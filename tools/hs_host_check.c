/* hs_host_check.c - loads hurusat.so the way a LADSPA host does and proves the
 * wrapper, not just the DSP:
 *
 *   1. descriptor: one class, id 22001, 5 ports (2 audio in, 2 out, Bypass)
 *   2. bit-identical output to the standalone CLI on the same input + preset
 *   3. live preset edit through the shared mmap file takes effect (no restart)
 *   4. Bypass is sample-transparent
 *   5. meters: running flag, frame counter, levels, spectrum bins move, and
 *      deactivate clears the running flag
 */
#include "ladspa_min.h"
#include "hurusat_dsp.h"
#include "hurusat_shared.h"

#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef const LADSPA_Descriptor *(*LADSPA_Descriptor_Function)(unsigned long Index);

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define BLOCK 512
#define FS 48000

static int failures = 0;
static int checks = 0;
#define CHECK(cond, ...) do { ++checks; if (!(cond)) { ++failures; \
    fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } \
    else { printf("ok  "); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct {
    void *lib;
    const LADSPA_Descriptor *desc;
    LADSPA_Handle h;
    LADSPA_Data inL[BLOCK], inR[BLOCK], outL[BLOCK], outR[BLOCK];
    LADSPA_Data bypass;
} Host;

static int host_open(Host *h, const char *so)
{
    memset(h, 0, sizeof(*h));
    h->lib = dlopen(so, RTLD_NOW);
    if (!h->lib) { fprintf(stderr, "dlopen: %s\n", dlerror()); return -1; }
    LADSPA_Descriptor_Function fn =
        (LADSPA_Descriptor_Function)dlsym(h->lib, "ladspa_descriptor");
    if (!fn) return -1;
    for (unsigned long i = 0;; ++i) {
        const LADSPA_Descriptor *d = fn(i);
        if (!d) break;
        if (d->UniqueID == 22001) { h->desc = d; break; }
    }
    if (!h->desc) { fprintf(stderr, "descriptor 22001 not found\n"); return -1; }
    h->h = h->desc->instantiate(h->desc, FS);
    if (!h->h) return -1;
    h->desc->connect_port(h->h, 0, h->inL);
    h->desc->connect_port(h->h, 1, h->inR);
    h->desc->connect_port(h->h, 2, h->outL);
    h->desc->connect_port(h->h, 3, h->outR);
    h->desc->connect_port(h->h, 4, &h->bypass);
    h->bypass = 0;
    if (h->desc->activate) h->desc->activate(h->h);
    return 0;
}

static void host_close(Host *h)
{
    if (h->desc && h->h) {
        if (h->desc->deactivate) h->desc->deactivate(h->h);
        if (h->desc->cleanup) h->desc->cleanup(h->h);
    }
    if (h->lib) dlclose(h->lib);
    memset(h, 0, sizeof(*h));
}

/* Run one block of interleaved stereo through the host. */
static void host_block(Host *h, const float *in, float *out, int frames)
{
    for (int i = 0; i < frames; ++i) {
        h->inL[i] = in[2 * i];
        h->inR[i] = in[2 * i + 1];
    }
    h->desc->run(h->h, (unsigned long)frames);
    for (int i = 0; i < frames; ++i) {
        out[2 * i] = h->outL[i];
        out[2 * i + 1] = h->outR[i];
    }
}

static void gen_input(float *buf, int frames, unsigned seed)
{
    unsigned rng = seed;
    for (int i = 0; i < frames; ++i) {
        rng = rng * 1664525u + 1013904223u;
        double noise = ((rng >> 8) * (1.0 / 16777216.0)) * 2.0 - 1.0;
        double t = (double)i / FS;
        buf[2 * i] = (float)(0.18 * sin(2.0 * M_PI * 220.0 * t) +
                             0.10 * sin(2.0 * M_PI * 2700.0 * t) + 0.05 * noise);
        buf[2 * i + 1] = (float)(0.18 * sin(2.0 * M_PI * 330.0 * t + 0.4) +
                                 0.10 * sin(2.0 * M_PI * 3700.0 * t) - 0.05 * noise);
    }
}

static double rms_db_range(const float *buf, int frames, int from, int to, int ch)
{
    double e = 0.0;
    (void)frames;
    for (int i = from; i < to; ++i) e += (double)buf[2 * i + ch] * buf[2 * i + ch];
    e /= (double)(to - from);
    return 10.0 * log10(e + 1e-30);
}

int main(int argc, char **argv)
{
    const char *so = argc > 1 ? argv[1] : "./hurusat.so";
    char dir[] = "/tmp/hshostXXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    char path[512];
    snprintf(path, sizeof(path), "%s/shared", dir);
    setenv("HURUSAT_SHARED", path, 1);

    /* ---- preset A: three bands, real saturation, 4x ---- */
    HsPreset a;
    hs_preset_default(&a);
    a.bands = 3;
    a.cross_hz[0] = 180.0f; a.cross_hz[1] = 3200.0f;
    a.oversample = 4;
    a.band[0].style = HS_TAPE_WARM;  a.band[0].drive_db = 12.0f; a.band[0].level_db = -1.5f;
    a.band[1].style = HS_TUBE_JUICY; a.band[1].drive_db = 18.0f; a.band[1].bass_db = 2.0f;
    a.band[2].style = HS_AMP_UK;     a.band[2].drive_db = 15.0f; a.band[2].treble_db = 3.0f;

    HsShared *sh = hs_shared_open(path, 1);
    if (!sh) { fprintf(stderr, "cannot open shared file %s\n", path); return 1; }
    hs_shared_write_params(sh, &a);

    Host h;
    if (host_open(&h, so) != 0) { fprintf(stderr, "host_open failed\n"); return 1; }

    /* ---- 1. descriptor ---- */
    CHECK(h.desc->UniqueID == 22001u, "unique id 22001");
    CHECK(h.desc->PortCount == 5, "5 ports");
    CHECK(!strcmp(h.desc->PortNames[0], "Input L") &&
          !strcmp(h.desc->PortNames[1], "Input R") &&
          !strcmp(h.desc->PortNames[2], "Output L") &&
          !strcmp(h.desc->PortNames[3], "Output R") &&
          !strcmp(h.desc->PortNames[4], "Bypass"), "port names in order");

    /* ---- 2. bit-identical to the CLI ---- */
    const int N = 92 * BLOCK; /* ~1 s, a whole number of blocks */
    float *in = (float *)malloc(sizeof(float) * 2 * N);
    float *out = (float *)malloc(sizeof(float) * 2 * N);
    float *cli = (float *)malloc(sizeof(float) * 2 * N);
    gen_input(in, N, 0x1234567u);

    char inraw[640], outraw[640], pfile[640], cmd[2048];
    snprintf(inraw, sizeof(inraw), "%s/in.raw", dir);
    snprintf(outraw, sizeof(outraw), "%s/out.raw", dir);
    snprintf(pfile, sizeof(pfile), "%s/a.sat", dir);
    FILE *f = fopen(inraw, "wb");
    fwrite(in, sizeof(float), (size_t)2 * N, f);
    fclose(f);
    hs_preset_save_file(pfile, &a);
    snprintf(cmd, sizeof(cmd), "./hurusat --raw --rate %d --config '%s' < '%s' > '%s'",
             FS, pfile, inraw, outraw);
    CHECK(system(cmd) == 0, "standalone CLI --raw render");

    for (int pos = 0; pos < N; pos += BLOCK)
        host_block(&h, in + 2 * pos, out + 2 * pos, BLOCK);

    f = fopen(outraw, "rb");
    size_t got = f ? fread(cli, sizeof(float), (size_t)2 * N, f) : 0;
    if (f) fclose(f);
    CHECK(got == (size_t)2 * N, "CLI output has %d frames", N);
    int diff = 0;
    float maxd = 0.0f;
    for (int i = 0; i < 2 * N; ++i) {
        float d = fabsf(out[i] - cli[i]);
        if (out[i] != cli[i]) { ++diff; if (d > maxd) maxd = d; }
    }
    CHECK(diff == 0, "plugin output bit-identical to CLI (%d differing samples, max %.3g)",
          diff, maxd);

    /* ---- 5a. meters after real audio ---- */
    unsigned long long frames = __atomic_load_n(&sh->frames, __ATOMIC_ACQUIRE);
    CHECK(sh->running == 1, "running flag set while processing");
    CHECK(frames == (unsigned long long)N, "frame counter %llu == %d", frames, N);
    CHECK(sh->in_level_db > -30.0f && sh->in_level_db < 0.0f,
          "in level %.2f dB in range", sh->in_level_db);
    CHECK(sh->out_level_db > -30.0f && sh->out_level_db < 0.0f,
          "out level %.2f dB in range", sh->out_level_db);
    int moved = 0, nonzero_bins = 0;
    for (int b = 0; b < HS_BINS; ++b) {
        if (sh->out_bins_db[b] > -119.0f) ++nonzero_bins;
        if (fabsf(sh->out_bins_db[b] - sh->in_bins_db[b]) > 1.0f) ++moved;
    }
    CHECK(nonzero_bins > 20 && moved > 10,
          "spectrum published (%d bins above floor, %d changed in/out)",
          nonzero_bins, moved);
    host_close(&h);

    /* ---- 3. live preset edit: clean 1-band, output gain stepped -9 dB ---- */
    HsPreset c;
    hs_preset_default(&c);
    c.bands = 1;
    c.oversample = 1;
    c.band[0].style = HS_CLEAN;
    c.band[0].drive_db = 0.0f;
    c.band[0].mix = 1.0f;
    c.band[0].level_db = 0.0f;
    c.output_db = 0.0f;
    hs_shared_write_params(sh, &c);

    if (host_open(&h, so) != 0) { fprintf(stderr, "re-open failed\n"); return 1; }
    const int tN = 92 * BLOCK; /* ~1 s of 440 Hz */
    float *tone = (float *)malloc(sizeof(float) * 2 * tN);
    float *tout = (float *)malloc(sizeof(float) * 2 * tN);
    for (int i = 0; i < tN; ++i) {
        tone[2 * i] = tone[2 * i + 1] = (float)(0.25 * sin(2.0 * M_PI * 440.0 * i / FS));
    }
    for (int pos = 0; pos < tN / 2; pos += BLOCK)
        host_block(&h, tone + 2 * pos, tout + 2 * pos, BLOCK);
    double before = rms_db_range(tout, tN, tN / 4, tN / 2, 0) -
                    rms_db_range(tone, tN, tN / 4, tN / 2, 0);
    CHECK(fabs(before) < 0.05, "clean 1-band: gain %.3f dB (expected 0)", before);

    c.output_db = -9.0f;
    hs_shared_write_params(sh, &c);
    for (int pos = tN / 2; pos < tN; pos += BLOCK)
        host_block(&h, tone + 2 * pos, tout + 2 * pos, BLOCK);
    double after = rms_db_range(tout, tN, 3 * tN / 4, tN, 1) -
                   rms_db_range(tone, tN, 3 * tN / 4, tN, 1);
    CHECK(fabs(after + 9.0) < 0.05,
          "live edit via shared file: output %.3f dB (expected -9)", after);

    /* ---- 4. bypass is transparent ---- */
    h.bypass = 1.0f;
    for (int pos = 0; pos < BLOCK; pos += BLOCK)
        host_block(&h, tone + 2 * pos, tout + 2 * pos, BLOCK);
    int bdiff = 0;
    for (int i = 0; i < 2 * BLOCK; ++i)
        if (tout[i] != tone[i]) ++bdiff;
    CHECK(bdiff == 0, "bypass transparent (%d differing samples)", bdiff);
    CHECK(sh->bypassed == 1, "bypassed flag not published (%d)", sh->bypassed);
    h.bypass = 0.0f;
    host_block(&h, tone, tout, BLOCK);
    CHECK(sh->bypassed == 0, "bypassed flag not cleared (%d)", sh->bypassed);
    printf("ok  bypass transparent + publishes bypassed flag\n");

    /* ---- 6. live linear_phase edit via the shared file: a clean 4-band
     * FIR tree (topology switch in the plugin), an impulse must emerge at
     * exactly the crossover latency hs_crossover_latency() reports. ---- */
    {
        HsPreset d;
        hs_preset_default(&d);
        d.bands = 4;
        d.oversample = 1;
        d.slope = 24;
        d.linear_phase = HS_LINEAR_PHASE_ON;
        d.cross_hz[0] = 150.0f; d.cross_hz[1] = 600.0f; d.cross_hz[2] = 2500.0f;
        for (int b = 0; b < HS_MAX_BANDS; ++b) {
            d.band[b].style = HS_CLEAN;
            d.band[b].drive_db = 0.0f;
            d.band[b].mix = 1.0f;
            d.band[b].bass_db = d.band[b].mid_db = 0.0f;
            d.band[b].treble_db = d.band[b].pres_db = 0.0f;
            d.band[b].level_db = 0.0f;
            d.band[b].feedback = 0.0f;
            d.band[b].dyn = 0.0f;
            d.band[b].lfo = 0.0f;
        }
        d.output_db = 0.0f;
        d.solo = -1;
        hs_shared_write_params(sh, &d);
        HsState *st2 = (HsState *)malloc(sizeof(HsState));
        hs_init(st2, FS, 2);
        hs_apply(st2, &d);
        int T = hs_crossover_latency(st2);
        free(st2);
        const int iN = 16 * BLOCK;
        float *imp = (float *)calloc((size_t)2 * iN, sizeof(float));
        float *oimp = (float *)calloc((size_t)2 * iN, sizeof(float));
        imp[2 * 100] = imp[2 * 100 + 1] = 0.25f;
        for (int pos = 0; pos < iN; pos += BLOCK)
            host_block(&h, imp + 2 * pos, oimp + 2 * pos, BLOCK);
        int peak = 0, bad = 0;
        double resid = 0.0;
        for (int i = 0; i < iN; ++i) {
            if (!isfinite(oimp[2 * i])) bad++;
            if (fabsf(oimp[2 * i]) > fabsf(oimp[2 * peak])) peak = i;
        }
        for (int i = 0; i < iN; ++i)
            if (i != peak && fabsf(oimp[2 * i]) > resid) resid = fabsf(oimp[2 * i]);
        CHECK(T > 0, "linear-phase crossover latency %d samples (%.2f ms at %d Hz)",
              T, T * 1000.0 / FS, FS);
        CHECK(bad == 0 && peak == 100 + T && resid < 1e-4,
              "live linear_phase edit via shared file: impulse at %d (100+%d), resid %.3g",
              peak, T, resid);
        free(imp);
        free(oimp);
    }

    /* ---- 5b. deactivate clears running ---- */
    host_close(&h);
    CHECK(sh->running == 0, "deactivate clears the running flag");

    hs_shared_close(sh);
    free(in); free(out); free(cli); free(tone); free(tout);
    char rm[600]; snprintf(rm, sizeof(rm), "rm -rf '%s'", dir);
    if (system(rm) != 0) { /* best effort */ }

    printf("\n%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
