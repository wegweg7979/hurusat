/* hurusat_presets.c - preset struct defaults, text parser, lookup. */
#include "hurusat_dsp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

static float clampf(float x, float lo, float hi)
{
    if (!(x == x)) return lo; /* NaN */
    return x < lo ? lo : (x > hi ? hi : x);
}

void hs_preset_default(HsPreset *p)
{
    memset(p, 0, sizeof(*p));
    p->bands = 1;
    p->oversample = 4;
    p->slope = 24;
    p->stereo = HS_STEREO_LR;
    p->linear_phase = HS_LINEAR_PHASE_OFF;
    p->lfo_rate = 1.0f;
    p->lfo_shape = HS_LFO_SINE;
    p->ef_attack_ms = 10.0f;
    p->ef_release_ms = 150.0f;
    p->output_db = 0.0f;
    p->solo = -1;
    for (int i = 0; i < HS_MAX_SPLITS; ++i) p->cross_hz[i] = 0.0f;
    p->cross_hz[0] = 120.0f;
    p->cross_hz[1] = 600.0f;
    p->cross_hz[2] = 2500.0f;
    p->cross_hz[3] = 8000.0f;
    p->cross_hz[4] = 12000.0f;
    for (int b = 0; b < HS_MAX_BANDS; ++b) {
        HsBandParam *bp = &p->band[b];
        bp->style = HS_TUBE_CLEAN;
        bp->drive_db = 6.0f;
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

void hs_preset_clamp(HsPreset *p)
{
    if (p->bands < 1) p->bands = 1;
    if (p->bands > HS_MAX_BANDS) p->bands = HS_MAX_BANDS;
    if (p->oversample != 1 && p->oversample != 2 && p->oversample != 4 &&
        p->oversample != 8)
        p->oversample = 4;
    if (p->slope != 12 && p->slope != 24 && p->slope != 48)
        p->slope = 24;
    if (p->stereo != HS_STEREO_LR && p->stereo != HS_STEREO_MS)
        p->stereo = HS_STEREO_LR;
    if (p->linear_phase != HS_LINEAR_PHASE_ON)
        p->linear_phase = HS_LINEAR_PHASE_OFF;
    p->lfo_rate = clampf(p->lfo_rate, 0.05f, 20.0f);
    if (p->lfo_shape < HS_LFO_SINE || p->lfo_shape > HS_LFO_SQUARE)
        p->lfo_shape = HS_LFO_SINE;
    p->ef_attack_ms = clampf(p->ef_attack_ms, 0.5f, 100.0f);
    p->ef_release_ms = clampf(p->ef_release_ms, 1.0f, 2000.0f);
    p->output_db = clampf(p->output_db, -60.0f, 18.0f);
    if (p->solo < -1 || p->solo >= p->bands) p->solo = -1;
    float prev = 20.0f;
    for (int s = 0; s < p->bands - 1; ++s) {
        float f = p->cross_hz[s];
        if (!(f > prev)) f = prev * 2.0f; /* keep splits ordered and increasing */
        if (f > 20000.0f) f = 20000.0f;
        p->cross_hz[s] = f;
        prev = f;
    }
    for (int b = 0; b < HS_MAX_BANDS; ++b) {
        HsBandParam *bp = &p->band[b];
        if (bp->style < 0 || bp->style >= HS_STYLE_COUNT) bp->style = HS_TUBE_CLEAN;
        bp->drive_db = clampf(bp->drive_db, 0.0f, 36.0f);
        bp->mix = clampf(bp->mix, 0.0f, 1.0f);
        bp->bass_db = clampf(bp->bass_db, -15.0f, 15.0f);
        bp->mid_db = clampf(bp->mid_db, -15.0f, 15.0f);
        bp->treble_db = clampf(bp->treble_db, -15.0f, 15.0f);
        bp->pres_db = clampf(bp->pres_db, -15.0f, 15.0f);
        bp->level_db = clampf(bp->level_db, -60.0f, 18.0f);
        bp->feedback = clampf(bp->feedback, 0.0f, 0.95f);
        bp->fb_freq_hz = clampf(bp->fb_freq_hz, 80.0f, 8000.0f);
        bp->dyn = clampf(bp->dyn, -1.0f, 1.0f);
        bp->dyn_thresh_db = clampf(bp->dyn_thresh_db, -60.0f, 0.0f);
        bp->dyn_attack_ms = clampf(bp->dyn_attack_ms, 0.5f, 100.0f);
        bp->dyn_release_ms = clampf(bp->dyn_release_ms, 5.0f, 2000.0f);
        bp->lfo = clampf(bp->lfo, -1.0f, 1.0f);
        bp->ef = clampf(bp->ef, -1.0f, 1.0f);
        bp->lfo_mix = clampf(bp->lfo_mix, -1.0f, 1.0f);
        bp->ef_mix = clampf(bp->ef_mix, -1.0f, 1.0f);
    }
}

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

int hs_preset_parse_file(const char *path, HsPreset *p, char *err, size_t errn)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        if (err) snprintf(err, errn, "cannot open %s", path);
        return -1;
    }
    hs_preset_default(p);
    int nbands = 0;
    char line[512];
    int lineno = 0;
    while (fgets(line, sizeof(line), f)) {
        lineno++;
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char *s = trim(line);
        if (!*s) continue;
        char *eq = strchr(s, '=');
        if (!eq) {
            if (err) snprintf(err, errn, "%s:%d: expected key = value", path, lineno);
            fclose(f);
            return -1;
        }
        *eq = 0;
        char *key = trim(s);
        char *val = trim(eq + 1);

        if (!strcmp(key, "cross")) {
            char *save = NULL;
            int i = 0;
            for (char *tok = strtok_r(val, " ,", &save); tok && i < HS_MAX_SPLITS;
                 tok = strtok_r(NULL, " ,", &save), ++i) {
                p->cross_hz[i] = (float)atof(tok);
            }
            /* fill unspecified splits up to the 12 kHz top end */
            while (i < HS_MAX_SPLITS) {
                float prev = i > 0 ? p->cross_hz[i - 1] : 40.0f;
                p->cross_hz[i] = prev > 0 ? prev * 2.0f : 80.0f;
                i++;
            }
        } else if (!strcmp(key, "oversample")) {
            p->oversample = atoi(val);
        } else if (!strcmp(key, "slope")) {
            p->slope = atoi(val);
        } else if (!strcmp(key, "stereo")) {
            p->stereo = !strcmp(val, "ms") ? HS_STEREO_MS : HS_STEREO_LR;
        } else if (!strcmp(key, "linear_phase")) {
            p->linear_phase = !strcmp(val, "on") ? HS_LINEAR_PHASE_ON
                                                 : HS_LINEAR_PHASE_OFF;
        } else if (!strcmp(key, "lfo_rate")) {
            p->lfo_rate = (float)atof(val);
        } else if (!strcmp(key, "lfo_shape")) {
            p->lfo_shape = !strcmp(val, "tri") ? HS_LFO_TRI
                         : !strcmp(val, "saw") ? HS_LFO_SAW
                         : !strcmp(val, "square") ? HS_LFO_SQUARE
                                                  : HS_LFO_SINE;
        } else if (!strcmp(key, "ef_attack_ms")) {
            p->ef_attack_ms = (float)atof(val);
        } else if (!strcmp(key, "ef_release_ms")) {
            p->ef_release_ms = (float)atof(val);
        } else if (!strcmp(key, "output")) {
            p->output_db = (float)atof(val);
        } else if (!strcmp(key, "solo")) {
            p->solo = atoi(val);
        } else if (!strcmp(key, "band")) {
            if (nbands >= HS_MAX_BANDS) {
                if (err) snprintf(err, errn, "%s:%d: too many bands (max %d)",
                                  path, lineno, HS_MAX_BANDS);
                fclose(f);
                return -1;
            }
            char st[64];
            float d = 6, m = 1, ba = 0, mi = 0, tr = 0, pr = 0, lv = 0;
            /* optional extension fields:
             * feedback fb_freq dyn thresh att rel lfo ef lfo_mix ef_mix */
            float fb = 0, fbf = 1200, dy = 0, dt = -24, da = 5, dr = 120, lf = 0, ef = 0;
            float lm = 0, em = 0;
            int got = sscanf(val,
                             "%63s %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f",
                             st, &d, &m, &ba, &mi, &tr, &pr, &lv,
                             &fb, &fbf, &dy, &dt, &da, &dr, &lf, &ef, &lm, &em);
            if (got < 1) {
                if (err) snprintf(err, errn, "%s:%d: band needs a style", path, lineno);
                fclose(f);
                return -1;
            }
            int style = hs_style_from_name(st);
            if (style < 0) {
                if (err) snprintf(err, errn, "%s:%d: unknown style '%s'", path, lineno, st);
                fclose(f);
                return -1;
            }
            HsBandParam *bp = &p->band[nbands++];
            bp->style = style;
            bp->drive_db = d;
            bp->mix = m;
            bp->bass_db = ba;
            bp->mid_db = mi;
            bp->treble_db = tr;
            bp->pres_db = pr;
            bp->level_db = lv;
            bp->feedback = fb;
            bp->fb_freq_hz = fbf;
            bp->dyn = dy;
            bp->dyn_thresh_db = dt;
            bp->dyn_attack_ms = da;
            bp->dyn_release_ms = dr;
            bp->lfo = lf;
            bp->ef = ef;
            bp->lfo_mix = lm;
            bp->ef_mix = em;
        } else {
            if (err) snprintf(err, errn, "%s:%d: unknown key '%s'", path, lineno, key);
            fclose(f);
            return -1;
        }
    }
    fclose(f);
    if (nbands > 0) p->bands = nbands;
    hs_preset_clamp(p);
    return 0;
}

int hs_preset_path(const char *name, char *buf, size_t n)
{
    if (strchr(name, '/')) { /* explicit path */
        snprintf(buf, n, "%s", name);
        return 0;
    }
    snprintf(buf, n, "presets/%s.sat", name);
    FILE *f = fopen(buf, "r");
    if (f) { fclose(f); return 0; }
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg)
        snprintf(buf, n, "%s/hurusat/presets/%s.sat", xdg, name);
    else
        snprintf(buf, n, "%s/.config/hurusat/presets/%s.sat",
                 getenv("HOME") ? getenv("HOME") : ".", name);
    f = fopen(buf, "r");
    if (f) { fclose(f); return 0; }
    return -1;
}

/* "%.3f" with trailing zeros trimmed (1.0, 2.5, 0.05, 150) */
static void fmt_trim3(char *buf, size_t n, float v)
{
    snprintf(buf, n, "%.3f", (double)v);
    char *dot = strchr(buf, '.');
    if (dot) {
        char *e = buf + strlen(buf) - 1;
        while (e > dot + 1 && *e == '0') *e-- = 0;
    }
}

void hs_preset_print(const HsPreset *p, void (*out)(const char *line, void *ud),
                     void *ud)
{
    char line[512];
    snprintf(line, sizeof(line), "oversample = %d", p->oversample);
    out(line, ud);
    snprintf(line, sizeof(line), "slope = %d", p->slope);
    out(line, ud);
    snprintf(line, sizeof(line), "stereo = %s",
             p->stereo == HS_STEREO_MS ? "ms" : "lr");
    out(line, ud);
    snprintf(line, sizeof(line), "linear_phase = %s",
             p->linear_phase == HS_LINEAR_PHASE_ON ? "on" : "off");
    out(line, ud);
    char num[32];
    fmt_trim3(num, sizeof(num), p->lfo_rate);
    snprintf(line, sizeof(line), "lfo_rate = %s", num);
    out(line, ud);
    snprintf(line, sizeof(line), "lfo_shape = %s",
             p->lfo_shape == HS_LFO_TRI    ? "tri"
             : p->lfo_shape == HS_LFO_SAW     ? "saw"
             : p->lfo_shape == HS_LFO_SQUARE ? "square"
                                             : "sine");
    out(line, ud);
    fmt_trim3(num, sizeof(num), p->ef_attack_ms);
    snprintf(line, sizeof(line), "ef_attack_ms = %s", num);
    out(line, ud);
    fmt_trim3(num, sizeof(num), p->ef_release_ms);
    snprintf(line, sizeof(line), "ef_release_ms = %s", num);
    out(line, ud);
    snprintf(line, sizeof(line), "output = %.1f", p->output_db);
    out(line, ud);
    if (p->solo >= 0) {
        snprintf(line, sizeof(line), "solo = %d", p->solo);
        out(line, ud);
    }
    char cross[128];
    size_t pos = 0;
    for (int i = 0; i < p->bands - 1 && i < HS_MAX_SPLITS; ++i)
        pos += (size_t)snprintf(cross + pos, sizeof(cross) - pos, "%s%.0f",
                                i ? " " : "", p->cross_hz[i]);
    snprintf(line, sizeof(line), "cross = %s", cross);
    out(line, ud);
    for (int b = 0; b < p->bands; ++b) {
        const HsBandParam *bp = &p->band[b];
        snprintf(line, sizeof(line),
                 "band = %s %.1f %.2f %.1f %.1f %.1f %.1f %.1f "
                 "%.3f %.0f %.2f %.1f %.1f %.1f %.2f %.2f %.2f %.2f",
                 hs_style_name(bp->style), bp->drive_db, bp->mix, bp->bass_db,
                 bp->mid_db, bp->treble_db, bp->pres_db, bp->level_db,
                 bp->feedback, bp->fb_freq_hz, bp->dyn, bp->dyn_thresh_db,
                 bp->dyn_attack_ms, bp->dyn_release_ms, bp->lfo, bp->ef,
                 bp->lfo_mix, bp->ef_mix);
        out(line, ud);
    }
}

static void save_line(const char *line, void *ud)
{
    fprintf((FILE *)ud, "%s\n", line);
}

int hs_preset_save_file(const char *path, const HsPreset *p)
{
    if (!path || !p) return -1;
    HsPreset tmp = *p;
    hs_preset_clamp(&tmp);
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    hs_preset_print(&tmp, save_line, f);
    return fclose(f) == 0 ? 0 : -1;
}
