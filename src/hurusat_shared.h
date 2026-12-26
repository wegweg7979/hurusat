/* hurusat_shared.h - the one definition of the GUI <-> engine state.
 *
 * Both sides include this header and map the same file in $XDG_RUNTIME_DIR:
 *   - the GUI writes the full preset under a seqlock (`seq`);
 *   - the engine (in-process audio thread now, LADSPA plugin later) reads it
 *     per block and publishes back the input/output spectrum and levels under
 *     `pseq`.
 */
#ifndef HURUSAT_SHARED_H
#define HURUSAT_SHARED_H

#include <stddef.h>
#include <stdint.h>

#include "glue_spectrum.h"
#include "hurusat_dsp.h"

#define HS_BINS        GLUE_BINS
#define HS_FFT_N       GLUE_FFT_N
#define HS_SHARED_MAGIC 0x48535539u /* "HSU9" (schema bumped: HsPreset lfo_mix/ef_mix fields) */
#define HS_SCHEMA       8u
#define HS_SHARED_SIZE  (1u * 1024u * 1024u)

typedef struct {
    unsigned int magic;
    int fs;
    uint32_t schema;

    /* ---- parameters, written by the GUI under `seq` ---- */
    volatile unsigned int seq;
    HsPreset preset;

    /* ---- what the engine is doing, written under `pseq` ---- */
    volatile unsigned int pseq;
    int running;
    int bypassed;             /* set by the plugin while its bypass port is up */
    unsigned long long frames;
    float in_level_db, out_level_db;
    float in_bins_db[HS_BINS];
    float out_bins_db[HS_BINS];
} HsShared;

#ifdef __cplusplus
extern "C" {
#endif

int hs_shared_default_path(char *buf, size_t n);
HsShared *hs_shared_open(const char *path, int create);
void hs_shared_close(HsShared *sh);
int hs_shared_initialised(const HsShared *sh);
int hs_shared_read_params(const HsShared *sh, HsPreset *out);
void hs_shared_write_params(HsShared *sh, const HsPreset *p);

/* Print/save a preset in the .sat text format. */
int hs_preset_save_file(const char *path, const HsPreset *p);

/* Log-spaced spectrum engine (shared by the GUI analyser; no alloc at run). */
typedef GlueSpec HsSpec;

static inline void hs_spec_init(HsSpec *sp, int fs) { glue_spec_init(sp, fs, GLUE_FFT_N, GLUE_BINS); }
static inline void hs_spec_reset(HsSpec *sp) { glue_spec_reset(sp); }
static inline int hs_spec_push(HsSpec *sp, const float *mono, int frames,
                              float *bins_db)
{ return glue_spec_push(sp, mono, frames, bins_db); }
static inline double hs_bin_freq(int b) { return glue_bin_freq(b); }

#ifdef __cplusplus
}
#endif
#endif
