/* hurusat_shared.c - mmap state file with seqlock handoff (params out,
 * spectrum back). The file lock/mapping/migration/seqlock lives in
 * glue_shared.c; this keeps the hurusat schema and thin wrappers. The
 * spectrum engine is glue_spectrum.c. */
#include "hurusat_shared.h"
#include "glue_shared.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define HS_SHARED_MAGIC_LEGACY 0x48535538u /* "HSU8" */

/* HsBandParam / HsPreset as of HSU8 (schema 7, before the lfo_mix/ef_mix
 * fields; the ef fields are present). */
typedef struct {
    int style;
    float drive_db;
    float mix;
    float bass_db;
    float mid_db;
    float treble_db;
    float pres_db;
    float level_db;
    float feedback;
    float fb_freq_hz;
    float dyn;
    float dyn_thresh_db;
    float dyn_attack_ms;
    float dyn_release_ms;
    float lfo;
    float ef;
} LegacyHsBandParam;

typedef struct {
    int bands;
    float cross_hz[HS_MAX_SPLITS];
    int oversample;
    int slope;
    int stereo;
    int linear_phase;
    float lfo_rate;
    int lfo_shape;
    float ef_attack_ms;
    float ef_release_ms;
    float output_db;
    int solo;
    LegacyHsBandParam band[HS_MAX_BANDS];
} LegacyHsPreset;

typedef struct {
    unsigned int magic;
    int fs;
    uint32_t schema;
    volatile unsigned int seq;
    LegacyHsPreset preset;
    volatile unsigned int pseq;
    int running;
    int bypassed;
    unsigned long long frames;
    float in_level_db, out_level_db;
    float in_bins_db[HS_BINS];
    float out_bins_db[HS_BINS];
} LegacyHsShared;

static void hs_shared_reset(HsShared *sh)
{
    memset(sh, 0, sizeof(*sh));
    sh->magic = HS_SHARED_MAGIC;
    sh->schema = HS_SCHEMA;
    sh->seq = 0;
    sh->pseq = 0;
    sh->running = 0;
    sh->bypassed = 0;
    hs_preset_default(&sh->preset);
    hs_preset_clamp(&sh->preset);
}

static void hs_migrate_legacy(HsShared *sh, const LegacyHsShared *old)
{
    LegacyHsShared src;
    memcpy(&src, old, sizeof(src));
    sh->magic = HS_SHARED_MAGIC;
    sh->schema = HS_SCHEMA;
    sh->fs = src.fs;
    sh->seq = src.seq;
    /* defaults supply the mix-modulation fields (lfo_mix/ef_mix amounts 0);
     * linear_phase, the LFO fields and the ef fields migrate as-is */
    hs_preset_default(&sh->preset);
    sh->preset.bands = src.preset.bands;
    memcpy(sh->preset.cross_hz, src.preset.cross_hz, sizeof(sh->preset.cross_hz));
    sh->preset.oversample = src.preset.oversample;
    sh->preset.slope = src.preset.slope;
    sh->preset.stereo = src.preset.stereo;
    sh->preset.linear_phase = src.preset.linear_phase;
    sh->preset.lfo_rate = src.preset.lfo_rate;
    sh->preset.lfo_shape = src.preset.lfo_shape;
    sh->preset.ef_attack_ms = src.preset.ef_attack_ms;
    sh->preset.ef_release_ms = src.preset.ef_release_ms;
    sh->preset.output_db = src.preset.output_db;
    sh->preset.solo = src.preset.solo;
    for (int b = 0; b < HS_MAX_BANDS; ++b) {
        const LegacyHsBandParam *lb = &src.preset.band[b];
        HsBandParam *bp = &sh->preset.band[b];
        bp->style = lb->style;
        bp->drive_db = lb->drive_db;
        bp->mix = lb->mix;
        bp->bass_db = lb->bass_db;
        bp->mid_db = lb->mid_db;
        bp->treble_db = lb->treble_db;
        bp->pres_db = lb->pres_db;
        bp->level_db = lb->level_db;
        bp->feedback = lb->feedback;
        bp->fb_freq_hz = lb->fb_freq_hz;
        bp->dyn = lb->dyn;
        bp->dyn_thresh_db = lb->dyn_thresh_db;
        bp->dyn_attack_ms = lb->dyn_attack_ms;
        bp->dyn_release_ms = lb->dyn_release_ms;
        bp->lfo = lb->lfo;
        bp->ef = lb->ef;
        /* lfo_mix/ef_mix stay at the defaults (0 = off) */
    }
    sh->pseq = src.pseq;
    sh->running = src.running;
    sh->bypassed = src.bypassed;
    sh->frames = src.frames;
    sh->in_level_db = src.in_level_db;
    sh->out_level_db = src.out_level_db;
    memcpy(sh->in_bins_db, src.in_bins_db, sizeof(sh->in_bins_db));
    memcpy(sh->out_bins_db, src.out_bins_db, sizeof(sh->out_bins_db));
}

static void hs_glue_reset(GlueShared *g, void *user)
{
    (void)user;
    hs_shared_reset((HsShared *)g->base);
}

static int hs_glue_migrate(GlueShared *g, const void *old, void *user)
{
    (void)user;
    hs_migrate_legacy((HsShared *)g->base, (const LegacyHsShared *)old);
    return 0;
}

static GlueShared hs_desc(const HsShared *sh)
{
    GlueShared g;
    glue_shared_desc(&g, (void *)sh, HS_SHARED_SIZE,
        HS_SHARED_MAGIC, HS_SCHEMA,
        offsetof(HsShared, preset), sizeof(HsPreset),
        offsetof(HsShared, magic), offsetof(HsShared, schema),
        offsetof(HsShared, seq), offsetof(HsShared, pseq));
    return g;
}

int hs_shared_default_path(char *buf, size_t n)
{
    const char *explicit_path = getenv("HURUSAT_SHARED");
    if (explicit_path && *explicit_path)
        return snprintf(buf, n, "%s", explicit_path) < (int)n ? 0 : -1;
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (!runtime || !*runtime) return -1;
    return snprintf(buf, n, "%s/hurusat-%ld.shared", runtime, (long)getuid()) < (int)n ? 0 : -1;
}

HsShared *hs_shared_open(const char *path, int create)
{
    if (!path || !*path) return NULL;
    GlueShared g;
    return glue_shared_open(&g, path, create,
        HS_SHARED_MAGIC, HS_SCHEMA, HS_SHARED_SIZE,
        offsetof(HsShared, preset), sizeof(HsPreset),
        offsetof(HsShared, magic), offsetof(HsShared, schema),
        offsetof(HsShared, seq), offsetof(HsShared, pseq),
        HS_SHARED_MAGIC_LEGACY, sizeof(LegacyHsShared),
        hs_glue_reset, NULL, hs_glue_migrate, NULL);
}

void hs_shared_close(HsShared *sh)
{
    if (sh) { GlueShared g = hs_desc(sh); glue_shared_close(&g); }
}

int hs_shared_initialised(const HsShared *sh)
{
    GlueShared g = hs_desc(sh);
    return glue_shared_initialised(&g);
}

int hs_shared_read_params(const HsShared *sh, HsPreset *out)
{
    GlueShared g = hs_desc(sh);
    return glue_shared_read_params(&g, out);
}

void hs_shared_write_params(HsShared *sh, const HsPreset *p)
{
    if (!sh || !p) return;
    HsPreset tmp = *p;
    hs_preset_clamp(&tmp);
    GlueShared g = hs_desc(sh);
    glue_shared_write_params(&g, &tmp);
}