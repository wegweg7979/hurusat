/* hurusat_cli.c - offline renderer for the multiband saturator.
 *
 *   hurusat [options] IN OUT         render a file through ffmpeg
 *   hurusat --raw [options]          f32le stereo stdin -> stdout
 *   hurusat --print-config [opts]    show the effective preset
 *   hurusat --list-models | --list-presets
 *
 * Options override the preset (or default) fields:
 *   --preset NAME | --config FILE
 *   --bands N   --style NAME   --drive DB   --mix 0..1
 *   --tone bass,mid,treble,presence (dB)
 *   --level DB  --output DB  --cross "f1,f2,.."  --oversample 1|2|4|8
 *   --solo N    --rate HZ
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hurusat_dsp.h"

static void usage(FILE *out)
{
    fprintf(out,
        "Usage: hurusat [options] IN OUT | --raw [options] | --print-config [options]\n"
        "  --preset NAME      preset (./presets/NAME.sat or ~/.config/hurusat/presets)\n"
        "  --config FILE      preset file path\n"
        "  --bands N          1..6 bands (overrides preset, band0 settings copied)\n"
        "  --style NAME       distortion style for band 0\n"
        "  --drive DB         drive for band 0 (0..36)\n"
        "  --mix 0..1         band 0 dry/wet\n"
        "  --tone b,m,t,p     band 0 bass,mid,treble,presence in dB (-15..15)\n"
        "  --level DB         band 0 level (dB)\n"
        "  --output DB        output gain (dB)\n"
        "  --cross f1,f2,..   crossover frequencies between bands\n"
        "  --oversample N     1, 2, 4 or 8\n"
        "  --solo N           solo band N (-1 none)\n"
        "  --rate HZ          sample rate for --raw / decode (default 48000)\n"
        "  --raw              raw f32le stereo on stdin -> stdout\n"
        "  --print-config     print the effective preset and exit\n"
        "  --list-models      list distortion styles\n"
        "  --list-presets     list preset names\n");
}

static void list_presets(void)
{
    const char *xdg = getenv("XDG_CONFIG_HOME");
    char dir[512];
    if (xdg && *xdg) snprintf(dir, sizeof(dir), "%s/hurusat/presets", xdg);
    else snprintf(dir, sizeof(dir), "%s/.config/hurusat/presets",
                  getenv("HOME") ? getenv("HOME") : ".");
    char cmd[700];
    snprintf(cmd, sizeof(cmd),
             "for d in presets '%s'; do ls -1 \"$d\" 2>/dev/null; done | "
             "sed -n 's/\\.sat$//p' | sort -u", dir);
    (void)system(cmd);
}

static void print_line(const char *line, void *ud)
{
    (void)ud;
    puts(line);
}

static int parse_floats(const char *s, float *out, int max)
{
    int n = 0;
    char *end = NULL;
    while (*s && n < max) {
        char *next = NULL;
        double v = strtod(s, &next);
        if (next == s) break;
        out[n++] = (float)v;
        s = next;
        while (*s == ' ' || *s == ',') s++;
        (void)end;
    }
    return n;
}

static int process_raw(HsState *st, FILE *in, FILE *out, int ch)
{
    float buf[512 * 2];
    for (;;) {
        size_t got = fread(buf, sizeof(float), 512 * (size_t)ch, in);
        if (got == 0) break;
        int frames = (int)(got / (size_t)ch);
        if (frames <= 0) break;
        hs_process(st, buf, frames);
        if (fwrite(buf, sizeof(float), (size_t)frames * (size_t)ch, out) !=
            (size_t)frames * (size_t)ch)
            return -1;
    }
    return 0;
}

int main(int argc, char *argv[])
{
    const char *preset = NULL, *cfg = NULL;
    int raw = 0, show = 0, list_models = 0, list = 0, fs = 48000;
    const char *pos[4] = {0};
    int npos = 0;

    HsPreset p;
    hs_preset_default(&p);

    /* first pass: load base preset so overrides apply on top */
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--preset") && i + 1 < argc) preset = argv[++i];
        else if (!strcmp(argv[i], "--config") && i + 1 < argc) cfg = argv[++i];
    }
    if (preset || cfg) {
        char path[600];
        if (!cfg) {
            if (hs_preset_path(preset, path, sizeof(path)) != 0) {
                fprintf(stderr, "hurusat: preset '%s' not found\n", preset);
                return 1;
            }
            cfg = path;
        }
        char err[256] = "";
        if (hs_preset_parse_file(cfg, &p, err, sizeof(err)) != 0) {
            fprintf(stderr, "hurusat: %s\n", err);
            return 1;
        }
    }

    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--preset") || !strcmp(argv[i], "--config")) { i++; continue; }
        if (!strcmp(argv[i], "--style") && i + 1 < argc) {
            int s = hs_style_from_name(argv[++i]);
            if (s < 0) { fprintf(stderr, "hurusat: unknown style\n"); return 2; }
            p.band[0].style = s;
        } else if (!strcmp(argv[i], "--drive") && i + 1 < argc) {
            p.band[0].drive_db = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--mix") && i + 1 < argc) {
            p.band[0].mix = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--level") && i + 1 < argc) {
            p.band[0].level_db = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--output") && i + 1 < argc) {
            p.output_db = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--solo") && i + 1 < argc) {
            p.solo = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--bands") && i + 1 < argc) {
            int nb = atoi(argv[++i]);
            if (nb < 1) nb = 1;
            if (nb > HS_MAX_BANDS) nb = HS_MAX_BANDS;
            int old = p.bands;
            for (int b = old; b < nb; ++b) p.band[b] = p.band[old - 1];
            p.bands = nb;
        } else if (!strcmp(argv[i], "--tone") && i + 1 < argc) {
            float t[4] = {0};
            int n = parse_floats(argv[++i], t, 4);
            if (n >= 1) p.band[0].bass_db = t[0];
            if (n >= 2) p.band[0].mid_db = t[1];
            if (n >= 3) p.band[0].treble_db = t[2];
            if (n >= 4) p.band[0].pres_db = t[3];
        } else if (!strcmp(argv[i], "--cross") && i + 1 < argc) {
            float c[HS_MAX_SPLITS];
            int n = parse_floats(argv[++i], c, HS_MAX_SPLITS);
            for (int k = 0; k < n; ++k) p.cross_hz[k] = c[k];
        } else if (!strcmp(argv[i], "--oversample") && i + 1 < argc) {
            p.oversample = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--rate") && i + 1 < argc) {
            fs = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--raw")) raw = 1;
        else if (!strcmp(argv[i], "--print-config")) show = 1;
        else if (!strcmp(argv[i], "--list-models")) list_models = 1;
        else if (!strcmp(argv[i], "--list-presets")) list = 1;
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage(stdout); return 0; }
        else if (argv[i][0] == '-') { usage(stderr); return 2; }
        else if (npos < 4) pos[npos++] = argv[i];
        else { usage(stderr); return 2; }
    }
    if (list_models) {
        for (int i = 0; i < HS_STYLE_COUNT; ++i)
            printf("%-13s %s\n", hs_style_name(i), hs_style_desc(i));
        return 0;
    }
    if (list) { list_presets(); return 0; }
    if (show) {
        hs_preset_clamp(&p);
        hs_preset_print(&p, print_line, NULL);
        return 0;
    }
    if (!raw && npos != 2) { usage(stderr); return 2; }

    hs_preset_clamp(&p);
    HsState st;
    hs_init(&st, fs, 2);
    hs_apply(&st, &p);

    if (raw) return process_raw(&st, stdin, stdout, 2) == 0 ? 0 : 1;

    char cmd[2048];
    snprintf(cmd, sizeof(cmd),
             "ffmpeg -v error -nostdin -i '%s' -f f32le -acodec pcm_f32le -ac 2 -ar %d -",
             pos[0], fs);
    FILE *pin = popen(cmd, "r");
    if (!pin) { fprintf(stderr, "hurusat: cannot start ffmpeg\n"); return 1; }
    snprintf(cmd, sizeof(cmd),
             "ffmpeg -v error -nostdin -y -f f32le -ar %d -ac 2 -i - '%s'",
             fs, pos[1]);
    FILE *pout = popen(cmd, "w");
    if (!pout) { pclose(pin); fprintf(stderr, "hurusat: cannot start ffmpeg\n"); return 1; }
    int rc = process_raw(&st, pin, pout, 2);
    if (pclose(pin) != 0) rc = -1;
    if (pclose(pout) != 0) rc = -1;
    return rc == 0 ? 0 : 1;
}
