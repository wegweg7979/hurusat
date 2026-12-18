/* hurusat_shared.c - mmap state file with seqlock handoff (params out,
 * spectrum back) and the log-spaced spectrum engine for the analyser. */
#include "hurusat_shared.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define HS_SHARED_SIZE (1u * 1024u * 1024u)
#define HS_SHARED_MAGIC_LEGACY 0x48535532u /* "HSU2" */

typedef struct {
    unsigned int magic;
    int fs;
    volatile unsigned int seq;
    HsPreset preset;
    volatile unsigned int pseq;
    int running;
    unsigned long long frames;
    float in_level_db, out_level_db;
    float in_bins_db[HS_BINS];
    float out_bins_db[HS_BINS];
} LegacyHsShared;

static unsigned hs_open_counter;

static void hs_shared_reset(HsShared *sh)
{
    memset(sh, 0, sizeof(*sh));
    sh->magic = HS_SHARED_MAGIC;
    sh->schema = HS_SCHEMA;
    sh->seq = 0;
    sh->pseq = 0;
    sh->running = 0;
    sh->bypassed = 0;
    hs_preset_default(&sh->preset);
    hs_preset_clamp(&sh->preset);
}

static void *hs_shared_map(int fd, size_t size, struct stat *st, int *was_empty)
{
    if (fstat(fd, st) != 0) return NULL;
    *was_empty = (st->st_size == 0);
    if ((size_t)st->st_size < size) {
        if (ftruncate(fd, (off_t)size) != 0) return NULL;
        st->st_size = (off_t)size;
    }
    void *mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    return mem == MAP_FAILED ? NULL : mem;
}

static int hs_make_backup(const char *path, char *out, size_t outsz)
{
    for (int i = 0; i < 16; ++i) {
        int n = snprintf(out, outsz, "%s.bak.%ld.%u", path,
                         (long)time(NULL), hs_open_counter++);
        if (n < 0 || n >= (int)outsz) return -1;
        int fd = open(out, O_CREAT | O_EXCL | O_WRONLY, 0600);
        if (fd >= 0) return fd;
        if (errno != EEXIST) return -1;
    }
    return -1;
}

static int hs_copy_to(int fd, const void *data, size_t len)
{
    const char *p = data;
    while (len > 0) {
        ssize_t w = write(fd, p, len);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        p += w; len -= (size_t)w;
    }
    return 0;
}

static void hs_migrate_legacy(HsShared *sh, const LegacyHsShared *old)
{
    LegacyHsShared src;
    memcpy(&src, old, sizeof(src));
    sh->magic = HS_SHARED_MAGIC;
    sh->schema = HS_SCHEMA;
    sh->fs = src.fs;
    sh->seq = src.seq;
    sh->preset = src.preset;
    sh->pseq = src.pseq;
    sh->running = src.running;
    sh->bypassed = 0;
    sh->frames = src.frames;
    sh->in_level_db = src.in_level_db;
    sh->out_level_db = src.out_level_db;
    memcpy(sh->in_bins_db, src.in_bins_db, sizeof(sh->in_bins_db));
    memcpy(sh->out_bins_db, src.out_bins_db, sizeof(sh->out_bins_db));
}

int hs_shared_default_path(char *buf, size_t n)
{
    const char *explicit_path = getenv("HURUSAT_SHARED");
    if (explicit_path && *explicit_path)
        return snprintf(buf, n, "%s", explicit_path) < (int)n ? 0 : -1;
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (!runtime || !*runtime) return -1;
    return snprintf(buf, n, "%s/hurusat-%ld.shared", runtime, (long)getuid()) < (int)n ? 0 : -1;
}

HsShared *hs_shared_open(const char *path, int create)
{
    if (!path || !*path) return NULL;

    char lockpath[600];
    int ln = snprintf(lockpath, sizeof(lockpath), "%s.lock", path);
    if (ln < 0 || ln >= (int)sizeof(lockpath)) return NULL;
    int lfd = open(lockpath, O_CREAT | O_RDWR, 0600);
    if (lfd < 0) return NULL;
    if (flock(lfd, LOCK_EX) != 0) { close(lfd); return NULL; }

    HsShared *sh = NULL;
    for (int attempt = 0; attempt < 4 && !sh; ++attempt) {
        int fd = open(path, O_RDWR | (create ? O_CREAT : 0), 0600);
        if (fd < 0) {
            if (errno != ENOENT) break;
            if (!create) break;
            continue;
        }

        struct stat st;
        off_t orig_size = 0;
        int was_empty = 0;
        if (fstat(fd, &st) == 0) orig_size = st.st_size;
        void *mem = hs_shared_map(fd, HS_SHARED_SIZE, &st, &was_empty);
        close(fd);
        if (!mem) break;

        HsShared *cand = mem;
        if (cand->magic == HS_SHARED_MAGIC && cand->schema == HS_SCHEMA
            && (size_t)st.st_size >= sizeof(HsShared)) {
            sh = cand;
            break;
        }

        /* Migrate the previous layout in place, after backing it up. */
        if (create && cand->magic == HS_SHARED_MAGIC_LEGACY
            && orig_size >= (off_t)sizeof(LegacyHsShared)) {
            char bak[600];
            int bfd = hs_make_backup(path, bak, sizeof(bak));
            if (bfd < 0) { munmap(mem, HS_SHARED_SIZE); break; }
            if (hs_copy_to(bfd, mem, HS_SHARED_SIZE) != 0) { close(bfd); munmap(mem, HS_SHARED_SIZE); break; }
            close(bfd);
            hs_migrate_legacy(cand, (const LegacyHsShared *)mem);
            sh = cand;
            break;
        }

        if (!create) { munmap(mem, HS_SHARED_SIZE); break; }

        if (was_empty) {
            hs_shared_reset(cand);
            sh = cand;
            break;
        }

        munmap(mem, HS_SHARED_SIZE);

        char bak[600];
        int bn = snprintf(bak, sizeof(bak), "%s.bak.%ld.%u",
                         path, (long)time(NULL), hs_open_counter++);
        if (bn < 0 || bn >= (int)sizeof(bak)) break;
        if (rename(path, bak) != 0) {
            if (errno == ENOENT) continue;
            break;
        }
        fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd < 0) {
            if (errno == EEXIST) continue;
            break;
        }
        mem = hs_shared_map(fd, HS_SHARED_SIZE, &st, &was_empty);
        close(fd);
        if (!mem) break;
        hs_shared_reset(mem);
        sh = mem;
        break;
    }

    flock(lfd, LOCK_UN);
    close(lfd);
    return sh;
}

void hs_shared_close(HsShared *sh)
{
    if (sh) munmap(sh, HS_SHARED_SIZE);
}

int hs_shared_initialised(const HsShared *sh)
{
    if (!sh || sh->magic != HS_SHARED_MAGIC || sh->schema != HS_SCHEMA) return 0;
    unsigned seq = __atomic_load_n(&sh->seq, __ATOMIC_ACQUIRE);
    return seq != 0;
}

int hs_shared_read_params(const HsShared *sh, HsPreset *out)
{
    if (!sh || !out || sh->magic != HS_SHARED_MAGIC || sh->schema != HS_SCHEMA) return 0;
    for (int attempt = 0; attempt < 8; ++attempt) {
        unsigned s1 = __atomic_load_n(&sh->seq, __ATOMIC_ACQUIRE);
        if (s1 & 1u) continue;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        HsPreset tmp = sh->preset;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        unsigned s2 = __atomic_load_n(&sh->seq, __ATOMIC_ACQUIRE);
        if (s1 != s2) continue;
        *out = tmp;
        return 1;
    }
    return 0;
}

void hs_shared_write_params(HsShared *sh, const HsPreset *p)
{
    if (!sh || !p || sh->magic != HS_SHARED_MAGIC || sh->schema != HS_SCHEMA) return;
    HsPreset tmp = *p;
    hs_preset_clamp(&tmp);
    unsigned s = __atomic_load_n(&sh->seq, __ATOMIC_RELAXED);
    __atomic_store_n(&sh->seq, s + 1, __ATOMIC_RELEASE); /* odd = writing */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    sh->preset = tmp;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    __atomic_store_n(&sh->seq, s + 2, __ATOMIC_RELEASE); /* even = done */
}

/* ---- spectrum engine ----------------------------------------------------- */

static void fft_radix2(float *re, float *im, int n)
{
    for (int i = 0, j = 0; i < n; ++i) {
        if (i < j) {
            float tr = re[i], ti = im[i];
            re[i] = re[j]; im[i] = im[j];
            re[j] = tr; im[j] = ti;
        }
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
    }
    for (int len = 2; len <= n; len <<= 1) {
        const double ang = -2.0 * M_PI / (double)len;
        const float wr = (float)cos(ang), wi = (float)sin(ang);
        for (int i = 0; i < n; i += len) {
            float cr = 1.0f, ci = 0.0f;
            for (int k = 0; k < len / 2; ++k) {
                const int a = i + k, b = i + k + len / 2;
                const float xr = re[b] * cr - im[b] * ci;
                const float xi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - xr; im[b] = im[a] - xi;
                re[a] += xr; im[a] += xi;
                const float ncr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = ncr;
            }
        }
    }
}

double hs_bin_freq(int b)
{
    const double lo = 20.0, hi = 20000.0;
    if (b < 0) b = 0;
    if (b >= HS_BINS) b = HS_BINS - 1;
    return lo * pow(hi / lo, (double)b / (double)(HS_BINS - 1));
}

static int bin_index_for(double f, int fs, int n)
{
    int k = (int)(f * (double)n / (double)fs + 0.5);
    if (k < 1) k = 1;
    if (k > n / 2 - 1) k = n / 2 - 1;
    return k;
}

void hs_spec_init(HsSpec *sp, int fs)
{
    memset(sp, 0, sizeof(*sp));
    sp->fs = fs > 0 ? fs : 48000;
    for (int i = 0; i < HS_FFT_N; ++i)
        sp->window[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * (float)i / (float)(HS_FFT_N - 1));
    hs_spec_reset(sp);
}

void hs_spec_reset(HsSpec *sp)
{
    sp->fill = 0;
    sp->primed = 0;
    for (int b = 0; b < HS_BINS; ++b) sp->last_db[b] = -120.0f;
}

int hs_spec_push(HsSpec *sp, const float *mono, int frames, float *bins_db)
{
    int produced = 0;
    int i = 0;
    while (i < frames) {
        int take = HS_FFT_N - sp->fill;
        if (take > frames - i) take = frames - i;
        memcpy(&sp->time[sp->fill], &mono[i], (size_t)take * sizeof(float));
        sp->fill += take;
        i += take;
        if (sp->fill < HS_FFT_N) break;

        for (int k = 0; k < HS_FFT_N; ++k) {
            sp->re[k] = sp->time[k] * sp->window[k];
            sp->im[k] = 0.0f;
        }
        fft_radix2(sp->re, sp->im, HS_FFT_N);

        const int n = HS_FFT_N;
        for (int b = 0; b < HS_BINS; ++b) {
            double f0 = hs_bin_freq(b);
            double f1 = (b + 1 < HS_BINS) ? hs_bin_freq(b + 1) : 20000.0;
            if (b > 0) f0 = sqrt(hs_bin_freq(b - 1) * f0);
            if (b + 1 < HS_BINS) f1 = sqrt(hs_bin_freq(b + 1) * hs_bin_freq(b));
            int k0 = bin_index_for(f0, sp->fs, n);
            int k1 = bin_index_for(f1, sp->fs, n);
            if (k1 < k0) k1 = k0;
            double p2 = 0.0;
            for (int k = k0; k <= k1; ++k) {
                double m2 = (double)sp->re[k] * sp->re[k] + (double)sp->im[k] * sp->im[k];
                if (m2 > p2) p2 = m2;
            }
            double amp = 4.0 * sqrt(p2) / (double)n;
            double db = 20.0 * log10(amp > 1e-10 ? amp : 1e-10);
            float prev = sp->last_db[b];
            float decayed = prev - 2.0f;
            float val = db > (double)decayed ? (float)db : decayed;
            if (val < -120.0f) val = -120.0f;
            sp->last_db[b] = val;
            bins_db[b] = val;
        }
        sp->primed = 1;
        sp->fill = 0;
        produced = 1;
    }
    return produced;
}
