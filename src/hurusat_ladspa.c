/* hurusat_ladspa.c - LADSPA wrapper around the hurusat DSP core.
 *
 * One class:
 *   hurusat_sat (unique id 22001) 2 in / 2 out / 1 control (Bypass)
 *
 * The preset does NOT ride control ports: LADSPA controls are static at instance
 * time and the chain config is only read at daemon start. It lives in the mmap'd
 * file shared with the window ($XDG_RUNTIME_DIR/hurusat-<uid>.shared, or
 * $HURUSAT_SHARED), which this plugin reads every run() block -- the same handoff
 * the standalone window's audio thread already uses. The plugin publishes the
 * analysed input/output spectrum and levels into the same file, so the window's
 * analyser shows the audio the chain actually processed.
 */
#include "ladspa_min.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "hurusat_dsp.h"
#include "hurusat_shared.h"

#define HS_PLUGIN_CHUNK 512
#define HS_UNIQUE_ID 22001u

typedef struct {
    HsState dsp;
    HsSpec spec_in, spec_out;
    HsShared *shared;
    char *shared_path;
    unsigned long fs;
    int ch;
    int ready;
    int bypassed;            /* bypass port state, published to the GUI */
    unsigned last_seq;
    unsigned long long frames;
    LADSPA_Data *port[8];
    float *in_buf;      /* HS_PLUGIN_CHUNK * 2 interleaved scratch */
    float *mono_in;
    float *mono_out;
    double in_sq, out_sq;
    int meter_frames;
    float in_bins[HS_BINS], out_bins[HS_BINS];
    int bins_valid;
    float in_level_db, out_level_db;
    int has_level;
} Plugin;

static char *shared_path_new(void)
{
    char buf[512];
    if (hs_shared_default_path(buf, sizeof(buf)) != 0) return NULL;
    return strdup(buf);
}

static void attach_shared(Plugin *p)
{
    if (!p->shared_path) return;
    p->shared = hs_shared_open(p->shared_path, 1);
    if (p->shared) p->shared->fs = (int)p->fs;
}

static void ensure_shared(Plugin *p)
{
    if (p->shared || !p->shared_path) return;
    attach_shared(p);
}

static void publish(Plugin *p)
{
    HsShared *sh = p->shared;
    if (!sh) return;
    unsigned s = __atomic_load_n(&sh->pseq, __ATOMIC_RELAXED);
    __atomic_store_n(&sh->pseq, s + 1, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    sh->fs = (int)p->fs;
    sh->running = 1;
    sh->bypassed = p->bypassed;
    sh->frames = p->frames;
    if (p->bins_valid) {
        memcpy((void *)sh->in_bins_db, p->in_bins, sizeof(p->in_bins));
        memcpy((void *)sh->out_bins_db, p->out_bins, sizeof(p->out_bins));
        p->bins_valid = 0;
    }
    if (p->has_level) {
        sh->in_level_db = p->in_level_db;
        sh->out_level_db = p->out_level_db;
        p->has_level = 0;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    __atomic_store_n(&sh->pseq, s + 2, __ATOMIC_RELEASE);
}

static LADSPA_Handle hs_instantiate(const LADSPA_Descriptor *d, unsigned long SampleRate)
{
    (void)d;
    Plugin *p = (Plugin *)calloc(1, sizeof(Plugin));
    if (!p) return NULL;
    p->fs = SampleRate ? SampleRate : 48000;
    p->ch = 2;
    if (hs_init(&p->dsp, (int)p->fs, 2) != 0) { free(p); return NULL; }
    hs_spec_init(&p->spec_in, (int)p->fs);
    hs_spec_init(&p->spec_out, (int)p->fs);
    for (int b = 0; b < HS_BINS; ++b) {
        p->in_bins[b] = -120.0f;
        p->out_bins[b] = -120.0f;
    }
    p->in_buf = (float *)calloc(HS_PLUGIN_CHUNK * 2, sizeof(float));
    p->mono_in = (float *)calloc(HS_PLUGIN_CHUNK, sizeof(float));
    p->mono_out = (float *)calloc(HS_PLUGIN_CHUNK, sizeof(float));
    if (!p->in_buf || !p->mono_in || !p->mono_out) {
        free(p->in_buf); free(p->mono_in); free(p->mono_out); free(p);
        return NULL;
    }
    p->shared_path = shared_path_new();
    attach_shared(p);
    return p;
}

static void hs_connect_port(LADSPA_Handle inst, unsigned long port, LADSPA_Data *data)
{
    Plugin *p = (Plugin *)inst;
    if (p && port < 8) p->port[port] = data;
}

static void hs_activate(LADSPA_Handle inst)
{
    Plugin *p = (Plugin *)inst;
    if (!p) return;
    if (p->shared) hs_shared_close(p->shared);
    p->shared = NULL;
    attach_shared(p);
    p->ready = 1;
}

static void hs_run(LADSPA_Handle inst, unsigned long SampleCount)
{
    Plugin *p = (Plugin *)inst;
    if (!p || !SampleCount) return;
    LADSPA_Data *inL = p->port[0], *inR = p->port[1];
    LADSPA_Data *outL = p->port[2], *outR = p->port[3];
    LADSPA_Data *bypass = p->port[4];
    if (!inL || !inR || !outL || !outR) return;
    const int byp = bypass && *bypass > 0.5f;
    p->bypassed = byp;
    ensure_shared(p);

    /* live parameters from the shared file (seqlock snapshot); only re-derive
     * the coefficients when the writer actually changed them. */
    if (p->shared) {
        unsigned s = __atomic_load_n(&p->shared->seq, __ATOMIC_ACQUIRE);
        if (s != p->last_seq) {
            HsPreset preset;
            if (hs_shared_read_params(p->shared, &preset)) {
                hs_apply_rt(&p->dsp, &preset);
                p->last_seq = s;
            }
        }
    }

    unsigned long done = 0;
    while (done < SampleCount) {
        unsigned long n = SampleCount - done;
        if (n > HS_PLUGIN_CHUNK) n = HS_PLUGIN_CHUNK;

        for (unsigned long i = 0; i < n; ++i) {
            float l = inL[done + i], r = inR[done + i];
            if (!isfinite(l)) l = 0.0f;
            if (!isfinite(r)) r = 0.0f;
            p->in_buf[2 * i] = l;
            p->in_buf[2 * i + 1] = r;
            if (!byp) p->mono_in[i] = 0.5f * (l + r);
        }

        if (!byp) hs_process(&p->dsp, p->in_buf, (int)n);

        for (unsigned long i = 0; i < n; ++i) {
            outL[done + i] = p->in_buf[2 * i];
            outR[done + i] = p->in_buf[2 * i + 1];
            if (byp) continue;
            p->mono_out[i] = 0.5f * (p->in_buf[2 * i] + p->in_buf[2 * i + 1]);
            p->in_sq += (double)inL[done + i] * inL[done + i];
            p->out_sq += (double)outL[done + i] * outL[done + i];
        }
        p->meter_frames += byp ? 0 : (int)n;

        int fresh = 0;
        if (!byp) {
            if (hs_spec_push(&p->spec_in, p->mono_in, (int)n, p->in_bins)) fresh = 1;
            if (hs_spec_push(&p->spec_out, p->mono_out, (int)n, p->out_bins)) fresh = 1;
            if (fresh) p->bins_valid = 1;
        } else {
            p->bins_valid = 0;
            p->has_level = 0;
            p->in_sq = p->out_sq = 0.0;
        }

        done += n;
    }

    if (!byp && p->meter_frames > 0) {
        double isq = p->in_sq / p->meter_frames, osq = p->out_sq / p->meter_frames;
        p->in_level_db = (float)(10.0 * log10(isq + 1e-30));
        p->out_level_db = (float)(10.0 * log10(osq + 1e-30));
        p->has_level = 1;
        p->in_sq = p->out_sq = 0.0;
        p->meter_frames = 0;
    } else {
        p->has_level = 0;
        p->meter_frames = 0;
        p->in_sq = p->out_sq = 0.0;
    }
    p->frames += (unsigned long long)SampleCount;
    publish(p);
}

static void hs_deactivate(LADSPA_Handle inst)
{
    Plugin *p = (Plugin *)inst;
    if (p && p->shared) {
        unsigned s = __atomic_load_n(&p->shared->pseq, __ATOMIC_RELAXED);
        __atomic_store_n(&p->shared->pseq, s + 1, __ATOMIC_RELEASE);
        p->shared->running = 0;
        __atomic_store_n(&p->shared->pseq, s + 2, __ATOMIC_RELEASE);
    }
}

static void hs_cleanup(LADSPA_Handle inst)
{
    Plugin *p = (Plugin *)inst;
    if (!p) return;
    if (p->shared) hs_shared_close(p->shared);
    free(p->shared_path);
    free(p->in_buf);
    free(p->mono_in);
    free(p->mono_out);
    free(p);
}

/* ---- descriptor tables (audio ports first, control after) ---- */
static const LADSPA_PortDescriptor kPortDesc[5] = {
    LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
    LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL,
};

static const char *const kPortNames[5] = {
    "Input L", "Input R", "Output L", "Output R", "Bypass"
};

static const LADSPA_PortRangeHint kPortHints[5] = {
    { 0, 0.0f, 0.0f },
    { 0, 0.0f, 0.0f },
    { 0, 0.0f, 0.0f },
    { 0, 0.0f, 0.0f },
    { LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE |
      LADSPA_HINT_INTEGER | LADSPA_HINT_DEFAULT_0, 0.0f, 1.0f },
};

static const LADSPA_Descriptor kDesc = {
    HS_UNIQUE_ID,
    "hurusat_sat",
    LADSPA_PROPERTY_HARD_RT_CAPABLE,
    "hurusat Multiband Saturator",
    "Huru",
    "MIT",
    5,
    kPortDesc,
    (const char **)kPortNames,
    kPortHints,
    NULL,
    hs_instantiate,
    hs_connect_port,
    hs_activate,
    hs_run,
    NULL,
    NULL,
    hs_deactivate,
    hs_cleanup,
};

const LADSPA_Descriptor *ladspa_descriptor(unsigned long index)
{
    return index == 0 ? &kDesc : NULL;
}
