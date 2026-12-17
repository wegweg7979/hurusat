/* hurusat_dsp.h - multiband saturation DSP core (pure C, no dependencies).
 *
 * Split into up to 6 bands with Linkwitz-Riley crossovers, run each band
 * through a drive -> oversampled waveshaper -> DC block -> tone stack ->
 * level -> mix chain, sum. Shared by the CLI and (later) the GUI/plugin.
 */
#ifndef HURUSAT_DSP_H
#define HURUSAT_DSP_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HS_MAX_BANDS  6
#define HS_MAX_SPLITS 5   /* bands - 1 */
#define HS_MAX_CH     2

typedef enum {
    HS_CLEAN = 0,     /* identity: gain staging / crossover tests */
    HS_TUBE_CLEAN,
    HS_TUBE_JUICY,
    HS_TAPE_WARM,
    HS_TAPE_EXTREME,
    HS_AMP_US,
    HS_AMP_UK,
    HS_TRANS_SUBTLE,
    HS_TRANS_WARM,
    HS_FOLDBACK,
    HS_RECTIFY,
    HS_DESTROY,
    HS_STYLE_COUNT
} HsStyle;

typedef struct {
    int style;            /* HsStyle */
    float drive_db;       /* 0..36 */
    float mix;            /* 0..1 dry/wet for the band */
    float bass_db;        /* -15..+15, low shelf 100 Hz */
    float mid_db;         /* -15..+15, bell 900 Hz */
    float treble_db;      /* -15..+15, high shelf 3.5 kHz */
    float pres_db;        /* -15..+15, bell 5.5 kHz */
    float level_db;       /* -60..+18 */
} HsBandParam;

typedef struct {
    int bands;                     /* 1..6 */
    float cross_hz[HS_MAX_SPLITS]; /* split s between band s and s+1 */
    int oversample;                /* 1, 2, 4 or 8 */
    float output_db;               /* -60..+18 */
    int solo;                      /* -1 none, else band index */
    HsBandParam band[HS_MAX_BANDS];
} HsPreset;

/* ---- shaper ------------------------------------------------------------- */

typedef struct {
    float hold;
    int cnt;
} HsShaperState;

/* Raw waveshaper transfer for an already driven sample u. */
float hs_shape(int style, float u, HsShaperState *st, float drive_db);

const char *hs_style_name(int style);
int hs_style_from_name(const char *name);
const char *hs_style_desc(int style);

/* ---- filters ------------------------------------------------------------ */

typedef struct { double b0, b1, b2, a1, a2; } HsBqC;
typedef struct { double z1, z2; } HsBqS;
typedef struct { float z1, z2; } HsBqSf;

typedef struct {
    float z1, z2;
} HsTiny;

/* ---- per band / channel state ------------------------------------------- */

#define HS_HB_M 64 /* halfband history ring (long kernel: 48 taps per phase) */

typedef struct {
    float hist[HS_HB_M];   /* up: input history; down: even stream */
    float hist2[HS_HB_M];  /* down: odd stream */
    int pos;
} HsHb;

typedef struct {
    HsHb up[3], dn[3];        /* up to 8x */
    HsShaperState sh;
    float dc_x1, dc_y1;
    HsBqSf tone[4];
    float dline[128];         /* dry alignment delay line (max OS latency 58.25) */
    int dpos;
} HsBandCh;

typedef struct {
    int fs, ch;
    HsPreset cur;
    int os_stages;
    double dry_lat;
    HsBqC tone_c[HS_MAX_BANDS][4];
    /* crossover tree: split s = input to band s (LP) + rest (HP) */
    HsBqC xlp_c[HS_MAX_SPLITS][2];
    HsBqC xhp_c[HS_MAX_SPLITS][2];
    HsBqSf xlp[HS_MAX_SPLITS][2][2];
    HsBqSf xhp[HS_MAX_SPLITS][2][2];
    /* LR4 split allpass (LP+HP), used to phase-align shallower bands:
     * band k passes through A_j for every deeper split j > k so all bands
     * sum to a flat-magnitude allpass. */
    HsBqC ap_c[HS_MAX_SPLITS][2];
    HsBqSf ap[HS_MAX_BANDS][HS_MAX_SPLITS][2];
    HsBandCh bch[HS_MAX_BANDS][HS_MAX_CH];
} HsState;

/* ---- lifecycle ---------------------------------------------------------- */

int  hs_init(HsState *s, int fs, int ch);
void hs_apply(HsState *s, const HsPreset *p);
/* Process `frames` interleaved frames in place. */
void hs_process(HsState *s, float *buf, int frames);

/* Latency (in frames at base rate) the oversampler adds for factor os. */
double hs_os_latency(int os);

/* ---- presets ------------------------------------------------------------ */

void hs_preset_default(HsPreset *p);
void hs_preset_clamp(HsPreset *p);
/* Returns 0 on success, -1 on parse error (msg written to err). */
int  hs_preset_parse_file(const char *path, HsPreset *p, char *err, size_t errn);
/* Look up a preset by name: first ./presets/NAME.sat, then
 * $XDG_CONFIG_HOME/hurusat/presets/NAME.sat (or ~/.config). */
int  hs_preset_path(const char *name, char *buf, size_t n);
/* Write a preset in the .sat text format. Returns 0 on success. */
int  hs_preset_save_file(const char *path, const HsPreset *p);
void hs_preset_print(const HsPreset *p, void (*out)(const char *line, void *ud), void *ud);

#ifdef __cplusplus
}
#endif
#endif
