/* hurusat_models.c - distortion style transfer curves.
 *
 * Clean-room behavioural approximations by family. Each raw curve has
 * raw(0) == 0; asymmetric curves may leave a DC offset, which the band's DC
 * blocker removes. Output is normalised by raw(1) and a drive-dependent makeup
 * so the perceived level stays roughly constant as Drive goes up.
 */
#include "hurusat_dsp.h"

#include <math.h>
#include <string.h>

typedef struct {
    const char *name;
    const char *desc;
    float makeup_exp; /* output *= drive_lin^-makeup_exp */
} HsStyleInfo;

static const HsStyleInfo styles[HS_STYLE_COUNT] = {
    { "clean",        "identity (gain staging / tests)",          0.0f },
    { "tube_clean",   "subtle mastering tube, 2nd harmonic",      0.0f },
    { "tube_juicy",   "hot asymmetric tube, rich even harmonics", 0.0f },
    { "tape_warm",    "warm soft-knee tape",                      0.0f },
    { "tape_extreme", "pushed tape, hard knee",                   0.0f },
    { "amp_us",       "American amp, smooth crunch",              0.0f },
    { "amp_uk",       "British amp, bright scream",               0.0f },
    { "trans_subtle", "subtle transformer colour",                0.0f },
    { "trans_warm",   "saturated transformer",                    0.62f },
    { "foldback",     "triangle wave folding",                    0.3f },
    { "rectify",      "full-wave rectify + soft clip",            0.3f },
    { "destroy",      "bit crush + sample-rate reduction + clip", 0.3f },
};

static float raw_shape(int style, float u, HsShaperState *st, float drive_db)
{
    switch (style) {
    case HS_CLEAN:
        return u;
    case HS_TUBE_CLEAN:
        return tanhf(0.9f * u + 0.12f) - tanhf(0.12f);
    case HS_TUBE_JUICY:
        return tanhf(1.8f * u + 0.45f) - tanhf(0.45f);
    case HS_TAPE_WARM: {
        float v = u + 0.08f;
        float c0 = 0.08f * (27.0f + 0.0064f) / (27.0f + 9.0f * 0.0064f);
        return v * (27.0f + v * v) / (27.0f + 9.0f * v * v) - c0;
    }
    case HS_TAPE_EXTREME: {
        float w = tanhf(1.2f * u);
        return tanhf(2.5f * w);
    }
    case HS_AMP_US:
        return tanhf(2.2f * u + 0.25f) - tanhf(0.25f);
    case HS_AMP_UK:
        return tanhf(3.2f * u + 0.15f) - tanhf(0.15f);
    case HS_TRANS_SUBTLE: {
        float w = tanhf(0.8f * u);
        return w + 0.22f * w * w - 0.10f * w * w * w;
    }
    case HS_TRANS_WARM: {
        float w = tanhf(1.3f * u);
        return w + 0.32f * w * w - 0.12f * w * w * w;
    }
    case HS_FOLDBACK: {
        float v = 2.0f * u; /* fold starts at |u| = 0.5 */
        float t = fmodf(v + 1.0f, 4.0f);
        if (t < 0.0f) t += 4.0f;
        return (fabsf(t - 2.0f) - 1.0f) * 0.5f;
    }
    case HS_RECTIFY: {
        float s = tanhf(1.8f * u);
        return 2.0f * fabsf(s) - 0.6f;
    }
    case HS_DESTROY: {
        /* Bits fall and the sample rate drops as drive rises; state holds the
         * last held sample. drive in 0..36 dB. */
        int bits = (int)(12.0f - drive_db / 3.5f);
        if (bits < 2) bits = 2;
        if (bits > 12) bits = 12;
        int hold = 1 + (int)(drive_db / 6.0f);
        if (hold > 8) hold = 8;
        if (!st) return tanhf(2.0f * u);
        if (st->cnt <= 0) {
            float step = 2.0f / (float)(1 << bits);
            float q = floorf(u / step + 0.5f) * step;
            st->hold = tanhf(2.0f * q);
            st->cnt = hold;
        }
        st->cnt--;
        return st->hold;
    }
    default:
        return tanhf(u);
    }
}

/* Per-style small-signal slope (measured once) and makeup exponent.
 * Output = raw(u)/slope * drive_lin^-exp: unity gain at drive 0 for small
 * signals; exp is chosen so a mid-level signal stays roughly level as drive
 * rises (slope-1 shapers get ~0.65, steep shapers much less). */
static float g_slope[HS_STYLE_COUNT];
static float g_exp[HS_STYLE_COUNT];
static int g_norm_ready;

static void ensure_norm(void)
{
    if (g_norm_ready) return;
    for (int i = 0; i < HS_STYLE_COUNT; ++i) {
        if (i == HS_CLEAN) { g_slope[i] = 1.0f; g_exp[i] = 0.0f; continue; }
        if (i == HS_DESTROY) {
            g_slope[i] = 2.0f; /* tanh(2q) near zero */
        } else {
            const float h = 1e-4f;
            float s = (raw_shape(i, h, NULL, 0.0f) - raw_shape(i, -h, NULL, 0.0f)) / (2.0f * h);
            g_slope[i] = fabsf(s) > 1e-4f ? s : 1.0f;
        }
        float raw1 = fabsf(raw_shape(i, 1.0f, NULL, 0.0f));
        float e = raw1 > 1e-4f
            ? logf(raw1 / (0.25f * fabsf(g_slope[i]))) / logf(4.0f)
            : 0.25f;
        if (e < 0.05f) e = 0.05f;
        if (e > 0.8f) e = 0.8f;
        g_exp[i] = e;
    }
    g_norm_ready = 1;
}

float hs_shape(int style, float u, HsShaperState *st, float drive_db)
{
    ensure_norm();
    if (style < 0 || style >= HS_STYLE_COUNT) style = HS_TUBE_CLEAN;
    if (style == HS_CLEAN) return u;
    float raw = raw_shape(style, u, st, drive_db);
    float drive_lin = powf(10.0f, drive_db / 20.0f);
    float exp = styles[style].makeup_exp > 0.0f ? styles[style].makeup_exp : g_exp[style];
    float makeup = 1.0f / powf(drive_lin, exp);
    return raw / g_slope[style] * makeup;
}

const char *hs_style_name(int style)
{
    if (style < 0 || style >= HS_STYLE_COUNT) return "?";
    return styles[style].name;
}

const char *hs_style_desc(int style)
{
    if (style < 0 || style >= HS_STYLE_COUNT) return "";
    return styles[style].desc;
}

int hs_style_from_name(const char *name)
{
    for (int i = 0; i < HS_STYLE_COUNT; ++i)
        if (!strcmp(styles[i].name, name)) return i;
    return -1;
}
