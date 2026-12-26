#include "hurusat_dsp.h"

#include <limits.h>
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---- halfband kernels ---------------------------------------------------
 * Two sizes: the stage touching the base rate must not fold audio-band
 * harmonics back (95-tap Blackman: flat to 22 kHz, -78 dB by 27 kHz); the
 * outer stages sit far above the audio band and use 31 taps. */

#define HS_K_SHORT 1
#define HS_K_LONG  0
static float g_E[2][HS_HB_M];
static float g_O[2][HS_HB_M];
static float g_C[2];
static int   g_M[2];       /* phase-kernel length per size */
static int   g_mask[2];    /* ring mask covering g_M */
static int   g_kernels_ready;

static void build_kernel(int set, int N)
{
    double h[128];
    int c = (N - 1) / 2;
    for (int k = 0; k < N; ++k) {
        double x = (k - c) * 0.5;
        double sg = fabs(x) < 1e-12 ? 1.0 : sin(M_PI * x) / (M_PI * x);
        double w = 0.42 - 0.5 * cos(2.0 * M_PI * k / (N - 1))
                 + 0.08 * cos(4.0 * M_PI * k / (N - 1));
        h[k] = sg * w;
    }
    int M = (N + 1) / 2;
    int mask = 64;
    for (int j = 0; j < M; ++j) g_E[set][j] = (float)h[2 * j];
    for (int j = 0; j < M - 1; ++j) g_O[set][j] = (float)h[2 * j + 1];
    g_O[set][M - 1] = 0.0f;
    g_C[set] = (float)h[c];
    g_M[set] = M;
    g_mask[set] = mask - 1;
}

static void build_kernels(void)
{
    if (g_kernels_ready) return;
    build_kernel(HS_K_LONG, 95);
    build_kernel(HS_K_SHORT, 31);
    g_kernels_ready = 1;
}

/* Upsample by 2: one input sample -> two output samples (E phase, centre). */
static inline void hb_up(HsHb *hb, int set, float x, float *out)
{
    int M = g_M[set], mask = g_mask[set];
    hb->hist[hb->pos & mask] = x;
    hb->pos++;
    int p = hb->pos;
    const float *e = hb->hist;
    float a = 0.0f;
    for (int j = 0; j < M; ++j)
        a += g_E[set][j] * e[(p - 1 - j) & mask];
    int cd = ((M * 2 - 1) / 2 - 1) / 2; /* centre-tap delay in input samples */
    out[0] = a;
    out[1] = g_C[set] * e[(p - 1 - cd) & mask];
}

/* Downsample by 2: two input samples -> one output sample.
 * y[n] = sum_j E[j]*v[n-j] + sum_j O[j]*w[n-1-j], halfband DC gain 2 -> 0.5. */
static inline float hb_down(HsHb *hb, int set, float u0, float u1)
{
    int M = g_M[set], mask = g_mask[set];
    hb->hist[hb->pos & mask] = u0;
    hb->hist2[hb->pos & mask] = u1;
    hb->pos++;
    int p = hb->pos;
    float y = 0.0f;
    for (int j = 0; j < M; ++j)
        y += g_E[set][j] * hb->hist[(p - 1 - j) & mask];
    for (int j = 0; j < M; ++j)
        y += g_O[set][j] * hb->hist2[(p - 2 - j) & mask];
    return 0.5f * y;
}

/* ---- biquads ------------------------------------------------------------ */

static void bq_identity(HsBqC *c)
{
    c->b0 = 1.0; c->b1 = 0.0; c->b2 = 0.0; c->a1 = 0.0; c->a2 = 0.0;
}

static void bq_norm(HsBqC *c, double b0, double b1, double b2,
                    double a0, double a1, double a2)
{
    c->b0 = b0 / a0; c->b1 = b1 / a0; c->b2 = b2 / a0;
    c->a1 = a1 / a0; c->a2 = a2 / a0;
}

static double clampd(double x, double lo, double hi)
{
    return x < lo ? lo : (x > hi ? hi : x);
}

static void bq_lp(HsBqC *c, double fc, double q, int fs)
{
    double f = clampd(fc, 10.0, 0.45 * fs);
    double w0 = 2.0 * M_PI * f / fs;
    double cs = cos(w0), sn = sin(w0);
    double alpha = sn / (2.0 * q);
    bq_norm(c, (1 - cs) * 0.5, 1 - cs, (1 - cs) * 0.5,
            1 + alpha, -2 * cs, 1 - alpha);
}

static void bq_hp(HsBqC *c, double fc, double q, int fs)
{
    double f = clampd(fc, 10.0, 0.45 * fs);
    double w0 = 2.0 * M_PI * f / fs;
    double cs = cos(w0), sn = sin(w0);
    double alpha = sn / (2.0 * q);
    bq_norm(c, (1 + cs) * 0.5, -(1 + cs), (1 + cs) * 0.5,
            1 + alpha, -2 * cs, 1 - alpha);
}

static void bq_shelf(HsBqC *c, double fc, double q, double gain_db, int fs, int high)
{
    if (fabs(gain_db) < 0.01) { bq_identity(c); return; }
    double f = clampd(fc, 10.0, 0.45 * fs);
    double w0 = 2.0 * M_PI * f / fs;
    double cs = cos(w0), sn = sin(w0);
    double A = pow(10.0, gain_db / 40.0);
    double alpha = sn / (2.0 * q);
    double sqA = sqrt(A);
    double b0, b1, b2, a0, a1, a2;
    if (!high) {
        b0 = A * ((A + 1) - (A - 1) * cs + 2 * sqA * alpha);
        b1 = 2 * A * ((A - 1) - (A + 1) * cs);
        b2 = A * ((A + 1) - (A - 1) * cs - 2 * sqA * alpha);
        a0 = (A + 1) + (A - 1) * cs + 2 * sqA * alpha;
        a1 = -2 * ((A - 1) + (A + 1) * cs);
        a2 = (A + 1) + (A - 1) * cs - 2 * sqA * alpha;
    } else {
        b0 = A * ((A + 1) + (A - 1) * cs + 2 * sqA * alpha);
        b1 = -2 * A * ((A - 1) + (A + 1) * cs);
        b2 = A * ((A + 1) + (A - 1) * cs - 2 * sqA * alpha);
        a0 = (A + 1) - (A - 1) * cs + 2 * sqA * alpha;
        a1 = 2 * ((A - 1) - (A + 1) * cs);
        a2 = (A + 1) - (A - 1) * cs - 2 * sqA * alpha;
    }
    bq_norm(c, b0, b1, b2, a0, a1, a2);
}

/* Linkwitz-Riley split-sum allpass section at fc with Q = q (verified
 * against closed form): for LR4 a single Q = 1/sqrt2 section, because the
 * (1+s^4) numerator cancels one of the two identical Butterworth sections;
 * for LR8 one such section per 4th-order Butterworth pair (2 total). */
static void bq_lr_allpass(HsBqC *c, double fc, double q, int fs)
{
    double f = clampd(fc, 10.0, 0.45 * fs);
    double w0 = 2.0 * M_PI * f / fs;
    double cs = cos(w0), sn = sin(w0);
    double alpha = sn / (2.0 * q);
    bq_norm(c, 1 - alpha, -2 * cs, 1 + alpha, 1 + alpha, -2 * cs, 1 - alpha);
}

/* 1st-order sections for LR2 (two identical cascaded per branch, critically
 * damped), stored as degenerate biquads (b2 = a2 = 0). K = tan(pi*fc/fs) is
 * the bilinear-transform constant for the prewarped corner. */
static void bq_lp1(HsBqC *c, double fc, int fs)
{
    double f = clampd(fc, 10.0, 0.45 * fs);
    double K = tan(M_PI * f / (double)fs);
    bq_norm(c, K, K, 0.0, K + 1.0, K - 1.0, 0.0);
}

static void bq_hp1(HsBqC *c, double fc, int fs)
{
    double f = clampd(fc, 10.0, 0.45 * fs);
    double K = tan(M_PI * f / (double)fs);
    bq_norm(c, 1.0, -1.0, 0.0, K + 1.0, K - 1.0, 0.0);
}

/* LR2 split-sum identity: LP2 - HP2 is this 1st-order allpass (analog
 * (1-s)/(1+s); the (1-s^2) numerator cancels one cascaded section). */
static void bq_ap1(HsBqC *c, double fc, int fs)
{
    double f = clampd(fc, 10.0, 0.45 * fs);
    double K = tan(M_PI * f / (double)fs);
    bq_norm(c, K - 1.0, K + 1.0, 0.0, K + 1.0, K - 1.0, 0.0);
}

static void bq_bell(HsBqC *c, double fc, double q, double gain_db, int fs)
{
    if (fabs(gain_db) < 0.01) { bq_identity(c); return; }
    double f = clampd(fc, 10.0, 0.45 * fs);
    double w0 = 2.0 * M_PI * f / fs;
    double cs = cos(w0), sn = sin(w0);
    double A = pow(10.0, gain_db / 40.0);
    double alpha = sn / (2.0 * q);
    bq_norm(c, 1 + alpha * A, -2 * cs, 1 - alpha * A,
            1 + alpha / A, -2 * cs, 1 - alpha / A);
}

/* Constant 0 dB peak-gain bandpass (the feedback loop's ringing filter). */
static void bq_bandpass(HsBqC *c, double fc, double q, int fs)
{
    double f = clampd(fc, 10.0, 0.45 * fs);
    double w0 = 2.0 * M_PI * f / fs;
    double cs = cos(w0), sn = sin(w0);
    double alpha = sn / (2.0 * q);
    bq_norm(c, alpha, 0.0, -alpha, 1 + alpha, -2 * cs, 1 - alpha);
}

/* Phase (radians) of a biquad at z = e^{jw}. */
static double bq_phase(const HsBqC *c, double w)
{
    double c1 = cos(w), s1 = sin(w), c2 = cos(2 * w), s2 = sin(2 * w);
    double nre = c->b0 + c->b1 * c1 + c->b2 * c2;
    double nim = -(c->b1 * s1 + c->b2 * s2);
    double dre = 1.0 + c->a1 * c1 + c->a2 * c2;
    double dim = -(c->a1 * s1 + c->a2 * s2);
    return atan2(nim, nre) - atan2(dim, dre);
}

/* Feedback loops close one sample late: the loop is z^-1 * BP(z), so it rings
 * where argument(BP) - w = 0, which is above the bandpass centre. Solve for the
 * centre that makes the loop ring exactly at f_ring. */
static void bq_ring_bandpass(HsBqC *c, double f_ring, double q, int fs)
{
    double f = clampd(f_ring, 10.0, 0.45 * fs);
    double w0 = 2.0 * M_PI * f / fs;
    double lo = f * 0.4, hi = f * 6.0;
    double fmax = 0.44 * fs;
    if (hi > fmax) hi = fmax;
    HsBqC t;
    for (int i = 0; i < 32; ++i) {
        double mid = sqrt(lo * hi);
        bq_bandpass(&t, mid, q, fs);
        if (bq_phase(&t, w0) < w0) lo = mid; else hi = mid;
    }
    bq_bandpass(c, sqrt(lo * hi), q, fs);
}

static inline float bq_tick(const HsBqC *c, HsBqSf *s, float x)
{
    double y = c->b0 * x + s->z1;
    s->z1 = c->b1 * x - c->a1 * y + s->z2;
    s->z2 = c->b2 * x - c->a2 * y;
    return (float)y;
}

/* Biquad sections per LP/HP branch and per alignment allpass, by slope:
 * 12 dB/oct LR2 = 2x 1st-order, AP = 1x 1st-order; 24 dB/oct LR4 = 2x 2nd-order
 * Butterworth, AP = 1x 2nd-order; 48 dB/oct LR8 = 2x cascaded 4th-order
 * Butterworth (4 sections), AP = 2 sections (one per Butterworth pair). */
static int hs_xsec_count(int slope) { return slope == 48 ? 4 : 2; }
static int hs_apsec_count(int slope) { return slope == 48 ? 2 : 1; }

/* ---- lifecycle ---------------------------------------------------------- */

static void state_zero(HsState *s)
{
    memset(s, 0, sizeof(*s));
}

int hs_init(HsState *s, int fs, int ch)
{
    build_kernels();
    state_zero(s);
    s->fs = fs > 0 ? fs : 48000;
    s->ch = ch == 1 ? 1 : 2;
    HsPreset def;
    hs_preset_default(&def);
    hs_apply(s, &def);
    s->rt_ready = 0; /* first hs_apply_rt after init applies instantly */
    return 0;
}

int hs_crossover_latency(const HsState *s)
{
    return s ? s->lin_latency : 0;
}

double hs_os_latency(int os)
{
    int k = 0;
    while ((1 << k) < os) k++;
    double lat = 0.0;
    for (int i = 0; i < k; ++i) {
        double d = i == 0 ? 23.5 : 7.5; /* long stage nearest base, then short */
        lat += 2.0 * d / (double)(1 << i);
    }
    return lat;
}


/* ---- parameter smoothing ---------------------------------------------- */
#define HS_CTRL 64

static void hs_design_filters(HsState *s, const HsPreset *p,
                              HsBqC tone[HS_MAX_BANDS][4],
                              HsBqC xlp[HS_MAX_SPLITS][HS_MAX_CH][HS_MAX_XSEC],
                              HsBqC xhp[HS_MAX_SPLITS][HS_MAX_CH][HS_MAX_XSEC],
                              HsBqC ap[HS_MAX_SPLITS][HS_MAX_CH][HS_MAX_APSEC],
                              HsBqC fb[HS_MAX_BANDS])
{
    for (int sp = 0; sp < HS_MAX_SPLITS; ++sp) {
        double fc = p->cross_hz[sp];
        for (int c = 0; c < HS_MAX_CH; ++c) {
            for (int sec = 0; sec < HS_MAX_XSEC; ++sec) {
                bq_identity(&xlp[sp][c][sec]);
                bq_identity(&xhp[sp][c][sec]);
            }
            for (int sec = 0; sec < HS_MAX_APSEC; ++sec)
                bq_identity(&ap[sp][c][sec]);
            if (p->slope == 12) {
                /* LR2 = two identical 1st-order sections per branch; the
                 * alignment allpass is LP2 - HP2 (see hs_process_chunk). */
                for (int sec = 0; sec < 2; ++sec) {
                    bq_lp1(&xlp[sp][c][sec], fc, s->fs);
                    bq_hp1(&xhp[sp][c][sec], fc, s->fs);
                }
                bq_ap1(&ap[sp][c][0], fc, s->fs);
            } else if (p->slope == 48) {
                /* LR8 = two cascaded 4th-order Butterworth filters; a 4th-order
                 * Butterworth is 2 biquads (Q below), repeated twice. */
                static const double qs[4] = { 0.541196100146197,
                                              1.306562964876376,
                                              0.541196100146197,
                                              1.306562964876376 };
                for (int sec = 0; sec < 4; ++sec) {
                    bq_lp(&xlp[sp][c][sec], fc, qs[sec], s->fs);
                    bq_hp(&xhp[sp][c][sec], fc, qs[sec], s->fs);
                }
                bq_lr_allpass(&ap[sp][c][0], fc, qs[0], s->fs);
                bq_lr_allpass(&ap[sp][c][1], fc, qs[1], s->fs);
            } else { /* 24 dB/oct (default): LR4 = two identical 2nd-order
                      * Butterworth sections */
                for (int sec = 0; sec < 2; ++sec) {
                    bq_lp(&xlp[sp][c][sec], fc, 0.7071067811865476, s->fs);
                    bq_hp(&xhp[sp][c][sec], fc, 0.7071067811865476, s->fs);
                }
                bq_lr_allpass(&ap[sp][c][0], fc, 0.7071067811865476, s->fs);
            }
        }
    }
    for (int b = 0; b < HS_MAX_BANDS; ++b) {
        const HsBandParam *bp = &p->band[b];
        bq_shelf(&tone[b][0], 100.0, 0.7071067811865476, bp->bass_db, s->fs, 0);
        bq_bell (&tone[b][1], 900.0, 0.7, bp->mid_db, s->fs);
        bq_shelf(&tone[b][2], 3500.0, 0.7071067811865476, bp->treble_db, s->fs, 1);
        bq_bell (&tone[b][3], 5500.0, 1.0, bp->pres_db, s->fs);
        bq_ring_bandpass(&fb[b], bp->fb_freq_hz, 1.0, s->fs);
    }
}

/* ---- linear-phase FIR crossover design ----------------------------------
 * Per split (fc, slope s with n = s/12) the LP kernel is the symmetric FIR
 * whose zero-phase magnitude targets |LP_n(f)| = 1/(1+(f/fc)^(2n))
 * (-6.02 dB at fc, 12n dB/oct in the stopband), designed by frequency
 * sampling that target on a 4096-point grid, inverse-FFTing, truncating to
 * the odd length N below and applying a Kaiser window (beta 5 at 12/24
 * dB/oct, 8 at 48 dB/oct: the deeper stopband target needs the lower
 * sidelobes); the taps are then scaled to exactly unity DC gain. Length
 * grows with fs/fc (narrow transition at low fc) with a per-slope constant
 * tuned so the measured -6 dB point and the 2fc-4fc / 4fc-8fc rolloffs
 * hold at 48 kHz for fc >= 150 Hz, clamped to [127, 2047] taps; below
 * ~150 Hz the cap is reached and the @fc point drifts high (documented
 * in the README). Design runs at apply time into preallocated state:
 * no allocation, and no work in hs_process beyond the convolution. */
#define HS_LIN_FFT_N 4096

static _Thread_local double hs_lin_re[HS_LIN_FFT_N];
static _Thread_local double hs_lin_im[HS_LIN_FFT_N];
static _Thread_local float  hs_lin_tmp[HS_LIN_MAX_TAPS];

static double hs_lin_i0(double x)
{
    double y = x * x * 0.25, sum = 1.0, term = 1.0;
    for (int k = 1; k <= 60; ++k) {
        term *= y / ((double)k * (double)k);
        sum += term;
        if (term < sum * 1e-15) break;
    }
    return sum;
}

/* Iterative inverse FFT (the + sign / 1/N form the design grid needs). */
static void hs_lin_ifft(double *re, double *im)
{
    const int n = HS_LIN_FFT_N;
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            double t;
            t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = 2.0 * M_PI / (double)len;
        double wr = cos(ang), wi = sin(ang);
        for (int i = 0; i < n; i += len) {
            double cwr = 1.0, cwi = 0.0;
            for (int k = 0; k < len / 2; ++k) {
                int a = i + k, b = a + len / 2;
                double tr = re[b] * cwr - im[b] * cwi;
                double ti = re[b] * cwi + im[b] * cwr;
                re[b] = re[a] - tr; im[b] = im[a] - ti;
                re[a] += tr;        im[a] += ti;
                double nwr = cwr * wr - cwi * wi;
                cwi = cwr * wi + cwi * wr;
                cwr = nwr;
            }
        }
    }
    for (int i = 0; i < n; ++i) { re[i] /= n; im[i] /= n; }
}

static int hs_lin_tap_count(double fc, int slope, int fs)
{
    double c = slope == 48 ? 14.0 : slope == 12 ? 10.0 : 8.0;
    double want = ceil(c * (double)fs / fc);
    if (want < HS_LIN_MIN_TAPS) want = HS_LIN_MIN_TAPS;
    if (want > HS_LIN_MAX_TAPS) want = HS_LIN_MAX_TAPS;
    int n = (int)want;
    if ((n & 1) == 0) n++;
    if (n > HS_LIN_MAX_TAPS) n = HS_LIN_MAX_TAPS;
    return n;
}

static void hs_lin_clear_histories(HsState *s)
{
    memset(s->lin_hist, 0, sizeof(s->lin_hist));
    memset(s->lin_pos, 0, sizeof(s->lin_pos));
    memset(s->lin_pool, 0, sizeof(s->lin_pool));
    memset(s->lin_dpos, 0, sizeof(s->lin_dpos));
}

static void hs_design_linphase(HsState *s, const HsPreset *p)
{
    const int n = p->slope / 12 < 1 ? 1 : p->slope / 12 > 4 ? 4 : p->slope / 12;
    const double beta = p->slope == 48 ? 8.0 : 5.0;
    const double i0b = hs_lin_i0(beta);
    int total = 0;
    for (int sp = 0; sp < HS_MAX_SPLITS; ++sp) {
        memset(s->lin_taps[sp], 0, sizeof(s->lin_taps[sp]));
        s->lin_D[sp] = 0;
        if (sp >= p->bands - 1) continue;
        double fc = clampd(p->cross_hz[sp], 10.0, 0.45 * (double)s->fs);
        int ntaps = hs_lin_tap_count(fc, p->slope, s->fs);
        int D = (ntaps - 1) / 2;
        s->lin_D[sp] = D;
        total += D;
        for (int k = 0; k < HS_LIN_FFT_N; ++k) {
            double f = k <= HS_LIN_FFT_N / 2
                           ? (double)k * (double)s->fs / HS_LIN_FFT_N
                           : (double)(HS_LIN_FFT_N - k) * (double)s->fs / HS_LIN_FFT_N;
            double r = f / fc, r2 = r * r, pw = r2;
            for (int e = 1; e < n; ++e) pw *= r2; /* (f/fc)^(2n) */
            hs_lin_re[k] = 1.0 / (1.0 + pw);
            hs_lin_im[k] = 0.0;
        }
        hs_lin_ifft(hs_lin_re, hs_lin_im);
        double sum = 0.0;
        for (int idx = 0; idx < ntaps; ++idx) {
            int m = idx - D;
            double v = hs_lin_re[m < 0 ? m + HS_LIN_FFT_N : m];
            double ratio = D > 0 ? (double)m / (double)D : 0.0;
            double w = hs_lin_i0(beta * sqrt(1.0 - ratio * ratio)) / i0b;
            hs_lin_tmp[idx] = (float)(v * w);
            sum += v * w;
        }
        double scale = sum != 0.0 ? 1.0 / sum : 1.0;
        s->lin_taps[sp][0] = (float)(hs_lin_tmp[D] * scale);
        for (int k = 1; k <= D; ++k)
            /* average the two sides so the stored kernel is exactly
             * symmetric (zero phase) whatever FFT rounding left */
            s->lin_taps[sp][k] =
                (float)(0.5 * ((double)hs_lin_tmp[D + k] + hs_lin_tmp[D - k]) * scale);
    }
    s->lin_latency = total;
    /* Per-band alignment: band k's raw stream is delayed by cum_k (band 0:
     * D_0; band k < nb-1: sum_{s<=k} D_s; last band: T), so it waits
     * extra_k = T - cum_k more samples in its delay-pool segment. */
    int cum = 0, off = 0;
    for (int b = 0; b < HS_MAX_BANDS; ++b) {
        int extra = 0;
        if (b < p->bands - 1) {
            cum += s->lin_D[b];
            extra = total - cum;
        }
        s->lin_extra[b] = extra;
        if (extra > 0) {
            s->lin_delay_off[b] = off;
            s->lin_delay_len[b] = extra + 1;
            off += extra + 1;
        } else {
            s->lin_delay_off[b] = 0;
            s->lin_delay_len[b] = 0;
        }
    }
    s->lin_ready = 1;
}

static void hs_update_dyn(HsState *s, const HsPreset *p)
{
    for (int b = 0; b < HS_MAX_BANDS; ++b) {
        const HsBandParam *bp = &p->band[b];
        if (fabsf(bp->dyn) < 0.01f) {
            s->dyn_dir[b] = 0;
            s->dyn_ratio[b] = 1.0f;
            s->dyn_range_db[b] = 0.0f;
        } else if (bp->dyn > 0.0f) {
            s->dyn_dir[b] = 1;
            s->dyn_ratio[b] = 1.0f + 19.0f * bp->dyn;
            s->dyn_range_db[b] = 60.0f;
        } else {
            s->dyn_dir[b] = -1;
            s->dyn_ratio[b] = 1.0f + 9.0f * (-bp->dyn);
            s->dyn_range_db[b] = 36.0f * (-bp->dyn);
        }
        s->dyn_thresh[b] = bp->dyn_thresh_db;
        double fsd = (double)s->fs;
        double ta = (double)bp->dyn_attack_ms * 0.001 * fsd;
        double tr = (double)bp->dyn_release_ms * 0.001 * fsd;
        s->dyn_att[b] = (float)exp(-1.0 / (ta > 0.25 ? ta : 0.25));
        s->dyn_rel[b] = (float)exp(-1.0 / (tr > 0.25 ? tr : 0.25));
    }
}

/* Envelope-follower one-pole coefficients from the header attack/release
 * times: coef = exp(-1/(tau_seconds*fs)), tau clamped to >= 0.25 samples
 * like the dynamics detector. The recursion itself (per band, per channel,
 * on the pre-feedback band input) is
 *   a = |x|; env = a + coef*(env - a),  coef = att if a > env else rel
 * so env reaches ~63% of a step in attack_ms and falls the same fraction
 * of the way to a new level in release_ms. */
static void hs_update_ef(HsState *s, const HsPreset *p)
{
    double fsd = (double)s->fs;
    double ta = (double)p->ef_attack_ms * 0.001 * fsd;
    double tr = (double)p->ef_release_ms * 0.001 * fsd;
    float att = (float)exp(-1.0 / (ta > 0.25 ? ta : 0.25));
    float rel = (float)exp(-1.0 / (tr > 0.25 ? tr : 0.25));
    for (int b = 0; b < HS_MAX_BANDS; ++b) {
        s->ef_att[b] = att;
        s->ef_rel[b] = rel;
    }
}

static void hs_blend_preset(HsPreset *d, const HsPreset *t, float a)
{
    if (a <= 0.0f) return;
    if (a >= 1.0f) { *d = *t; return; }
#define BL(f) d->f = d->f + (t->f - d->f) * a
    BL(output_db);
    BL(lfo_rate); /* blends like drive; the phase re-anchors, never jumps */
    BL(ef_attack_ms); /* blends like the dynamics times */
    BL(ef_release_ms);
    for (int sp = 0; sp < HS_MAX_SPLITS; ++sp) BL(cross_hz[sp]);
    for (int b = 0; b < HS_MAX_BANDS; ++b) {
        BL(band[b].drive_db); BL(band[b].mix); BL(band[b].bass_db);
        BL(band[b].mid_db); BL(band[b].treble_db); BL(band[b].pres_db);
        BL(band[b].level_db); BL(band[b].feedback); BL(band[b].fb_freq_hz);
        BL(band[b].dyn); BL(band[b].dyn_thresh_db);
        BL(band[b].dyn_attack_ms); BL(band[b].dyn_release_ms);
        BL(band[b].lfo); /* blends like drive */
        BL(band[b].ef); /* blends like drive */
        BL(band[b].lfo_mix); /* blends like drive */
        BL(band[b].ef_mix); /* blends like drive */
        d->band[b].style = t->band[b].style;
    }
    d->bands = t->bands;
    d->oversample = t->oversample;
    d->slope = t->slope;
    d->stereo = t->stereo;
    d->linear_phase = t->linear_phase; /* categorical: switches instantly */
    d->lfo_shape = t->lfo_shape; /* categorical: switches instantly, like style */
    d->solo = t->solo;
#undef BL
}

static int hs_preset_converged(const HsPreset *d, const HsPreset *t)
{
    if (d->bands != t->bands || d->slope != t->slope ||
        d->stereo != t->stereo || d->linear_phase != t->linear_phase ||
        d->lfo_shape != t->lfo_shape ||
        d->oversample != t->oversample || d->solo != t->solo)
        return 0;
    if (fabsf(d->output_db - t->output_db) > 1e-4f ||
        fabsf(d->lfo_rate - t->lfo_rate) > 1e-4f ||
        fabsf(d->ef_attack_ms - t->ef_attack_ms) > 1e-2f ||
        fabsf(d->ef_release_ms - t->ef_release_ms) > 1e-2f)
        return 0;
    for (int sp = 0; sp < HS_MAX_SPLITS; ++sp)
        if (fabsf(d->cross_hz[sp] - t->cross_hz[sp]) > 1e-3f) return 0;
    for (int b = 0; b < HS_MAX_BANDS; ++b) {
        if (d->band[b].style != t->band[b].style) return 0;
        if (fabsf(d->band[b].drive_db - t->band[b].drive_db) > 1e-4f ||
            fabsf(d->band[b].mix - t->band[b].mix) > 1e-4f ||
            fabsf(d->band[b].bass_db - t->band[b].bass_db) > 1e-4f ||
            fabsf(d->band[b].mid_db - t->band[b].mid_db) > 1e-4f ||
            fabsf(d->band[b].treble_db - t->band[b].treble_db) > 1e-4f ||
            fabsf(d->band[b].pres_db - t->band[b].pres_db) > 1e-4f ||
            fabsf(d->band[b].level_db - t->band[b].level_db) > 1e-4f ||
            fabsf(d->band[b].feedback - t->band[b].feedback) > 1e-4f ||
            fabsf(d->band[b].fb_freq_hz - t->band[b].fb_freq_hz) > 1e-2f ||
            fabsf(d->band[b].dyn - t->band[b].dyn) > 1e-4f ||
            fabsf(d->band[b].dyn_thresh_db - t->band[b].dyn_thresh_db) > 1e-3f ||
            fabsf(d->band[b].dyn_attack_ms - t->band[b].dyn_attack_ms) > 1e-2f ||
            fabsf(d->band[b].dyn_release_ms - t->band[b].dyn_release_ms) > 1e-2f ||
            fabsf(d->band[b].lfo - t->band[b].lfo) > 1e-4f ||
            fabsf(d->band[b].ef - t->band[b].ef) > 1e-4f ||
            fabsf(d->band[b].lfo_mix - t->band[b].lfo_mix) > 1e-4f ||
            fabsf(d->band[b].ef_mix - t->band[b].ef_mix) > 1e-4f)
            return 0;
    }
    return 1;
}

static void hs_slew_bq(HsBqC *d, const HsBqC *t, float a)
{
    d->b0 += (t->b0 - d->b0) * a;
    d->b1 += (t->b1 - d->b1) * a;
    d->b2 += (t->b2 - d->b2) * a;
    d->a1 += (t->a1 - d->a1) * a;
    d->a2 += (t->a2 - d->a2) * a;
}

/* hs_apply variant for the rt path: the LFO phase (position, phase and
 * rate anchor) is never reset by a control/topology change. */
static void hs_apply_keep_lfo(HsState *s, const HsPreset *p)
{
    unsigned long long pos = s->lfo_pos, apos = s->lfo_anchor_pos;
    double phase = s->lfo_phase, aphase = s->lfo_anchor_phase;
    float arate = s->lfo_anchor_rate;
    hs_apply(s, p);
    s->lfo_pos = pos;
    s->lfo_phase = phase;
    s->lfo_anchor_pos = apos;
    s->lfo_anchor_phase = aphase;
    s->lfo_anchor_rate = arate;
}

/* Any crossover frequency differs (exact compare: this gates the FIR
 * redesign/reset decision, where a sub-Hz drag still changes the kernel). */
static int hs_cross_differs(const HsPreset *a, const HsPreset *b)
{
    for (int sp = 0; sp < HS_MAX_SPLITS; ++sp)
        if (a->cross_hz[sp] != b->cross_hz[sp]) return 1;
    return 0;
}

static void hs_control_update(HsState *s)
{
    /* Style/bands/oversample/slope/stereo/linear_phase/solo are topology:
     * apply instantly. A crossover-frequency change is topology too while
     * linear_phase is on (the FIR length/delay changes with it; the FIR
     * histories are dropped and the new tree refills over its latency).
     * Everything else blends over ~10 ms and slews tone/crossover/feedback
     * coefficients over ~5 ms. */
    int topo = s->tgt.bands != s->cur.bands ||
               s->tgt.slope != s->cur.slope ||
               s->tgt.stereo != s->cur.stereo ||
               s->tgt.linear_phase != s->cur.linear_phase ||
               ((s->cur.linear_phase || s->tgt.linear_phase) &&
                hs_cross_differs(&s->cur, &s->tgt)) ||
               s->tgt.oversample != s->cur.oversample ||
               s->tgt.solo != s->cur.solo;
    for (int b = 0; b < HS_MAX_BANDS; ++b)
        if (s->tgt.band[b].style != s->cur.band[b].style) topo = 1;
    if (topo) { hs_apply_keep_lfo(s, &s->tgt); return; }

    float a = (float)(1.0 - exp(-HS_CTRL / (0.010 * (double)s->fs)));
    hs_blend_preset(&s->cur, &s->tgt, a);
    hs_update_dyn(s, &s->cur);
    hs_update_ef(s, &s->cur);
    hs_design_filters(s, &s->cur, s->tone_tgt, s->xlp_tgt, s->xhp_tgt,
                     s->ap_tgt, s->fb_tgt);

    float ac = (float)(1.0 - exp(-HS_CTRL / (0.005 * (double)s->fs)));
    for (int b = 0; b < HS_MAX_BANDS; ++b) {
        for (int t = 0; t < 4; ++t)
            hs_slew_bq(&s->tone_c[b][t], &s->tone_tgt[b][t], ac);
        hs_slew_bq(&s->fb_c[b], &s->fb_tgt[b], ac);
    }
    for (int sp = 0; sp < HS_MAX_SPLITS; ++sp)
        for (int c = 0; c < HS_MAX_CH; ++c) {
            for (int sec = 0; sec < HS_MAX_XSEC; ++sec) {
                hs_slew_bq(&s->xlp_c[sp][c][sec], &s->xlp_tgt[sp][c][sec], ac);
                hs_slew_bq(&s->xhp_c[sp][c][sec], &s->xhp_tgt[sp][c][sec], ac);
            }
            for (int sec = 0; sec < HS_MAX_APSEC; ++sec)
                hs_slew_bq(&s->ap_c[sp][c][sec], &s->ap_tgt[sp][c][sec], ac);
        }

    if (hs_preset_converged(&s->cur, &s->tgt)) {
        for (int b = 0; b < HS_MAX_BANDS; ++b) {
            for (int t = 0; t < 4; ++t) s->tone_c[b][t] = s->tone_tgt[b][t];
            s->fb_c[b] = s->fb_tgt[b];
        }
        for (int sp = 0; sp < HS_MAX_SPLITS; ++sp)
            for (int c = 0; c < HS_MAX_CH; ++c) {
                for (int sec = 0; sec < HS_MAX_XSEC; ++sec) {
                    s->xlp_c[sp][c][sec] = s->xlp_tgt[sp][c][sec];
                    s->xhp_c[sp][c][sec] = s->xhp_tgt[sp][c][sec];
                }
                for (int sec = 0; sec < HS_MAX_APSEC; ++sec)
                    s->ap_c[sp][c][sec] = s->ap_tgt[sp][c][sec];
            }
        s->cur = s->tgt;
        s->rt_active = 0;
    }
}

void hs_apply(HsState *s, const HsPreset *in)
{
    HsPreset p = *in;
    hs_preset_clamp(&p);
    /* Linear-phase bookkeeping, decided against the outgoing preset before
     * cur is overwritten: a toggle, or (while linphase is on) a bands/slope/
     * crossover change, redesigns the FIRs and drops the FIR histories and
     * band-alignment queues (their contents are streams of the old tree);
     * an unrelated edit (drive, tone, ...) keeps both taps and histories.
     * Band shaper states keep running, as they do for a slope switch. */
    int lin_keep = p.linear_phase && s->lin_ready && s->cur.linear_phase &&
                   p.bands == s->cur.bands && p.slope == s->cur.slope &&
                   p.stereo == s->cur.stereo &&
                   !hs_cross_differs(&p, &s->cur);
    int lin_reset = p.linear_phase != s->cur.linear_phase ||
                    (p.linear_phase && !lin_keep && s->cur.linear_phase);
    if (p.slope != s->cur.slope || p.stereo != s->cur.stereo ||
        p.linear_phase != s->cur.linear_phase) {
        /* Slope/linear_phase is a topology change (section count/sign, or
         * IIR tree vs FIR tree): drop the old crossover/allpass states so
         * no stale intermediate rings into the new tree. Band
         * shaper/delay states keep running. */
        memset(s->xlp, 0, sizeof(s->xlp));
        memset(s->xhp, 0, sizeof(s->xhp));
        memset(s->ap, 0, sizeof(s->ap));
    }
    if (p.stereo != s->cur.stereo) {
        /* Stereo is a topology change too: every per-channel state's
         * meaning changes (L/R histories are not M/S histories), so drop
         * the band states as well rather than ring stale L/R content
         * into the new tree. */
        memset(s->bch, 0, sizeof(s->bch));
    }
    {
        /* A bands change stops per-band state from advancing for the bands
         * that become inactive; their delay line, shaper, filters and
         * envelopes keep whatever they last held. Re-activating one
         * without clearing it replays that old audio (measured: a 0.38
         * peak burst out of silence on a live 1 -> 4 switch). Clear the
         * bands on the changed side of the switch; bands active in both
         * topologies keep running undisturbed. */
        int old_nb = s->cur.bands, new_nb = p.bands;
        int first = old_nb < new_nb ? old_nb : new_nb;
        int last = old_nb < new_nb ? new_nb : old_nb;
        for (int b = first; b < last && b < HS_MAX_BANDS; ++b)
            memset(&s->bch[b], 0, sizeof(s->bch[b]));
        /* splits k >= nb-1 are inactive too: their crossover sections and
         * alignment allpasses are frozen on a bands change. The allpass
         * state is s->ap[band][split] (band k passes through every deeper
         * split j > k): clear every band slot of a deactivated split. */
        for (int sp = first - 1; sp < last - 1 && sp < HS_MAX_SPLITS; ++sp) {
            if (sp < 0) continue;
            memset(s->xlp[sp], 0, sizeof(s->xlp[sp]));
            memset(s->xhp[sp], 0, sizeof(s->xhp[sp]));
            for (int b = 0; b < HS_MAX_BANDS; ++b)
                memset(s->ap[b][sp], 0, sizeof(s->ap[b][sp]));
        }
    }
    s->cur = p;
    s->lfo_pos = 0; /* hs_apply restarts the LFO at phase 0 */
    s->lfo_phase = 0.0;
    s->lfo_anchor_pos = 0;
    s->lfo_anchor_phase = 0.0;
    s->lfo_anchor_rate = p.lfo_rate;
    int k = 0;
    while ((1 << k) < p.oversample) k++;
    s->os_stages = k;
    s->dry_lat = hs_os_latency(1 << k);
    hs_design_filters(s, &p, s->tone_c, s->xlp_c, s->xhp_c, s->ap_c, s->fb_c);
    if (p.linear_phase) {
        if (lin_reset) hs_lin_clear_histories(s);
        if (!lin_keep) hs_design_linphase(s, &p);
    } else {
        s->lin_latency = 0;
        s->lin_ready = 0;
    }
    hs_update_dyn(s, &p);
    hs_update_ef(s, &p);
    /* The EF boundary values describe the old preset's grid block; force a
     * recompute at the next block (the envelopes in bch keep running, and
     * are reset only where the other band states are: a stereo switch). */
    s->ef_mod_block = ULLONG_MAX;
    memset(s->ef_prev_valid, 0, sizeof(s->ef_prev_valid));
    s->tgt = p;
    s->rt_ready = 1;
    s->rt_active = 0;
}

void hs_apply_rt(HsState *s, const HsPreset *in)
{
    HsPreset p = *in;
    hs_preset_clamp(&p);
    if (!s->rt_ready) {
        /* first apply: instant, like the CLI (same preserve-phase rule as
         * hs_control_update: an rt change never restarts the LFO) */
        hs_apply_keep_lfo(s, &p);
        return;
    }
    s->tgt = p;
    s->rt_active = 1;
}


/* ---- process ------------------------------------------------------------ */

/* Global LFO value in -1..+1 at a phase given in cycles (any real value;
 * the fractional part p in [0,1) selects the point in the cycle, p = 0 at
 * reset):
 *   sine:   sin(2*pi*p)              (0 at p=0, +1 at 1/4, 0 at 1/2, -1 at 3/4)
 *   tri:    p < 0.5 ? -1+4p : 3-4p   (-1 at p=0, 0 at 1/4, +1 at 1/2, 0 at 3/4)
 *   saw:    2p-1                     (-1 at p=0, 0 at 1/2, ->+1 as p->1)
 *   square: p < 0.5 ? +1 : -1        (+1 for the first half cycle) */
static double hs_lfo_frac(double cycles)
{
    return cycles - floor(cycles);
}

/* Phase (cycles) at a global sample index, in closed form from the rate
 * anchor: anchor_phase + (pos - anchor_pos) * inc. For a fixed rate the
 * anchor is (0, 0), so the value at a given index is one deterministic
 * product, identical whatever chunk sizes led here (an accumulating
 * phase would round differently per chunking and could flip a square/
 * saw boundary value that lands exactly on a cycle edge). */
static double hs_lfo_phase_at(const HsState *s, unsigned long long pos,
                              double inc)
{
    long long d = (long long)pos - (long long)s->lfo_anchor_pos;
    return hs_lfo_frac(s->lfo_anchor_phase + (double)d * inc);
}

static double hs_lfo_value(int shape, double cycles)
{
    double p = hs_lfo_frac(cycles);
    switch (shape) {
    case HS_LFO_TRI:
        return p < 0.5 ? -1.0 + 4.0 * p : 3.0 - 4.0 * p;
    case HS_LFO_SAW:
        return 2.0 * p - 1.0;
    case HS_LFO_SQUARE:
        return p < 0.5 ? 1.0 : -1.0;
    case HS_LFO_SINE:
    default:
        return sin(2.0 * M_PI * p);
    }
}

static inline float frac_delay(HsBandCh *bc, float x, double lat)
{
    const int N = 128;
    bc->dline[bc->dpos & (N - 1)] = x;
    int dpos = bc->dpos;
    bc->dpos++;
    int i = (int)lat;
    double f = lat - (double)i;
    if (i < 0) i = 0;
    if (i > N - 2) i = N - 2;
    float a = bc->dline[(dpos - i) & (N - 1)];
    float b = bc->dline[(dpos - i - 1) & (N - 1)];
    return (float)(a * (1.0 - f) + b * f);
}

static float band_shape_os(HsBandCh *bc, float u, int style, float drive_db,
                           int stages)
{
    float bufA[8], bufB[8];
    float *src = bufA, *dst = bufB;
    int n = 1;
    src[0] = u;
    for (int st = 0; st < stages; ++st) {
        int set = st == 0 ? HS_K_LONG : HS_K_SHORT;
        for (int i = 0; i < n; ++i) hb_up(&bc->up[st], set, src[i], dst + 2 * i);
        float *t = src; src = dst; dst = t;
        n *= 2;
    }
    for (int i = 0; i < n; ++i) src[i] = hs_shape(style, src[i], &bc->sh, drive_db);
    /* downsample: stages run from highest rate down */
    for (int st = stages - 1; st >= 0; --st) {
        int set = st == 0 ? HS_K_LONG : HS_K_SHORT;
        int np = n / 2;
        for (int i = 0; i < np; ++i)
            dst[i] = hb_down(&bc->dn[st], set, src[2 * i], src[2 * i + 1]);
        float *t = src; src = dst; dst = t;
        n = np;
    }
    return src[0];
}

static inline float dyn_gain(HsState *s, int b, float env)
{
    const float env_db = 20.0f * log10f(env + 1e-9f);
    const float knee = 6.0f;
    const float slope = 1.0f - 1.0f / s->dyn_ratio[b];
    float gdb = 0.0f;
    if (s->dyn_dir[b] > 0) {
        const float over = env_db - s->dyn_thresh[b];
        if (over >= knee * 0.5f) gdb = -slope * over;
        else if (over > -knee * 0.5f) {
            const float t = over + knee * 0.5f;
            gdb = -slope * t * t / (2.0f * knee);
        }
    } else if (s->dyn_dir[b] < 0) {
        const float under = s->dyn_thresh[b] - env_db;
        float r;
        if (under >= knee * 0.5f) r = slope * under;
        else if (under > -knee * 0.5f) {
            const float t = under + knee * 0.5f;
            r = slope * t * t / (2.0f * knee);
        } else r = 0.0f;
        gdb = -r;
        if (gdb < -s->dyn_range_db[b]) gdb = -s->dyn_range_db[b];
    }
    return powf(10.0f, gdb / 20.0f);
}

/* Map a linear peak envelope to the EF modulation value over a fixed
 * -60..0 dBFS window: ef_db = 20*log10(max(env, 1e-9)),
 * ef_value = clamp((ef_db + 60)/60, 0, 1) (-60 dBFS -> 0, -12 -> 0.8,
 * 0 dBFS -> 1). Evaluated only at 64-sample grid boundaries, never per
 * sample. */
static float hs_ef_value(float env)
{
    float e = env > 1e-9f ? env : 1e-9f;
    float v = (20.0f * log10f(e) + 60.0f) / 60.0f;
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static void hs_process_chunk(HsState *s, float *buf, int frames);

void hs_process(HsState *s, float *buf, int frames)
{
    /* Control-rate chunks so a pending preset change converges between
     * host blocks; the DSP body itself is frame-based. Chunk boundaries
     * are aligned to the global sample count (multiples of HS_CTRL since
     * reset), not to this call, so the result does not depend on how the
     * host sizes its blocks. */
    int done = 0;
    while (done < frames) {
        int room = HS_CTRL - (int)(s->lfo_pos % HS_CTRL);
        int n = frames - done;
        if (n > room) n = room;
        if (s->rt_active) hs_control_update(s);
        hs_process_chunk(s, buf + (size_t)done * s->ch, n);
        done += n;
    }
}

static void hs_process_chunk(HsState *s, float *buf, int frames)
{
    const HsPreset *p = &s->cur;
    const int ch = s->ch;
    const int nb = p->bands;
    const int xsec = hs_xsec_count(p->slope);
    const int apsec = hs_apsec_count(p->slope);
    const int stages = s->os_stages;
    const float out_gain = powf(10.0f, p->output_db / 20.0f);
    const float dc_R = 1.0f - (float)(2.0 * M_PI * 20.0 / (double)s->fs);
    /* Mid/side (stereo only; mono ignores it): the whole per-channel chain
     * below runs on M as channel 0 and S as channel 1 exactly as it runs on
     * L/R, then the pair is reconstructed. Metering stays in the callers,
     * which read the real L/R before/after this transform. */
    const int ms = (ch == 2 && p->stereo == HS_STEREO_MS);

    /* per-band cached gains */
    float drv[HS_MAX_BANDS], mix[HS_MAX_BANDS], lvl[HS_MAX_BANDS];
    for (int b = 0; b < nb; ++b) {
        drv[b] = powf(10.0f, p->band[b].drive_db / 20.0f);
        mix[b] = p->band[b].mix;
        lvl[b] = powf(10.0f, p->band[b].level_db / 20.0f);
    }

    /* Global LFO -> per-band drive. The effective drive of band b is
     *   clamp(drive_db + lfo * 12 * lfo_value, 0, 36) dB
     * and the shaper's drive_db (hence its normalisation/makeup) follows
     * that effective value exactly as a static drive change does. The
     * boundary values of the 64-sample control grid block holding each
     * sample are evaluated once (one powf per band per boundary, no powf
     * per sample), then drive gain and effective drive_db are linearly
     * interpolated per sample across the block: no zipper, and a grid
     * block's values depend only on the global sample index, not on how
     * the host chunked its calls. With every band's lfo at 0 this whole
     * path is skipped and the gains above are used unchanged.
     *
     * The same grid carries the modulation matrix's mix destination:
     *   mix_eff_b(t) = clamp(band.mix + lfo_mix * lfo_value
     *                        + ef_mix * ef_value_b, 0, 1)
     * clamped at the block boundaries and then linearly interpolated
     * across the block exactly like the effective drive (the LFO term
     * rides this path, the EF term the EF path below, with the same
     * one-block causal lag as the EF drive term). With every amount at
     * 0 the mix paths are skipped and mix[b] above is used unchanged. */
    int mod_active = 0;
    int ef_active = 0;
    int lfo_mix_active = 0;
    int ef_mix_active = 0;
    for (int b = 0; b < nb; ++b) {
        if (p->band[b].lfo != 0.0f) mod_active = 1;
        if (p->band[b].ef != 0.0f) ef_active = 1;
        if (p->band[b].lfo_mix != 0.0f) lfo_mix_active = 1;
        if (p->band[b].ef_mix != 0.0f) ef_mix_active = 1;
    }
    /* The EF (per-channel) boundary path carries both destinations
     * whenever either EF amount is on; the LFO-only path below runs
     * only when no EF amount is on. */
    const int ef_path_active = ef_active || ef_mix_active;
    const int mix_mod_active = lfo_mix_active || ef_mix_active;
    float drv_s[HS_CTRL][HS_MAX_BANDS], eff_s[HS_CTRL][HS_MAX_BANDS];
    float mix_s[HS_CTRL][HS_MAX_BANDS];
    /* Per-channel EF+LFO drive/mix values (only filled when ef_path_active). */
    float drv_es[HS_CTRL][HS_MAX_BANDS][HS_MAX_CH];
    float eff_es[HS_CTRL][HS_MAX_BANDS][HS_MAX_CH];
    float mix_es[HS_CTRL][HS_MAX_BANDS][HS_MAX_CH];
    const double lfo_inc = (double)p->lfo_rate / (double)s->fs;
    /* A rate change re-anchors the closed-form phase at the current
     * sample (phase itself is continuous), so a blended rate slews the
     * oscillator without a jump. */
    if (p->lfo_rate != s->lfo_anchor_rate) {
        s->lfo_anchor_pos = s->lfo_pos;
        s->lfo_anchor_phase = s->lfo_phase;
        s->lfo_anchor_rate = p->lfo_rate;
    }
    if ((mod_active || lfo_mix_active) && !ef_path_active) {
        int i = 0;
        while (i < frames) {
            unsigned long long gpos = s->lfo_pos + (unsigned long long)i;
            int off = (int)(gpos % HS_CTRL);
            int seg = HS_CTRL - off;
            if (seg > frames - i) seg = frames - i;
            unsigned long long grid0 = gpos - (unsigned long long)off;
            double v0 = hs_lfo_value(p->lfo_shape,
                                     hs_lfo_phase_at(s, grid0, lfo_inc));
            double v1 = hs_lfo_value(p->lfo_shape,
                                     hs_lfo_phase_at(s, grid0 + HS_CTRL,
                                                     lfo_inc));
            float drv0[HS_MAX_BANDS], drv1[HS_MAX_BANDS];
            float eff0[HS_MAX_BANDS], eff1[HS_MAX_BANDS];
            float mix0[HS_MAX_BANDS], mix1[HS_MAX_BANDS];
            for (int b = 0; b < nb; ++b) {
                double amt = (double)p->band[b].lfo;
                double e0 = clampd((double)p->band[b].drive_db + amt * 12.0 * v0,
                                   0.0, 36.0);
                double e1 = clampd((double)p->band[b].drive_db + amt * 12.0 * v1,
                                   0.0, 36.0);
                eff0[b] = (float)e0;
                eff1[b] = (float)e1;
                drv0[b] = powf(10.0f, eff0[b] / 20.0f);
                drv1[b] = powf(10.0f, eff1[b] / 20.0f);
                /* mix at the boundaries (ef_mix is 0 on this path) */
                double mamt = (double)p->band[b].lfo_mix;
                mix0[b] = (float)clampd((double)p->band[b].mix + mamt * v0,
                                        0.0, 1.0);
                mix1[b] = (float)clampd((double)p->band[b].mix + mamt * v1,
                                        0.0, 1.0);
            }
            for (int k = 0; k < seg; ++k) {
                float t = (float)(off + k) / (float)HS_CTRL;
                for (int b = 0; b < nb; ++b) {
                    drv_s[i + k][b] = drv0[b] + (drv1[b] - drv0[b]) * t;
                    eff_s[i + k][b] = eff0[b] + (eff1[b] - eff0[b]) * t;
                    mix_s[i + k][b] = mix0[b] + (mix1[b] - mix0[b]) * t;
                }
            }
            i += seg;
        }
    }

    /* Envelope follower -> per-band drive, summed with the LFO term:
     *   clamp(band.drive_db + (band.lfo * lfo_value
     *                          + band.ef * ef_value_b,c) * 12, 0, 36) dB
     * per band b and channel c, the shaper's normalisation/makeup following
     * the effective drive exactly as for the LFO. The envelope itself runs
     * per sample in the loop below (on the un-driven, pre-feedback band
     * input), but the mapping to a drive value rides the same 64-sample
     * grid as the LFO: at a grid boundary the envelope accumulated up to
     * that boundary is mapped once (one log10f + powf per band per channel
     * per boundary, none per sample), and the block that follows
     * interpolates the EF term from the previous boundary's value to this
     * one while the (closed-form, known ahead) LFO term interpolates to
     * the next boundary -- so the EF term lags its ideal by at most one
     * block (~1.3 ms at 48 kHz), negligible next to the >= 0.5 ms attack.
     * The boundary values are kept in the state (ef_drv0/1, ef_eff0/1,
     * keyed by ef_mod_block) so a host chunk that starts mid-block reuses
     * the values computed at that block's start: chunk-size invariance.
     * The effective mix rides the same recompute (ef_mix0/1, computed
     * unconditionally in it so a mix amount raised mid-render by an rt
     * blend never reads a stale boundary): the LFO part interpolates
     * v0->v1 ahead, the EF part ef_prev->ef_cur behind, exactly like
     * the drive terms beside it. With every band's ef and ef_mix at 0
     * this path is skipped entirely and the LFO/static gains above are
     * used unchanged (bit-identical). */
    if (ef_path_active) {
        int i = 0;
        while (i < frames) {
            unsigned long long gpos = s->lfo_pos + (unsigned long long)i;
            int off = (int)(gpos % HS_CTRL);
            int seg = HS_CTRL - off;
            if (seg > frames - i) seg = frames - i;
            unsigned long long grid0 = gpos - (unsigned long long)off;
            unsigned long long block = grid0 / HS_CTRL;
            if (s->ef_mod_block != block) {
                double v0 = hs_lfo_value(p->lfo_shape,
                                         hs_lfo_phase_at(s, grid0, lfo_inc));
                double v1 = hs_lfo_value(p->lfo_shape,
                                         hs_lfo_phase_at(s, grid0 + HS_CTRL,
                                                         lfo_inc));
                for (int b = 0; b < nb; ++b) {
                    for (int c = 0; c < ch; ++c) {
                        float ef_cur = hs_ef_value(s->bch[b][c].ef_env);
                        float ef_prev = s->ef_prev_valid[b][c]
                                        ? s->ef_prev_value[b][c] : ef_cur;
                        double e0 = clampd((double)p->band[b].drive_db
                                           + ((double)p->band[b].lfo * v0
                                              + (double)p->band[b].ef * ef_prev) * 12.0,
                                           0.0, 36.0);
                        double e1 = clampd((double)p->band[b].drive_db
                                           + ((double)p->band[b].lfo * v1
                                              + (double)p->band[b].ef * ef_cur) * 12.0,
                                           0.0, 36.0);
                        s->ef_eff0[b][c] = (float)e0;
                        s->ef_eff1[b][c] = (float)e1;
                        s->ef_drv0[b][c] = powf(10.0f, s->ef_eff0[b][c] / 20.0f);
                        s->ef_drv1[b][c] = powf(10.0f, s->ef_eff1[b][c] / 20.0f);
                        double m0 = clampd((double)p->band[b].mix
                                           + (double)p->band[b].lfo_mix * v0
                                           + (double)p->band[b].ef_mix * ef_prev,
                                           0.0, 1.0);
                        double m1 = clampd((double)p->band[b].mix
                                           + (double)p->band[b].lfo_mix * v1
                                           + (double)p->band[b].ef_mix * ef_cur,
                                           0.0, 1.0);
                        s->ef_mix0[b][c] = (float)m0;
                        s->ef_mix1[b][c] = (float)m1;
                        s->ef_prev_value[b][c] = ef_cur;
                        s->ef_prev_valid[b][c] = 1;
                    }
                }
                s->ef_mod_block = block;
            }
            for (int k = 0; k < seg; ++k) {
                float t = (float)(off + k) / (float)HS_CTRL;
                for (int b = 0; b < nb; ++b)
                    for (int c = 0; c < ch; ++c) {
                        drv_es[i + k][b][c] = s->ef_drv0[b][c]
                            + (s->ef_drv1[b][c] - s->ef_drv0[b][c]) * t;
                        eff_es[i + k][b][c] = s->ef_eff0[b][c]
                            + (s->ef_eff1[b][c] - s->ef_eff0[b][c]) * t;
                        mix_es[i + k][b][c] = s->ef_mix0[b][c]
                            + (s->ef_mix1[b][c] - s->ef_mix0[b][c]) * t;
                    }
            }
            i += seg;
        }
    }

    for (int n = 0; n < frames; ++n) {
        float in_ch[HS_MAX_CH], out_ch[HS_MAX_CH];
        if (ms) {
            float l = buf[(size_t)n * ch], r = buf[(size_t)n * ch + 1];
            in_ch[0] = 0.5f * (l + r);
            in_ch[1] = 0.5f * (l - r);
        }
        for (int c = 0; c < ch; ++c) {
            float *px = &buf[(size_t)n * ch + c];
            float x = ms ? in_ch[c] : *px;
            float bs[HS_MAX_BANDS];
            float rem = x;
            if (p->linear_phase) {
                /* Zero-phase FIR tree: each split convolves its input with
                 * the symmetric LP kernel (cost: one symmetric dot product
                 * per split; HP is the D-delayed input minus LP, never
                 * convolved, so LP+HP is exactly a D-sample delay and the
                 * band sum telescopes to a pure T-sample delay, T = sum D_s).
                 * Band k then waits extra_k = T - cum_k samples in its
                 * alignment segment so every band lines up at delay T. */
                for (int sp = 0; sp < nb - 1; ++sp) {
                    const int D = s->lin_D[sp];
                    float *hist = s->lin_hist[sp][c];
                    const float *taps = s->lin_taps[sp];
                    int pos = s->lin_pos[sp][c];
                    hist[pos] = rem;
                    int cen = (pos - D) & (HS_LIN_HIST_M - 1);
                    /* symmetric pairs, 4 accumulators (fixed order) */
                    float a0 = taps[0] * hist[cen], a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
                    int k = 1;
                    for (; k + 3 <= D; k += 4) {
                        a0 += taps[k]     * (hist[(cen + k) & (HS_LIN_HIST_M - 1)] +
                                             hist[(cen - k) & (HS_LIN_HIST_M - 1)]);
                        a1 += taps[k + 1] * (hist[(cen + k + 1) & (HS_LIN_HIST_M - 1)] +
                                             hist[(cen - k - 1) & (HS_LIN_HIST_M - 1)]);
                        a2 += taps[k + 2] * (hist[(cen + k + 2) & (HS_LIN_HIST_M - 1)] +
                                             hist[(cen - k - 2) & (HS_LIN_HIST_M - 1)]);
                        a3 += taps[k + 3] * (hist[(cen + k + 3) & (HS_LIN_HIST_M - 1)] +
                                             hist[(cen - k - 3) & (HS_LIN_HIST_M - 1)]);
                    }
                    for (; k <= D; ++k)
                        a0 += taps[k] * (hist[(cen + k) & (HS_LIN_HIST_M - 1)] +
                                         hist[(cen - k) & (HS_LIN_HIST_M - 1)]);
                    float lp = (a0 + a1) + (a2 + a3);
                    bs[sp] = lp;
                    rem = hist[cen] - lp; /* HP = delayed input - LP */
                    s->lin_pos[sp][c] = (pos + 1) & (HS_LIN_HIST_M - 1);
                }
                bs[nb - 1] = rem;
                for (int b = 0; b < nb; ++b) {
                    int extra = s->lin_extra[b];
                    if (extra <= 0) continue;
                    float *pool = s->lin_pool[c] + s->lin_delay_off[b];
                    int len = s->lin_delay_len[b];
                    int dp = s->lin_dpos[b][c];
                    pool[dp] = bs[b];
                    int rd = dp - extra;
                    if (rd < 0) rd += len;
                    bs[b] = pool[rd];
                    if (++dp >= len) dp = 0;
                    s->lin_dpos[b][c] = dp;
                }
            } else {
            for (int sp = 0; sp < nb - 1; ++sp) {
                float lp = rem, hp = rem;
                for (int sec = 0; sec < xsec; ++sec) {
                    lp = bq_tick(&s->xlp_c[sp][c][sec], &s->xlp[sp][c][sec], lp);
                    hp = bq_tick(&s->xhp_c[sp][c][sec], &s->xhp[sp][c][sec], hp);
                }
                bs[sp] = lp;
                /* LR2 convention: the HP branch is inverted, so LP-HP (not
                 * LP+HP) is the allpass; the alternating signs this puts on
                 * deeper bands are exactly what the alignment allpasses
                 * below (also LP-HP for this slope) cancel into a flat sum. */
                rem = (p->slope == 12) ? -hp : hp;
            }
            bs[nb - 1] = rem;

            /* phase-align shallower bands: band k goes through the split-sum
             * allpass of every deeper split j > k */
            for (int k = 0; k < nb - 1; ++k) {
                float y = bs[k];
                for (int j = k + 1; j < nb - 1; ++j)
                    for (int sec = 0; sec < apsec; ++sec)
                        y = bq_tick(&s->ap_c[j][c][sec], &s->ap[k][j][c][sec], y);
                bs[k] = y;
            }
            }

            float sum = 0.0f;
            for (int b = 0; b < nb; ++b) {
                HsBandCh *bc = &s->bch[b][c];
                const HsBandParam *bp = &p->band[b];
                const float band_in = bs[b];
                /* EF peak follower on the un-driven band input (the signal
                 * the dynamics detector sees; the drive gain ahead of the
                 * shaper does not feed it). Runs every sample for every
                 * active band -- solo-muted and clean included -- so the
                 * envelope is continuous through control changes and is
                 * already warm if ef is raised later. */
                {
                    const float a = fabsf(band_in);
                    const float coef = a > bc->ef_env ? s->ef_att[b] : s->ef_rel[b];
                    bc->ef_env = a + coef * (bc->ef_env - a);
                }
                const float drv_b = ef_path_active ? drv_es[n][b][c]
                                  : (mod_active ? drv_s[n][b] : drv[b]);
                const float eff_b = ef_path_active ? eff_es[n][b][c]
                                  : (mod_active ? eff_s[n][b] : bp->drive_db);
                /* Effective mix (modulation matrix): the modulated value
                 * replaces the static mix everywhere mix is used below --
                 * the wet/dry blend, and the > 0 gate that decides whether
                 * the shaper runs at all (solo-muted bands included) --
                 * while level and the dynamics gain after the blend are
                 * untouched, exactly as for a static mix change. */
                const float mix_b = mix_mod_active
                    ? (ef_path_active ? mix_es[n][b][c] : mix_s[n][b])
                    : mix[b];
                if (p->solo >= 0 && p->solo != b) {
                    /* keep filter/shaper states moving for a click-free solo,
                     * but do not contribute to the output */
                    if (bp->style != HS_CLEAN && mix_b > 0.0f) {
                        (void)frac_delay(bc, band_in, s->dry_lat);
                        (void)band_shape_os(bc, band_in * drv_b, bp->style,
                                            eff_b, stages);
                    }
                    continue;
                }
                float in = band_in;
                if (bp->feedback > 0.0f && bc->fb_sig != 0.0f)
                    in = band_in + bp->feedback * tanhf(bc->fb_sig);
                float dry;
                if (bp->style == HS_CLEAN) {
                    dry = in;
                    bc->dline[bc->dpos & 127] = in;
                    bc->dpos++;
                } else {
                    dry = frac_delay(bc, in, s->dry_lat);
                }
                float proc = dry;
                if (bp->style != HS_CLEAN && mix_b > 0.0f) {
                    proc = band_shape_os(bc, in * drv_b, bp->style,
                                         eff_b, stages);
                    /* DC blocker (removes asymmetry offset / rectify DC) */
                    float y = proc - bc->dc_x1 + dc_R * bc->dc_y1;
                    bc->dc_x1 = proc;
                    bc->dc_y1 = y;
                    proc = y;
                    for (int t = 0; t < 4; ++t)
                        proc = bq_tick(&s->tone_c[b][t], &bc->tone[t], proc);
                } else if (bp->style == HS_CLEAN) {
                    for (int t = 0; t < 4; ++t)
                        proc = bq_tick(&s->tone_c[b][t], &bc->tone[t], proc);
                } else {
                    /* mix_eff == 0 with a style: keep tone fed by dry */
                    for (int t = 0; t < 4; ++t)
                        proc = bq_tick(&s->tone_c[b][t], &bc->tone[t], proc);
                }
                float y = (dry * (1.0f - mix_b) + proc * mix_b) * lvl[b];
                if (s->dyn_dir[b] != 0) {
                    const float a = fabsf(band_in);
                    const float coef = (a > bc->dyn_env) ? s->dyn_att[b] : s->dyn_rel[b];
                    bc->dyn_env = a + coef * (bc->dyn_env - a);
                    y *= dyn_gain(s, b, bc->dyn_env);
                }
                if (bp->feedback > 0.0f)
                    bc->fb_sig = bq_tick(&s->fb_c[b], &bc->fb_filt, y);
                sum += y;
            }
            if (ms) out_ch[c] = sum * out_gain;
            else *px = sum * out_gain;
        }
        if (ms) {
            buf[(size_t)n * ch] = out_ch[0] + out_ch[1];
            buf[(size_t)n * ch + 1] = out_ch[0] - out_ch[1];
        }
    }
    /* The global sample count chunk boundaries align to advances by
     * exactly the samples just processed, whether or not any band is
     * modulated right now, so raising an lfo amount later joins the
     * oscillator mid-cycle; lfo_phase caches the closed-form phase at
     * the new position (the re-anchor point if the rate changes next). */
    s->lfo_phase = hs_lfo_phase_at(s, s->lfo_pos + (unsigned long long)frames,
                                   lfo_inc);
    s->lfo_pos += (unsigned long long)frames;
}
