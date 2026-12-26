/* Shared-file lifecycle: old-layout migration + backup, short-file extension,
 * compatible reopen, corrupt-file backup, and no-create on a missing file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <glob.h>
#include <sys/stat.h>
#include "hurusat_shared.h"

#define CHECK(cond, ...) do { ++checks; if (!(cond)) { ++failures; \
    fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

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
} LegacyHs;

static int write_legacy(const char *path)
{
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    LegacyHs old;
    memset(&old, 0, sizeof(old));
    old.magic = 0x48535538u; /* HSU8 */
    old.fs = 48000;
    old.schema = 7;
    old.seq = 11;
    old.preset.bands = 2;
    old.preset.oversample = 2;
    old.preset.slope = 48;
    old.preset.stereo = HS_STEREO_MS;
    old.preset.linear_phase = HS_LINEAR_PHASE_ON;
    old.preset.lfo_rate = 2.5f;
    old.preset.lfo_shape = HS_LFO_TRI;
    old.preset.ef_attack_ms = 27.0f;
    old.preset.ef_release_ms = 333.0f;
    old.preset.output_db = -3.0f;
    old.preset.solo = -1;
    old.preset.band[0].feedback = 0.37f;
    old.preset.band[0].lfo = 0.33f;
    old.preset.band[0].ef = 0.44f;
    old.preset.band[1].dyn = 0.4f;
    old.preset.band[1].lfo = -0.25f;
    old.preset.band[1].ef = -0.55f;
    old.pseq = 5;
    old.running = 1;
    old.bypassed = 1;
    old.frames = 555001;
    old.in_level_db = -10.0f;
    old.out_level_db = -14.0f;
    for (int i = 0; i < HS_BINS; ++i) old.in_bins_db[i] = (float)(i + 1);
    if (write(fd, &old, sizeof(old)) != (ssize_t)sizeof(old)) { close(fd); return -1; }
    close(fd);
    return 0;
}

static int write_new(const char *path, float output_db, int oversample, unsigned long long frames)
{
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    HsShared sh;
    memset(&sh, 0, sizeof(sh));
    sh.magic = HS_SHARED_MAGIC;
    sh.schema = HS_SCHEMA;
    sh.fs = 48000;
    sh.seq = 13;
    hs_preset_default(&sh.preset);
    sh.preset.bands = 3;
    sh.preset.oversample = oversample;
    sh.preset.output_db = output_db;
    sh.preset.band[0].feedback = 0.5f;
    sh.pseq = 6;
    sh.running = 0;
    sh.frames = frames;
    if (write(fd, &sh, sizeof(sh)) != (ssize_t)sizeof(sh)) { close(fd); return -1; }
    close(fd);
    return 0;
}

static int count_backups(const char *path)
{
    char pat[700];
    snprintf(pat, sizeof(pat), "%s.bak.*", path);
    glob_t g;
    int n = (glob(pat, 0, NULL, &g) == 0) ? (int)g.gl_pathc : 0;
    if (g.gl_pathc) globfree(&g);
    return n;
}

static int backup_is_legacy(const char *bak)
{
    int fd = open(bak, O_RDONLY);
    if (fd < 0) return 0;
    LegacyHs old;
    ssize_t n = read(fd, &old, sizeof(old));
    close(fd);
    if (n != (ssize_t)sizeof(old)) return 0;
    return old.magic == 0x48535538u && old.preset.bands == 2
        && old.preset.oversample == 2 && old.preset.slope == 48
        && old.preset.stereo == HS_STEREO_MS
        && old.preset.band[0].feedback == 0.37f
        && old.frames == 555001 && old.in_bins_db[0] == 1.0f;
}

int main(void)
{
    int checks = 0, failures = 0;
    char path[512], path2[512], path3[512], path4[512];
    snprintf(path, sizeof(path), "/tmp/hs-life-%d.shared", (int)getpid());
    snprintf(path2, sizeof(path2), "/tmp/hs-life2-%d.shared", (int)getpid());
    snprintf(path3, sizeof(path3), "/tmp/hs-life3-%d.shared", (int)getpid());
    snprintf(path4, sizeof(path4), "/tmp/hs-life4-%d.shared", (int)getpid());
    unlink(path); unlink(path2); unlink(path3); unlink(path4);
    char lock[600];
    snprintf(lock, sizeof(lock), "%s.lock", path); unlink(lock);

    /* 1. old-layout file with a known preset: migrate and back up. */
    CHECK(write_legacy(path) == 0, "write legacy file");
    HsShared *sh = hs_shared_open(path, 1);
    CHECK(sh != NULL, "open legacy returned NULL");
    if (sh) {
        CHECK(sh->magic == HS_SHARED_MAGIC, "magic after migrate %x", sh->magic);
        CHECK(sh->schema == HS_SCHEMA, "schema after migrate %u", sh->schema);
        CHECK(sh->preset.bands == 2, "band count not migrated (%d)", sh->preset.bands);
        CHECK(sh->preset.oversample == 2, "oversample not migrated (%d)", sh->preset.oversample);
        CHECK(sh->preset.output_db == -3.0f, "output gain not migrated (%.1f)", sh->preset.output_db);
        CHECK(sh->preset.band[0].feedback == 0.37f, "feedback not migrated (%.2f)", sh->preset.band[0].feedback);
        CHECK(sh->preset.band[1].dyn == 0.4f, "dyn not migrated (%.2f)", sh->preset.band[1].dyn);
        CHECK(sh->preset.slope == 48, "slope not migrated (%d)", sh->preset.slope);
        CHECK(sh->preset.stereo == HS_STEREO_MS, "stereo not migrated (%d)", sh->preset.stereo);
        CHECK(sh->preset.lfo_rate == 2.5f, "lfo_rate migrated (%.3f)", sh->preset.lfo_rate);
        CHECK(sh->preset.lfo_shape == HS_LFO_TRI, "lfo_shape migrated (%d)", sh->preset.lfo_shape);
        CHECK(sh->preset.band[0].lfo == 0.33f && sh->preset.band[1].lfo == -0.25f,
              "band lfo migrated (%.3f/%.3f)",
              sh->preset.band[0].lfo, sh->preset.band[1].lfo);
        CHECK(sh->preset.linear_phase == HS_LINEAR_PHASE_ON,
              "linear_phase migrated (%d)", sh->preset.linear_phase);
        CHECK(sh->preset.band[0].ef == 0.44f && sh->preset.band[1].ef == -0.55f,
              "ef amounts migrated (%.2f/%.2f)",
              sh->preset.band[0].ef, sh->preset.band[1].ef);
        CHECK(sh->preset.ef_attack_ms == 27.0f && sh->preset.ef_release_ms == 333.0f,
              "ef times migrated (%.1f/%.1f)",
              sh->preset.ef_attack_ms, sh->preset.ef_release_ms);
        CHECK(sh->preset.band[0].lfo_mix == 0.0f && sh->preset.band[1].lfo_mix == 0.0f &&
              sh->preset.band[0].ef_mix == 0.0f && sh->preset.band[1].ef_mix == 0.0f,
              "mix-mod amounts default to 0 after HSU8 migrate (%.2f/%.2f/%.2f/%.2f)",
              sh->preset.band[0].lfo_mix, sh->preset.band[1].lfo_mix,
              sh->preset.band[0].ef_mix, sh->preset.band[1].ef_mix);
        CHECK(sh->seq == 11, "seq not migrated (%u)", sh->seq);
        CHECK(sh->frames == 555001, "frames not migrated (%llu)", sh->frames);
        CHECK(sh->running == 1, "running not migrated (%d)", sh->running);
        CHECK(sh->bypassed == 1, "bypassed not migrated (%d)", sh->bypassed);
        CHECK(sh->in_bins_db[0] == 1.0f, "bins not migrated");
        printf("ok  legacy schema migrated in place (preset/bins/frames kept)\n");
        hs_shared_close(sh);
    }
    CHECK(count_backups(path) == 1, "expected 1 backup after migrate, got %d", count_backups(path));
    char pat[700];
    snprintf(pat, sizeof(pat), "%s.bak.*", path);
    glob_t g;
    if (glob(pat, 0, NULL, &g) == 0 && g.gl_pathc > 0) {
        CHECK(backup_is_legacy(g.gl_pathv[0]), "backup does not contain the old preset/bins");
        printf("ok  old-layout file backed up before migration\n");
        globfree(&g);
    }

    /* 2. short new-schema file: extend, keep preset, no backup. */
    CHECK(write_new(path2, -7.0f, 4, 888888) == 0, "write short new file");
    struct stat st;
    CHECK(stat(path2, &st) == 0, "stat short file");
    if (st.st_size > 0 && st.st_size < (off_t)(1024 * 1024)) {
        HsShared *sh2 = hs_shared_open(path2, 1);
        CHECK(sh2 != NULL, "open short new file returned NULL");
        if (sh2) {
            CHECK(sh2->preset.output_db == -7.0f, "short preset not preserved (%.1f)", sh2->preset.output_db);
            CHECK(sh2->preset.oversample == 4, "short oversample not preserved (%d)", sh2->preset.oversample);
            CHECK(sh2->frames == 888888, "short frames not preserved (%llu)", sh2->frames);
            CHECK(stat(path2, &st) == 0 && st.st_size == (off_t)(1024 * 1024),
                  "short file not extended to mapping size (%ld)", (long)st.st_size);
            printf("ok  short new-schema file extended, preset preserved\n");
            hs_shared_close(sh2);
        }
        CHECK(count_backups(path2) == 0, "compatible new file was backed up");
    }

    /* 3. corrupt file: backed up, new default created. */
    {
        int fd = open(path3, O_RDWR | O_CREAT | O_TRUNC, 0600);
        CHECK(fd >= 0, "create corrupt file");
        if (fd >= 0) {
            const char *bad = "XXXXBAD!";
            if (write(fd, bad, 8) != 8) {}
            close(fd);
        }
    }
    HsShared *sh3 = hs_shared_open(path3, 1);
    CHECK(sh3 != NULL, "open corrupt file returned NULL");
    if (sh3) {
        HsPreset def;
        hs_preset_default(&def);
        CHECK(sh3->preset.output_db == def.output_db,
              "corrupt file did not reset to default (%.1f)", sh3->preset.output_db);
        CHECK(sh3->schema == HS_SCHEMA, "corrupt file not schema %u", sh3->schema);
        printf("ok  corrupt file backed up and reset to default\n");
        hs_shared_close(sh3);
    }
    CHECK(count_backups(path3) == 1, "corrupt file was not backed up");

    /* 4. create=0 on a corrupt file: NULL, untouched; create=1 recovers. */
    {
        int fd = open(path4, O_RDWR | O_CREAT | O_TRUNC, 0600);
        CHECK(fd >= 0, "create corrupt file 4");
        if (fd >= 0) {
            const char *bad = "XXXXBAD!";
            if (write(fd, bad, 8) != 8) {}
            close(fd);
        }
        CHECK(hs_shared_open(path4, 0) == NULL, "create=0 on corrupt returned non-NULL");
        unsigned char m[4] = {0};
        int rfd = open(path4, O_RDONLY);
        if (rfd >= 0) { read(rfd, m, 4); close(rfd); }
        CHECK(m[0] == 'X' && m[1] == 'X' && m[2] == 'X' && m[3] == 'X',
              "create=0 modified the corrupt file");
        CHECK(count_backups(path4) == 0, "create=0 backed up/modified the corrupt file");
        HsShared *sh4 = hs_shared_open(path4, 1);
        CHECK(sh4 != NULL && sh4->schema == HS_SCHEMA,
              "create=1 did not recover the corrupt file");
        CHECK(count_backups(path4) == 1, "create=1 did not back up the corrupt file");
        if (sh4) hs_shared_close(sh4);
        printf("ok  create=0 leaves corrupt file alone; create=1 backs it up\n");
        unlink(path4);
        snprintf(pat, sizeof(pat), "%s.bak.*", path4);
        glob_t g2;
        if (glob(pat, 0, NULL, &g2) == 0) {
            for (size_t i = 0; i < g2.gl_pathc; ++i) unlink(g2.gl_pathv[i]);
            globfree(&g2);
        }
    }
    HsShared *none = hs_shared_open("/tmp/hs-life-missing-%d.shared", 0);
    CHECK(none == NULL, "create=0 on missing returned non-NULL");
    CHECK(access("/tmp/hs-life-missing-%d.shared", F_OK) != 0, "create=0 created the file");
    printf("ok  create=0 on missing returns NULL without creating\n");

    printf("\n%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
