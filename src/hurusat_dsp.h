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
#define HS_MAX_XSEC   4   /* LR8: 4 biquad sections per LP/HP split branch */
#define HS_MAX_APSEC  2   /* LR8 phase-alignment allpass needs 2 sections;
                           * LR2 (1st-order) and LR4 need 1 */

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
    /* per-band feedback: processed band output fed back into the band input
     * through a resonant bandpass at fb_freq_hz */
    float feedback;       /* 0..0.95 loop gain (0 = off) */
    float fb_freq_hz;     /* 80..8000 ringing frequency */
    /* per-band dynamics: negative = gate/expander, positive = compressor */
    float dyn;            /* -1..+1 (0 = off) */
    float dyn_thresh_db;  /* -60..0 dBFS envelope threshold */
    float dyn_attack_ms;  /* 0.5..100 */
    float dyn_release_ms; /* 5..2000 */
    /* per-band LFO amount: how much the global LFO modulates this band's
     * drive, added as lfo * 12 dB * lfo_value (clamped to 0..36 dB) */
    float lfo;            /* -1..+1 (0 = off) */
} HsBandParam;

#define HS_STEREO_LR 0  /* channels run as L/R (default, existing behaviour) */
#define HS_STEREO_MS 1  /* channels run as mid/side: M = (L+R)/2, S = (L-R)/2 */

typedef enum {
    HS_LFO_SINE = 0,    /* sin(2*pi*p) */
    HS_LFO_TRI,         /* p < 0.5 ? -1+4p : 3-4p */
    HS_LFO_SAW,         /* 2p-1 */
    HS_LFO_SQUARE       /* p < 0.5 ? +1 : -1 */
} HsLfoShape;

typedef struct {
    int bands;                     /* 1..6 */
    float cross_hz[HS_MAX_SPLITS]; /* split s between band s and s+1 */
    int oversample;                /* 1, 2, 4 or 8 */
    int slope;                     /* crossover slope dB/oct: 12, 24 or 48 */
    int stereo;                    /* HS_STEREO_LR or HS_STEREO_MS */
    float lfo_rate;                /* LFO rate in Hz, 0.05..20 */
    int lfo_shape;                 /* HsLfoShape */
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
    HsBqSf fb_filt;           /* bandpass state of the feedback loop */
    float fb_sig;             /* filtered band output fed back next sample */
    float dyn_env;            /* peak envelope of the band input (linear) */
} HsBandCh;

typedef struct {
    int fs, ch;
    HsPreset cur;
    HsPreset tgt;
    int rt_ready, rt_active;
    HsBqC tone_tgt[HS_MAX_BANDS][4];
    HsBqC xlp_tgt[HS_MAX_SPLITS][HS_MAX_CH][HS_MAX_XSEC];
    HsBqC xhp_tgt[HS_MAX_SPLITS][HS_MAX_CH][HS_MAX_XSEC];
    HsBqC ap_tgt[HS_MAX_SPLITS][HS_MAX_CH][HS_MAX_APSEC];
    HsBqC fb_tgt[HS_MAX_BANDS];
    int os_stages;
    double dry_lat;
    HsBqC tone_c[HS_MAX_BANDS][4];
    /* crossover tree: split s = input to band s (LP) + rest (HP).
     * Sections beyond the current slope's count stay identity/unused. */
    HsBqC xlp_c[HS_MAX_SPLITS][HS_MAX_CH][HS_MAX_XSEC];
    HsBqC xhp_c[HS_MAX_SPLITS][HS_MAX_CH][HS_MAX_XSEC];
    HsBqSf xlp[HS_MAX_SPLITS][HS_MAX_CH][HS_MAX_XSEC];
    HsBqSf xhp[HS_MAX_SPLITS][HS_MAX_CH][HS_MAX_XSEC];
    /* Split-sum allpass (LR2: LP-HP, LR4/LR8: LP+HP), used to phase-align
     * shallower bands: band k passes through A_j for every deeper split
     * j > k so all bands sum to a flat-magnitude allpass. */
    HsBqC ap_c[HS_MAX_SPLITS][HS_MAX_CH][HS_MAX_APSEC];
    HsBqSf ap[HS_MAX_BANDS][HS_MAX_SPLITS][HS_MAX_CH][HS_MAX_APSEC];
    /* per-band feedback filter + dynamics detector constants */
    HsBqC fb_c[HS_MAX_BANDS];
    int   dyn_dir[HS_MAX_BANDS];       /* -1 gate, 0 off, +1 compress */
    float dyn_ratio[HS_MAX_BANDS];
    float dyn_range_db[HS_MAX_BANDS];
    float dyn_thresh[HS_MAX_BANDS];
    float dyn_att[HS_MAX_BANDS];       /* one-pole coefficients */
    float dyn_rel[HS_MAX_BANDS];
    /* Global LFO phase: cycles at lfo_pos (samples since reset) and the
     * sample index itself. lfo_pos is zeroed by hs_init/hs_apply and is a
     * pure function of samples processed since then (for a fixed rate);
     * hs_apply_rt never resets it, including topology re-applies. The
     * phase at any sample index is evaluated in closed form from the
     * anchor (the sample index/phase/rate at the last rate change), so
     * boundary values are identical for every host chunking. */
    unsigned long long lfo_pos;
    double lfo_phase;
    unsigned long long lfo_anchor_pos;
    double lfo_anchor_phase;
    float lfo_anchor_rate;
    HsBandCh bch[HS_MAX_BANDS][HS_MAX_CH];
} HsState;

/* ---- lifecycle ---------------------------------------------------------- */

int  hs_init(HsState *s, int fs, int ch);
/* Apply a preset instantly and restart the global LFO phase at 0 (the
 * usual hs_init + hs_apply setup therefore starts the LFO at phase 0). */
void hs_apply(HsState *s, const HsPreset *p);
/* Same as hs_apply but smooths preset changes: topology (style/bands/oversample/
 * slope/stereo/solo/per-band style) applies instantly; other parameters blend over ~10 ms
 * and tone/crossover/feedback coefficients slew over ~5 ms (per-band lfo
 * amounts and lfo_rate blend like drive; lfo_shape switches instantly, like
 * style). The first call after init applies instantly, matching the
 * CLI/harness. The LFO phase is never reset by this path, topology
 * switches included. */
void hs_apply_rt(HsState *s, const HsPreset *p);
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
