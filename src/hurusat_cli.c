/* hurusat_cli.c - offline renderer for the multiband saturator.
 *
 *   hurusat [options] IN OUT         render a file through ffmpeg
 *   hurusat --raw [options]          f32le stereo stdin -> stdout
 *   hurusat --emit-conf [--plugin PATH] [--target NAME]   PipeWire filter-chain block
        "  --input NAME       source node to tap instead of the virtual sink\n"
        "                     (\"system\", the default, presents the sink)\n"
 *   hurusat --print-config [opts]    show the effective preset
 *   hurusat --list-models | --list-presets
 *
 * Options override the preset (or default) fields:
 *   --preset NAME | --config FILE
 *   --bands N   --style NAME   --drive DB   --mix 0..1
 *   --tone bass,mid,treble,presence (dB)
 *   --level DB  --output DB  --cross "f1,f2,.."  --oversample 1|2|4|8
 *   --slope 12|24|48 (crossover slope dB/oct)
 *   --stereo lr|ms (run the chain on L/R or on mid/side)
 *   --linear-phase on|off (zero-phase FIR crossover tree)
 *   --solo N    --rate HZ
 *   --feedback 0..0.95  --fb-freq HZ  --dynamics -1..1
 *   --dyn-thresh DB  --dyn-att MS  --dyn-rel MS
 *   --lfo -1..1  --lfo-rate HZ  --lfo-shape sine|tri|saw|square
 *   --ef -1..1  --ef-attack MS  --ef-release MS
 *   --lfo-mix -1..1  --ef-mix -1..1 (LFO/EF -> band 0 mix amounts)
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
        "  --feedback 0..0.95 band 0 feedback amount (0 = off)\n"
        "  --fb-freq HZ       band 0 feedback ringing frequency (80..8000)\n"
        "  --dynamics -1..1   band 0 dynamics: + compress, - gate/expand, 0 off\n"
        "  --dyn-thresh DB    band 0 dynamics threshold (-60..0)\n"
        "  --dyn-att MS       band 0 dynamics attack (0.5..100)\n"
        "  --dyn-rel MS       band 0 dynamics release (5..2000)\n"
        "  --lfo AMOUNT       band 0 LFO drive amount (-1..1, 0 = off)\n"
        "  --lfo-rate HZ      global LFO rate (0.05..20)\n"
        "  --lfo-shape NAME   global LFO shape: sine|tri|saw|square (default sine)\n"
        "  --ef AMOUNT        band 0 envelope-follower drive amount (-1..1, 0 = off)\n"
        "  --ef-attack MS     envelope follower attack (0.5..100, default 10)\n"
        "  --ef-release MS    envelope follower release (1..2000, default 150)\n"
        "  --lfo-mix AMOUNT   band 0 LFO mix amount (-1..1, 0 = off)\n"
        "  --ef-mix AMOUNT    band 0 envelope-follower mix amount (-1..1, 0 = off)\n"
        "  --output DB        output gain (dB)\n"
        "  --cross f1,f2,..   crossover frequencies between bands\n"
        "  --oversample N     1, 2, 4 or 8\n"
        "  --slope N          crossover slope 12, 24 or 48 dB/oct (default 24)\n"
        "  --stereo MODE      lr (default) or ms (mid/side: chain runs on M=(L+R)/2, S=(L-R)/2)\n"
        "  --linear-phase MODE on (zero-phase FIR crossover; adds latency) or off (default)\n"
        "  --band N           band index the per-band options below target (default 0);\n"
        "                     place it before them, e.g. --band 2 --drive 20 --ef 0.5\n"
        "  --solo N           solo band N (-1 none)\n"
        "  --rate HZ          sample rate for --raw / decode (default 48000)\n"
        "  --raw              raw f32le stereo on stdin -> stdout\n"
        "  --emit-conf        print the PipeWire filter-chain config block\n"
        "  --plugin PATH      plugin path to write into the emitted config\n"
        "  --target NAME      hardware sink to attach the chain playback to\n"
        "  --input NAME       tap that Pulse source (\"system\" presents the chain node;\n"
        "                     a SINK.monitor name becomes the native sink tap)\n"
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


/* Requested node latency in frames: $HURUSAT_LATENCY, default 256 (~5.3 ms
 * at 48 kHz instead of PipeWire's 1024-frame default quantum); 0 disables
 * the request (no node.latency emitted). */
static int latency_frames(const char *envname)
{
    const char *e = getenv(envname);
    if (e && *e) {
        char *end = NULL;
        long v = strtol(e, &end, 10);
        if (end && !*end) {
            if (v == 0) return 0;
            if (v >= 32 && v <= 8192) return (int)v;
        }
    }
    return 256;
}

/* Emit s as a quoted SPA string, escaped, using at most n bytes. Device names
 * come from the session's node names; none of them may break out of the SPA
 * string they are interpolated into. The length limit exists so a Pulse
 * monitor suffix can be dropped while the remainder stays escaped. */
static void print_conf_string_n(const char *s, size_t n)
{
    putchar('"');
    for (const unsigned char *p = (const unsigned char *)(s ? s : "");
         n-- > 0 && *p; ++p) {
        if (*p == '"' || *p == '\\') { putchar('\\'); putchar(*p); }
        else if (*p < 0x20 || *p == 0x7f) putchar(' ');
        else putchar(*p);
    }
    putchar('"');
}

static void print_conf_string(const char *s)
{
    print_conf_string_n(s, s ? strlen(s) : 0);
}

/* A Pulse sink-monitor source name ("<sink>.monitor"). */
static int ends_with_monitor(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    return n > 8 && strcmp(s + n - 8, ".monitor") == 0;
}

static void emit_conf(const char *plugin, const char *target, const char *input)
{
    const char *pl = (plugin && *plugin) ? plugin : "";
    const int lat = latency_frames("HURUSAT_LATENCY");
    const int source_mode = input && *input && strcmp(input, "system") != 0;
    /* A sink monitor is a Pulse-layer name: the native graph has no
     * "<sink>.monitor" node to point at (pipewire-pulse synthesizes the
     * source). WirePlumber links a capture node to a sink's monitor ports
     * only when the stream asks for the sink (stream.capture.sink) and the
     * target is the sink itself, so the suffix comes off and the flag goes
     * on — the same config then works with or without the Pulse layer. */
    const int monitor_tap = source_mode && ends_with_monitor(input);
    printf("# hurusat - PipeWire filter chain\n");
    if (lat > 0) printf("# node latency request: %d/48000 frames (~%.1f ms; $HURUSAT_LATENCY)\n", lat, lat * 1000.0 / 48000);
    if (source_mode) { printf("# input: source "); print_conf_string(input); printf(" (capture target; no virtual sink)\n"); }
    printf("# generated by hurusat --emit-conf\n\n");
    printf("context.modules = [\n");
    printf("    {   name = libpipewire-module-filter-chain\n");
    printf("        flags = [ nofail ]\n");
    printf("        args = {\n");
    printf("            node.description = \"hurusat saturation\"\n");
    printf("            media.name       = \"hurusat multiband saturator\"\n");
    printf("            filter.graph = {\n");
    printf("                nodes = [\n");
    printf("                    {\n");
    printf("                        type   = ladspa\n");
    printf("                        name   = sat\n");
    printf("                        plugin = \"%s\"\n", pl);
    printf("                        label  = hurusat_sat\n");
    printf("                        control = {\n");
    printf("                            0 = 0\n"); /* Bypass = off */
    printf("                        }\n");
    printf("                    }\n");
    printf("                ]\n");
    printf("                inputs  = [ \"sat:Input L\" \"sat:Input R\" ]\n");
    printf("                outputs = [ \"sat:Output L\" \"sat:Output R\" ]\n");
    printf("            }\n");
    printf("            capture.props = {\n");
    if (source_mode) {
        printf("                node.name        = \"hurusat.capture\"\n");
        printf("                node.description = \"hurusat saturation\"\n");
        printf("                audio.channels   = 2\n");
        printf("                audio.position   = [ FL FR ]\n");
        if (lat > 0) printf("                node.latency     = \"%d/48000\"\n", lat);
        printf("                node.passive     = true\n");
        if (monitor_tap) printf("                stream.capture.sink = true\n");
        printf("                target.object    = ");
        /* A monitor tap targets the sink itself: its monitor ports are what
         * WirePlumber connects when stream.capture.sink is set. */
        if (monitor_tap) print_conf_string_n(input, strlen(input) - 8);
        else print_conf_string(input);
        printf("\n");
    } else {
        printf("                node.name        = \"hurusat.sink\"\n");
        printf("                node.description = \"hurusat saturation\"\n");
        printf("                media.class      = \"Audio/Sink\"\n");
        printf("                audio.channels   = 2\n");
        printf("                audio.position   = [ FL FR ]\n");
        if (lat > 0) printf("                node.latency     = \"%d/48000\"\n", lat);
        printf("                node.passive     = true\n");
    }
    printf("            }\n");
    printf("            playback.props = {\n");
    printf("                node.name    = \"hurusat.playback\"\n");
    if (lat > 0) printf("                node.latency = \"%d/48000\"\n", lat);
    printf("                node.passive = true\n");
    if (target && *target) printf("                node.target  = \"%s\"\n", target);
    printf("            }\n");
    printf("        }\n");
    printf("    }\n");
    printf("]\n");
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
    int raw = 0, show = 0, list_models = 0, list = 0, fs = 48000, emit = 0;
    const char *plugin = NULL, *target = NULL, *input = NULL;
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

    int band_idx = 0; /* --band N: target of the per-band options (default band 0) */
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--preset") || !strcmp(argv[i], "--config")) { i++; continue; }
        if (!strcmp(argv[i], "--style") && i + 1 < argc) {
            int s = hs_style_from_name(argv[++i]);
            if (s < 0) { fprintf(stderr, "hurusat: unknown style\n"); return 2; }
            p.band[band_idx].style = s;
        } else if (!strcmp(argv[i], "--drive") && i + 1 < argc) {
            p.band[band_idx].drive_db = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--mix") && i + 1 < argc) {
            p.band[band_idx].mix = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--level") && i + 1 < argc) {
            p.band[band_idx].level_db = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--feedback") && i + 1 < argc) {
            p.band[band_idx].feedback = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--fb-freq") && i + 1 < argc) {
            p.band[band_idx].fb_freq_hz = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--dynamics") && i + 1 < argc) {
            p.band[band_idx].dyn = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--dyn-thresh") && i + 1 < argc) {
            p.band[band_idx].dyn_thresh_db = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--dyn-att") && i + 1 < argc) {
            p.band[band_idx].dyn_attack_ms = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--dyn-rel") && i + 1 < argc) {
            p.band[band_idx].dyn_release_ms = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--lfo") && i + 1 < argc) {
            p.band[band_idx].lfo = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--lfo-rate") && i + 1 < argc) {
            p.lfo_rate = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--lfo-shape") && i + 1 < argc) {
            const char *s = argv[++i];
            p.lfo_shape = !strcmp(s, "tri") ? HS_LFO_TRI
                        : !strcmp(s, "saw") ? HS_LFO_SAW
                        : !strcmp(s, "square") ? HS_LFO_SQUARE
                                               : HS_LFO_SINE;
        } else if (!strcmp(argv[i], "--ef") && i + 1 < argc) {
            p.band[band_idx].ef = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--ef-attack") && i + 1 < argc) {
            p.ef_attack_ms = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--ef-release") && i + 1 < argc) {
            p.ef_release_ms = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--lfo-mix") && i + 1 < argc) {
            p.band[band_idx].lfo_mix = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--ef-mix") && i + 1 < argc) {
            p.band[band_idx].ef_mix = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--output") && i + 1 < argc) {
            p.output_db = (float)atof(argv[++i]);
        } else if (!strcmp(argv[i], "--band") && i + 1 < argc) {
            const char *bv2 = argv[++i];
            char *bend2 = NULL;
            long bn = strtol(bv2, &bend2, 10);
            if (!bend2 || *bend2 != '\0' || bn < 0 || bn >= HS_MAX_BANDS) {
                fprintf(stderr, "hurusat: invalid --band '%s' (0..%d)\n", bv2, HS_MAX_BANDS - 1);
                return 2;
            }
            band_idx = (int)bn;
            if (band_idx >= p.bands) {
                fprintf(stderr, "hurusat: --band %d out of range for %d band(s) (use --bands %d first)\n",
                        band_idx, p.bands, band_idx + 1);
                return 2;
            }
        } else if (!strcmp(argv[i], "--solo") && i + 1 < argc) {
            const char *sv = argv[++i];
            char *send = NULL;
            long sv_n = strtol(sv, &send, 10);
            if (!send || *send != '\0' || sv_n < -1 || sv_n >= HS_MAX_BANDS) {
                fprintf(stderr, "hurusat: invalid --solo '%s' (-1..%d)\n", sv, HS_MAX_BANDS - 1);
                return 2;
            }
            p.solo = (int)sv_n;
        } else if (!strcmp(argv[i], "--bands") && i + 1 < argc) {
            const char *bv = argv[++i];
            char *bend = NULL;
            long bv_n = strtol(bv, &bend, 10);
            if (!bend || *bend != '\0' || bv_n < 1 || bv_n > HS_MAX_BANDS) {
                fprintf(stderr, "hurusat: invalid --bands '%s' (1..%d)\n", bv, HS_MAX_BANDS);
                return 2;
            }
            int nb = (int)bv_n;
            int old = p.bands;
            for (int b = old; b < nb; ++b) p.band[b] = p.band[old - 1];
            p.bands = nb;
        } else if (!strcmp(argv[i], "--tone") && i + 1 < argc) {
            float t[4] = {0};
            int n = parse_floats(argv[++i], t, 4);
            if (n >= 1) p.band[band_idx].bass_db = t[0];
            if (n >= 2) p.band[band_idx].mid_db = t[1];
            if (n >= 3) p.band[band_idx].treble_db = t[2];
            if (n >= 4) p.band[band_idx].pres_db = t[3];
        } else if (!strcmp(argv[i], "--cross") && i + 1 < argc) {
            float c[HS_MAX_SPLITS];
            int n = parse_floats(argv[++i], c, HS_MAX_SPLITS);
            for (int k = 0; k < n; ++k) p.cross_hz[k] = c[k];
        } else if (!strcmp(argv[i], "--oversample") && i + 1 < argc) {
            const char *ov = argv[++i];
            char *oend = NULL;
            long ov_n = strtol(ov, &oend, 10);
            if (!oend || *oend != '\0' || (ov_n != 1 && ov_n != 2 && ov_n != 4 && ov_n != 8)) {
                fprintf(stderr, "hurusat: invalid --oversample '%s' (1, 2, 4 or 8)\n", ov);
                return 2;
            }
            p.oversample = (int)ov_n;
        } else if (!strcmp(argv[i], "--slope") && i + 1 < argc) {
            const char *sv2 = argv[++i];
            char *send2 = NULL;
            long sn = strtol(sv2, &send2, 10);
            if (!send2 || *send2 != '\0' || (sn != 12 && sn != 24 && sn != 48)) {
                fprintf(stderr, "hurusat: invalid --slope '%s' (12, 24 or 48)\n", sv2);
                return 2;
            }
            p.slope = (int)sn;
        } else if (!strcmp(argv[i], "--stereo") && i + 1 < argc) {
            p.stereo = !strcmp(argv[++i], "ms") ? HS_STEREO_MS : HS_STEREO_LR;
        } else if (!strcmp(argv[i], "--linear-phase") && i + 1 < argc) {
            p.linear_phase = !strcmp(argv[++i], "on") ? HS_LINEAR_PHASE_ON
                                                      : HS_LINEAR_PHASE_OFF;
        } else if (!strcmp(argv[i], "--rate") && i + 1 < argc) {
            const char *rv = argv[++i];
            char *rend = NULL;
            long rn = strtol(rv, &rend, 10);
            if (!rend || *rend != '\0' || rn < 1000) {
                fprintf(stderr, "hurusat: invalid --rate '%s' (integer >= 1000)\n", rv);
                return 2;
            }
            fs = (int)rn;
        } else if (!strcmp(argv[i], "--raw")) raw = 1;
        else if (!strcmp(argv[i], "--emit-conf")) emit = 1;
        else if (!strcmp(argv[i], "--plugin") && i + 1 < argc) plugin = argv[++i];
        else if (!strcmp(argv[i], "--target") && i + 1 < argc) target = argv[++i];
        else if (!strcmp(argv[i], "--input") && i + 1 < argc) input = argv[++i];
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
    if (emit) { emit_conf(plugin, target, input); return 0; }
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
