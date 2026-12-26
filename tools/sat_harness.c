/* sat_harness.c - numeric verification of the hurusat DSP core.
 *
 * Measures behaviour instead of listening: crossover flatness, THD per style,
 * drive auto-level, mix, tone, DC removal, aliasing vs oversampling, latency
 * alignment and stability. Prints measurements and fails on violated bounds.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "hurusat_dsp.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FS 48000
#define FFT_N 16384

static int fails;

static void check(int cond, const char *what)
{
    printf("%s  %s\n", cond ? "ok  " : "FAIL", what);
    if (!cond) fails++;
}

/* ---- minimal radix-2 FFT ------------------------------------------------- */

static void fft(float *re, float *im, int n)
{
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = -2.0 * M_PI / len;
        for (int i = 0; i < n; i += len) {
            for (int k = 0; k < len / 2; ++k) {
                double wr = cos(ang * k), wi = sin(ang * k);
                int a = i + k, b = i + k + len / 2;
                double tr = re[b] * wr - im[b] * wi;
                double ti = re[b] * wi + im[b] * wr;
                re[b] = (float)(re[a] - tr);
                im[b] = (float)(im[a] - ti);
                re[a] = (float)(re[a] + tr);
                im[a] = (float)(im[a] + ti);
            }
        }
    }
}

/* Process `n` mono frames (stereo duplicated) through the chain. */
static void run_mono(HsState *st, float *buf, int n) /* buf interleaved stereo */
{
    hs_process(st, buf, n);
}

static void setup(HsState *st, const HsPreset *p)
{
    hs_init(st, FS, 2);
    hs_apply(st, p);
}

static double rms_db(const float *buf, int n, int start)
{
    double e = 0.0;
    for (int i = start; i < n; ++i) e += (double)buf[i] * buf[i];
    e /= (double)(n - start);
    return 10.0 * log10(e + 1e-30);
}

static void make_sine(float *buf, int n, double f, double amp_db)
{
    double a = pow(10.0, amp_db / 20.0);
    for (int i = 0; i < n; ++i) {
        float v = (float)(a * sin(2.0 * M_PI * f * i / FS));
        buf[2 * i] = v;
        buf[2 * i + 1] = v;
    }
}

/* Spectrum energy in dB, Hann windowed, mono (left channel only). */
static void spectrum(const float *buf, int n, float *mag_db)
{
    static float re[FFT_N], im[FFT_N];
    for (int i = 0; i < FFT_N; ++i) {
        /* 4-term Blackman-Harris: sidelobes below -92 dB so alias/THD
         * measurements are not polluted by leakage from the fundamental */
        double w = 0.35875 - 0.48829 * cos(2.0 * M_PI * i / (FFT_N - 1))
                 + 0.14128 * cos(4.0 * M_PI * i / (FFT_N - 1))
                 - 0.01168 * cos(6.0 * M_PI * i / (FFT_N - 1));
        float v = i < n ? buf[2 * i] : 0.0f;
        re[i] = (float)(v * w);
        im[i] = 0.0f;
    }
    fft(re, im, FFT_N);
    for (int k = 0; k < FFT_N / 2; ++k) {
        double p = (double)re[k] * re[k] + (double)im[k] * im[k];
        mag_db[k] = (float)(10.0 * log10(p / (FFT_N * FFT_N) + 1e-30));
    }
}

/* THD of a bin-aligned tone: harmonics m*k (m=2..12) vs fundamental. */
static double thd_and_fund(const float *buf, int n, int k, double *fund_db)
{
    float mag[FFT_N / 2];
    spectrum(buf, n, mag);
    /* peak near k for fundamental */
    int best = k;
    for (int j = k - 3; j <= k + 3; ++j)
        if (j > 0 && j < FFT_N / 2 && mag[j] > mag[best]) best = j;
    double p1 = 0, ph = 0;
    for (int j = best - 3; j <= best + 3; ++j)
        if (j > 0 && j < FFT_N / 2) p1 += pow(10.0, mag[j] / 10.0);
    for (int m = 2; m <= 12; ++m) {
        int h = (m * k) % FFT_N;
        if (h > FFT_N / 2) h = FFT_N - h;
        for (int j = h - 3; j <= h + 3; ++j)
            if (j > 0 && j < FFT_N / 2 && abs(j - best) > 6)
                ph += pow(10.0, mag[j] / 10.0);
    }
    if (fund_db) *fund_db = 10.0 * log10(p1 + 1e-30);
    return 100.0 * sqrt(ph / (p1 + 1e-30));
}

/* Non-harmonic (alias) energy relative to total, for a tone at bin k. */
static double alias_residual_db(const float *buf, int n, int k)
{
    float mag[FFT_N / 2];
    spectrum(buf, n, mag);
    double tot = 0, resid = 0;
    for (int j = 1; j < FFT_N / 2; ++j) {
        double p = pow(10.0, mag[j] / 10.0);
        tot += p;
        int is_harm = 0;
        for (int m = 1; m <= 16; ++m) {
            int h = m * k;
            if (h >= FFT_N / 2) continue; /* aliases land elsewhere: count them */
            if (abs(j - h) <= 8) { is_harm = 1; break; }
        }
        if (!is_harm) resid += p;
    }
    return 10.0 * log10(resid / (tot + 1e-30) + 1e-30);
}

static HsPreset base_preset(int style, float drive, int os)
{
    HsPreset p;
    hs_preset_default(&p);
    p.bands = 1;
    p.oversample = os;
    p.band[0].style = style;
    p.band[0].drive_db = drive;
    p.band[0].mix = 1.0f;
    return p;
}

/* ---- tests --------------------------------------------------------------- */

static void test_crossover(void)
{
    HsPreset p = base_preset(HS_CLEAN, 0, 1);
    p.bands = 4;
    p.cross_hz[0] = 200; p.cross_hz[1] = 1500; p.cross_hz[2] = 6000;
    for (int b = 0; b < 4; ++b) p.band[b].style = HS_CLEAN;
    HsState st;
    setup(&st, &p);

    /* multi-sine probe: every 7th bin (bin-aligned, so no leakage and the
     * window edge introduces no artefact) -- compares per-bin magnitude only */
    enum { LEAD = 4096, TOT = LEAD + FFT_N };
    static float in[2 * TOT], out[2 * TOT];
    srand(1234);
    for (int i = 0; i < TOT; ++i) in[2 * i] = in[2 * i + 1] = 0.0f;
    for (int k = 12; k < 700; k += 7) {
        double f = (double)k * FS / FFT_N;
        double a = 0.04;
        double ph = 0.3 * k;
        for (int i = 0; i < TOT; ++i)
            in[2 * i] += (float)(a * sin(2.0 * M_PI * f * i / FS + ph));
    }
    for (int i = 0; i < TOT; ++i) in[2 * i + 1] = in[2 * i];
    memcpy(out, in, sizeof(out));
    run_mono(&st, out, TOT);

    float mi[FFT_N / 2], mo[FFT_N / 2];
    spectrum(in + 2 * LEAD, FFT_N, mi);
    spectrum(out + 2 * LEAD, FFT_N, mo);
    double worst = 0.0;
    int worst_bin = 0;
    for (int k = 12; k < 700; k += 7) {
        double d = fabs((double)mo[k] - mi[k]);
        if (d > worst) { worst = d; worst_bin = k; }
    }
    double f_worst = (double)worst_bin * FS / FFT_N;
    printf("     crossover 4-band LR4: max |dB| deviation %.3f dB at %.0f Hz\n",
           worst, f_worst);
    check(worst < 0.15, "4-band LR4 crossover sum is magnitude-flat (<0.15 dB)");
    double d_in = rms_db(in, TOT, LEAD + 1000), d_out = rms_db(out, TOT, LEAD + 1000);
    printf("     rms in %.2f dB, out %.2f dB\n", d_in, d_out);
    check(fabs(d_in - d_out) < 0.05, "crossover preserves RMS (<0.05 dB)");

    /* band separation: solo band 0 with +12 dB should only lift the lows */
    HsPreset q = p;
    q.solo = 0;
    q.band[0].level_db = 12.0f;
    HsState st2;
    setup(&st2, &q);
    static float buf[2 * TOT];
    memcpy(buf, in, sizeof(buf));
    run_mono(&st2, buf, TOT);
    float ms[FFT_N / 2];
    spectrum(buf + 2 * LEAD, FFT_N, ms);
    /* probe bins on the multi-sine grid (12 + 7n) */
    int k100 = 33, k1000 = 341, k2000 = 690;
    double lift100 = ms[k100] - mi[k100];
    double att1000 = ms[k1000] - mi[k1000];
    printf("     solo band0 (+12 dB, split 200 Hz): %.0f Hz %+.1f dB, %.0f Hz %+.1f dB, %.0f Hz %+.1f dB\n",
           k100 * (double)FS / FFT_N, lift100, k1000 * (double)FS / FFT_N, att1000,
           k2000 * (double)FS / FFT_N, (double)ms[k2000] - mi[k2000]);
    check((double)ms[k2000] - mi[k2000] < -40.0, "solo band 0 rejects highs");
    check(lift100 > 10.0 && att1000 < -20.0,
          "solo band 0 lifts lows and rejects mids");
}

/* Gain (dB, left channel, settled tail) of a solo-band-0 clean preset at f. */
static double solo_gain_db(const HsPreset *p, double f)
{
    HsState st;
    setup(&st, p);
    static float buf[FFT_N * 2];
    make_sine(buf, FFT_N, f, -12.0);
    run_mono(&st, buf, FFT_N);
    double e = 0.0;
    const int from = 4096;
    for (int i = from; i < FFT_N; ++i) e += (double)buf[2 * i] * buf[2 * i];
    e /= (double)(FFT_N - from);
    return 10.0 * log10(e + 1e-30) - (-12.0 - 3.0102999566);
}

static void test_slopes(void)
{
    /* Band-sum flatness per slope: same wideband multi-sine probe as the
     * crossover test, extended to ~18 kHz, for 4- and 6-band clean presets. */
    enum { LEAD = 4096, TOT = LEAD + FFT_N, KMAX = 6144 };
    static float in[2 * TOT], out[2 * TOT];
    for (int i = 0; i < TOT; ++i) in[2 * i] = in[2 * i + 1] = 0.0f;
    for (int k = 8; k <= KMAX; k += 7) {
        double f = (double)k * FS / FFT_N;
        double ph = 0.3 * k;
        for (int i = 0; i < TOT; ++i)
            in[2 * i] += (float)(0.01 * sin(2.0 * M_PI * f * i / FS + ph));
    }
    for (int i = 0; i < TOT; ++i) in[2 * i + 1] = in[2 * i];
    float mi[FFT_N / 2];
    spectrum(in + 2 * LEAD, FFT_N, mi);

    static const int slopes[3] = { 12, 24, 48 };
    static const float cross4[3] = { 200, 1500, 6000 };
    static const float cross6[5] = { 150, 600, 2500, 7000, 12000 };
    for (int si = 0; si < 3; ++si) {
        for (int cfg = 0; cfg < 2; ++cfg) {
            HsPreset p = base_preset(HS_CLEAN, 0, 1);
            p.slope = slopes[si];
            p.bands = cfg ? 6 : 4;
            for (int s = 0; s < p.bands - 1; ++s)
                p.cross_hz[s] = cfg ? cross6[s] : cross4[s];
            for (int b = 0; b < p.bands; ++b) p.band[b].style = HS_CLEAN;
            HsState st;
            setup(&st, &p);
            memcpy(out, in, sizeof(out));
            run_mono(&st, out, TOT);
            float mo[FFT_N / 2];
            spectrum(out + 2 * LEAD, FFT_N, mo);
            double worst = 0.0;
            int worst_bin = 0;
            for (int k = 8; k <= KMAX; k += 7) {
                double d = fabs((double)mo[k] - mi[k]);
                if (d > worst) { worst = d; worst_bin = k; }
            }
            printf("     slope %2d, %d-band clean sum: max |dB| %.3f at %.0f Hz\n",
                   slopes[si], p.bands, worst, worst_bin * (double)FS / FFT_N);
            char what[96];
            snprintf(what, sizeof(what),
                     "%d dB/oct %d-band band sum flat (<=0.05 dB, 20 Hz-18 kHz)",
                     slopes[si], p.bands);
            check(worst <= 0.05, what);
        }
    }

    /* LP branch magnitude: -6 dB at fc and the per-octave stopband rolloff,
     * measured on solo band 0 of a 2-band clean preset (fc = 250 Hz). */
    for (int si = 0; si < 3; ++si) {
        HsPreset p = base_preset(HS_CLEAN, 0, 1);
        p.slope = slopes[si];
        p.bands = 2;
        p.cross_hz[0] = 250.0f;
        p.solo = 0;
        double g1 = solo_gain_db(&p, 250.0);
        double g2 = solo_gain_db(&p, 500.0);
        double g4 = solo_gain_db(&p, 1000.0);
        double g8 = solo_gain_db(&p, 2000.0);
        double oct1 = g2 - g4, oct2 = g4 - g8;
        printf("     slope %2d LP (fc=250): %+.2f dB @fc, %+.2f @2fc, %+.2f @4fc, "
               "%+.2f @8fc; rolloff %.2f dB/oct (2-4fc), %.2f dB/oct (4-8fc)\n",
               slopes[si], g1, g2, g4, g8, oct1, oct2);
        char what[96];
        snprintf(what, sizeof(what), "%d dB/oct LP is -6 dB at fc (+/-0.5 dB)",
                 slopes[si]);
        check(fabs(g1 + 6.0) <= 0.5, what);
        snprintf(what, sizeof(what),
                 "%d dB/oct LP rolloff 2-8fc within 3 dB/oct of nominal",
                 slopes[si]);
        check(fabs(oct1 - slopes[si]) <= 3.0 && fabs(oct2 - slopes[si]) <= 3.0,
              what);
    }

    /* 48 dB/oct, 6 bands, extreme drive: finite and bounded. */
    {
        int bad = 0;
        double worst = 0;
        static const int styles[3] = { HS_TUBE_JUICY, HS_AMP_UK, HS_DESTROY };
        for (int si = 0; si < 3; ++si) {
            HsPreset p = base_preset(styles[si], 36.0f, 8);
            p.slope = 48;
            p.bands = 6;
            for (int s = 0; s < 5; ++s) p.cross_hz[s] = cross6[s];
            for (int b = 0; b < 6; ++b) { p.band[b] = p.band[0]; p.band[b].style = styles[si]; }
            HsState st;
            setup(&st, &p);
            float buf[2 * 2048];
            srand(99 + si);
            for (int i = 0; i < 2048; ++i) {
                float v = ((float)rand() / RAND_MAX * 2.0f - 1.0f) * 1.5f;
                buf[2 * i] = v;
                buf[2 * i + 1] = -v;
            }
            hs_process(&st, buf, 2048);
            for (int i = 0; i < 4096; ++i) {
                if (!(buf[i] == buf[i]) || fabsf(buf[i]) > 50.0f) bad++;
                if (fabsf(buf[i]) > worst) worst = fabsf(buf[i]);
            }
        }
        printf("     slope 48, 6 bands, drive 36 dB, noise +-1.5: peak %.2f\n", worst);
        check(bad == 0, "48 dB/oct 6-band extreme drive finite and bounded");
    }

    /* Live slope switch via hs_apply_rt: settles to a flat clean sum with
     * no NaNs and unity gain, in both directions. */
    {
        HsPreset p = base_preset(HS_CLEAN, 0, 1);
        p.bands = 4;
        for (int s = 0; s < 3; ++s) p.cross_hz[s] = cross4[s];
        for (int b = 0; b < p.bands; ++b) p.band[b].style = HS_CLEAN;
        HsState st;
        setup(&st, &p);
        static float buf[FFT_N * 2];
        int bad = 0;
        static const int seq[2] = { 48, 12 };
        for (int si = 0; si < 2; ++si) {
            make_sine(buf, FFT_N, 1000.0, -12.0);
            run_mono(&st, buf, 4096); /* drain the old tree at the old slope */
            HsPreset q = p;
            q.slope = seq[si];
            hs_apply_rt(&st, &q);
            make_sine(buf, FFT_N, 1000.0, -12.0);
            run_mono(&st, buf, FFT_N);
            for (int i = 0; i < FFT_N * 2; ++i)
                if (!isfinite(buf[i])) bad++;
            double e = 0.0;
            for (int i = FFT_N / 2; i < FFT_N; ++i) e += (double)buf[2 * i] * buf[2 * i];
            e /= (double)(FFT_N / 2);
            double gain = 10.0 * log10(e + 1e-30) - (-12.0 - 3.0102999566);
            printf("     live switch to slope %d: settled 1 kHz gain %+.3f dB\n",
                   seq[si], gain);
            check(bad == 0 && fabs(gain) < 0.05,
                  "live slope switch settles flat and finite");
            p = q; /* next switch starts from this slope */
        }
    }
}

static double max_diff(const float *a, const float *b, int n);

/* Magnitude and group delay (samples) of an impulse response at f, from
 * S0 = sum h[n] e^{-iwn} and S1 = sum n h[n] e^{-iwn}: tau = Re(S1/S0),
 * the exact local group delay (no phase unwrapping needed). */
static double imp_mag_tau(const float *h, int n, double f, double *mag)
{
    double w = 2.0 * M_PI * f / FS;
    double sr = cos(w), si = -sin(w), pr = 1.0, pi = 0.0;
    double s0r = 0.0, s0i = 0.0, s1r = 0.0, s1i = 0.0;
    for (int i = 0; i < n; ++i) {
        s0r += h[i] * pr;        s0i += h[i] * pi;
        s1r += i * h[i] * pr;    s1i += i * h[i] * pi;
        double nr = pr * sr - pi * si;
        pi = pr * si + pi * sr;
        pr = nr;
    }
    if (mag) *mag = hypot(s0r, s0i);
    return (s1r * s0r + s1i * s0i) / (s0r * s0r + s0i * s0i + 1e-300);
}

static void test_linear_phase(void)
{
    static const int slopes[3] = { 12, 24, 48 };
    static const float cross4[3] = { 150, 600, 2500 };
    static const float cross6[5] = { 150, 600, 2500, 7000, 12000 };

    /* Band sum flatness + latency, same multi-sine probe as the slopes test. */
    {
        enum { LEAD = 4096, TOT = LEAD + FFT_N, KMAX = 6144 };
        static float in[2 * TOT], out[2 * TOT];
        for (int i = 0; i < TOT; ++i) in[2 * i] = in[2 * i + 1] = 0.0f;
        for (int k = 8; k <= KMAX; k += 7) {
            double f = (double)k * FS / FFT_N;
            double ph = 0.3 * k;
            for (int i = 0; i < TOT; ++i)
                in[2 * i] += (float)(0.01 * sin(2.0 * M_PI * f * i / FS + ph));
        }
        for (int i = 0; i < TOT; ++i) in[2 * i + 1] = in[2 * i];
        float mi[FFT_N / 2];
        spectrum(in + 2 * LEAD, FFT_N, mi);
        for (int si = 0; si < 3; ++si) {
            for (int cfg = 0; cfg < 2; ++cfg) {
                HsPreset p = base_preset(HS_CLEAN, 0, 1);
                p.slope = slopes[si];
                p.linear_phase = HS_LINEAR_PHASE_ON;
                p.bands = cfg ? 6 : 4;
                for (int s = 0; s < p.bands - 1; ++s)
                    p.cross_hz[s] = cfg ? cross6[s] : cross4[s];
                for (int b = 0; b < p.bands; ++b) p.band[b].style = HS_CLEAN;
                HsState st;
                setup(&st, &p);
                int dsum = 0;
                for (int s = 0; s < p.bands - 1; ++s) dsum += st.lin_D[s];
                memcpy(out, in, sizeof(out));
                run_mono(&st, out, TOT);
                float mo[FFT_N / 2];
                spectrum(out + 2 * LEAD, FFT_N, mo);
                double worst = 0.0;
                int worst_bin = 0;
                for (int k = 8; k <= KMAX; k += 7) {
                    double d = fabs((double)mo[k] - mi[k]);
                    if (d > worst) { worst = d; worst_bin = k; }
                }
                printf("     lin slope %2d, %d-band clean sum: max |dB| %.3f at %.0f Hz, "
                       "latency %d samples (%.2f ms)\n",
                       slopes[si], p.bands, worst,
                       worst_bin * (double)FS / FFT_N,
                       hs_crossover_latency(&st),
                       hs_crossover_latency(&st) * 1000.0 / FS);
                char what[96];
                snprintf(what, sizeof(what),
                         "linear-phase %d dB/oct %d-band sum flat (<=0.05 dB)",
                         slopes[si], p.bands);
                check(worst <= 0.05, what);
                check(hs_crossover_latency(&st) == dsum && dsum > 0,
                      "linear-phase latency is the deepest-path delay sum");
            }
        }
    }

    /* Crossover point (-6 dB at fc) and stopband rolloff, solo band 0 of a
     * 2-band clean preset at each preset crossover frequency. */
    {
        static const float fcs[4] = { 150, 250, 600, 2500 };
        for (int si = 0; si < 3; ++si) {
            for (int fi = 0; fi < 4; ++fi) {
                HsPreset p = base_preset(HS_CLEAN, 0, 1);
                p.slope = slopes[si];
                p.linear_phase = HS_LINEAR_PHASE_ON;
                p.bands = 2;
                p.cross_hz[0] = fcs[fi];
                p.solo = 0;
                double g1 = solo_gain_db(&p, fcs[fi]);
                double g2 = solo_gain_db(&p, 2.0 * fcs[fi]);
                double g4 = solo_gain_db(&p, 4.0 * fcs[fi]);
                double g8 = solo_gain_db(&p, 8.0 * fcs[fi]);
                double oct1 = g2 - g4, oct2 = g4 - g8;
                printf("     lin slope %2d LP (fc=%.0f): %+.2f dB @fc; rolloff "
                       "%.2f dB/oct (2-4fc), %.2f dB/oct (4-8fc)\n",
                       slopes[si], fcs[fi], g1, oct1, oct2);
                char what[96];
                snprintf(what, sizeof(what),
                         "linear-phase %d dB/oct LP -6 dB at fc=%.0f (+/-0.3 dB)",
                         slopes[si], fcs[fi]);
                check(fabs(g1 + 6.0) <= 0.3, what);
                snprintf(what, sizeof(what),
                         "linear-phase %d dB/oct LP rolloff at fc=%.0f within 3 dB/oct",
                         slopes[si], fcs[fi]);
                check(fabs(oct1 - slopes[si]) <= 3.0 && fabs(oct2 - slopes[si]) <= 3.0,
                      what);
            }
        }
    }

    /* Impulse responses: solo LP symmetric around its centre tap (zero
     * phase), clean band sum a pure delay (single impulse at T), and the
     * band-sum group delay constant at T in lin mode vs varying in
     * minimum-phase mode. */
    for (int si = 0; si < 3; ++si) {
        static float buf[16384 * 2], h[16384];
        HsPreset p = base_preset(HS_CLEAN, 0, 1);
        p.slope = slopes[si];
        p.linear_phase = HS_LINEAR_PHASE_ON;
        p.bands = 2;
        p.cross_hz[0] = 250.0f;
        p.solo = 0;
        HsState st;
        setup(&st, &p);
        int D = st.lin_D[0];
        memset(buf, 0, sizeof(buf));
        buf[0] = buf[1] = 1e-3f;
        hs_process(&st, buf, 16384);
        int peak = 0;
        for (int i = 0; i < 16384; ++i)
            if (fabsf(buf[2 * i]) > fabsf(buf[2 * peak])) peak = i;
        double asym = 0.0;
        double pk = fabsf(buf[2 * peak]);
        for (int k = 0; k <= D; ++k) {
            double d = fabs((double)buf[2 * (D - k)] - (double)buf[2 * (D + k)]);
            if (d > asym) asym = d;
        }
        printf("     lin slope %2d solo LP impulse: peak at %d (D=%d), "
               "max asymmetry %.3g (peak %.3g)\n",
               slopes[si], peak, D, asym, pk);
        check(peak == D && asym <= 1e-3 * pk,
              "linear-phase LP impulse is symmetric around the centre tap");

        for (int lin = 1; lin >= 0; --lin) {
            HsPreset q = base_preset(HS_CLEAN, 0, 1);
            q.slope = slopes[si];
            q.linear_phase = lin;
            q.bands = 4;
            for (int s = 0; s < 3; ++s) q.cross_hz[s] = cross4[s];
            for (int b = 0; b < 4; ++b) q.band[b].style = HS_CLEAN;
            HsState st2;
            setup(&st2, &q);
            int T = hs_crossover_latency(&st2);
            memset(buf, 0, sizeof(buf));
            buf[0] = buf[1] = 1e-3f;
            hs_process(&st2, buf, 16384);
            for (int i = 0; i < 16384; ++i) h[i] = buf[2 * i] / 1e-3f;
            double mn = 1e30, mx = -1e30;
            for (int j = 0; j <= 200; ++j) {
                double f = 20.0 * pow(18000.0 / 20.0, j / 200.0);
                double tau = imp_mag_tau(h, 16384, f, NULL);
                if (tau < mn) mn = tau;
                if (tau > mx) mx = tau;
            }
            printf("     slope %2d %s band-sum group delay 20 Hz-18 kHz: "
                   "min %.2f max %.2f variation %.2f samples (T=%d)\n",
                   slopes[si], lin ? "lin" : "min", mn, mx, mx - mn, T);
            if (lin) {
                int pk2 = 0;
                for (int i = 0; i < 16384; ++i)
                    if (fabsf(h[i]) > fabsf(h[pk2])) pk2 = i;
                double resid = 0.0;
                for (int i = 0; i < 16384; ++i)
                    if (i != pk2 && fabsf(h[i]) > resid) resid = fabsf(h[i]);
                check(pk2 == T && resid < 1e-3,
                      "linear-phase band sum is a pure delay by T");
                check(mx - mn < 0.05 && fabs(mn - T) < 0.05,
                      "linear-phase group delay is constant = latency");
            } else {
                check(mx - mn > 10.0,
                      "minimum-phase group delay varies with frequency");
            }
        }
    }

    /* LP magnitude, lin vs minimum-phase (fc=250 solo band 0, from impulse
     * DFTs): max dB difference where the min-phase magnitude is >= -50 dB
     * (below that both are deep in the stopband and a dB difference of two
     * tiny numbers is meaningless). */
    for (int si = 0; si < 3; ++si) {
        static float hl[16384], hm[16384], buf[16384 * 2];
        double worst = 0.0, wf = 0.0;
        for (int lin = 1; lin >= 0; --lin) {
            HsPreset p = base_preset(HS_CLEAN, 0, 1);
            p.slope = slopes[si];
            p.linear_phase = lin;
            p.bands = 2;
            p.cross_hz[0] = 250.0f;
            p.solo = 0;
            HsState st;
            setup(&st, &p);
            memset(buf, 0, sizeof(buf));
            buf[0] = buf[1] = 1e-3f;
            hs_process(&st, buf, 16384);
            float *hh = lin ? hl : hm;
            for (int i = 0; i < 16384; ++i) hh[i] = buf[2 * i] / 1e-3f;
        }
        for (int j = 0; j <= 400; ++j) {
            double f = 20.0 * pow(18000.0 / 20.0, j / 400.0);
            double ml = 0.0, mm = 0.0;
            imp_mag_tau(hl, 16384, f, &ml);
            imp_mag_tau(hm, 16384, f, &mm);
            if (mm >= pow(10.0, -50.0 / 20.0)) {
                double d = fabs(20.0 * log10(ml + 1e-300) - 20.0 * log10(mm + 1e-300));
                if (d > worst) { worst = d; wf = f; }
            }
        }
        printf("     slope %2d LP magnitude lin vs min (fc=250, min>=-50 dB): "
               "max diff %.2f dB at %.0f Hz\n", slopes[si], worst, wf);
        char what[96];
        snprintf(what, sizeof(what),
                 "linear-phase %d dB/oct LP magnitude close to min-phase (<=2 dB)",
                 slopes[si]);
        check(worst <= 2.0, what);
    }

    /* Live linear_phase toggle and crossover change through hs_apply_rt:
     * topology changes (histories dropped, latency follows), finite, and
     * settling back to the flat sum in both modes. */
    {
        static float buf[16384 * 2];
        HsPreset p = base_preset(HS_CLEAN, 0, 1);
        p.slope = 24;
        p.bands = 4;
        for (int s = 0; s < 3; ++s) p.cross_hz[s] = cross4[s];
        for (int b = 0; b < 4; ++b) p.band[b].style = HS_CLEAN;
        HsState st;
        setup(&st, &p);
        make_sine(buf, 4096, 1000.0, -12.0);
        run_mono(&st, buf, 4096);
        HsPreset q = p;
        q.linear_phase = HS_LINEAR_PHASE_ON;
        hs_apply_rt(&st, &q);
        memset(buf, 0, sizeof(buf));
        buf[2 * 100] = buf[2 * 100 + 1] = 1e-3f;
        hs_process(&st, buf, 8192);
        int bad = 0, peak = 0;
        double resid = 0.0;
        int T = hs_crossover_latency(&st);
        for (int i = 0; i < 8192; ++i) {
            if (!isfinite(buf[2 * i])) bad++;
            if (fabsf(buf[2 * i]) > fabsf(buf[2 * peak])) peak = i;
        }
        for (int i = 0; i < 8192; ++i)
            if (i != peak && fabs((double)buf[2 * i]) > resid) resid = fabs((double)buf[2 * i]);
        printf("     live rt toggle to lin: impulse peak at %d (expect %d), "
               "latency %d, resid %.3g\n", peak, 100 + T, T, resid);
        check(bad == 0 && peak == 100 + T && resid < 1e-5,
              "live rt linear_phase toggle resets states to the new tree");
        q.linear_phase = HS_LINEAR_PHASE_OFF;
        hs_apply_rt(&st, &q);
        make_sine(buf, 16384, 1000.0, -12.0);
        run_mono(&st, buf, 16384);
        for (int i = 0; i < 32768; ++i) if (!isfinite(buf[i])) bad++;
        double e = 0.0;
        for (int i = 8192; i < 16384; ++i) e += (double)buf[2 * i] * buf[2 * i];
        e /= 8192.0;
        double gain = 10.0 * log10(e + 1e-30) - (-12.0 - 3.0102999566);
        printf("     live rt toggle back to min: settled 1 kHz gain %+.3f dB, "
               "latency now %d\n", gain, hs_crossover_latency(&st));
        check(bad == 0 && fabs(gain) < 0.05 && hs_crossover_latency(&st) == 0,
              "live rt toggle back settles flat and finite, latency 0");
        /* crossover change while lin is on is a topology change too */
        q = p;
        q.linear_phase = HS_LINEAR_PHASE_ON;
        hs_apply_rt(&st, &q);
        make_sine(buf, 4096, 1000.0, -12.0);
        run_mono(&st, buf, 4096);
        q.cross_hz[0] = 300.0f;
        hs_apply_rt(&st, &q);
        memset(buf, 0, sizeof(buf));
        buf[2 * 100] = buf[2 * 100 + 1] = 1e-3f;
        hs_process(&st, buf, 8192);
        T = hs_crossover_latency(&st);
        peak = 0;
        for (int i = 0; i < 8192; ++i) {
            if (!isfinite(buf[2 * i])) bad++;
            if (fabsf(buf[2 * i]) > fabsf(buf[2 * peak])) peak = i;
        }
        printf("     live rt cross change in lin mode: impulse peak at %d "
               "(expect %d), latency %d\n", peak, 100 + T, T);
        check(bad == 0 && peak == 100 + T,
              "live rt crossover change in lin mode redesigns and resets");
    }

    /* Mid/side and the LFO run unchanged on the FIR bands. */
    {
        static float inb[16384 * 2], bl[16384 * 2], bm[16384 * 2];
        for (int i = 0; i < 16384; ++i) {
            double a = 0.30 * sin(2.0 * M_PI * 1000.0 * i / FS);
            double b = 0.20 * sin(2.0 * M_PI * 2500.0 * i / FS + 0.4);
            inb[2 * i] = (float)(a + b);
            inb[2 * i + 1] = (float)(a - b);
        }
        HsPreset p = base_preset(HS_CLEAN, 0, 1);
        p.slope = 24;
        p.linear_phase = HS_LINEAR_PHASE_ON;
        p.bands = 4;
        for (int s = 0; s < 3; ++s) p.cross_hz[s] = cross4[s];
        for (int b = 0; b < 4; ++b) p.band[b].style = HS_CLEAN;
        HsState st;
        setup(&st, &p);
        memcpy(bl, inb, sizeof(bl));
        run_mono(&st, bl, 16384);
        HsPreset q = p;
        q.stereo = HS_STEREO_MS;
        setup(&st, &q);
        memcpy(bm, inb, sizeof(bm));
        run_mono(&st, bm, 16384);
        double d = max_diff(bl, bm, 32768);
        printf("     lin clean 4-band: max |ms-lr| %.3g\n", d);
        check(d < 1e-4, "linear-phase clean ms output equals lr output");
        /* saturating + LFO-modulated in ms mode: finite and bounded */
        HsPreset r = base_preset(HS_TUBE_JUICY, 12.0f, 4);
        r.slope = 48;
        r.linear_phase = HS_LINEAR_PHASE_ON;
        r.stereo = HS_STEREO_MS;
        r.bands = 4;
        for (int s = 0; s < 3; ++s) r.cross_hz[s] = cross4[s];
        for (int b = 0; b < 4; ++b) r.band[b] = r.band[0];
        r.band[0].lfo = 1.0f;
        r.lfo_rate = 2.0f;
        setup(&st, &r);
        make_sine(inb, 16384, 1000.0, -12.0);
        run_mono(&st, inb, 16384);
        int bad = 0;
        double worst = 0.0;
        for (int i = 0; i < 32768; ++i) {
            if (!isfinite(inb[i])) bad++;
            if (fabsf(inb[i]) > worst) worst = fabsf(inb[i]);
        }
        printf("     lin + ms + LFO saturating: peak %.2f\n", worst);
        check(bad == 0 && worst < 20.0,
              "linear-phase runs finite in ms mode with the LFO");
    }

    /* Chunk-size invariance in lin mode (the crossover is per-sample FIR
     * state, exactly as the IIR tree was). */
    {
        static float a[8192 * 2], b[8192 * 2];
        HsPreset p = base_preset(HS_TUBE_JUICY, 12.0f, 4);
        p.slope = 48;
        p.linear_phase = HS_LINEAR_PHASE_ON;
        p.bands = 4;
        for (int s = 0; s < 3; ++s) p.cross_hz[s] = cross4[s];
        for (int bb = 0; bb < 4; ++bb) p.band[bb] = p.band[0];
        unsigned rng = 7;
        for (int i = 0; i < 8192; ++i) {
            rng = rng * 1664525u + 1013904223u;
            float v = 0.4f * sin(2.0 * M_PI * 997.0 * i / FS) +
                      (((rng >> 8) * (1.0f / 16777216.0f)) - 0.5f) * 0.2f;
            a[2 * i] = v;
            a[2 * i + 1] = 0.7f * v;
        }
        memcpy(b, a, sizeof(a));
        HsState st;
        setup(&st, &p);
        hs_process(&st, a, 8192);
        setup(&st, &p);
        for (int pos = 0; pos < 8192; pos += 37)
            hs_process(&st, b + (size_t)pos * 2, pos + 37 <= 8192 ? 37 : 8192 - pos);
        double d = max_diff(a, b, 16384);
        printf("     lin chunk invariance: max diff %.3g\n", d);
        check(d == 0.0, "linear-phase chunk-size invariance (37 vs whole)");
    }

    /* Mono path (ch == 1): the FIR tree runs on channel 0 alone and the
     * clean sum is still the pure T delay. */
    {
        HsPreset p = base_preset(HS_CLEAN, 0, 1);
        p.slope = 24;
        p.linear_phase = HS_LINEAR_PHASE_ON;
        p.bands = 2;
        p.cross_hz[0] = 250.0f;
        HsState st;
        hs_init(&st, FS, 1);
        hs_apply(&st, &p);
        int T = hs_crossover_latency(&st);
        static float buf[4096];
        memset(buf, 0, sizeof(buf));
        buf[100] = 1e-3f;
        hs_process(&st, buf, 4096);
        int peak = 0, bad = 0;
        for (int i = 0; i < 4096; ++i) {
            if (!isfinite(buf[i])) bad++;
            if (fabsf(buf[i]) > fabsf(buf[peak])) peak = i;
        }
        printf("     lin mono: impulse peak at %d (expect %d)\n", peak, 100 + T);
        check(bad == 0 && peak == 100 + T && T > 0,
              "linear-phase mono sum is a pure delay");
    }

    /* CPU: 10 s of stereo at 48 kHz through a 6-band 48 dB/oct clean
     * lin-phase preset (oversample 1, so this is the crossover cost on top
     * of the per-band tone/level path the min-phase tree also pays). */
    {
        HsPreset p = base_preset(HS_CLEAN, 0, 1);
        p.slope = 48;
        p.linear_phase = HS_LINEAR_PHASE_ON;
        p.bands = 6;
        for (int s = 0; s < 5; ++s) p.cross_hz[s] = cross6[s];
        for (int b = 0; b < 6; ++b) p.band[b].style = HS_CLEAN;
        HsState st;
        setup(&st, &p);
        const int N = FS * 10;
        float *buf = malloc(sizeof(float) * 2 * N);
        if (!buf) { check(0, "cpu buffer alloc"); return; }
        unsigned rng = 42;
        for (int i = 0; i < 2 * N; ++i) {
            rng = rng * 1664525u + 1013904223u;
            buf[i] = (((rng >> 8) * (1.0f / 16777216.0f)) - 0.5f) * 0.5f;
        }
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        hs_process(&st, buf, N);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double dt = (double)(t1.tv_sec - t0.tv_sec) +
                    (double)(t1.tv_nsec - t0.tv_nsec) * 1e-9;
        int bad = 0;
        for (int i = 0; i < 2 * N; ++i) if (!isfinite(buf[i])) bad++;
        printf("     lin CPU, 6-band 48 dB/oct clean: 10 s stereo in %.3f s "
               "(realtime x%.1f), latency %d samples %.2f ms\n",
               dt, 10.0 / dt, hs_crossover_latency(&st),
               hs_crossover_latency(&st) * 1000.0 / FS);
        check(bad == 0 && 10.0 / dt >= 10.0,
              "linear-phase CPU keeps >=10x realtime (6-band 48 dB/oct)");
        free(buf);
    }
}

/* Max |a-b| over n interleaved samples. */
static double max_diff(const float *a, const float *b, int n)
{
    double m = 0.0;
    for (int i = 0; i < n; ++i) {
        double d = fabs((double)a[i] - (double)b[i]);
        if (d > m) m = d;
    }
    return m;
}

/* Max adjacent-sample step (per channel) over frames [from, from+len). */
static double max_adjacent(const float *buf, int from, int len)
{
    double m = 0.0;
    for (int i = from; i < from + len; ++i)
        for (int c = 0; c < 2; ++c) {
            double d = fabs((double)buf[2 * i + c] - (double)buf[2 * (i - 1) + c]);
            if (d > m) m = d;
        }
    return m;
}

static void test_mid_side(void)
{
    enum { N = 16384 };
    static float in_lr[2 * N], in_ab[2 * N], out_ms[2 * N], out_ab[2 * N],
        out_lr[2 * N];
    /* A (1 kHz, mid) and B (2.5 kHz, side): L = A+B, R = A-B, so the
     * mid/side pair of the LR input is exactly (A, B). */
    for (int i = 0; i < N; ++i) {
        double a = 0.30 * sin(2.0 * M_PI * 1000.0 * i / FS);
        double b = 0.20 * sin(2.0 * M_PI * 2500.0 * i / FS + 0.4);
        in_lr[2 * i] = (float)(a + b);
        in_lr[2 * i + 1] = (float)(a - b);
        in_ab[2 * i] = (float)a;
        in_ab[2 * i + 1] = (float)b;
    }

    /* Clean 4-band: the chain is linear, so M/S commutes with L/R at every
     * crossover slope (up to float rounding in the transform itself). */
    static const int slopes[3] = { 12, 24, 48 };
    for (int si = 0; si < 3; ++si) {
        HsPreset p = base_preset(HS_CLEAN, 0, 1);
        p.slope = slopes[si];
        p.bands = 4;
        p.cross_hz[0] = 200; p.cross_hz[1] = 1500; p.cross_hz[2] = 6000;
        for (int b = 0; b < 4; ++b) p.band[b].style = HS_CLEAN;
        HsState st;
        setup(&st, &p);
        memcpy(out_lr, in_lr, sizeof(out_lr));
        run_mono(&st, out_lr, N);
        HsPreset q = p;
        q.stereo = HS_STEREO_MS;
        setup(&st, &q);
        memcpy(out_ms, in_lr, sizeof(out_ms));
        run_mono(&st, out_ms, N);
        double d = max_diff(out_lr, out_ms, 2 * N);
        printf("     clean 4-band slope %2d: max |ms-lr| %.3g\n", slopes[si], d);
        char what[96];
        snprintf(what, sizeof(what),
                 "clean 4-band slope %d: ms output equals lr output", slopes[si]);
        check(d < 1e-4, what);
    }

    /* Decomposition, through a saturating 4-band preset: the MS render of
     * (A+B, A-B) must equal the LR engine fed (A, B), recombined as
     * a'+b' / a'-b' -- the per-channel machinery (crossover tree, shaper
     * state, tone, dry lines) runs on M/S exactly as on L/R. */
    HsPreset juicy = base_preset(HS_TUBE_JUICY, 12.0f, 4);
    juicy.bands = 4;
    juicy.cross_hz[0] = 200; juicy.cross_hz[1] = 1500; juicy.cross_hz[2] = 6000;
    for (int b = 0; b < 4; ++b) juicy.band[b] = juicy.band[0];
    {
        HsPreset q = juicy;
        q.stereo = HS_STEREO_MS;
        HsState st;
        setup(&st, &q);
        memcpy(out_ms, in_lr, sizeof(out_ms));
        run_mono(&st, out_ms, N);

        setup(&st, &juicy);
        memcpy(out_ab, in_ab, sizeof(out_ab));
        run_mono(&st, out_ab, N);

        double d = 0.0;
        for (int i = 0; i < N; ++i) {
            double el = (double)out_ab[2 * i] + (double)out_ab[2 * i + 1];
            double er = (double)out_ab[2 * i] - (double)out_ab[2 * i + 1];
            double dl = fabs((double)out_ms[2 * i] - el);
            double dr = fabs((double)out_ms[2 * i + 1] - er);
            if (dl > d) d = dl;
            if (dr > d) d = dr;
        }
        printf("     decomposition (juicy 4-band): max |ms - recombined lr(A,B)| %.3g\n", d);
        check(d < 1e-4, "ms decomposition equals lr engine on (A,B) recombined");

        /* Nonlinear discriminator: both M and S nonzero through the
         * saturator, so ms and lr must actually differ. */
        setup(&st, &juicy);
        memcpy(out_lr, in_lr, sizeof(out_lr));
        run_mono(&st, out_lr, N);
        double dmax = max_diff(out_ms, out_lr, 2 * N);
        double e_diff = 0.0, e_lr = 0.0;
        for (int i = 0; i < 2 * N; ++i) {
            double dd = (double)out_ms[i] - (double)out_lr[i];
            e_diff += dd * dd;
            e_lr += (double)out_lr[i] * out_lr[i];
        }
        double d_rms = 10.0 * log10((e_diff + 1e-30) / (e_lr + 1e-30));
        printf("     discriminator (juicy 4-band, drive 12 dB): max |ms-lr| %.3f, "
               "rms diff %.1f dB rel. lr\n", dmax, d_rms);
        check(dmax > 0.1 && d_rms > -25.0,
              "nonlinear ms output differs from lr output");
    }

    /* Exactness: mono input keeps S at 0 (L == R exactly after the round
     * trip) and pure-side input keeps M at 0 (L == -R exactly). */
    {
        static float buf[2 * N];
        for (int i = 0; i < N; ++i) {
            float v = (float)(0.25 * sin(2.0 * M_PI * 1000.0 * i / FS));
            buf[2 * i] = v;
            buf[2 * i + 1] = v; /* mono: M = v, S = 0 */
        }
        HsPreset q = juicy;
        q.stereo = HS_STEREO_MS;
        HsState st;
        setup(&st, &q);
        run_mono(&st, buf, N);
        int neq = 0;
        for (int i = 0; i < N; ++i)
            if (buf[2 * i] != buf[2 * i + 1]) neq++;
        printf("     ms mono input through juicy: %d frames with L != R\n", neq);
        check(neq == 0, "ms mono input keeps L == R exactly (S stays 0)");

        for (int i = 0; i < N; ++i) {
            float v = (float)(0.25 * sin(2.0 * M_PI * 1000.0 * i / FS));
            buf[2 * i] = v;
            buf[2 * i + 1] = -v; /* pure side: M = 0, S = v */
        }
        setup(&st, &q);
        run_mono(&st, buf, N);
        neq = 0;
        for (int i = 0; i < N; ++i)
            if (buf[2 * i] != -buf[2 * i + 1]) neq++;
        printf("     ms pure-side input through juicy: %d frames with L != -R\n", neq);
        check(neq == 0, "ms pure-side input keeps L == -R exactly (M stays 0)");
    }

    /* Mono path (ch == 1) ignores stereo mode entirely. */
    {
        static float a[N], b[N];
        for (int i = 0; i < N; ++i)
            a[i] = b[i] = (float)(0.3 * sin(2.0 * M_PI * 1000.0 * i / FS));
        HsState st;
        hs_init(&st, FS, 1);
        hs_apply(&st, &juicy);
        hs_process(&st, a, N);
        HsPreset q = juicy;
        q.stereo = HS_STEREO_MS;
        hs_init(&st, FS, 1);
        hs_apply(&st, &q);
        hs_process(&st, b, N);
        double d = max_diff(a, b, N);
        printf("     mono path (ch=1) ms vs lr: max diff %.3g\n", d);
        check(d == 0.0, "mono path ignores ms (bit-identical)");
    }

    /* Live switch lr -> ms -> lr through hs_apply_rt (a topology change:
     * instant re-apply). It must settle back onto the never-switched LR
     * render with no NaNs; report the adjacent-step size at each switch
     * against the steady tone's own step. */
    {
        enum { TOT = 32768, SW1 = 8192, SW2 = 16384 };
        static float buf[2 * TOT], ref[2 * TOT];
        for (int i = 0; i < TOT; ++i) {
            double a = 0.30 * sin(2.0 * M_PI * 1000.0 * i / FS);
            double b = 0.20 * sin(2.0 * M_PI * 2500.0 * i / FS + 0.4);
            buf[2 * i] = ref[2 * i] = (float)(a + b);
            buf[2 * i + 1] = ref[2 * i + 1] = (float)(a - b);
        }
        HsPreset p = base_preset(HS_CLEAN, 0, 1);
        p.bands = 4;
        p.cross_hz[0] = 200; p.cross_hz[1] = 1500; p.cross_hz[2] = 6000;
        for (int b = 0; b < 4; ++b) p.band[b].style = HS_CLEAN;
        HsState st;
        setup(&st, &p);
        run_mono(&st, ref, TOT);
        setup(&st, &p);
        hs_process(&st, buf, SW1);
        HsPreset q = p;
        q.stereo = HS_STEREO_MS;
        hs_apply_rt(&st, &q);
        hs_process(&st, buf + 2 * SW1, SW2 - SW1);
        hs_apply_rt(&st, &p);
        hs_process(&st, buf + 2 * SW2, TOT - SW2);
        int bad = 0;
        for (int i = 0; i < 2 * TOT; ++i)
            if (!isfinite(buf[i])) bad++;
        double pre1 = max_adjacent(buf, SW1 - 1024, 1024);
        double post1 = max_adjacent(buf, SW1, 1024);
        double pre2 = max_adjacent(buf, SW2 - 1024, 1024);
        double post2 = max_adjacent(buf, SW2, 1024);
        double tail = max_diff(buf + 2 * (TOT - 4096), ref + 2 * (TOT - 4096), 2 * 4096);
        printf("     live lr->ms step %.4f (steady %.4f), ms->lr step %.4f "
               "(steady %.4f); settled tail vs fresh lr %.3g\n",
               post1, pre1, post2, pre2, tail);
        check(bad == 0 && tail < 1e-4,
              "live stereo switch lr->ms->lr settles finite");
        check(post1 < 0.5 && post2 < 0.5,
              "live stereo switch step stays bounded (<0.5)");
        check(post1 < 5.0 * pre1 && post2 < 5.0 * pre2,
              "live stereo switch step within 5x the steady step");
    }
}

static void test_latency(void)
{
    static float a[8192 * 2], b[8192 * 2];
    for (int os = 1; os <= 8; os *= 2) {
        HsPreset p = base_preset(HS_TUBE_CLEAN, 0, os);
        HsState st;
        setup(&st, &p);
        memset(a, 0, sizeof(a));
        memset(b, 0, sizeof(b));
        for (int i = 0; i < 8192; ++i) {
            float v = i == 100 ? 1e-4f : 0.0f;
            a[2 * i] = a[2 * i + 1] = v;
            b[2 * i] = b[2 * i + 1] = v;
        }
        run_mono(&st, b, 8192);
        int peak = 0;
        for (int i = 90; i < 200; ++i)
            if (fabsf(b[2 * i]) > fabsf(b[2 * peak])) peak = i;
        double exp_lat = hs_os_latency(os);
        printf("     os=%dx: impulse peak at %d (expected %.2f %+.1f)\n",
               os, peak, exp_lat, peak - 100.0 - exp_lat);
        check(fabs((peak - 100.0) - exp_lat) <= 1.0,
              "dry alignment latency matches oversampler delay");
    }
}

static void test_styles(void)
{
    const int k = 341; /* 999.02 Hz, bin-aligned */
    const double f = (double)k * FS / FFT_N;
    double thd[HS_STYLE_COUNT];
    printf("     style THD @ -12 dBFS, drive 12 dB, 1 band:\n");
    for (int s = 0; s < HS_STYLE_COUNT; ++s) {
        HsPreset p = base_preset(s, 12.0f, 8);
        HsState st;
        setup(&st, &p);
        static float buf[FFT_N * 2];
        make_sine(buf, FFT_N, f, -12.0);
        run_mono(&st, buf, FFT_N);
        double fund = 0;
        thd[s] = thd_and_fund(buf, FFT_N, k, &fund);
        if (s == HS_RECTIFY) thd[s] = 100.0 * (thd[s] > 100.0 ? 1.0 : thd[s] / 100.0);
        printf("       %-13s THD %8.3f %%\n", hs_style_name(s), thd[s]);
    }
    check(thd[HS_CLEAN] < 0.001, "clean style is transparent");
    check(thd[HS_TUBE_CLEAN] > 0.2 && thd[HS_TUBE_CLEAN] < 15, "tube_clean saturates moderately");
    check(thd[HS_TUBE_JUICY] > thd[HS_TUBE_CLEAN] * 1.5, "tube_juicy distorts more than tube_clean");
    check(thd[HS_TAPE_WARM] > 0.2, "tape_warm saturates");
    check(thd[HS_TAPE_EXTREME] > thd[HS_TAPE_WARM], "tape_extreme distorts more than tape_warm");
    check(thd[HS_AMP_US] > 2.0 && thd[HS_AMP_UK] > thd[HS_AMP_US], "amps distort, UK > US");
    check(thd[HS_TRANS_SUBTLE] > 0.05, "trans_subtle colours the signal");
    check(thd[HS_FOLDBACK] > 1.0, "foldback folds");
    /* full-wave rectify has no fundamental: measure 2nd harmonic energy instead */
    {
        HsPreset p = base_preset(HS_RECTIFY, 12.0f, 8);
        HsState st;
        setup(&st, &p);
        static float buf[FFT_N * 2];
        make_sine(buf, FFT_N, f, -12.0);
        run_mono(&st, buf, FFT_N);
        float mag[FFT_N / 2];
        spectrum(buf, FFT_N, mag);
        int h2 = 2 * k;
        double p2 = 0, p1 = 0;
        for (int j = h2 - 3; j <= h2 + 3; ++j) p2 += pow(10.0, mag[j] / 10.0);
        for (int j = k - 3; j <= k + 3; ++j) p1 += pow(10.0, mag[j] / 10.0);
        printf("       rectify 2nd harmonic vs fundamental: %+.1f dB\n",
               10.0 * log10((p2 + 1e-30) / (p1 + 1e-30)));
        check(p2 > p1 * 10.0, "rectify produces doubled-frequency content");
    }
    check(thd[HS_DESTROY] > 1.0, "destroy crushes");
}

static void test_levels(void)
{
    const int k = 341;
    const double f = (double)k * FS / FFT_N;
    printf("     drive auto-level (out-in RMS dB, 1 kHz -12 dBFS, os=4):\n");
    int bad = 0;
    for (int s = 1; s < HS_STYLE_COUNT; ++s) {
        printf("       %-13s", hs_style_name(s));
        for (int d = 0; d <= 36; d += 12) {
            HsPreset p = base_preset(s, (float)d, 4);
            if (s == HS_DESTROY) p.band[0].mix = 1.0f;
            HsState st;
            setup(&st, &p);
            static float buf[FFT_N * 2];
            make_sine(buf, FFT_N, f, -12.0);
            run_mono(&st, buf, FFT_N);
            double in_db = -12.0 - 3.0103; /* sine RMS */
            double out_db = rms_db(buf, FFT_N, 2000);
            double diff = out_db - in_db;
            printf(" %+5.1f", diff);
            double tol = d <= 24 ? 6.5 : 16.0;
            if (diff < -tol || diff > tol) bad++;
        }
        printf("\n");
    }
    check(bad == 0, "all styles stay within +/-6.5 dB to drive 24 and +/-16 dB at 36");
}

static void test_mix_tone_dc(void)
{
    const double f = 1000.0;
    HsPreset p = base_preset(HS_AMP_UK, 15.0f, 8);
    p.band[0].mix = 0.0f;
    HsState st;
    setup(&st, &p);
    static float buf[FFT_N * 2], dry[FFT_N * 2];
    make_sine(buf, FFT_N, f, -12.0);
    memcpy(dry, buf, sizeof(dry));
    run_mono(&st, buf, FFT_N);
    double diff = rms_db(buf, FFT_N, 2000) - rms_db(dry, FFT_N, 2000);
    printf("     mix=0 vs dry: %+.2f dB\n", diff);
    check(fabs(diff) < 0.05, "mix=0 returns the dry band");
    double thd = thd_and_fund(buf, FFT_N, 341, NULL);
    check(thd < 0.05, "mix=0 adds no distortion");

    /* dry/wet alignment: at mix 0.5 the summed level must be the same at every
     * oversampling factor (a fractional-sample latency error combs the mix) */
    {
        double rms[4];
        int idx = 0;
        for (int os = 1; os <= 8; os *= 2) {
            HsPreset q = base_preset(HS_AMP_UK, 12.0f, os);
            q.band[0].mix = 0.5f;
            HsState s4;
            setup(&s4, &q);
            static float b4[FFT_N * 2];
            make_sine(b4, FFT_N, f, -12.0);
            run_mono(&s4, b4, FFT_N);
            rms[idx++] = rms_db(b4, FFT_N, 2000);
        }
        double lo = rms[0], hi = rms[0];
        for (int i = 1; i < 4; ++i) { if (rms[i] < lo) lo = rms[i]; if (rms[i] > hi) hi = rms[i]; }
        printf("     mix 0.5 across os 1..8: %.2f..%.2f dB\n", lo, hi);
        check(hi - lo < 0.2, "dry/wet mix level is oversampling-independent (<0.2 dB)");
    }

    /* tone controls */
    struct { int ctl; double freq; int kbin; } tones[4] = {
        { 0, 60.0, 60 * FFT_N / FS }, { 1, 900.0, 900 * FFT_N / FS },
        { 2, 14000.0, 14000 * FFT_N / FS }, { 3, 5500.0, 5500 * FFT_N / FS },
    };
    for (int t = 0; t < 4; ++t) {
        HsPreset q = base_preset(HS_CLEAN, 0, 1);
        float *field[4] = { &q.band[0].bass_db, &q.band[0].mid_db,
                            &q.band[0].treble_db, &q.band[0].pres_db };
        *field[t] = 12.0f;
        HsState s2;
        setup(&s2, &q);
        static float b2[FFT_N * 2];
        make_sine(b2, FFT_N, (double)tones[t].kbin * FS / FFT_N, -12.0);
        double before = rms_db(b2, FFT_N, 2000);
        run_mono(&s2, b2, FFT_N);
        double gain = rms_db(b2, FFT_N, 2000) - before;
        printf("     tone %d: +12 dB -> %+.2f dB at %.0f Hz\n", t, gain,
               (double)tones[t].kbin * FS / FFT_N);
        check(gain > 7.5 && gain < 14.0, "tone control lifts its band ~12 dB");
    }

    /* DC removal with rectify */
    HsPreset r = base_preset(HS_RECTIFY, 15.0f, 8);
    HsState s3;
    setup(&s3, &r);
    static float b3[FFT_N * 2];
    make_sine(b3, FFT_N, 100.0, -6.0);
    run_mono(&s3, b3, FFT_N);
    double mean = 0;
    int from = FFT_N - 4800; /* 100 ms = whole cycles of the 200 Hz rectified tone */
    for (int i = from; i < FFT_N; ++i) mean += b3[2 * i];
    mean /= (FFT_N - from);
    double mean_db = 20.0 * log10(fabs(mean) + 1e-30);
    printf("     rectify DC offset: %.1f dBFS\n", mean_db);
    check(mean_db < -70.0, "DC blocker removes rectify offset (<-70 dBFS)");

}

static void test_alias(void)
{
    const int k = 3072; /* 9000 Hz */
    const double f = (double)k * FS / FFT_N;
    double r[4];
    int idx = 0;
    for (int os = 1; os <= 8; os *= 2) {
        HsPreset p = base_preset(HS_AMP_UK, 24.0f, os);
        HsState st;
        setup(&st, &p);
        static float buf[FFT_N * 2];
        make_sine(buf, FFT_N, f, -12.0);
        run_mono(&st, buf, FFT_N);
        r[idx++] = alias_residual_db(buf, FFT_N, k);
        printf("     alias residual os=%dx: %.1f dB (rel. total)\n", os, r[idx - 1]);
    }
    check(r[0] - r[3] > 12.0, "8x oversampling cuts aliasing by >12 dB vs 1x");
    check(r[3] < -50.0, "8x alias residual below -50 dB");
}

static void test_stability(void)
{
    int bad = 0;
    double worst = 0;
    for (int s = 0; s < HS_STYLE_COUNT; ++s) {
        HsPreset p = base_preset(s, 36.0f, 8);
        p.bands = 6;
        p.cross_hz[0] = 100; p.cross_hz[1] = 400; p.cross_hz[2] = 1500;
        p.cross_hz[3] = 5000; p.cross_hz[4] = 10000;
        for (int b = 0; b < 6; ++b) { p.band[b] = p.band[0]; p.band[b].style = s; }
        HsState st;
        setup(&st, &p);
        float buf[2 * 2048];
        srand(99 + s);
        for (int i = 0; i < 2048; ++i) {
            float v = ((float)rand() / RAND_MAX * 2.0f - 1.0f) * 1.5f;
            buf[2 * i] = v;
            buf[2 * i + 1] = -v;
        }
        hs_process(&st, buf, 1024);
        hs_process(&st, buf, 1024);
        for (int i = 0; i < 4096; ++i) {
            if (!(buf[i] == buf[i]) || fabsf(buf[i]) > 1e3f) bad++;
            if (fabsf(buf[i]) > worst) worst = fabsf(buf[i]);
        }
    }
    printf("     extreme drive 36 dB, 6 bands, noise +-1.5: peak %.2f\n", worst);
    check(bad == 0, "all styles finite and bounded at max drive");
}

static void test_feedback(void)
{
    /* clean 1-band: output == input, so the loop is x[n] = in[n] + fb*BP(x[n-1]).
     * An impulse rings at the bandpass frequency, and only when feedback > 0. */
    for (int pass = 0; pass < 2; ++pass) {
        const float fbf = pass == 0 ? 1000.0f : 3000.0f;
        HsPreset p = base_preset(HS_CLEAN, 0, 1);
        p.band[0].feedback = 0.9f;
        p.band[0].fb_freq_hz = fbf;
        HsState st;
        setup(&st, &p);
        float buf[FFT_N * 2];
        memset(buf, 0, sizeof(buf));
        buf[0] = buf[1] = 0.5f; /* impulse */
        hs_process(&st, buf, FFT_N);

        float mag[FFT_N / 2];
        spectrum(buf, FFT_N, mag);
        int lo = (int)(fbf * 0.6 * FFT_N / FS), hi = (int)(fbf * 1.4 * FFT_N / FS);
        int best = lo;
        for (int k = lo; k <= hi; ++k)
            if (mag[k] > mag[best]) best = k;
        double fa = (double)best * FS / FFT_N;
        double err = fabs(fa - fbf) / fbf;
        printf("     feedback 0.9, ringing %.0f Hz -> peak %.1f Hz\n", fbf, fa);
        check(err < 0.04, "feedback rings at the Feedback Frequency");

        /* decayed energy after the impulse: present with fb, gone without */
        double e_fb = 0, e_dry = 0;
        HsState st0;
        HsPreset p0 = p;
        p0.band[0].feedback = 0.0f;
        setup(&st0, &p0);
        float dry[FFT_N * 2];
        memset(dry, 0, sizeof(dry));
        dry[0] = dry[1] = 0.5f;
        hs_process(&st0, dry, FFT_N);
        for (int i = 200; i < 4000; ++i) {
            e_fb += (double)buf[2 * i] * buf[2 * i];
            e_dry += (double)dry[2 * i] * dry[2 * i];
        }
        printf("     ring energy (frames 200..4000): fb %.4g vs none %.4g\n", e_fb, e_dry);
        check(e_fb > 5.0 * e_dry && e_fb > 1e-4, "first pass loop rings and decays");
        break; /* one measurement per frequency is enough; do the other below */
    }
    /* peak at the second frequency */
    {
        const float fbf = 3000.0f;
        HsPreset p = base_preset(HS_CLEAN, 0, 1);
        p.band[0].feedback = 0.9f;
        p.band[0].fb_freq_hz = fbf;
        HsState st;
        setup(&st, &p);
        float buf[FFT_N * 2];
        memset(buf, 0, sizeof(buf));
        buf[0] = buf[1] = 0.5f;
        hs_process(&st, buf, FFT_N);
        float mag[FFT_N / 2];
        spectrum(buf, FFT_N, mag);
        int lo = (int)(fbf * 0.6 * FFT_N / FS), hi = (int)(fbf * 1.4 * FFT_N / FS);
        int best = lo;
        for (int k = lo; k <= hi; ++k) if (mag[k] > mag[best]) best = k;
        double fa = (double)best * FS / FFT_N;
        printf("     feedback 0.9, ringing %.0f Hz -> peak %.1f Hz\n", fbf, fa);
        check(fabs(fa - fbf) / fbf < 0.04, "ringing tracks a second Feedback Frequency");
    }
    /* stability at max feedback with heavy drive, all bands */
    int bad = 0;
    double worst = 0;
    for (int s = 0; s < HS_STYLE_COUNT; ++s) {
        HsPreset p = base_preset(s, 30.0f, 4);
        p.bands = 6;
        p.cross_hz[0] = 100; p.cross_hz[1] = 400; p.cross_hz[2] = 1500;
        p.cross_hz[3] = 5000; p.cross_hz[4] = 10000;
        for (int b = 0; b < 6; ++b) {
            p.band[b] = p.band[0];
            p.band[b].style = s;
            p.band[b].feedback = 0.95f;
            p.band[b].fb_freq_hz = 400.0f + 300.0f * b;
        }
        HsState st;
        setup(&st, &p);
        float buf[4096];
        srand(7 + s);
        for (int i = 0; i < 2048; ++i) {
            float v = ((float)rand() / RAND_MAX * 2.0f - 1.0f) * 0.6f;
            buf[2 * i] = v; buf[2 * i + 1] = -v;
        }
        hs_process(&st, buf, 2048);
        for (int i = 0; i < 4096; ++i) {
            if (!(buf[i] == buf[i]) || fabsf(buf[i]) > 50.0f) bad++;
            if (fabsf(buf[i]) > worst) worst = fabsf(buf[i]);
        }
    }
    printf("     max feedback 0.95 + 30 dB drive, 6 bands, all styles: peak %.2f\n", worst);
    check(bad == 0, "feedback at 0.95 is finite and bounded for every style");
}

static double tone_gain_db(const HsPreset *p, double amp_db, int total, int meas)
{
    HsState st;
    setup(&st, p);
    float *buf = (float *)calloc((size_t)total * 2, sizeof(float));
    make_sine(buf, total, 1000.0, amp_db);
    hs_process(&st, buf, total);
    double gi = rms_db(buf, total, total - meas);
    /* input RMS for a sine of peak amp_db */
    double gi_in = amp_db - 3.0102999566;
    free(buf);
    return gi - gi_in; /* gain applied by the band, dB */
}

static void test_dynamics(void)
{
    /* compression: static slope above threshold must be 1/R */
    HsPreset p = base_preset(HS_CLEAN, 0, 1);
    p.band[0].dyn = 0.5f; /* R = 1 + 19*0.5 = 10.5 */
    p.band[0].dyn_thresh_db = -30.0f;
    p.band[0].dyn_attack_ms = 2.0f;
    p.band[0].dyn_release_ms = 50.0f;
    const double R = 10.5;
    const int total = FS, meas = FS / 2;
    double g_lo = tone_gain_db(&p, -12.0, total, meas);
    double g_hi = tone_gain_db(&p, -6.0, total, meas);
    double slope = ((-6.0 + g_hi) - (-12.0 + g_lo)) / 6.0; /* output dB per input dB */
    printf("     compress 0.5 (R=10.5) T=-30: gain %.2f dB @-12, %.2f dB @-6, slope %.3f\n",
           g_lo, g_hi, slope);
    check(fabs(slope - 1.0 / R) < 0.02, "compressor static slope above threshold is 1/ratio");
    check(g_lo < -1.0 && g_hi < -3.0, "compressor reduces gain above threshold");

    /* gate/expander: below threshold attenuation, capped at range */
    HsPreset g = base_preset(HS_CLEAN, 0, 1);
    g.band[0].dyn = -0.5f; /* R = 5.5, range 18 dB */
    g.band[0].dyn_thresh_db = -20.0f;
    g.band[0].dyn_attack_ms = 2.0f;
    g.band[0].dyn_release_ms = 30.0f;
    double gq = tone_gain_db(&g, -50.0, total, meas);
    double gl = tone_gain_db(&g, -6.0, total, meas);
    printf("     gate -0.5 (R=5.5, range 18): gain %.2f dB @-50, %.2f dB @-6\n", gq, gl);
    check(fabs(gq + 18.0) < 1.0, "gate attenuates below threshold to its range limit");
    check(fabs(gl) < 0.4, "gate leaves signal above threshold untouched");

    /* release timing: drop from -6 dBFS to -46 dBFS and time the gain recovery
     * to within 1 dB of unity; doubling the release doubles the time */
    double times[2];
    const float relms[2] = {50.0f, 200.0f};
    for (int r = 0; r < 2; ++r) {
        HsPreset q = p;
        q.band[0].dyn_release_ms = relms[r];
        HsState st;
        setup(&st, &q);
        const int n1 = (int)(0.3 * FS), n2 = (int)(0.7 * FS), n = n1 + n2;
        float *buf = (float *)calloc((size_t)n * 2, sizeof(float));
        make_sine(buf, n1, 1000.0, -6.0);
        /* quiet tail: -46 dBFS */
        double aq = pow(10.0, -46.0 / 20.0);
        for (int i = n1; i < n; ++i) {
            float v = (float)(aq * sin(2.0 * M_PI * 1000.0 * i / FS));
            buf[2 * i] = v; buf[2 * i + 1] = v;
        }
        hs_process(&st, buf, n);
        /* gain per 2 ms window after the step, relative to the input tone */
        int win = FS / 500;
        int found = -1;
        for (int i = n1; i + win < n; i += win) {
            double e = 0.0;
            for (int k = i; k < i + win; ++k) e += (double)buf[2 * k] * buf[2 * k];
            e /= win;
            double in_rms2 = 0.5 * aq * aq;
            double gain_db = 10.0 * log10(e / in_rms2 + 1e-30);
            if (gain_db > -1.0) { found = i - n1; break; }
        }
        times[r] = found < 0 ? 9999.0 : (double)found * 1000.0 / FS;
        free(buf);
    }
    printf("     release 50 ms: gain back within 1 dB after %.0f ms; 200 ms: %.0f ms\n",
           times[0], times[1]);
    check(times[0] > 20.0 && times[0] < 500.0, "release 50 ms recovery in a sensible time");
    double ratio = times[1] / (times[0] + 1e-9);
    check(ratio > 2.5 && ratio < 5.5, "release 200 ms takes ~4x as long as 50 ms");

    /* attack: higher attack slows the onset of gain reduction */
    double att_gain[2];
    const float attms[2] = {1.0f, 40.0f};
    for (int a = 0; a < 2; ++a) {
        HsPreset q = p;
        q.band[0].dyn_attack_ms = attms[a];
        HsState st;
        setup(&st, &q);
        float *buf = (float *)calloc((size_t)(FS / 20) * 2, sizeof(float));
        make_sine(buf, FS / 20, 1000.0, -6.0); /* first 50 ms of a loud tone */
        hs_process(&st, buf, FS / 20);
        att_gain[a] = rms_db(buf, FS / 20, FS / 50) - (-6.0 - 3.0102999566);
        free(buf);
    }
    printf("     attack 1 ms: gain at 20-50 ms %.2f dB; attack 40 ms: %.2f dB\n",
           att_gain[0], att_gain[1]);
    check(att_gain[0] < att_gain[1] - 1.5, "slower attack holds back the gain reduction");
}

/* ---- LFO -> drive ---------------------------------------------------------- */

#define LFO_WIN  1200 /* 25 ms = 25 whole cycles of the 1 kHz probe tone */
#define LFO_LEAD 1800 /* settle time before window 0 (offset into the cycle) */
#define LFO_NWIN 40   /* 1 s of windows = 2 whole 2 Hz LFO periods */

/* THD (%) of a window of a 1 kHz tone by direct DFT at the harmonics.
 * `start` is a global frame index, so the DFT phases are coherent. */
static double window_thd(const float *buf, int start, int len, int ch)
{
    double amp[6];
    for (int m = 1; m <= 5; ++m) {
        double re = 0.0, im = 0.0;
        for (int i = 0; i < len; ++i) {
            double ph = 2.0 * M_PI * (double)m * 1000.0 * (start + i) / FS;
            double v = buf[2 * (start + i) + ch];
            re += v * cos(ph);
            im += v * sin(ph);
        }
        amp[m] = hypot(re, im);
    }
    double harm = 0.0;
    for (int m = 2; m <= 5; ++m) harm += amp[m] * amp[m];
    return 100.0 * sqrt(harm) / (amp[1] + 1e-30);
}

static HsPreset lfo_preset(int shape, float rate, float amt, float drive)
{
    HsPreset p = base_preset(HS_TUBE_JUICY, drive, 4);
    p.lfo_shape = shape;
    p.lfo_rate = rate;
    p.band[0].lfo = amt;
    return p;
}

/* Windowed THD sequence of a 1 kHz -12 dBFS tone through `p`. Window k
 * covers global frames [LFO_LEAD + k*LFO_WIN, +LFO_WIN); with a 2 Hz LFO
 * its centre phase is (LFO_LEAD + 600 + 1200k) * 2 / FS cycles. */
static void lfo_windows(const HsPreset *p, double *thd, int nwin, int ch,
                        double *peak_out)
{
    int total = LFO_LEAD + nwin * LFO_WIN;
    float *buf = (float *)calloc((size_t)total * 2, sizeof(float));
    if (!buf) { perror("calloc"); exit(2); }
    make_sine(buf, total, 1000.0, -12.0);
    HsState st;
    setup(&st, p);
    hs_process(&st, buf, total);
    double peak = 0.0;
    for (int i = 0; i < 2 * total; ++i) {
        if (!isfinite(buf[i])) peak = -1.0;
        else if (fabs((double)buf[i]) > peak) peak = fabs((double)buf[i]);
    }
    for (int k = 0; k < nwin; ++k)
        thd[k] = window_thd(buf, LFO_LEAD + k * LFO_WIN, LFO_WIN, ch);
    free(buf);
    if (peak_out) *peak_out = peak;
}

static double lfo_static_thd(double drive_db)
{
    HsPreset p = lfo_preset(HS_LFO_SINE, 1.0f, 0.0f, (float)drive_db);
    double thd[1];
    lfo_windows(&p, thd, 1, 0, NULL);
    return thd[0];
}

/* Documented shape formulas (mirror of README/dsp.c), for quoting the
 * expected lfo_value at a window centre. */
static double lfo_shape_value(int shape, double cycles)
{
    double p = cycles - floor(cycles);
    switch (shape) {
    case HS_LFO_TRI:    return p < 0.5 ? -1.0 + 4.0 * p : 3.0 - 4.0 * p;
    case HS_LFO_SAW:    return 2.0 * p - 1.0;
    case HS_LFO_SQUARE: return p < 0.5 ? 1.0 : -1.0;
    default:            return sin(2.0 * M_PI * p);
    }
}

static double seq_dft_mag(const double *seq, int n, int bin)
{
    double mean = 0.0;
    for (int i = 0; i < n; ++i) mean += seq[i];
    mean /= n;
    double re = 0.0, im = 0.0;
    for (int i = 0; i < n; ++i) {
        double ph = 2.0 * M_PI * bin * i / n;
        re += (seq[i] - mean) * cos(ph);
        im += (seq[i] - mean) * sin(ph);
    }
    return hypot(re, im);
}

static int seq_arg(const double *seq, int n, int want_max)
{
    int best = 0;
    for (int i = 1; i < n; ++i)
        if (want_max ? seq[i] > seq[best] : seq[i] < seq[best]) best = i;
    return best;
}

static void print_seq(const char *label, const double *seq, int n)
{
    printf("     %s window THD %%:", label);
    for (int i = 0; i < n; ++i) {
        if (i % 20 == 0) printf("\n       ");
        printf(" %5.2f", seq[i]);
    }
    printf("\n");
}

static void test_lfo(void)
{
    double sine[LFO_NWIN], neg[LFO_NWIN], fast[LFO_NWIN], tri[LFO_NWIN],
        sqr[LFO_NWIN], saw[LFO_NWIN];

    /* --- sine, 2 Hz, amount +1: THD must oscillate at 2 Hz --- */
    {
        HsPreset p = lfo_preset(HS_LFO_SINE, 2.0f, 1.0f, 12.0f);
        lfo_windows(&p, sine, LFO_NWIN, 0, NULL);
        print_seq("sine 2 Hz lfo +1 (drive 12)", sine, LFO_NWIN);
        double hi = sine[seq_arg(sine, LFO_NWIN, 1)];
        double lo = sine[seq_arg(sine, LFO_NWIN, 0)];
        int kmax = seq_arg(sine, LFO_NWIN, 1), kmin = seq_arg(sine, LFO_NWIN, 0);
        double d1 = seq_dft_mag(sine, LFO_NWIN, 1), d2 = seq_dft_mag(sine, LFO_NWIN, 2);
        double d3 = seq_dft_mag(sine, LFO_NWIN, 3), d4 = seq_dft_mag(sine, LFO_NWIN, 4);
        double d6 = seq_dft_mag(sine, LFO_NWIN, 6);
        int dom = 1;
        for (int b = 2; b < LFO_NWIN / 2; ++b)
            if (seq_dft_mag(sine, LFO_NWIN, b) > seq_dft_mag(sine, LFO_NWIN, dom))
                dom = b;
        printf("     sine: peak/trough %.2f/%.2f%% = x%.2f, argmax %d (mod 20 = %d), "
               "argmin %d (mod 20 = %d); DFT of window sequence: "
               "bin1 %.3f bin2 %.3f bin3 %.3f bin4 %.3f bin6 %.3f, dominant bin %d (%.0f Hz)\n",
               hi, lo, hi / lo, kmax, kmax % 20, kmin, kmin % 20,
               d1, d2, d3, d4, d6, dom, dom * (double)FS / (LFO_NWIN * LFO_WIN));
        check(hi / lo > 3.0, "sine LFO: window THD peak/trough ratio > 3");
        check(dom == 2, "sine LFO: dominant DFT component of the window sequence is 2 Hz");
        check(kmax % 20 >= 2 && kmax % 20 <= 4 && kmin % 20 >= 12 && kmin % 20 <= 14,
              "sine LFO: THD peaks 1/4 cycle in and troughs 3/4 cycle in");
        /* known phase: window 3 centres on global frame 6000 = phase 0.25,
         * lfo_value = +1, effective drive 24 dB */
        double ref24 = lfo_static_thd(24.0);
        double v = lfo_shape_value(HS_LFO_SINE, 0.25);
        printf("     sine window 3 @ phase 0.25: lfo_value %+.2f, eff. drive %.0f dB, "
               "measured THD %.2f%% vs static-24dB %.2f%% (ratio %.2f)\n",
               v, 12.0 + 12.0 * v, sine[3], ref24, sine[3] / ref24);
        check(sine[3] / ref24 > 0.65 && sine[3] / ref24 < 1.5,
              "sine LFO at phase 0.25 matches static THD at +12 dB modulation");
    }

    /* --- negative amount inverts the modulation --- */
    {
        HsPreset p = lfo_preset(HS_LFO_SINE, 2.0f, -1.0f, 12.0f);
        lfo_windows(&p, neg, LFO_NWIN, 0, NULL);
        int kmax = seq_arg(neg, LFO_NWIN, 1), kmin = seq_arg(neg, LFO_NWIN, 0);
        double hi = neg[kmax], lo = neg[kmin];
        printf("     lfo -1: peak/trough %.2f/%.2f%% = x%.2f, argmax %d (mod 20 = %d), "
               "argmin %d (mod 20 = %d)\n",
               hi, lo, hi / lo, kmax, kmax % 20, kmin, kmin % 20);
        check(hi / lo > 3.0, "negative lfo: window THD still oscillates strongly");
        check(kmax % 20 >= 12 && kmax % 20 <= 14 && kmin % 20 >= 2 && kmin % 20 <= 4,
              "negative lfo: peak/trough swap half a period vs +1");
    }

    /* --- rate 4 Hz: half the period of 2 Hz --- */
    {
        HsPreset p = lfo_preset(HS_LFO_SINE, 4.0f, 1.0f, 12.0f);
        lfo_windows(&p, fast, LFO_NWIN, 0, NULL);
        int dom = 1;
        for (int b = 2; b < LFO_NWIN / 2; ++b)
            if (seq_dft_mag(fast, LFO_NWIN, b) > seq_dft_mag(fast, LFO_NWIN, dom))
                dom = b;
        printf("     sine 4 Hz: DFT dominant bin %d (%.0f Hz), bin4 %.3f vs bin2 %.3f\n",
               dom, dom * (double)FS / (LFO_NWIN * LFO_WIN),
               seq_dft_mag(fast, LFO_NWIN, 4), seq_dft_mag(fast, LFO_NWIN, 2));
        check(dom == 4, "4 Hz LFO: dominant DFT component is 4 Hz (half the 2 Hz period)");
    }

    /* --- shapes --- */
    {
        HsPreset p = lfo_preset(HS_LFO_SQUARE, 2.0f, 1.0f, 12.0f);
        lfo_windows(&p, sqr, LFO_NWIN, 0, NULL);
        print_seq("square 2 Hz lfo +1 (drive 12)", sqr, LFO_NWIN);
        double hi_min = sqr[1], hi_max = sqr[1];
        for (int k = 1; k <= 6; ++k) {
            if (sqr[k] < hi_min) hi_min = sqr[k];
            if (sqr[k] > hi_max) hi_max = sqr[k];
        }
        double lo_min = sqr[10], lo_max = sqr[10];
        for (int k = 10; k <= 16; ++k) {
            if (sqr[k] < lo_min) lo_min = sqr[k];
            if (sqr[k] > lo_max) lo_max = sqr[k];
        }
        double d2 = seq_dft_mag(sqr, LFO_NWIN, 2), d6 = seq_dft_mag(sqr, LFO_NWIN, 6);
        printf("     square: high plateau (win 1-6) %.2f..%.2f%%, low plateau "
               "(win 10-16) %.2f..%.2f%%, transition win 8 %.2f%%; "
               "DFT bin6/bin2 %.3f\n",
               hi_min, hi_max, lo_min, lo_max, sqr[8], d6 / d2);
        check(hi_min > 2.0 * lo_max, "square LFO: two flat plateaus, high >> low");
        check(sqr[8] > lo_max && sqr[8] < hi_min,
              "square LFO: the window straddling the step sits between the plateaus");
        /* known phases: win 3 centre phase 0.25 -> +1 (eff. 24 dB),
         * win 13 centre phase 0.75 -> -1 (eff. 0 dB) */
        double ref24 = lfo_static_thd(24.0), ref0 = lfo_static_thd(0.0);
        printf("     square win 3 @ phase 0.25 (value %+.0f, eff. 24 dB): %.2f%% vs "
               "static %.2f%%; win 13 @ phase 0.75 (value %+.0f, eff. 0 dB): %.2f%% "
               "vs static %.2f%%\n",
               lfo_shape_value(HS_LFO_SQUARE, 0.25), sqr[3], ref24,
               lfo_shape_value(HS_LFO_SQUARE, 0.75), sqr[13], ref0);
        check(sqr[3] / ref24 > 0.65 && sqr[3] / ref24 < 1.5 &&
              sqr[13] / ref0 > 0.65 && sqr[13] / ref0 < 1.5,
              "square LFO plateaus match static THD at eff. drives 24/0 dB");
    }
    {
        HsPreset p = lfo_preset(HS_LFO_TRI, 2.0f, 1.0f, 12.0f);
        lfo_windows(&p, tri, LFO_NWIN, 0, NULL);
        print_seq("tri 2 Hz lfo +1 (drive 12)", tri, LFO_NWIN);
        int kmax = seq_arg(tri, LFO_NWIN, 1);
        double ref24 = lfo_static_thd(24.0);
        printf("     tri: argmax %d (mod 20 = %d), win 3 (phase 0.25, value %+.2f) "
               "%.2f%% vs sine win 3 %.2f%%; win 8 @ phase 0.5 (value %+.0f, "
               "eff. 24 dB) %.2f%% vs static %.2f%% (ratio %.2f)\n",
               kmax, kmax % 20, lfo_shape_value(HS_LFO_TRI, 0.25), tri[3],
               sine[3], lfo_shape_value(HS_LFO_TRI, 0.5), tri[8], ref24,
               tri[8] / ref24);
        check(kmax % 20 >= 7 && kmax % 20 <= 9,
              "tri LFO: THD peaks at phase 0.5 (half a period after the sine peak)");
        check(tri[3] < 0.66 * sine[3],
              "tri LFO differs from sine at phase 0.25 (tri value 0, sine +1)");
        check(tri[8] / ref24 > 0.65 && tri[8] / ref24 < 1.5,
              "tri LFO at phase 0.5 matches static THD at eff. drive 24 dB");
    }
    {
        HsPreset p = lfo_preset(HS_LFO_SAW, 2.0f, 1.0f, 12.0f);
        lfo_windows(&p, saw, LFO_NWIN, 0, NULL);
        print_seq("saw 2 Hz lfo +1 (drive 12)", saw, LFO_NWIN);
        double ref12 = lfo_static_thd(12.0);
        printf("     saw: win 0 %.2f%%, win 8 @ phase 0.5 (value %+.2f, eff. 12 dB) "
               "%.2f%% vs static %.2f%% (ratio %.2f), win 17 %.2f%%, win 18 %.2f%%, "
               "win 19 %.2f%%\n",
               saw[0], lfo_shape_value(HS_LFO_SAW, 0.5), saw[8], ref12,
               saw[8] / ref12, saw[17], saw[18], saw[19]);
        check(saw[17] > saw[9] && saw[9] > saw[0] && saw[17] > 2.0 * saw[0],
              "saw LFO: THD climbs across the cycle (asymmetric ramp)");
        check(saw[17] > saw[18] && saw[18] > saw[19] && saw[17] > 3.0 * saw[19],
              "saw LFO: THD falls off a cliff at the wrap");
        check(saw[8] / ref12 > 0.6 && saw[8] / ref12 < 1.6,
              "saw LFO at phase 0.5 matches static THD at eff. drive 12 dB");
    }

    /* --- chunk-size invariance --- */
    {
        enum { N = 48000 };
        static float ref[2 * N], got[2 * N];
        HsPreset p = lfo_preset(HS_LFO_SINE, 2.0f, 1.0f, 12.0f);
        make_sine(ref, N, 1000.0, -12.0);
        memcpy(got, ref, sizeof(ref));
        HsState st;
        setup(&st, &p);
        hs_process(&st, got, N);
        memcpy(ref, got, sizeof(ref)); /* ref now holds the one-call render */
        /* (regenerate the input below for each chunking run) */
        double d64 = 0.0, d37 = 0.0;
        {
            float *input = (float *)malloc(sizeof(float) * 2 * N);
            make_sine(input, N, 1000.0, -12.0);
            memcpy(got, input, sizeof(float) * 2 * N);
            setup(&st, &p);
            for (int pos = 0; pos < N; pos += 64)
                hs_process(&st, got + 2 * pos, 64);
            d64 = max_diff(ref, got, 2 * N);
            memcpy(got, input, sizeof(float) * 2 * N);
            setup(&st, &p);
            for (int pos = 0; pos < N; ) {
                int n = N - pos < 37 ? N - pos : 37;
                hs_process(&st, got + 2 * pos, n);
                pos += n;
            }
            d37 = max_diff(ref, got, 2 * N);
            free(input);
        }
        printf("     chunk invariance (sine 2 Hz): 64-frame chunks vs one call "
               "max diff %.3g; 37-frame chunks vs one call %.3g\n", d64, d37);
        check(d64 < 1e-6, "LFO chunk invariance: 64-frame chunks == one call");
        check(d37 < 1e-4, "LFO chunk invariance: 37-frame chunks == one call (tiny tolerance)");
        /* square steps land inside blocks: the grid interpolation must
         * still be chunking-independent */
        {
            float *input = (float *)malloc(sizeof(float) * 2 * N);
            make_sine(input, N, 1000.0, -12.0);
            HsPreset sq = lfo_preset(HS_LFO_SQUARE, 2.0f, 1.0f, 12.0f);
            memcpy(got, input, sizeof(float) * 2 * N);
            setup(&st, &sq);
            hs_process(&st, got, N);
            memcpy(ref, got, sizeof(float) * 2 * N);
            memcpy(got, input, sizeof(float) * 2 * N);
            setup(&st, &sq);
            for (int pos = 0; pos < N; ) {
                int n = N - pos < 37 ? N - pos : 37;
                hs_process(&st, got + 2 * pos, n);
                pos += n;
            }
            double dq = max_diff(ref, got, 2 * N);
            printf("     chunk invariance (square 2 Hz): 37-frame chunks vs one "
                   "call max diff %.3g\n", dq);
            check(dq < 1e-4, "LFO chunk invariance holds for square steps too");
            free(input);
        }
    }

    /* --- explicit lfo 0 == amount off, whatever rate/shape --- */
    {
        enum { N = 8192 };
        static float a[2 * N], b[2 * N];
        make_sine(a, N, 1000.0, -12.0);
        memcpy(b, a, sizeof(a));
        HsPreset p = lfo_preset(HS_LFO_SQUARE, 7.3f, 0.0f, 12.0f);
        HsState st;
        setup(&st, &p);
        hs_process(&st, a, N);
        HsPreset q = lfo_preset(HS_LFO_SINE, 1.0f, 0.0f, 12.0f);
        setup(&st, &q);
        hs_process(&st, b, N);
        double d = max_diff(a, b, 2 * N);
        printf("     lfo explicit 0 (square 7.3 Hz) vs 0 (sine 1 Hz): max diff %.3g\n", d);
        check(d == 0.0, "lfo amount 0 is bit-identical regardless of rate/shape");
    }

    /* --- both stereo channels modulated (asymmetric levels) --- */
    {
        int total = LFO_LEAD + LFO_NWIN * LFO_WIN;
        float *buf = (float *)calloc((size_t)total * 2, sizeof(float));
        if (!buf) { perror("calloc"); exit(2); }
        double al = pow(10.0, -12.0 / 20.0), ar = pow(10.0, -24.0 / 20.0);
        for (int i = 0; i < total; ++i) {
            double v = sin(2.0 * M_PI * 1000.0 * i / FS);
            buf[2 * i] = (float)(al * v);
            buf[2 * i + 1] = (float)(ar * v);
        }
        HsPreset p = lfo_preset(HS_LFO_SINE, 2.0f, 1.0f, 12.0f);
        HsState st;
        setup(&st, &p);
        hs_process(&st, buf, total);
        double thd_r[LFO_NWIN];
        int bad = 0;
        for (int i = 0; i < 2 * total; ++i)
            if (!isfinite(buf[i])) bad++;
        for (int k = 0; k < LFO_NWIN; ++k)
            thd_r[k] = window_thd(buf, LFO_LEAD + k * LFO_WIN, LFO_WIN, 1);
        double hi = thd_r[seq_arg(thd_r, LFO_NWIN, 1)];
        double lo = thd_r[seq_arg(thd_r, LFO_NWIN, 0)];
        printf("     stereo asym (R at -24 dBFS): R peak/trough %.2f/%.2f%% = x%.2f, "
               "non-finite %d\n", hi, lo, hi / lo, bad);
        free(buf);
        check(bad == 0 && hi / lo > 2.0,
              "LFO modulates both stereo channels (quiet R still oscillates)");
    }

    /* --- slopes + mid/side with the LFO running; extreme drive stays sane --- */
    {
        static const int slopes[3] = { 12, 24, 48 };
        int bad = 0;
        double worst = 0.0;
        for (int si = 0; si < 3; ++si) {
            for (int ms_mode = 0; ms_mode < 2; ++ms_mode) {
                HsPreset p = lfo_preset(HS_LFO_TRI, 3.0f, 0.8f, 18.0f);
                p.bands = 4;
                p.slope = slopes[si];
                p.stereo = ms_mode ? HS_STEREO_MS : HS_STEREO_LR;
                p.cross_hz[0] = 200; p.cross_hz[1] = 1500; p.cross_hz[2] = 6000;
                for (int b = 0; b < 4; ++b) p.band[b] = p.band[0];
                HsState st;
                setup(&st, &p);
                float buf[2 * 8192];
                srand(4242 + si * 7 + ms_mode);
                for (int i = 0; i < 8192; ++i) {
                    float v = ((float)rand() / RAND_MAX * 2.0f - 1.0f) * 0.5f;
                    buf[2 * i] = v;
                    buf[2 * i + 1] = 0.7f * v;
                }
                hs_process(&st, buf, 8192);
                for (int i = 0; i < 2 * 8192; ++i) {
                    if (!isfinite(buf[i])) bad++;
                    if (fabs((double)buf[i]) > worst) worst = fabs((double)buf[i]);
                }
            }
        }
        printf("     LFO on all slopes x lr/ms (4-band tri): peak %.2f\n", worst);
        check(bad == 0 && worst < 20.0, "LFO runs finite on every slope and in ms mode");
    }
    {
        double peak = 0.0;
        int bad = 0;
        for (int sgn = 0; sgn < 2; ++sgn) {
            HsPreset p = lfo_preset(HS_LFO_SINE, 2.0f, sgn ? -1.0f : 1.0f, 36.0f);
            float *buf = (float *)calloc((size_t)FS * 2, sizeof(float));
            if (!buf) { perror("calloc"); exit(2); }
            make_sine(buf, FS, 1000.0, -12.0);
            HsState st;
            setup(&st, &p);
            hs_process(&st, buf, FS);
            for (int i = 0; i < 2 * FS; ++i) {
                if (!isfinite(buf[i])) bad++;
                if (fabs((double)buf[i]) > peak) peak = fabs((double)buf[i]);
            }
            free(buf);
        }
        printf("     drive 36 + lfo +/-1 (eff. clamped 24..36 dB): peak %.2f\n", peak);
        check(bad == 0 && peak < 10.0 && peak > 0.0,
              "modulated drive at the 36 dB ceiling stays finite and bounded");
    }

    /* --- phase: preserved by rt/topology, restarted by direct hs_apply --- */
    {
        HsPreset p = lfo_preset(HS_LFO_SINE, 2.0f, 1.0f, 12.0f);
        HsState st;
        setup(&st, &p);
        float buf[2 * 5120];
        make_sine(buf, 5120, 1000.0, -12.0);
        hs_process(&st, buf, 5120);
        unsigned long long pos0 = st.lfo_pos;
        double ph0 = st.lfo_phase;
        HsPreset q = p;
        q.slope = 48; /* topology switch through the rt path */
        hs_apply_rt(&st, &q);
        hs_process(&st, buf, 512);
        double expect = ph0 + 512.0 * 2.0 / FS;
        expect -= floor(expect);
        printf("     rt topology switch: lfo_pos %llu -> %llu, phase %.6f -> %.6f "
               "(expected %.6f)\n",
               pos0, st.lfo_pos, ph0, st.lfo_phase, expect);
        check(pos0 == 5120 && st.lfo_pos == pos0 + 512 &&
              fabs(st.lfo_phase - expect) < 1e-9,
              "LFO phase is not reset by an rt topology switch");
        hs_apply(&st, &p);
        check(st.lfo_pos == 0 && st.lfo_phase == 0.0,
              "direct hs_apply restarts the LFO phase at 0");
    }

    /* --- clamps --- */
    {
        HsPreset c;
        hs_preset_default(&c);
        c.lfo_rate = 100.0f; c.lfo_shape = 99; c.band[0].lfo = 5.0f;
        hs_preset_clamp(&c);
        check(c.lfo_rate == 20.0f && c.lfo_shape == HS_LFO_SINE && c.band[0].lfo == 1.0f,
              "lfo_rate/lfo_shape/lfo clamp high (20 Hz, sine, +1)");
        c.lfo_rate = 0.0f; c.lfo_shape = -2; c.band[0].lfo = -5.0f;
        hs_preset_clamp(&c);
        check(c.lfo_rate == 0.05f && c.lfo_shape == HS_LFO_SINE && c.band[0].lfo == -1.0f,
              "lfo_rate/lfo_shape/lfo clamp low (0.05 Hz, sine, -1)");
    }
}

struct collect { char buf[8192]; };
static void collect_line(const char *line, void *ud)
{
    struct collect *c = (struct collect *)ud;
    strncat(c->buf, line, sizeof(c->buf) - strlen(c->buf) - 2);
    strcat(c->buf, "\n");
}

/* ---- envelope follower -> drive ------------------------------------------ */

static HsPreset ef_preset(float amt, float drive, float att_ms, float rel_ms)
{
    HsPreset p = base_preset(HS_TUBE_JUICY, drive, 4);
    p.ef_attack_ms = att_ms;
    p.ef_release_ms = rel_ms;
    p.band[0].ef = amt;
    return p;
}

/* ef_value mapping exactly as documented in hs_ef_value (test mirror). */
static double ef_value_of(double env)
{
    double e = env > 1e-9 ? env : 1e-9;
    double v = (20.0 * log10(e) + 60.0) / 60.0;
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

/* Steady-state THD (%) of a 1 kHz tone at amp_db in the last 25 ms window
 * of a 1 s render; also reports the band-0 left envelope at the end. */
static double ef_steady_thd(const HsPreset *p, double amp_db, double *env_out)
{
    float *buf = (float *)calloc((size_t)FS * 2, sizeof(float));
    if (!buf) { perror("calloc"); exit(2); }
    make_sine(buf, FS, 1000.0, amp_db);
    HsState st;
    setup(&st, p);
    hs_process(&st, buf, FS);
    if (env_out) *env_out = st.bch[0][0].ef_env;
    double thd = window_thd(buf, FS - LFO_WIN, LFO_WIN, 0);
    free(buf);
    return thd;
}

static void test_ef(void)
{
    const double amp_m6 = pow(10.0, -6.0 / 20.0);
    const double amp_m24 = pow(10.0, -24.0 / 20.0);

    /* --- steady state: -12 dBFS, ef 1 -> ef_value 0.8 -> base+9.6 dB ---
     * matches a static preset at that effective drive. */
    {
        double env = 0.0;
        HsPreset p = ef_preset(1.0f, 6.0f, 10.0f, 150.0f);
        double thd_ef = ef_steady_thd(&p, -12.0, &env);
        HsPreset q = ef_preset(0.0f, 15.6f, 10.0f, 150.0f);
        double thd_st = ef_steady_thd(&q, -12.0, NULL);
        double v = ef_value_of(env);
        printf("     steady -12 dBFS ef1 (base 6): env %.4f (%.2f dBFS), "
               "ef_value %.3f (theory 0.800), eff drive %.2f dB; "
               "THD ef %.2f%% vs static 15.6 dB %.2f%% (ratio %.2f)\n",
               env, 20.0 * log10(env + 1e-30), v, 6.0 + 12.0 * v,
               thd_ef, thd_st, thd_ef / thd_st);
        check(thd_ef / thd_st > 0.7 && thd_ef / thd_st < 1.4,
              "EF steady state at -12 dBFS matches static drive base+0.8*12 dB");
    }

    /* --- level dependence: -6 -> 0.9 (+10.8 dB), -24 -> 0.6 (+7.2 dB) --- */
    {
        double env6 = 0.0, env24 = 0.0;
        HsPreset p = ef_preset(1.0f, 6.0f, 10.0f, 150.0f);
        double t6 = ef_steady_thd(&p, -6.0, &env6);
        double t24 = ef_steady_thd(&p, -24.0, &env24);
        HsPreset q6 = ef_preset(0.0f, 16.8f, 10.0f, 150.0f);
        HsPreset q24 = ef_preset(0.0f, 13.2f, 10.0f, 150.0f);
        double s6 = ef_steady_thd(&q6, -6.0, NULL);
        double s24 = ef_steady_thd(&q24, -24.0, NULL);
        printf("     level dep ef1 base6: -6 dBFS env %.3f ef_value %.3f "
               "(theory 0.900) THD %.2f%% vs static16.8 %.2f%% (x%.2f); "
               "-24 dBFS env %.3f ef_value %.3f (theory 0.600) THD %.2f%% "
               "vs static13.2 %.2f%% (x%.2f)\n",
               env6, ef_value_of(env6), t6, s6, t6 / s6,
               env24, ef_value_of(env24), t24, s24, t24 / s24);
        check(t6 > t24, "level dependence: THD at -6 dBFS exceeds -24 dBFS (ef +1)");
        check(t6 / s6 > 0.7 && t6 / s6 < 1.4 && t24 / s24 > 0.6 && t24 / s24 < 1.5,
              "level dependence: each level matches its static effective drive");
    }

    /* --- negative ef inverts: quiet gets the higher effective drive ---
     * base 18: -24 dBFS -> 18-7.2 = 10.8 dB; -6 dBFS -> 18-10.8 = 7.2 dB. */
    {
        double env6 = 0.0, env24 = 0.0;
        HsPreset p = ef_preset(-1.0f, 18.0f, 10.0f, 150.0f);
        double t6 = ef_steady_thd(&p, -6.0, &env6);
        double t24 = ef_steady_thd(&p, -24.0, &env24);
        HsPreset q6 = ef_preset(0.0f, 7.2f, 10.0f, 150.0f);
        HsPreset q24 = ef_preset(0.0f, 10.8f, 10.0f, 150.0f);
        double s6 = ef_steady_thd(&q6, -6.0, NULL);
        double s24 = ef_steady_thd(&q24, -24.0, NULL);
        printf("     negative ef-1 base18: -6 dBFS eff %.1f dB (env %.3f) "
               "THD %.2f%% vs static7.2 %.2f%% (x%.2f); -24 dBFS eff %.1f dB "
               "(env %.3f) THD %.2f%% vs static10.8 %.2f%% (x%.2f)\n",
               18.0 - 12.0 * ef_value_of(env6), env6, t6, s6, t6 / s6,
               18.0 - 12.0 * ef_value_of(env24), env24, t24, s24, t24 / s24);
        check(t6 / s6 > 0.6 && t6 / s6 < 1.5 && t24 / s24 > 0.6 && t24 / s24 < 1.5,
              "negative ef: each level matches its (inverted) static effective drive");
        check(18.0 - 12.0 * ef_value_of(env24) > 18.0 - 12.0 * ef_value_of(env6),
              "negative ef: quiet tone keeps the higher effective drive");
    }

    /* --- step response, attack ---
     * Silence, then a -6 dBFS burst. The linear envelope reaches 63% of
     * the step at t = attack_ms (one-pole); the log-mapped ef_value and
     * the window THD rise faster (the -60..0 dB window compresses the
     * early rise). Both times are quoted. */
    {
        static const float atts[2] = { 40.0f, 10.0f };
        double t63_att[2];
        for (int run = 0; run < 2; ++run) {
            const int lead = 4800, tone = 28800, total = lead + tone;
            const int hop = 48; /* 1 ms */
            float *buf = (float *)calloc((size_t)total * 2, sizeof(float));
            if (!buf) { perror("calloc"); exit(2); }
            for (int i = lead; i < total; ++i) {
                float v = (float)(amp_m6 * sin(2.0 * M_PI * 1000.0 * (i - lead) / FS));
                buf[2 * i] = v; buf[2 * i + 1] = v;
            }
            HsPreset p = ef_preset(1.0f, 6.0f, atts[run], 150.0f);
            HsState st;
            setup(&st, &p);
            int nhop = total / hop;
            double *envtr = (double *)malloc(sizeof(double) * nhop);
            if (!envtr) { perror("malloc"); exit(2); }
            for (int h = 0; h < nhop; ++h) {
                hs_process(&st, buf + (size_t)h * hop * 2, hop);
                envtr[h] = st.bch[0][0].ef_env;
            }
            int h0 = lead / hop;
            double lvl63 = amp_m6 * (1.0 - exp(-1.0));
            /* search only the tone segment of the trace */
            double t63 = -1.0;
            for (int i = h0 + 1; i < nhop; ++i) {
                if (envtr[i - 1] < lvl63 && envtr[i] >= lvl63) {
                    double f = (lvl63 - envtr[i - 1]) / (envtr[i] - envtr[i - 1] + 1e-30);
                    t63 = (i - 1 - h0 + f) * (1000.0 * hop / FS);
                    break;
                }
            }
            /* 63% of the settled envelope: a peak follower driven by a
             * sine settles below the sine peak (it only attacks near the
             * peaks), so the settled value is the honest step size. */
            double env_settled = envtr[nhop - 1];
            double lvl63s = env_settled * (1.0 - exp(-1.0));
            double t63s = -1.0;
            for (int i = h0 + 1; i < nhop; ++i) {
                if (envtr[i - 1] < lvl63s && envtr[i] >= lvl63s) {
                    double f = (lvl63s - envtr[i - 1]) / (envtr[i] - envtr[i - 1] + 1e-30);
                    t63s = (i - 1 - h0 + f) * (1000.0 * hop / FS);
                    break;
                }
            }
            t63_att[run] = t63s;
            /* ef_value 63% time (of the settled 0.9) for comparison */
            double *vtr = (double *)malloc(sizeof(double) * nhop);
            if (!vtr) { perror("malloc"); exit(2); }
            for (int h = 0; h < nhop; ++h) vtr[h] = ef_value_of(envtr[h]);
            double t63v = -1.0;
            for (int i = h0 + 1; i < nhop; ++i) {
                if (vtr[i - 1] < 0.63 * 0.9 && vtr[i] >= 0.63 * 0.9) {
                    double f = (0.63 * 0.9 - vtr[i - 1]) / (vtr[i] - vtr[i - 1] + 1e-30);
                    t63v = (i - 1 - h0 + f) * (1000.0 * hop / FS);
                    break;
                }
            }
            printf("     attack %4.0f ms: env 63%% of settled at %.1f ms "
                   "(63%% of peak %.1f ms); ef_value 63%% (of settled 0.9) "
                   "at %.1f ms; settled env %.3f ef_value %.3f\n",
                   (double)atts[run], t63s, t63, t63v, envtr[nhop - 1], vtr[nhop - 1]);
            if (run == 0) {
                printf("     attack THD curve every 20 ms (drive 6, ef 1, "
                       "-6 dBFS burst): env/ef_value/eff_dB/THD%%");
                for (int k = 0; k < 20; ++k) {
                    int s = lead + k * 960;
                    int h = (s + 960) / hop - 1;
                    double ev = envtr[h];
                    printf("\n       +%3d ms env %.3f efv %.3f eff %5.2f dB THD %6.2f",
                           k * 20, ev, ef_value_of(ev), 6.0 + 12.0 * ef_value_of(ev),
                           window_thd(buf, s, 960, 0));
                }
                printf("\n");
            }
            free(vtr);
            free(envtr);
            free(buf);
        }
        printf("     attack scaling: t63(40 ms) %.1f ms vs t63(10 ms) %.1f ms = x%.2f\n",
               t63_att[0], t63_att[1], t63_att[1] > 0 ? t63_att[0] / t63_att[1] : 0.0);
        check(t63_att[0] > 25.0 && t63_att[0] < 60.0,
              "attack 40 ms: envelope 63% time tracks ef_attack_ms");
        check(t63_att[1] > 5.0 && t63_att[1] < 20.0 &&
              t63_att[0] / t63_att[1] > 2.5 && t63_att[0] / t63_att[1] < 6.0,
              "attack 10 vs 40 ms: 63% times scale with ef_attack_ms");
    }

    /* --- step response, release ---
     * Loud -6 dBFS settles the envelope, then a -24 dBFS probe: the
     * envelope falls to 37% of the step at t = release_ms (150 ms). */
    {
        const int loud = 19200, quiet = FS, total = loud + quiet;
        const int hop = 240; /* 5 ms */
        float *buf = (float *)calloc((size_t)total * 2, sizeof(float));
        if (!buf) { perror("calloc"); exit(2); }
        for (int i = 0; i < total; ++i) {
            double a = i < loud ? amp_m6 : amp_m24;
            float v = (float)(a * sin(2.0 * M_PI * 1000.0 * i / FS));
            buf[2 * i] = v; buf[2 * i + 1] = v;
        }
        HsPreset p = ef_preset(1.0f, 6.0f, 10.0f, 150.0f);
        HsState st;
        setup(&st, &p);
        int nhop = total / hop;
        double *frac = (double *)malloc(sizeof(double) * nhop);
        if (!frac) { perror("malloc"); exit(2); }
        double *envtr = (double *)malloc(sizeof(double) * nhop);
        if (!envtr) { perror("malloc"); exit(2); }
        for (int h = 0; h < nhop; ++h) {
            hs_process(&st, buf + (size_t)h * hop * 2, hop);
            double env = st.bch[0][0].ef_env;
            envtr[h] = env;
            frac[h] = (env - amp_m24) / (amp_m6 - amp_m24);
        }
        int h0 = loud / hop;
        double t63 = -1.0;
        for (int i = h0 + 1; i < nhop; ++i) {
            if (frac[i - 1] > exp(-1.0) && frac[i] <= exp(-1.0)) {
                double f = (exp(-1.0) - frac[i - 1]) / (frac[i] - frac[i - 1] + 1e-30);
                t63 = (i - 1 - h0 + f) * (1000.0 * hop / FS);
                break;
            }
        }
        /* same fall normalised to the settled envelopes either side */
        double e_loud = envtr[h0 - 1], e_quiet = envtr[nhop - 1];
        double t63s = -1.0;
        for (int i = h0 + 1; i < nhop; ++i) {
            double f1 = (envtr[i - 1] - e_quiet) / (e_loud - e_quiet);
            double f2 = (envtr[i] - e_quiet) / (e_loud - e_quiet);
            if (f1 > exp(-1.0) && f2 <= exp(-1.0)) {
                double f = (exp(-1.0) - f1) / (f2 - f1 + 1e-30);
                t63s = (i - 1 - h0 + f) * (1000.0 * hop / FS);
                break;
            }
        }
        printf("     release 150 ms: envelope falls to 37%% of the step at "
               "%.1f ms (%.1f ms settled-normalised; settled env %.3f -> %.3f) "
               "(loud->quiet -6 -> -24 dBFS)\n", t63, t63s, e_loud, e_quiet);
        printf("     release THD curve every 20 ms after the drop:");
        for (int k = 0; k < 12; ++k) {
            int s = loud + k * 960;
            printf("\n       +%3d ms THD %6.2f", k * 20, window_thd(buf, s, 960, 0));
        }
        printf("\n       settled (+480 ms) THD %6.2f\n",
               window_thd(buf, loud + 23040, 960, 0));
        check(t63 > 100.0 && t63 < 210.0,
              "release 150 ms: envelope 63%-fall time tracks ef_release_ms");
        free(frac);
        free(buf);
    }

    /* --- ef 0 identity: explicit 0 with odd times == defaults --- */
    {
        enum { N = 16384 };
        static float a[2 * N], b[2 * N];
        make_sine(a, N, 1000.0, -12.0);
        memcpy(b, a, sizeof(a));
        HsPreset p = ef_preset(0.0f, 12.0f, 77.0f, 999.0f);
        HsState st;
        setup(&st, &p);
        hs_process(&st, a, N);
        HsPreset q = ef_preset(0.0f, 12.0f, 10.0f, 150.0f);
        setup(&st, &q);
        hs_process(&st, b, N);
        double d = max_diff(a, b, 2 * N);
        printf("     ef explicit 0 (att 77/rel 999) vs defaults: max diff %.3g\n", d);
        check(d == 0.0, "ef 0 with any attack/release is bit-identical to no EF");
    }

    /* --- LFO + EF sum and clamp --- */
    {
        HsPreset p = ef_preset(1.0f, 24.0f, 10.0f, 150.0f);
        p.lfo_shape = HS_LFO_SINE;
        p.lfo_rate = 2.0f;
        p.band[0].lfo = 1.0f;
        float *buf = (float *)calloc((size_t)FS * 2, sizeof(float));
        if (!buf) { perror("calloc"); exit(2); }
        make_sine(buf, FS, 1000.0, -6.0);
        HsState st;
        setup(&st, &p);
        hs_process(&st, buf, FS);
        int bad = 0;
        double peak = 0.0;
        for (int i = 0; i < 2 * FS; ++i) {
            if (!isfinite(buf[i])) bad++;
            if (fabs((double)buf[i]) > peak) peak = fabs((double)buf[i]);
        }
        printf("     LFO+EF drive24 lfo1 ef1 @-6 dBFS (eff clamped <=36): "
               "peak %.2f, non-finite %d\n", peak, bad);
        check(bad == 0 && peak > 0.0 && peak < 10.0,
              "LFO+EF summed drive stays clamped and finite");
        free(buf);
    }

    /* --- chunk-size invariance (EF + LFO combined path) --- */
    {
        enum { N = 48000 };
        static float ref[2 * N], got[2 * N], input[2 * N];
        HsPreset p = ef_preset(1.0f, 6.0f, 25.0f, 180.0f);
        p.lfo_shape = HS_LFO_SINE;
        p.lfo_rate = 2.0f;
        p.band[0].lfo = 0.5f;
        make_sine(input, N, 1000.0, -12.0);
        HsState st;
        memcpy(ref, input, sizeof(ref));
        setup(&st, &p);
        hs_process(&st, ref, N);
        double d64, d37;
        memcpy(got, input, sizeof(got));
        setup(&st, &p);
        for (int pos = 0; pos < N; pos += 64)
            hs_process(&st, got + 2 * pos, 64);
        d64 = max_diff(ref, got, 2 * N);
        memcpy(got, input, sizeof(got));
        setup(&st, &p);
        for (int pos = 0; pos < N; ) {
            int n = N - pos < 37 ? N - pos : 37;
            hs_process(&st, got + 2 * pos, n);
            pos += n;
        }
        d37 = max_diff(ref, got, 2 * N);
        printf("     EF chunk invariance: 64-frame vs one call %.3g; "
               "37-frame vs one call %.3g\n", d64, d37);
        check(d64 == 0.0, "EF chunk invariance: 64-frame chunks == one call (exact)");
        check(d37 == 0.0, "EF chunk invariance: 37-frame chunks == one call (exact)");
    }

    /* --- slopes x stereo x linear-phase with EF running --- */
    {
        static const int slopes[3] = { 12, 24, 48 };
        int bad = 0;
        double worst = 0.0;
        for (int si = 0; si < 3; ++si)
            for (int ms_mode = 0; ms_mode < 2; ++ms_mode)
                for (int lin = 0; lin < 2; ++lin) {
                    HsPreset p = ef_preset(0.9f, 12.0f, 15.0f, 200.0f);
                    p.slope = slopes[si];
                    p.stereo = ms_mode ? HS_STEREO_MS : HS_STEREO_LR;
                    p.linear_phase = lin;
                    p.bands = 4;
                    p.cross_hz[0] = 200; p.cross_hz[1] = 1500; p.cross_hz[2] = 6000;
                    for (int b = 0; b < 4; ++b) p.band[b] = p.band[0];
                    HsState st;
                    setup(&st, &p);
                    float buf[2 * 8192];
                    srand(777 + si * 13 + ms_mode * 3 + lin);
                    for (int i = 0; i < 8192; ++i) {
                        float v = ((float)rand() / RAND_MAX * 2.0f - 1.0f) * 0.5f;
                        buf[2 * i] = v;
                        buf[2 * i + 1] = 0.7f * v;
                    }
                    hs_process(&st, buf, 8192);
                    for (int i = 0; i < 2 * 8192; ++i) {
                        if (!isfinite(buf[i])) bad++;
                        if (fabs((double)buf[i]) > worst) worst = fabs((double)buf[i]);
                    }
                }
        printf("     EF on all slopes x lr/ms x lin/min (4-band): peak %.2f\n", worst);
        check(bad == 0 && worst < 20.0,
              "EF runs finite on every slope, in ms mode and linear-phase");
    }

    /* --- clamps --- */
    {
        HsPreset c;
        hs_preset_default(&c);
        c.ef_attack_ms = 999.0f; c.ef_release_ms = 99999.0f; c.band[0].ef = 5.0f;
        hs_preset_clamp(&c);
        check(c.ef_attack_ms == 100.0f && c.ef_release_ms == 2000.0f && c.band[0].ef == 1.0f,
              "ef_attack/ef_release/ef clamp high (100 ms, 2000 ms, +1)");
        c.ef_attack_ms = 0.0f; c.ef_release_ms = 0.0f; c.band[0].ef = -5.0f;
        hs_preset_clamp(&c);
        check(c.ef_attack_ms == 0.5f && c.ef_release_ms == 1.0f && c.band[0].ef == -1.0f,
              "ef_attack/ef_release/ef clamp low (0.5 ms, 1 ms, -1)");
        HsPreset d;
        hs_preset_default(&d);
        check(d.ef_attack_ms == 10.0f && d.ef_release_ms == 150.0f && d.band[0].ef == 0.0f,
              "EF defaults are attack 10 ms, release 150 ms, amount 0");
    }
}

/* ---- modulation matrix: LFO/EF -> drive/mix -------------------------------- */

static HsPreset matrix_preset(float drive, float base_mix)
{
    HsPreset p = base_preset(HS_TUBE_JUICY, drive, 4);
    p.lfo_shape = HS_LFO_SINE;
    p.lfo_rate = 2.0f;
    p.band[0].mix = base_mix;
    return p;
}

static void test_mod_matrix(void)
{
    const double amp_m6 = pow(10.0, -6.0 / 20.0);
    const double amp_m24 = pow(10.0, -24.0 / 20.0);
    double seq[LFO_NWIN], seq2[LFO_NWIN];
    double static_mix1 = 0.0, static_mix0 = 0.0;

    /* --- zeros identity: explicit 0 amounts with odd rate/shape/times
     * are bit-identical to the defaults (no mix path runs) --- */
    {
        enum { N = 16384 };
        static float a[2 * N], b[2 * N];
        make_sine(a, N, 1000.0, -12.0);
        memcpy(b, a, sizeof(a));
        HsPreset p = matrix_preset(12.0f, 0.5f);
        p.lfo_shape = HS_LFO_SQUARE; p.lfo_rate = 7.3f;
        p.ef_attack_ms = 77.0f; p.ef_release_ms = 999.0f;
        p.band[0].lfo = 0.0f; p.band[0].ef = 0.0f;
        p.band[0].lfo_mix = 0.0f; p.band[0].ef_mix = 0.0f;
        HsState st;
        setup(&st, &p);
        hs_process(&st, a, N);
        HsPreset q = matrix_preset(12.0f, 0.5f);
        q.lfo_shape = HS_LFO_SINE; q.lfo_rate = 1.0f;
        setup(&st, &q);
        hs_process(&st, b, N);
        double d = max_diff(a, b, 2 * N);
        printf("     mix-mod explicit zeros (square 7.3 Hz, ef 77/999) vs defaults: max diff %.3g\n", d);
        check(d == 0.0, "lfo_mix/ef_mix 0 is bit-identical regardless of rate/shape/ef times");
    }

    /* --- LFO -> mix, base 0: only the positive half-cycle wets --- */
    {
        HsPreset p = matrix_preset(12.0f, 0.0f);
        p.band[0].lfo_mix = 1.0f;
        lfo_windows(&p, seq, LFO_NWIN, 0, NULL);
        print_seq("sine 2 Hz lfo_mix +1 base mix 0 (drive 12)", seq, LFO_NWIN);
        HsPreset s1 = matrix_preset(12.0f, 1.0f);
        lfo_windows(&s1, &static_mix1, 1, 0, NULL);
        HsPreset s0 = matrix_preset(12.0f, 0.0f);
        lfo_windows(&s0, &static_mix0, 1, 0, NULL);
        int kmax = seq_arg(seq, LFO_NWIN, 1), kmin = seq_arg(seq, LFO_NWIN, 0);
        int dom = 1;
        for (int b2 = 2; b2 < LFO_NWIN / 2; ++b2)
            if (seq_dft_mag(seq, LFO_NWIN, b2) > seq_dft_mag(seq, LFO_NWIN, dom))
                dom = b2;
        printf("     base0 lfo_mix+1: peak %.2f%% (win %d, mod20 %d) trough %.2f%% "
               "(win %d, mod20 %d); win3 @phase.25(v=%+.2f,mix=1) %.2f%% vs static mix1 %.2f%% "
               "(x%.2f), static mix0 %.3f%%; DFT bin1 %.3f bin2 %.3f bin3 %.3f bin4 %.3f "
               "bin6 %.3f, dominant %d (%.0f Hz)\n",
               seq[kmax], kmax, kmax % 20, seq[kmin], kmin, kmin % 20,
               lfo_shape_value(HS_LFO_SINE, 0.25), seq[3], static_mix1,
               seq[3] / static_mix1, static_mix0,
               seq_dft_mag(seq, LFO_NWIN, 1), seq_dft_mag(seq, LFO_NWIN, 2),
               seq_dft_mag(seq, LFO_NWIN, 3), seq_dft_mag(seq, LFO_NWIN, 4),
               seq_dft_mag(seq, LFO_NWIN, 6), dom,
               dom * (double)FS / (LFO_NWIN * LFO_WIN));
        check(dom == 2, "LFO->mix base0: dominant DFT component of the window sequence is 2 Hz");
        /* the trough is a flat zero plateau (half the cycle is clamped
         * dry), so argmin lands on its first tie; assert the known
         * phases instead: win3 (phase .25) at the peak, win13 (.75) dry */
        check(seq[3] > 0.9 * seq[kmax] && seq[13] < 0.2 * seq[3],
              "LFO->mix base0: win3 (phase .25) peaks, win13 (.75) is dry (positive half only)");
        check(seq[3] / static_mix1 > 0.65 && seq[3] / static_mix1 < 1.5,
              "LFO->mix base0 at phase 0.25 matches static mix=1 THD");
        check(seq[kmin] < 0.2 * seq[kmax],
              "LFO->mix base0: clamped negative half-cycle returns to (near) dry THD");
    }

    /* --- LFO -> mix, base 0.5: full 0..1 swing both ways --- */
    {
        HsPreset p = matrix_preset(12.0f, 0.5f);
        p.band[0].lfo_mix = 1.0f;
        lfo_windows(&p, seq2, LFO_NWIN, 0, NULL);
        print_seq("sine 2 Hz lfo_mix +1 base mix 0.5 (drive 12)", seq2, LFO_NWIN);
        int kmax = seq_arg(seq2, LFO_NWIN, 1), kmin = seq_arg(seq2, LFO_NWIN, 0);
        int dom = 1;
        for (int b2 = 2; b2 < LFO_NWIN / 2; ++b2)
            if (seq_dft_mag(seq2, LFO_NWIN, b2) > seq_dft_mag(seq2, LFO_NWIN, dom))
                dom = b2;
        printf("     base0.5 lfo_mix+1: peak %.2f%% (mod20 %d) trough %.2f%% (mod20 %d); "
               "win3 (mix~1) %.2f%% vs static mix1 %.2f%% (x%.2f); win13 (mix=0) %.3f%% "
               "vs static mix0 %.3f%%; DFT dominant %d (%.0f Hz)\n",
               seq2[kmax], kmax % 20, seq2[kmin], kmin % 20,
               seq2[3], static_mix1, seq2[3] / static_mix1,
               seq2[13], static_mix0, dom,
               dom * (double)FS / (LFO_NWIN * LFO_WIN));
        check(dom == 2, "LFO->mix base0.5: dominant DFT component is 2 Hz (full swing)");
        /* mix clamps at 1 for a stretch around the peak (flat plateau,
         * argmax is its first tie), so assert known phases: win3 at
         * mix~1, win13 at mix=0 */
        check(seq2[3] > 0.9 * seq2[kmax] && seq2[13] < 0.2 * seq2[3],
              "LFO->mix base0.5: win3 (mix~1) peaks, win13 (mix=0) is dry (both ways)");
        check(seq2[3] / static_mix1 > 0.65 && seq2[3] / static_mix1 < 1.5 &&
              seq2[13] < 0.2 * seq2[kmax],
              "LFO->mix base0.5: peak matches static mix=1, trough returns to dry");
    }

    /* --- negative lfo_mix inverts the phase --- */
    {
        HsPreset p = matrix_preset(12.0f, 0.0f);
        p.band[0].lfo_mix = -1.0f;
        double neg[LFO_NWIN];
        lfo_windows(&p, neg, LFO_NWIN, 0, NULL);
        int kmax = seq_arg(neg, LFO_NWIN, 1), kmin = seq_arg(neg, LFO_NWIN, 0);
        printf("     base0 lfo_mix-1: peak %.2f%% (mod20 %d) trough %.2f%% (mod20 %d)\n",
               neg[kmax], kmax % 20, neg[kmin], kmin % 20);
        /* known phases (plateau ties make argmin/argmax positions
         * arbitrary): win13 (phase .75) now peaks, win3 (.25) is dry */
        check(neg[13] > 0.9 * neg[kmax] && neg[3] < 0.2 * neg[13],
              "negative lfo_mix: win13 peaks / win3 dry (swapped half a period vs +1)");
    }

    /* --- EF -> mix, steady state: mix_eff = ef_value at each level --- */
    {
        double env6 = 0.0, env24 = 0.0;
        HsPreset p = matrix_preset(12.0f, 0.0f);
        p.band[0].ef_mix = 1.0f;
        p.ef_attack_ms = 10.0f; p.ef_release_ms = 150.0f;
        double t6 = ef_steady_thd(&p, -6.0, &env6);
        double t24 = ef_steady_thd(&p, -24.0, &env24);
        double v6 = ef_value_of(env6), v24 = ef_value_of(env24);
        HsPreset q6 = matrix_preset(12.0f, (float)v6);
        HsPreset q24 = matrix_preset(12.0f, (float)v24);
        double s6 = ef_steady_thd(&q6, -6.0, NULL);
        double s24 = ef_steady_thd(&q24, -24.0, NULL);
        printf("     steady ef_mix+1 base0: -6 dBFS env %.3f efv/mix_eff %.3f THD %.2f%% "
               "vs static mix %.3f %.2f%% (x%.2f); -24 dBFS env %.3f efv/mix %.3f "
               "THD %.2f%% vs static %.3f %.2f%% (x%.2f)\n",
               env6, v6, t6, v6, s6, t6 / s6, env24, v24, t24, v24, s24, t24 / s24);
        check(t6 / s6 > 0.7 && t6 / s6 < 1.4 && t24 / s24 > 0.7 && t24 / s24 < 1.4,
              "EF->mix steady: each level matches static mix = ef_value");
        check(t6 > t24, "EF->mix steady: louder tone is wetter (higher THD)");
    }

    /* --- EF -> mix, negative: loud lowers the mix --- */
    {
        double env6 = 0.0, env24 = 0.0;
        HsPreset p = matrix_preset(12.0f, 1.0f);
        p.band[0].ef_mix = -1.0f;
        p.ef_attack_ms = 10.0f; p.ef_release_ms = 150.0f;
        double t6 = ef_steady_thd(&p, -6.0, &env6);
        double t24 = ef_steady_thd(&p, -24.0, &env24);
        double m6 = 1.0 - ef_value_of(env6), m24 = 1.0 - ef_value_of(env24);
        HsPreset q6 = matrix_preset(12.0f, (float)m6);
        HsPreset q24 = matrix_preset(12.0f, (float)m24);
        double s6 = ef_steady_thd(&q6, -6.0, NULL);
        double s24 = ef_steady_thd(&q24, -24.0, NULL);
        printf("     steady ef_mix-1 base1: -6 dBFS mix_eff %.3f THD %.2f%% vs static "
               "%.3f %.2f%% (x%.2f); -24 dBFS mix_eff %.3f THD %.2f%% vs static %.3f "
               "%.2f%% (x%.2f)\n",
               m6, t6, m6, s6, t6 / s6, m24, t24, m24, s24, t24 / s24);
        check(t6 / s6 > 0.6 && t6 / s6 < 1.6 && t24 / s24 > 0.6 && t24 / s24 < 1.6,
              "negative ef_mix: each level matches static mix = 1-ef_value");
        check(t6 < t24, "negative ef_mix lowers mix when loud (loud THD below quiet)");
    }

    /* --- EF -> mix burst, attack: silence -> -6 dBFS, attack 40 ms --- */
    {
        const int lead = 4800, tone = 28800, total = lead + tone;
        const int hop = 48; /* 1 ms */
        float *buf = (float *)calloc((size_t)total * 2, sizeof(float));
        if (!buf) { perror("calloc"); exit(2); }
        for (int i = lead; i < total; ++i) {
            float v = (float)(amp_m6 * sin(2.0 * M_PI * 1000.0 * (i - lead) / FS));
            buf[2 * i] = v; buf[2 * i + 1] = v;
        }
        HsPreset p = matrix_preset(12.0f, 0.0f);
        p.band[0].ef_mix = 1.0f;
        p.band[0].ef = 0.0f;
        p.ef_attack_ms = 40.0f; p.ef_release_ms = 150.0f;
        HsState st;
        setup(&st, &p);
        int nhop = total / hop;
        double *envtr = (double *)malloc(sizeof(double) * nhop);
        if (!envtr) { perror("malloc"); exit(2); }
        for (int h = 0; h < nhop; ++h) {
            hs_process(&st, buf + (size_t)h * hop * 2, hop);
            envtr[h] = st.bch[0][0].ef_env;
        }
        int h0 = lead / hop;
        double env_settled = envtr[nhop - 1];
        double lvl63s = env_settled * (1.0 - exp(-1.0));
        double t63s = -1.0;
        for (int i = h0 + 1; i < nhop; ++i) {
            if (envtr[i - 1] < lvl63s && envtr[i] >= lvl63s) {
                double f = (lvl63s - envtr[i - 1]) / (envtr[i] - envtr[i - 1] + 1e-30);
                t63s = (i - 1 - h0 + f) * (1000.0 * hop / FS);
                break;
            }
        }
        printf("     ef_mix burst attack40: env 63%% of settled at %.1f ms; "
               "settled env %.3f mix_eff %.3f\n", t63s, env_settled,
               ef_value_of(env_settled));
        printf("     attack mix curve every 20 ms (base mix 0, ef_mix 1, -6 dBFS):");
        double first_thd = 0.0, last_thd = 0.0;
        for (int k = 0; k < 10; ++k) {
            int s = lead + k * 960;
            int h = (s + 960) / hop - 1;
            double thd = window_thd(buf, s, 960, 0);
            if (k == 0) first_thd = thd;
            if (k == 9) last_thd = thd;
            printf("\n       +%3d ms env %.3f mix_eff %.3f THD %6.2f",
                   k * 20, envtr[h], ef_value_of(envtr[h]), thd);
        }
        printf("\n");
        /* mix_eff derived from the envelope trace at the window ends */
        double m0v = ef_value_of(envtr[h0]);
        double m20v = ef_value_of(envtr[h0 + 20]);
        double m100v = ef_value_of(envtr[h0 + 100]);
        printf("     attack mix_eff trace: +0 ms %.3f, +20 ms %.3f, +100 ms %.3f; "
               "THD first 20 ms %.2f%%, +180 ms %.2f%%\n",
               m0v, m20v, m100v, first_thd, last_thd);
        check(t63s > 25.0 && t63s < 80.0,
              "ef_mix attack 40 ms: envelope 63% time tracks ef_attack_ms");
        check(m100v > m20v && m20v >= m0v && last_thd > first_thd,
              "ef_mix burst: mix_eff (and THD) follow the envelope up after silence");
        free(envtr);
        free(buf);
    }

    /* --- EF -> mix burst, release: loud -> -24 dBFS, release 150 ms --- */
    {
        const int loud = 19200, quiet = FS, total = loud + quiet;
        const int hop = 240; /* 5 ms */
        float *buf = (float *)calloc((size_t)total * 2, sizeof(float));
        if (!buf) { perror("calloc"); exit(2); }
        for (int i = 0; i < total; ++i) {
            double a = i < loud ? amp_m6 : amp_m24;
            float v = (float)(a * sin(2.0 * M_PI * 1000.0 * i / FS));
            buf[2 * i] = v; buf[2 * i + 1] = v;
        }
        HsPreset p = matrix_preset(12.0f, 0.0f);
        p.band[0].ef_mix = 1.0f;
        p.ef_attack_ms = 10.0f; p.ef_release_ms = 150.0f;
        HsState st;
        setup(&st, &p);
        int nhop = total / hop;
        double *envtr = (double *)malloc(sizeof(double) * nhop);
        if (!envtr) { perror("malloc"); exit(2); }
        for (int h = 0; h < nhop; ++h) {
            hs_process(&st, buf + (size_t)h * hop * 2, hop);
            envtr[h] = st.bch[0][0].ef_env;
        }
        int h0 = loud / hop;
        double e_loud = envtr[h0 - 1], e_quiet = envtr[nhop - 1];
        double t63s = -1.0;
        for (int i = h0 + 1; i < nhop; ++i) {
            double f1 = (envtr[i - 1] - e_quiet) / (e_loud - e_quiet);
            double f2 = (envtr[i] - e_quiet) / (e_loud - e_quiet);
            if (f1 > exp(-1.0) && f2 <= exp(-1.0)) {
                double f = (exp(-1.0) - f1) / (f2 - f1 + 1e-30);
                t63s = (i - 1 - h0 + f) * (1000.0 * hop / FS);
                break;
            }
        }
        double thd0 = window_thd(buf, loud, 960, 0);
        double thd_settled = window_thd(buf, loud + 23040, 960, 0);
        printf("     ef_mix release150: env falls to 37%% at %.1f ms (settled-normalised; "
               "env %.3f -> %.3f, mix_eff %.3f -> %.3f); THD +0 ms %.2f%% -> settled %.2f%%\n",
               t63s, e_loud, e_quiet, ef_value_of(e_loud), ef_value_of(e_quiet),
               thd0, thd_settled);
        printf("     release THD curve every 20 ms after the drop:");
        for (int k = 0; k < 12; ++k)
            printf("\n       +%3d ms THD %6.2f", k * 20,
                   window_thd(buf, loud + k * 960, 960, 0));
        printf("\n");
        check(t63s > 80.0 && t63s < 250.0,
              "ef_mix release 150 ms: envelope fall tracks ef_release_ms");
        check(thd0 > 1.1 * thd_settled,
              "ef_mix release: THD (mix_eff) falls as the envelope releases");
        free(envtr);
        free(buf);
    }

    /* --- both sources sum and clamp (square plateaus are observable) --- */
    {
        double env = 0.0;
        HsPreset p = matrix_preset(12.0f, 0.8f);
        p.lfo_shape = HS_LFO_SQUARE;
        p.band[0].lfo_mix = 1.0f;
        p.band[0].ef_mix = 1.0f;
        p.ef_attack_ms = 10.0f; p.ef_release_ms = 150.0f;
        double dummy = ef_steady_thd(&p, -12.0, &env);
        (void)dummy;
        double v = ef_value_of(env);
        double sq[LFO_NWIN];
        double peak = 0.0;
        lfo_windows(&p, sq, LFO_NWIN, 0, &peak);
        double minus_mix = 0.8 - 1.0 + v; /* - plateau, before clamp */
        HsPreset qm = matrix_preset(12.0f, (float)minus_mix);
        double thd_minus = 0.0;
        lfo_windows(&qm, &thd_minus, 1, 0, NULL);
        printf("     sum clamp base0.8 lfo_mix1 ef_mix1 (square, -12 dBFS): efv %.3f; "
               "win3 (+ plateau, raw %.2f -> clamp 1) THD %.2f%% vs static mix1 %.2f%% "
               "(x%.2f); win13 (- plateau, raw %.3f) THD %.2f%% vs static %.3f %.2f%% "
               "(x%.2f); peak %.2f\n",
               v, 0.8 + 1.0 + v, sq[3], static_mix1, sq[3] / static_mix1,
               minus_mix, sq[13], minus_mix, thd_minus, sq[13] / thd_minus, peak);
        check(peak > 0.0 && sq[3] / static_mix1 > 0.65 && sq[3] / static_mix1 < 1.5,
              "sum clamp: +plateau clamps to mix 1 (matches static mix=1, no overshoot)");
        check(sq[13] / thd_minus > 0.65 && sq[13] / thd_minus < 1.5,
              "sum clamp: -plateau matches static mix = base-1+ef_value");
        /* negative amounts at base 0 stay at 0 on the + plateau */
        HsPreset n = matrix_preset(12.0f, 0.0f);
        n.lfo_shape = HS_LFO_SQUARE;
        n.band[0].lfo_mix = -1.0f;
        n.band[0].ef_mix = -1.0f;
        n.ef_attack_ms = 10.0f; n.ef_release_ms = 150.0f;
        double nseq[LFO_NWIN];
        double npeak = 0.0;
        lfo_windows(&n, nseq, LFO_NWIN, 0, &npeak);
        double plus_mix = 1.0 - v; /* - plateau for negative amounts */
        HsPreset qp = matrix_preset(12.0f, (float)plus_mix);
        double thd_plus = 0.0;
        lfo_windows(&qp, &thd_plus, 1, 0, NULL);
        printf("     sum clamp base0 lfo_mix-1 ef_mix-1 (square): win3 (+ plateau, raw "
               "%.2f -> clamp 0) THD %.3f%% vs static mix0 %.3f%%; win13 (- plateau, "
               "mix %.3f) THD %.2f%% vs static %.2f%% (x%.2f); peak %.2f\n",
               -1.0 - v, nseq[3], static_mix0, plus_mix, nseq[13], thd_plus,
               nseq[13] / (thd_plus + 1e-30), npeak);
        check(npeak > 0.0 && nseq[3] < 0.2 * nseq[13],
              "sum clamp: negative amounts at base 0 stay at dry (mix clamped to 0)");
        check(nseq[13] / thd_plus > 0.65 && nseq[13] / thd_plus < 1.5,
              "sum clamp: negative-sum plateau matches its static mix");
    }

    /* --- combined: drive modulation and mix modulation together --- */
    {
        HsPreset p = matrix_preset(12.0f, 0.5f);
        p.band[0].lfo = 1.0f;
        p.band[0].ef = 1.0f;
        p.band[0].lfo_mix = 1.0f;
        p.band[0].ef_mix = 1.0f;
        p.ef_attack_ms = 10.0f; p.ef_release_ms = 150.0f;
        double peak = 0.0;
        lfo_windows(&p, seq, LFO_NWIN, 0, &peak);
        double hi = seq[seq_arg(seq, LFO_NWIN, 1)];
        double lo = seq[seq_arg(seq, LFO_NWIN, 0)];
        printf("     combined lfo/ef -> drive+mix (all +1, base mix 0.5, -12 dBFS): "
               "peak %.2f, window THD %.2f..%.2f%% (x%.2f)\n",
               peak, lo, hi, hi / (lo + 1e-30));
        check(peak > 0.0 && peak < 10.0 && hi / (lo + 1e-30) > 2.0,
              "combined drive+mix modulation is finite, bounded and oscillating");
    }

    /* --- chunk-size invariance with all four amounts on --- */
    {
        enum { N = 48000 };
        static float ref[2 * N], got[2 * N], input[2 * N];
        HsPreset p = matrix_preset(12.0f, 0.5f);
        p.band[0].lfo = 0.7f;
        p.band[0].ef = 0.6f;
        p.band[0].lfo_mix = 0.8f;
        p.band[0].ef_mix = -0.4f;
        p.ef_attack_ms = 25.0f; p.ef_release_ms = 180.0f;
        make_sine(input, N, 1000.0, -12.0);
        HsState st;
        memcpy(ref, input, sizeof(ref));
        setup(&st, &p);
        hs_process(&st, ref, N);
        memcpy(got, input, sizeof(got));
        setup(&st, &p);
        for (int pos = 0; pos < N; pos += 64)
            hs_process(&st, got + 2 * pos, 64);
        double d64 = max_diff(ref, got, 2 * N);
        memcpy(got, input, sizeof(got));
        setup(&st, &p);
        for (int pos = 0; pos < N; ) {
            int n = N - pos < 37 ? N - pos : 37;
            hs_process(&st, got + 2 * pos, n);
            pos += n;
        }
        double d37 = max_diff(ref, got, 2 * N);
        printf("     matrix chunk invariance (all four on): 64-frame vs one call %.3g; "
               "37-frame vs one call %.3g\n", d64, d37);
        check(d64 == 0.0, "matrix chunk invariance: 64-frame chunks == one call (exact)");
        check(d37 == 0.0, "matrix chunk invariance: 37-frame chunks == one call (exact)");
    }

    /* --- slopes x stereo x linear-phase with the matrix running --- */
    {
        static const int slopes[3] = { 12, 24, 48 };
        int bad = 0;
        double worst = 0.0;
        for (int si = 0; si < 3; ++si)
            for (int ms_mode = 0; ms_mode < 2; ++ms_mode)
                for (int lin = 0; lin < 2; ++lin) {
                    HsPreset p = matrix_preset(18.0f, 0.5f);
                    p.band[0].lfo = 0.8f;
                    p.band[0].ef = 0.9f;
                    p.band[0].lfo_mix = 0.7f;
                    p.band[0].ef_mix = -0.6f;
                    p.slope = slopes[si];
                    p.stereo = ms_mode ? HS_STEREO_MS : HS_STEREO_LR;
                    p.linear_phase = lin;
                    p.bands = 4;
                    p.cross_hz[0] = 200; p.cross_hz[1] = 1500; p.cross_hz[2] = 6000;
                    for (int b = 0; b < 4; ++b) p.band[b] = p.band[0];
                    HsState st;
                    setup(&st, &p);
                    float buf[2 * 8192];
                    srand(31337 + si * 13 + ms_mode * 3 + lin);
                    for (int i = 0; i < 8192; ++i) {
                        float v = ((float)rand() / RAND_MAX * 2.0f - 1.0f) * 0.5f;
                        buf[2 * i] = v;
                        buf[2 * i + 1] = 0.7f * v;
                    }
                    hs_process(&st, buf, 8192);
                    for (int i = 0; i < 2 * 8192; ++i) {
                        if (!isfinite(buf[i])) bad++;
                        if (fabs((double)buf[i]) > worst) worst = fabs((double)buf[i]);
                    }
                }
        printf("     matrix on all slopes x lr/ms x lin/min (4-band): peak %.2f\n", worst);
        check(bad == 0 && worst < 20.0,
              "matrix runs finite on every slope, in ms mode and linear-phase");
    }

    /* --- clamps and defaults --- */
    {
        HsPreset c;
        hs_preset_default(&c);
        c.band[0].lfo_mix = 5.0f; c.band[0].ef_mix = 5.0f;
        hs_preset_clamp(&c);
        check(c.band[0].lfo_mix == 1.0f && c.band[0].ef_mix == 1.0f,
              "lfo_mix/ef_mix clamp high (+1)");
        c.band[0].lfo_mix = -5.0f; c.band[0].ef_mix = -5.0f;
        hs_preset_clamp(&c);
        check(c.band[0].lfo_mix == -1.0f && c.band[0].ef_mix == -1.0f,
              "lfo_mix/ef_mix clamp low (-1)");
        HsPreset d;
        hs_preset_default(&d);
        check(d.band[0].lfo_mix == 0.0f && d.band[0].ef_mix == 0.0f,
              "mix-mod defaults are 0 (off)");
    }
}

static void test_preset_roundtrip(void)
{
    HsPreset p;
    hs_preset_default(&p);
    p.bands = 2;
    p.slope = 48;
    p.stereo = HS_STEREO_MS;
    p.linear_phase = HS_LINEAR_PHASE_ON;
    p.lfo_rate = 2.5f;
    p.lfo_shape = HS_LFO_SAW;
    p.ef_attack_ms = 25.0f;
    p.ef_release_ms = 300.0f;
    p.cross_hz[0] = 600.0f;
    p.band[0].style = HS_TAPE_WARM;
    p.band[0].drive_db = 14.0f;
    p.band[0].bass_db = -2.0f;
    p.band[0].feedback = 0.6f;
    p.band[0].fb_freq_hz = 1800.0f;
    p.band[0].dyn = 0.45f;
    p.band[0].dyn_thresh_db = -22.0f;
    p.band[0].dyn_attack_ms = 3.0f;
    p.band[0].dyn_release_ms = 90.0f;
    p.band[0].lfo = 0.75f;
    p.band[1].lfo = -0.5f;
    p.band[0].ef = 0.8f;
    p.band[1].ef = -0.4f;
    p.band[0].lfo_mix = 0.65f;
    p.band[1].lfo_mix = -0.45f;
    p.band[0].ef_mix = -0.35f;
    p.band[1].ef_mix = 0.55f;
    p.band[1].style = HS_CLEAN;
    p.band[1].mix = 0.5f;
    p.band[1].dyn = -0.35f;
    p.band[1].dyn_thresh_db = -35.0f;

    const char *path = "/tmp/hs_roundtrip.sat";
    check(hs_preset_save_file(path, &p) == 0, "preset save with fb/dyn fields");
    {
        struct collect coll;
        coll.buf[0] = 0;
        hs_preset_print(&p, collect_line, &coll);
        check(strstr(coll.buf, "lfo_rate = 2.5\n") != NULL,
              "print writes the lfo_rate header key");
        check(strstr(coll.buf, "lfo_shape = saw\n") != NULL,
              "print writes the lfo_shape header key");
        check(strstr(coll.buf, "ef_attack_ms = 25.0\n") != NULL,
              "print writes the ef_attack_ms header key");
        check(strstr(coll.buf, "ef_release_ms = 300.0\n") != NULL,
              "print writes the ef_release_ms header key");
        check(strstr(coll.buf, "linear_phase = on\n") != NULL,
              "print writes the linear_phase header key");
        char *band = strstr(coll.buf, "band = tape_warm");
        check(band && strstr(band, "90.0 0.75 0.80 0.65 -0.35\n") != NULL,
              "printed band line ends dyn_rel, lfo, ef, lfo_mix, ef_mix");
        int ntok = 0;
        if (band) {
            char *nl = strchr(band, '\n');
            if (nl) *nl = 0;
            char *save = NULL;
            for (char *tok = strtok_r(band, " ", &save); tok;
                 tok = strtok_r(NULL, " ", &save))
                ntok++;
        }
        printf("     printed band line tokens: %d (band, =, 18 fields)\n", ntok);
        check(band && ntok == 20, "print writes 18 band fields (20 tokens with 'band =')");
    }
    HsPreset q;
    char err[128] = "";
    int ok = hs_preset_parse_file(path, &q, err, sizeof(err)) == 0;
    check(ok, "preset parse with fb/dyn fields");
    remove(path);
    if (!ok) return;
    check(q.slope == 48, "slope round-trips through preset save/parse");
    check(q.stereo == HS_STEREO_MS, "stereo round-trips through preset save/parse");
    check(q.linear_phase == HS_LINEAR_PHASE_ON,
          "linear_phase round-trips through preset save/parse");
    check(fabsf(q.lfo_rate - 2.5f) < 0.01f && q.lfo_shape == HS_LFO_SAW,
          "lfo_rate/lfo_shape round-trip through preset save/parse");
    check(fabsf(q.band[0].lfo - 0.75f) < 0.01f && fabsf(q.band[1].lfo + 0.5f) < 0.01f,
          "per-band lfo round-trips (15th band field)");
    check(fabsf(q.ef_attack_ms - 25.0f) < 0.01f && fabsf(q.ef_release_ms - 300.0f) < 0.01f,
          "ef_attack_ms/ef_release_ms round-trip through preset save/parse");
    check(fabsf(q.band[0].ef - 0.8f) < 0.01f && fabsf(q.band[1].ef + 0.4f) < 0.01f,
          "per-band ef round-trips (16th band field)");
    check(fabsf(q.band[0].lfo_mix - 0.65f) < 0.01f && fabsf(q.band[1].lfo_mix + 0.45f) < 0.01f,
          "per-band lfo_mix round-trips incl. negative (17th band field)");
    check(fabsf(q.band[0].ef_mix + 0.35f) < 0.01f && fabsf(q.band[1].ef_mix - 0.55f) < 0.01f,
          "per-band ef_mix round-trips incl. negative (18th band field)");
    check(q.band[0].style == HS_TAPE_WARM && fabsf(q.band[0].drive_db - 14.0f) < 0.1f &&
          fabsf(q.band[0].bass_db + 2.0f) < 0.1f, "existing band fields round-trip");
    check(fabsf(q.band[0].feedback - 0.6f) < 0.002f &&
          fabsf(q.band[0].fb_freq_hz - 1800.0f) < 0.5f &&
          fabsf(q.band[0].dyn - 0.45f) < 0.01f &&
          fabsf(q.band[0].dyn_thresh_db + 22.0f) < 0.1f &&
          fabsf(q.band[0].dyn_attack_ms - 3.0f) < 0.1f &&
          fabsf(q.band[0].dyn_release_ms - 90.0f) < 0.1f,
          "feedback + dynamics fields round-trip");
    check(fabsf(q.band[1].dyn + 0.35f) < 0.01f &&
          fabsf(q.band[1].dyn_thresh_db + 35.0f) < 0.1f &&
          fabsf(q.band[1].dyn_attack_ms - 5.0f) < 0.1f,
          "second band dynamics + defaults round-trip");

    /* old eight-field band lines still parse with dynamics/feedback off */
    FILE *f = fopen(path, "w");
    if (f) {
        fputs("oversample = 4\nband = tube_clean 5.0 0.75 1.5 0.0 1.0 0.0 -1.0\n", f);
        fclose(f);
    }
    HsPreset old;
    ok = hs_preset_parse_file(path, &old, err, sizeof(err)) == 0;
    remove(path);
    check(ok && fabsf(old.band[0].drive_db - 5.0f) < 0.01f &&
          old.band[0].feedback == 0.0f && old.band[0].dyn == 0.0f &&
          fabsf(old.band[0].fb_freq_hz - 1200.0f) < 0.5f,
          "old 8-field preset lines parse with fb/dyn off");
    check(ok && old.slope == 24,
          "preset files without slope parse as 24 dB/oct");
    check(ok && old.stereo == HS_STEREO_LR,
          "preset files without stereo parse as lr");
    check(ok && old.linear_phase == HS_LINEAR_PHASE_OFF,
          "preset files without linear_phase parse as off");
    check(ok && old.lfo_rate == 1.0f && old.lfo_shape == HS_LFO_SINE &&
          old.band[0].lfo == 0.0f,
          "preset files without lfo keys parse as 1.0 Hz sine, lfo 0");
    check(ok && old.ef_attack_ms == 10.0f && old.ef_release_ms == 150.0f &&
          old.band[0].ef == 0.0f,
          "preset files without ef keys parse as 10/150 ms, ef 0");
    check(ok && old.band[0].lfo_mix == 0.0f && old.band[0].ef_mix == 0.0f,
          "old 8-field preset lines parse with lfo_mix/ef_mix 0");
    /* a 14-field band line (fb/dyn tail, no lfo) parses with lfo off */
    f = fopen(path, "w");
    if (f) {
        fputs("band = tube_clean 5.0 0.75 1.5 0.0 1.0 0.0 -1.0 "
              "0.100 900 0.20 -20.0 4.0 80.0\n", f);
        fclose(f);
    }
    HsPreset old14;
    ok = hs_preset_parse_file(path, &old14, err, sizeof(err)) == 0;
    remove(path);
    check(ok && fabsf(old14.band[0].feedback - 0.1f) < 0.01f &&
          fabsf(old14.band[0].dyn - 0.2f) < 0.01f && old14.band[0].lfo == 0.0f,
          "old 14-field preset lines parse with lfo 0");
    check(ok && old14.band[0].ef == 0.0f,
          "old 14-field preset lines parse with ef 0");
    check(ok && old14.band[0].lfo_mix == 0.0f && old14.band[0].ef_mix == 0.0f,
          "old 14-field preset lines parse with lfo_mix/ef_mix 0");
    /* a 15-field band line (lfo tail, no ef) parses with ef 0 */
    f = fopen(path, "w");
    if (f) {
        fputs("band = tube_clean 5.0 0.75 1.5 0.0 1.0 0.0 -1.0 "
              "0.100 900 0.20 -20.0 4.0 80.0 0.30\n", f);
        fclose(f);
    }
    HsPreset old15;
    ok = hs_preset_parse_file(path, &old15, err, sizeof(err)) == 0;
    remove(path);
    check(ok && fabsf(old15.band[0].lfo - 0.3f) < 0.01f && old15.band[0].ef == 0.0f,
          "old 15-field preset lines parse with lfo kept, ef 0");
    check(ok && old15.band[0].lfo_mix == 0.0f && old15.band[0].ef_mix == 0.0f,
          "old 15-field preset lines parse with lfo_mix/ef_mix 0");
    /* a 16-field band line (ef tail, no mix modulation) parses mix amounts 0 */
    f = fopen(path, "w");
    if (f) {
        fputs("band = tube_clean 5.0 0.75 1.5 0.0 1.0 0.0 -1.0 "
              "0.100 900 0.20 -20.0 4.0 80.0 0.30 -0.60\n", f);
        fclose(f);
    }
    HsPreset old16;
    ok = hs_preset_parse_file(path, &old16, err, sizeof(err)) == 0;
    remove(path);
    check(ok && fabsf(old16.band[0].ef + 0.6f) < 0.01f &&
          old16.band[0].lfo_mix == 0.0f && old16.band[0].ef_mix == 0.0f,
          "old 16-field preset lines parse with ef kept, lfo_mix/ef_mix 0");
    /* explicit lfo keys parsing to the defaults == a file without them */
    f = fopen(path, "w");
    if (f) {
        fputs("lfo_rate = 1.0\nlfo_shape = sine\n"
              "ef_attack_ms = 10.0\nef_release_ms = 150.0\n"
              "band = tube_clean 5.0 0.75 1.5 0.0 1.0 0.0 -1.0 "
              "0.000 1200 0.00 -24.0 5.0 120.0 0.00 0.00\n", f);
        fclose(f);
    }
    HsPreset expl;
    ok = hs_preset_parse_file(path, &expl, err, sizeof(err)) == 0;
    remove(path);
    check(ok && expl.lfo_rate == old.lfo_rate && expl.lfo_shape == old.lfo_shape &&
          expl.band[0].lfo == old.band[0].lfo && expl.band[0].drive_db == old.band[0].drive_db,
          "explicit lfo 0 preset == preset without the lfo keys");
    check(ok && expl.ef_attack_ms == old.ef_attack_ms &&
          expl.ef_release_ms == old.ef_release_ms && expl.band[0].ef == old.band[0].ef,
          "explicit ef defaults == preset without the ef keys");
    check(ok && expl.band[0].lfo_mix == old.band[0].lfo_mix &&
          expl.band[0].ef_mix == old.band[0].ef_mix,
          "old 16-field explicit zeros == preset without the mix-mod fields (lfo_mix/ef_mix 0)");
    HsPreset bad_slope = old;
    bad_slope.slope = 99;
    hs_preset_clamp(&bad_slope);
    check(bad_slope.slope == 24, "invalid slope clamps to 24 dB/oct");
    HsPreset bad_stereo = old;
    bad_stereo.stereo = 99;
    hs_preset_clamp(&bad_stereo);
    check(bad_stereo.stereo == HS_STEREO_LR, "invalid stereo clamps to lr");
    HsPreset bad_lin = old;
    bad_lin.linear_phase = 99;
    hs_preset_clamp(&bad_lin);
    check(bad_lin.linear_phase == HS_LINEAR_PHASE_OFF,
          "invalid linear_phase clamps to off");
    bad_lin.linear_phase = HS_LINEAR_PHASE_ON;
    hs_preset_clamp(&bad_lin);
    check(bad_lin.linear_phase == HS_LINEAR_PHASE_ON,
          "linear_phase on survives clamp");
    /* explicit off parses like a missing key */
    f = fopen(path, "w");
    if (f) {
        fputs("linear_phase = off\nband = tube_clean 5.0 0.75 1.5 0.0 1.0 0.0 -1.0\n", f);
        fclose(f);
    }
    HsPreset expl_lin;
    ok = hs_preset_parse_file(path, &expl_lin, err, sizeof(err)) == 0;
    remove(path);
    check(ok && expl_lin.linear_phase == HS_LINEAR_PHASE_OFF,
          "explicit linear_phase = off parses as off");
    /* an unknown linear_phase value in the file parses as off */
    f = fopen(path, "w");
    if (f) {
        fputs("linear_phase = perhaps\nband = tube_clean 5.0 0.75 1.5 0.0 1.0 0.0 -1.0\n", f);
        fclose(f);
    }
    HsPreset bogus_lin;
    ok = hs_preset_parse_file(path, &bogus_lin, err, sizeof(err)) == 0;
    remove(path);
    check(ok && bogus_lin.linear_phase == HS_LINEAR_PHASE_OFF,
          "unknown linear_phase value parses as off");
    /* an unknown stereo value in the file parses as lr, like slope */
    f = fopen(path, "w");
    if (f) {
        fputs("stereo = sideways\nband = tube_clean 5.0 0.75 1.5 0.0 1.0 0.0 -1.0\n", f);
        fclose(f);
    }
    HsPreset bogus;
    ok = hs_preset_parse_file(path, &bogus, err, sizeof(err)) == 0;
    remove(path);
    check(ok && bogus.stereo == HS_STEREO_LR,
          "unknown stereo value parses as lr");
    f = fopen(path, "w");
    if (f) {
        fputs("lfo_shape = wobbly\nband = tube_clean 5.0 0.75 1.5 0.0 1.0 0.0 -1.0\n", f);
        fclose(f);
    }
    ok = hs_preset_parse_file(path, &bogus, err, sizeof(err)) == 0;
    remove(path);
    check(ok && bogus.lfo_shape == HS_LFO_SINE,
          "unknown lfo_shape value parses as sine");
}

int main(void)
{
    printf("== crossover\n");   test_crossover();
    printf("== slopes\n");      test_slopes();
    printf("== linear-phase\n"); test_linear_phase();
    printf("== mid/side\n");    test_mid_side();
    printf("== latency\n");     test_latency();
    printf("== styles\n");      test_styles();
    printf("== levels\n");      test_levels();
    printf("== mix/tone/dc\n"); test_mix_tone_dc();
    printf("== aliasing\n");    test_alias();
    printf("== feedback\n");    test_feedback();
    printf("== dynamics\n");    test_dynamics();
    printf("== lfo\n");         test_lfo();
    printf("== envelope follower\n"); test_ef();
    printf("== modulation matrix\n"); test_mod_matrix();
    printf("== presets\n");     test_preset_roundtrip();
    printf("== stability\n");   test_stability();
    printf(fails ? "\n%d FAILED\n" : "\nall checks passed\n", fails);
    return fails ? 1 : 0;
}
