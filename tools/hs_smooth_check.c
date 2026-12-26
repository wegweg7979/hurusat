/* hurusat parameter smoothing / click test (core, same approach as the
 * huruverb smooth_check): instant vs blended/slewed preset steps. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hurusat_dsp.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FS 48000
#define BLK 512
#define N (FS * 3 / 2)
#define STEP_BLOCK 32
#define STEP_FRAME (STEP_BLOCK * BLK)
#define WINDOW 2048
#define TAIL (FS / 5)

static void base_preset(HsPreset *p, HsStyle style)
{
    hs_preset_default(p);
    p->bands = 2;
    p->oversample = 1;
    p->output_db = 0.0f;
    p->solo = -1;
    p->cross_hz[0] = 800.0f;
    for (int b = 0; b < HS_MAX_BANDS; ++b) {
        HsBandParam *bp = &p->band[b];
        bp->style = style;
        bp->drive_db = 0.0f;
        bp->mix = 1.0f;
        bp->bass_db = 0.0f;
        bp->mid_db = 0.0f;
        bp->treble_db = 0.0f;
        bp->pres_db = 0.0f;
        bp->level_db = 0.0f;
        bp->feedback = 0.0f;
        bp->fb_freq_hz = 1200.0f;
        bp->dyn = 0.0f;
        bp->dyn_thresh_db = -24.0f;
        bp->dyn_attack_ms = 5.0f;
        bp->dyn_release_ms = 120.0f;
        bp->lfo = 0.0f;
        bp->ef = 0.0f;
        bp->lfo_mix = 0.0f;
        bp->ef_mix = 0.0f;
    }
}

static void fill_tone(float *buf, int n)
{
    for (int i = 0; i < n; ++i) {
        double v = 0.10 * sin(2.0 * M_PI * 100.0 * i / FS);
        buf[2 * i] = (float)v;
        buf[2 * i + 1] = (float)v;
    }
}

static void run_case(const HsPreset *init, const HsPreset *step, int smoothed,
                     float *out)
{
    HsState *st = malloc(sizeof(HsState));
    if (!st) { perror("malloc"); exit(2); }
    hs_init(st, FS, 2);
    if (smoothed) hs_apply_rt(st, init);
    else hs_apply(st, init);

    int pos = 0;
    while (pos < N) {
        int b = N - pos;
        if (b > BLK) b = BLK;
        if (pos == STEP_FRAME) {
            if (smoothed) hs_apply_rt(st, step);
            else hs_apply(st, step);
        }
        hs_process(st, out + (size_t)pos * 2, b);
        pos += b;
    }
    free(st);
}

static double max_adj(const float *buf, int start, int len)
{
    double m = 0.0;
    for (int i = start; i < start + len; ++i) {
        double d = fabs((double)buf[2 * i] - (double)buf[2 * i - 1]);
        if (d > m) m = d;
    }
    return m;
}

static double rms(const float *buf, int start, int len)
{
    double s = 0.0;
    for (int i = 0; i < len; ++i) {
        double v = buf[2 * (start + i)];
        s += v * v;
    }
    return 10.0 * log10(s / len + 1e-30);
}

static int finite_buf(const float *buf, int n)
{
    for (int i = 0; i < n; ++i)
        if (!isfinite(buf[i])) return 0;
    return 1;
}

static int check_case(const char *name, const HsPreset *init, const HsPreset *step,
                      int ratio_check, double tol_db)
{
    float *inst = malloc(sizeof(float) * 2 * N);
    float *sm = malloc(sizeof(float) * 2 * N);
    if (!inst || !sm) { perror("malloc"); exit(2); }
    fill_tone(inst, N);
    memcpy(sm, inst, sizeof(float) * 2 * N);

    run_case(init, step, 0, inst);
    run_case(init, step, 1, sm);

    int pre_bad = 0;
    double pre_max = 0.0;
    for (int i = 0; i < STEP_FRAME * 2; ++i) {
        double d = fabs((double)inst[i] - (double)sm[i]);
        if (d > pre_max) pre_max = d;
        if (inst[i] != sm[i]) pre_bad = 1;
    }

    double imax = max_adj(inst, STEP_FRAME, WINDOW);
    double smax = max_adj(sm, STEP_FRAME, WINDOW);
    double irms = rms(inst, N - TAIL, TAIL);
    double smrms = rms(sm, N - TAIL, TAIL);
    double dr = 20.0 * log10((smrms + 1e-30) / (irms + 1e-30));
    int ratio_ok = !ratio_check || (imax > 1e-6 && smax < 0.5 * imax);
    int ok = !pre_bad && finite_buf(inst, 2 * N) && finite_buf(sm, 2 * N) &&
             ratio_ok && fabs(dr) < tol_db;

    printf("%-34s instant_max_adj=%8.4f smoothed_max_adj=%8.4f ratio=%5.2f  "
           "final_dB=%+7.2f smoothed_final=%+7.2f  pre_diff=%g  %s\n",
           name, imax, smax, imax > 0 ? smax / imax : 0.0,
           irms, smrms, pre_max, ok ? "PASS" : "FAIL");
    if (pre_bad) printf("  !! pre-step outputs differ (max %g)\n", pre_max);
    if (ratio_check && imax <= 1e-6) printf("  !! step produced no measurable change\n");
    if (ratio_check && !(smax < 0.5 * imax)) printf("  !! smoothing did not reduce the step enough\n");
    if (fabs(dr) >= tol_db) printf("  !! final levels differ by %.2f dB\n", dr);
    free(inst);
    free(sm);
    return ok;
}

int main(void)
{
    int fails = 0;

    /* 1. feedback loop engagement: convergence/finiteness (the loop
     * build-up is gradual; the strong click cases are drive/output/mix) */
    HsPreset a0, a1;
    base_preset(&a0, HS_TUBE_CLEAN);
    a1 = a0;
    a0.band[0].feedback = 0.0f;
    a1.band[0].feedback = 0.5f;
    a0.band[0].fb_freq_hz = 100.0f;
    a1.band[0].fb_freq_hz = 100.0f;
    fails += !check_case("feedback 0 -> 0.5", &a0, &a1, 0, 0.5);

    HsPreset b0, b1;
    base_preset(&b0, HS_TUBE_CLEAN);
    b1 = b0;
    b0.band[0].bass_db = -12.0f;
    b1.band[0].bass_db = 12.0f;
    fails += !check_case("bass shelf -12 -> +12 dB", &b0, &b1, 0, 0.5);

    /* 2. waveshaper drive step (style stays the same) */
    HsPreset d0, d1;
    base_preset(&d0, HS_TUBE_JUICY);
    d1 = d0;
    d0.band[0].drive_db = 0.0f;
    d1.band[0].drive_db = 12.0f;
    fails += !check_case("drive 0 -> +12 dB", &d0, &d1, 1, 0.5);

    /* 3. output gain step */
    HsPreset g0, g1;
    base_preset(&g0, HS_TUBE_CLEAN);
    g1 = g0;
    g0.output_db = 0.0f;
    g1.output_db = -12.0f;
    fails += !check_case("output 0 -> -12 dB", &g0, &g1, 1, 0.5);

    /* 4. stereo lr -> ms: both paths must settle to the same level with
     * identical pre-step output (topology: instant in both) */
    HsPreset s0, s1;
    base_preset(&s0, HS_TUBE_CLEAN);
    s1 = s0;
    s1.stereo = HS_STEREO_MS;
    fails += !check_case("stereo lr -> ms", &s0, &s1, 0, 0.5);

    /* 4b. linear_phase off -> on: topology in both paths (instant re-apply,
     * FIR histories dropped), so pre-step output is identical and final
     * levels agree; the tone is 100 Hz, below the 800 Hz split, so the
     * FIR delay itself does not change the settled level. */
    HsPreset lp0, lp1;
    base_preset(&lp0, HS_TUBE_CLEAN);
    lp1 = lp0;
    lp1.linear_phase = HS_LINEAR_PHASE_ON;
    fails += !check_case("linear_phase off -> on", &lp0, &lp1, 0, 0.5);

    /* 5. per-band mix crossfade: convergence/finiteness (window is
     * wet/dry dominated, so no absolute max-delta requirement) */
    HsPreset m0, m1;
    base_preset(&m0, HS_TUBE_CLEAN);
    m1 = m0;
    m0.band[0].mix = 1.0f;
    m1.band[0].mix = 0.5f;
    fails += !check_case("band 0 mix 1.0 -> 0.5", &m0, &m1, 0, 0.5);

    /* 6. live LFO amount removal: at the step (16384 samples in, 2 Hz sine
     * at phase 0.683 -> lfo_value -0.91) the modulated drive sits near
     * 12 - 11 = 1 dB, so dropping the amount to 0 jumps it straight back
     * to 12 dB instantly, while the blended path slews the amount (and
     * with it the effective drive) to 0 over ~10 ms with the phase
     * running on. Both settle to the same static render. */
    HsPreset l0, l1;
    base_preset(&l0, HS_TUBE_JUICY);
    l1 = l0;
    l0.band[0].drive_db = 12.0f;
    l1.band[0].drive_db = 12.0f;
    l0.lfo_rate = 2.0f;
    l1.lfo_rate = 2.0f;
    l0.band[0].lfo = 1.0f;
    l1.band[0].lfo = 0.0f;
    fails += !check_case("band 0 lfo 1.0 -> 0", &l0, &l1, 1, 0.5);

    /* 7. live EF amount engagement: the envelope has been tracking the
     * band input all along (band 0 sees most of the 100 Hz tone at 0.10
     * peak -> ef_value ~0.67 once settled), so switching ef 0 -> 1 at
     * drive 12 raises the effective drive by ~8 dB in one step on the
     * instant path, while the rt path blends the amount (and with it
     * the effective drive) over ~10 ms. Both settle to the same render. */
    HsPreset e0, e1;
    base_preset(&e0, HS_TUBE_JUICY);
    e1 = e0;
    e0.band[0].drive_db = 12.0f;
    e1.band[0].drive_db = 12.0f;
    e0.band[0].ef = 0.0f;
    e1.band[0].ef = 1.0f;
    fails += !check_case("band 0 ef 0 -> 1.0", &e0, &e1, 1, 0.5);

    /* 8. live EF -> mix engagement: the envelope has been tracking the
     * 100 Hz band-0 tone all along (ef_value ~0.67 settled, as in case 7),
     * so at base mix 0 raising ef_mix 0 -> 1 jumps the effective mix to
     * ~0.67 instantly, while the rt path blends the amount over ~10 ms
     * (the EF mix term rides the same boundary cache as EF drive).
     * Both settle to the same render. */
    HsPreset em0, em1;
    base_preset(&em0, HS_TUBE_JUICY);
    em1 = em0;
    em0.band[0].drive_db = 12.0f;
    em1.band[0].drive_db = 12.0f;
    em0.band[0].mix = 0.0f;
    em1.band[0].mix = 0.0f;
    em0.band[0].ef_mix = 0.0f;
    em1.band[0].ef_mix = 1.0f;
    fails += !check_case("band 0 ef_mix 0 -> 1.0", &em0, &em1, 1, 0.5);

    /* 9. live LFO -> mix removal: at the step (16384 samples in, 1 Hz
     * sine at phase 0.341 -> lfo_value +0.84) the effective mix sits at
     * clamp(0 + 0.84) = 0.84, so dropping lfo_mix to 0 jumps it straight
     * back to the base 0 instantly (amount 0 makes the instant path's
     * phase reset irrelevant), while the blended path slews the amount
     * to 0 over ~10 ms with the phase running on. Both settle static. */
    HsPreset lm0, lm1;
    base_preset(&lm0, HS_TUBE_JUICY);
    lm1 = lm0;
    lm0.band[0].drive_db = 12.0f;
    lm1.band[0].drive_db = 12.0f;
    lm0.band[0].mix = 0.0f;
    lm1.band[0].mix = 0.0f;
    lm0.lfo_rate = 1.0f;
    lm1.lfo_rate = 1.0f;
    lm0.band[0].lfo_mix = 1.0f;
    lm1.band[0].lfo_mix = 0.0f;
    fails += !check_case("band 0 lfo_mix 1.0 -> 0", &lm0, &lm1, 1, 0.5);

    /* 10. a live bands 1 -> 4 switch must not replay stale per-band state:
     * bands 1..3 (and the splits/allpasses they use) are frozen, not
     * advanced, while bands = 1 runs. Fill all four bands with a loud
     * tone, drop to bands = 1 and run silence for a second, then raise to
     * 4 on silence: the tail must stay silent (before the reset the
     * re-activated chains burst out at peak ~0.38). */
    {
        HsState *st = malloc(sizeof(HsState));
        if (!st) { perror("malloc"); exit(2); }
        HsPreset q;
        base_preset(&q, HS_TUBE_JUICY);
        q.bands = 4;
        q.oversample = 1;
        q.cross_hz[0] = 300.0f; q.cross_hz[1] = 1200.0f; q.cross_hz[2] = 4000.0f;
        for (int b = 0; b < 4; ++b) { q.band[b].drive_db = 18.0f; q.band[b].mix = 1.0f; }
        hs_init(st, FS, 2);
        hs_apply(st, &q);
        hs_apply_rt(st, &q);
        const int blk = 64;
        float *buf = malloc(sizeof(float) * 2 * blk);
        if (!buf) { perror("malloc"); exit(2); }
        for (int k = 0; k < 750; ++k) {
            for (int n = 0; n < blk; ++n) {
                float v = 0.5f * (float)sin(2.0 * M_PI * 1000.0 * (k * blk + n) / FS);
                buf[2 * n] = buf[2 * n + 1] = v;
            }
            hs_process(st, buf, blk);
        }
        HsPreset one = q;
        one.bands = 1;
        hs_apply_rt(st, &one);
        for (int k = 0; k < 750; ++k) {
            memset(buf, 0, sizeof(float) * 2 * blk);
            hs_process(st, buf, blk);
        }
        HsPreset back = q;
        back.bands = 4;
        hs_apply_rt(st, &back);
        float peak = 0.0f;
        for (int k = 0; k < 64; ++k) {
            memset(buf, 0, sizeof(float) * 2 * blk);
            hs_process(st, buf, blk);
            for (int i = 0; i < 2 * blk; ++i) {
                float a = fabsf(buf[i]);
                if (a > peak) peak = a;
            }
        }
        int ok = peak < 1e-4f;
        printf("%-34s silence tail peak=%.6f  %s\n",
               "bands 1 -> 4 stale state", (double)peak, ok ? "PASS" : "FAIL");
        if (!ok) {
            ++fails;
            printf("  !! bands 1 -> 4 replayed stale per-band audio\n");
        }
        free(buf);
        free(st);
    }

    /* 11. a live bands 4 -> 2 -> 4 round trip must not replay stale
     * alignment-allpass state: band 0 keeps running through bands = 2,
     * so the split-2 allpasses it passes through (s->ap[0][2]) are frozen
     * while bands = 2 (only split 0 is live) and must be cleared on the
     * way back. Before the ap[band][split] fix this burst at peak ~0.024
     * on silence (the 1 -> 4 case above cleaned every band, masking it). */
    {
        HsState *st = malloc(sizeof(HsState));
        if (!st) { perror("malloc"); exit(2); }
        HsPreset q;
        base_preset(&q, HS_TUBE_JUICY);
        q.bands = 4;
        q.oversample = 1;
        q.cross_hz[0] = 300.0f; q.cross_hz[1] = 1200.0f; q.cross_hz[2] = 4000.0f;
        for (int b = 0; b < 4; ++b) { q.band[b].drive_db = 18.0f; q.band[b].mix = 1.0f; }
        hs_init(st, FS, 2);
        hs_apply(st, &q);
        hs_apply_rt(st, &q);
        const int blk = 64;
        float *buf = malloc(sizeof(float) * 2 * blk);
        if (!buf) { perror("malloc"); exit(2); }
        double ph = 0.0;
        for (int k = 0; k < 750; ++k) {
            for (int n = 0; n < blk; ++n) {
                float v = 0.5f * (float)sin(ph);
                ph += 2.0 * M_PI * 1000.0 / FS;
                buf[2 * n] = buf[2 * n + 1] = v;
            }
            hs_process(st, buf, blk);
        }
        HsPreset two = q;
        two.bands = 2;
        hs_apply_rt(st, &two);
        for (int k = 0; k < 750; ++k) {
            memset(buf, 0, sizeof(float) * 2 * blk);
            hs_process(st, buf, blk);
        }
        HsPreset back = q;
        back.bands = 4;
        hs_apply_rt(st, &back);
        float peak = 0.0f;
        for (int k = 0; k < 64; ++k) {
            memset(buf, 0, sizeof(float) * 2 * blk);
            hs_process(st, buf, blk);
            for (int i = 0; i < 2 * blk; ++i) {
                float a = fabsf(buf[i]);
                if (a > peak) peak = a;
            }
        }
        int ok = peak < 1e-4f;
        printf("%-34s silence tail peak=%.6f  %s\n",
               "bands 4 -> 2 -> 4 stale ap", (double)peak, ok ? "PASS" : "FAIL");
        if (!ok) {
            ++fails;
            printf("  !! bands 4 -> 2 -> 4 replayed stale allpass audio\n");
        }
        free(buf);
        free(st);
    }

    printf("\n%s (%d failure%s)\n", fails ? "HS SMOOTH CHECK FAILED" : "all hurusat smoothing checks passed",
           fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}