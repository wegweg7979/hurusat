/* hurusat_dsp.h - multiband saturation DSP core (pure C, no dependencies).
 *
 * Split into up to 6 bands with Linkwitz-Riley crossovers (or, with
 * linear_phase on, a zero-phase complementary FIR tree), run each band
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
    /* per-band envelope-follower amount: how much this band's input peak
     * envelope (mapped to 0..1 over -60..0 dBFS) modulates its drive, added
     * as ef * 12 dB * ef_value next to the LFO term (same clamp; see
     * hs_process_chunk) */
    float ef;             /* -1..+1 (0 = off) */
    /* Per-band mix-modulation amounts (the modulation matrix: sources
     * LFO/EF x destinations drive/mix): how much the global LFO / this
     * band's envelope follower modulate the band's dry/wet mix, added
     * directly in mix units and clamped with the sum to 0..1 (see
     * hs_process_chunk). Defaults 0 = off. */
    float lfo_mix;        /* -1..+1 (0 = off) */
    float ef_mix;         /* -1..+1 (0 = off) */
} HsBandParam;

#define HS_STEREO_LR 0  /* channels run as L/R (default, existing behaviour) */
#define HS_STEREO_MS 1  /* channels run as mid/side: M = (L+R)/2, S = (L-R)/2 */

#define HS_LINEAR_PHASE_OFF 0 /* minimum-phase LR tree (default, existing) */
#define HS_LINEAR_PHASE_ON  1 /* zero-phase complementary FIR tree */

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
    int linear_phase;              /* HS_LINEAR_PHASE_OFF (default) or _ON */
    float lfo_rate;                /* LFO rate in Hz, 0.05..20 */
    int lfo_shape;                 /* HsLfoShape */
    float ef_attack_ms;            /* EF attack time, 0.5..100 (default 10) */
    float ef_release_ms;           /* EF release time, 1..2000 (default 150) */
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

/* Linear-phase FIR crossover (linear_phase = on). Per split at fc with
 * slope s dB/oct (n = s/12): a symmetric (zero-phase) FIR LP whose magnitude
 * targets 1/(1+(f/fc)^(2n)), odd length N in [HS_LIN_MIN_TAPS,
 * HS_LIN_MAX_TAPS], D = (N-1)/2 centre delay. The HP branch is not stored:
 * HP = (input delayed by D) - LP, so LP+HP is exactly a D-sample delay by
 * construction. History rings are pow2sized >= max taps. Band alignment
 * delay lines share one pool per channel: band k needs extra_k = T - cum_k
 * samples (T = sum of all D_s, cum_k = sum_{s<=k} D_s, last band 0); the
 * pool holds sum(extra_k+1) in the worst case (5 splits at Dmax, 6 bands:
 * 4092+3069+2046+1023 = 10230, plus per-segment +1 ring slots => 10240). */
#define HS_LIN_MAX_TAPS      2047
#define HS_LIN_MIN_TAPS      127
#define HS_LIN_MAX_HALF      1024  /* centre tap + Dmax pair taps */
#define HS_LIN_HIST_M        2048  /* pow2 ring >= HS_LIN_MAX_TAPS */
#define HS_LIN_DELAY_POOL_M  10240 /* per channel, see above */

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
    float ef_env;             /* EF peak envelope of the band input, linear;
                               * tracked every sample (pre-feedback), reset
                               * with the other band states */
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
    /* Linear-phase FIR tree (only used when cur.linear_phase is on; the
     * biquad tree above is untouched and kept for the off path). lin_taps
     * stores half the symmetric LP kernel: index 0 is the centre tap,
     * index k >= 1 the pair at +/-k. lin_hist is the per-split input
     * history ring; lin_pool holds the per-band alignment delay segments
     * (lin_delay_off/len per band, same layout in each channel). */
    float lin_taps[HS_MAX_SPLITS][HS_LIN_MAX_HALF];
    float lin_hist[HS_MAX_SPLITS][HS_MAX_CH][HS_LIN_HIST_M];
    int   lin_pos[HS_MAX_SPLITS][HS_MAX_CH];
    int   lin_D[HS_MAX_SPLITS];
    int   lin_latency;    /* deepest-path delay T = sum D_s (0 if lin off) */
    int   lin_extra[HS_MAX_BANDS];   /* per-band alignment delay */
    int   lin_delay_off[HS_MAX_BANDS];
    int   lin_delay_len[HS_MAX_BANDS];
    float lin_pool[HS_MAX_CH][HS_LIN_DELAY_POOL_M];
    int   lin_dpos[HS_MAX_BANDS][HS_MAX_CH];
    int   lin_ready;      /* lin_* describes cur (skip redundant redesign) */
    /* per-band feedback filter + dynamics detector constants */
    HsBqC fb_c[HS_MAX_BANDS];
    int   dyn_dir[HS_MAX_BANDS];       /* -1 gate, 0 off, +1 compress */
    float dyn_ratio[HS_MAX_BANDS];
    float dyn_range_db[HS_MAX_BANDS];
    float dyn_thresh[HS_MAX_BANDS];
    float dyn_att[HS_MAX_BANDS];       /* one-pole coefficients */
    float dyn_rel[HS_MAX_BANDS];
    /* Envelope-follower coefficients and the current 64-sample control
     * block's boundary drive values (per band, per channel). The EF term
     * is evaluated only at grid boundaries (one log10f + powf per band per
     * channel per boundary) and linearly interpolated across the block
     * that follows, exactly like the LFO's drive values; the envelope
     * itself runs per sample. ef_mod_block is the global grid-block index
     * ef_drv0/1 describe (ULLONG_MAX = none computed yet, e.g. right after
     * an apply); ef_prev_value is the ef_value mapped from the envelope at
     * the previous grid boundary, the interpolation start of the current
     * block's EF term. */
    float ef_att[HS_MAX_BANDS];        /* one-pole coefficients */
    float ef_rel[HS_MAX_BANDS];
    float ef_prev_value[HS_MAX_BANDS][HS_MAX_CH];
    int ef_prev_valid[HS_MAX_BANDS][HS_MAX_CH];
    float ef_drv0[HS_MAX_BANDS][HS_MAX_CH], ef_drv1[HS_MAX_BANDS][HS_MAX_CH];
    float ef_eff0[HS_MAX_BANDS][HS_MAX_CH], ef_eff1[HS_MAX_BANDS][HS_MAX_CH];
    /* Effective-mix boundary values for the EF path, computed in the same
     * recompute as ef_drv0/1 (so the EF mix term lags a block exactly like
     * the EF drive term): clamp(mix + lfo_mix*lfo_value +
     * ef_mix*ef_value) at the two grid boundaries. */
    float ef_mix0[HS_MAX_BANDS][HS_MAX_CH], ef_mix1[HS_MAX_BANDS][HS_MAX_CH];
    unsigned long long ef_mod_block;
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
 * slope/stereo/linear_phase/solo/per-band style, and crossover frequencies
 * while linear_phase is on) applies instantly; other parameters blend over ~10 ms
 * and tone/crossover/feedback coefficients slew over ~5 ms (per-band lfo,
 * ef, lfo_mix and ef_mix amounts and lfo_rate blend like drive;
 * ef_attack_ms/ef_release_ms blend like the dynamics times; lfo_shape
 * switches instantly, like style). The first call after init applies
 * instantly, matching the CLI/harness. The LFO phase is never reset
 * by this path, topology switches included. */
void hs_apply_rt(HsState *s, const HsPreset *p);
/* Process `frames` interleaved frames in place. */
void hs_process(HsState *s, float *buf, int frames);

/* Latency (in frames at base rate) the oversampler adds for factor os. */
double hs_os_latency(int os);

/* Added crossover latency of the live preset, in frames at the state's fs:
 * the linear-phase FIR tree's deepest-path delay sum_s D_s, or 0 for the
 * minimum-phase LR tree. A wet (non-clean) band adds hs_os_latency() on top
 * of this (its dry part is fractionally delayed to match, as before). */
int hs_crossover_latency(const HsState *s);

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
