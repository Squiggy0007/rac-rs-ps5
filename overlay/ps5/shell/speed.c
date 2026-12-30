/* rac-rs for PS5: a cheap clock, and test-build measurements of the game thread. SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Clock: the translated game reads the time at every call it hands to native code. CLOCK_MONOTONIC is answered here from the
 * processor's counter, kept in step with the system's clock (waits with a deadline still use the system's).
 * Measurements: speed.txt gets a self-test at start-up and, every 10 seconds, where the game thread ("ee") spent its time. */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <x86intrin.h>

#ifndef DATA_DIR
#define DATA_DIR "/data/rac-ps5"
#endif
#define CODE_SPAN 0x20000000ull
#define CLK_MONO 4
#define CLK_THREAD 14

int main(void);
int __real_clock_gettime(clockid_t id, struct timespec *t);
void __real_pthread_set_name_np(pthread_t t, const char *name);
void ps5_stack_mine(void);
uint64_t sceKernelGetTscFrequency(void);
int sceKernelGetCurrentCpu(void);
int32_t scePthreadGetaffinity(pthread_t t, uint64_t *mask);
int32_t scePthreadSetaffinity(pthread_t t, uint64_t mask);
int32_t scePthreadGetprio(pthread_t t, int *prio);
int32_t scePthreadSetprio(pthread_t t, int prio);

/* ---- the clock ---- */
struct base { uint64_t tsc, ns; double mul; };
static struct base g_base[2];
static atomic_uint g_slot;              /* 0: not ready; else the number of the current base */

static uint64_t real_ns(clockid_t id)
{
    struct timespec t = {0, 0};
    __real_clock_gettime(id, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static uint64_t fast_ns(void)
{
    for (;;) {
        unsigned s = atomic_load_explicit(&g_slot, memory_order_acquire);
        struct base b = g_base[s & 1];
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&g_slot, memory_order_relaxed) != s) continue;
        int64_t d = (int64_t)(__rdtsc() - b.tsc);
        return b.ns + (d > 0 ? (uint64_t)((double)d * b.mul) : 0);
    }
}

int __wrap_clock_gettime(clockid_t id, struct timespec *t)
{
    if (id != CLK_MONO || !atomic_load_explicit(&g_slot, memory_order_relaxed)) return __real_clock_gettime(id, t);
    uint64_t n = fast_ns();
    t->tv_sec = (time_t)(n / 1000000000ull);
    t->tv_nsec = (long)(n % 1000000000ull);
    return 0;
}

/* system time and counter read together (the closest of a few tries) */
static void pair(uint64_t *tsc, uint64_t *ns)
{
    uint64_t best = UINT64_MAX;
    for (int i = 0; i < 16; i++) {
        uint64_t a = __rdtsc(), n = real_ns(CLK_MONO), b = __rdtsc();
        if (b - a < best) { best = b - a; *tsc = a + (b - a) / 2; *ns = n; }
    }
}

static double g_rate;                   /* ns per count */

static void publish(struct base b)
{
    unsigned s = atomic_load(&g_slot) + 1;
    g_base[s & 1] = b;
    atomic_store_explicit(&g_slot, s, memory_order_release);
}

/* Every two seconds: steer towards the system's clock without ever stepping back. */
static double clock_steer(void)
{
    uint64_t tsc, ns;
    pair(&tsc, &ns);
    struct base o = g_base[atomic_load(&g_slot) & 1], b;
    b.tsc = tsc;
    b.ns = o.ns + (uint64_t)((double)(tsc - o.tsc) * o.mul);
    double off = (double)((int64_t)(ns - b.ns));
    b.mul = g_rate;
    if (off > 50e6) b.ns = ns;          /* the console slept */
    else {
        double k = off / 2e9;
        b.mul = g_rate * (1.0 + (k > 0.01 ? 0.01 : k < -0.01 ? -0.01 : k));
    }
    publish(b);
    return off;
}

/* ---- speed.txt ---- */
static int g_fd = -1;
static void say(const char *fmt, ...)
{
    char b[600];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b - 1, fmt, ap);
    va_end(ap);
    if (n < 0 || g_fd < 0) return;
    if (n > (int)sizeof b - 2) n = (int)sizeof b - 2;
    b[n++] = '\n';
    write(g_fd, b, (size_t)n);
}

/* ---- the threads, by the names Rust gives them ---- */
#define MAX_THREADS 256
static struct { pthread_t t; char name[20]; } g_threads[MAX_THREADS];
static int g_nthreads;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_key_t g_key;
static int g_ready;
static pthread_t g_ee;
static atomic_int g_have_ee;

static void thread_gone(void *p)
{
    int i = (int)(intptr_t)p - 1;
    pthread_mutex_lock(&g_lock);
    if (atomic_load(&g_have_ee) && pthread_equal(g_threads[i].t, g_ee)) atomic_store(&g_have_ee, 0);
    g_threads[i].name[0] = 0;
    pthread_mutex_unlock(&g_lock);
}

static uint64_t affinity(pthread_t t)
{
    uint64_t m = 0;
    return scePthreadGetaffinity(t, &m) == 0 ? m : 0;
}

static int priority(pthread_t t)
{
    int p = -1;
    return scePthreadGetprio(t, &p) == 0 ? p : -1;
}

void __wrap_pthread_set_name_np(pthread_t t, const char *name)
{
    __real_pthread_set_name_np(t, name);
    if (pthread_equal(t, pthread_self())) ps5_stack_mine();
    if (!g_ready || !name || !*name || !pthread_equal(t, pthread_self())) return;
    pthread_mutex_lock(&g_lock);
    int i = 0;
    while (i < g_nthreads && g_threads[i].name[0]) i++;
    if (i < MAX_THREADS && !pthread_getspecific(g_key)) {
        g_threads[i].t = t;
        strncpy(g_threads[i].name, name, sizeof g_threads[i].name - 1);
        if (i == g_nthreads) g_nthreads++;
        pthread_setspecific(g_key, (void *)(intptr_t)(i + 1));
        if (!strcmp(name, "ee")) { g_ee = t; atomic_store(&g_have_ee, 1); }
    }
    pthread_mutex_unlock(&g_lock);
    if (g_fd != 2) say("thread %-18s cpus %04llx priority %d now on %d", name, (unsigned long long)affinity(t), priority(t), sceKernelGetCurrentCpu());
}

/* ---- function names: /app0/names.txt, "<distance from main, hex> <name>" by address ---- */
static char *g_text;
static struct { int64_t at; const char *name; } *g_names;
static int g_nnames;

static void names_load(void)
{
    int fd = open("/app0/names.txt", O_RDONLY);
    if (fd < 0) { say("names.txt: missing"); return; }
    long n = (long)lseek(fd, 0, SEEK_END), got = 0;
    lseek(fd, 0, SEEK_SET);
    g_text = n > 0 ? malloc((size_t)n + 1) : NULL;
    while (g_text && got < n) {
        ssize_t r = read(fd, g_text + got, (size_t)(n - got));
        if (r <= 0) break;
        got += r;
    }
    close(fd);
    if (!g_text) return;
    g_text[got] = 0;
    int lines = 0;
    for (long i = 0; i < got; i++) lines += g_text[i] == '\n';
    g_names = malloc(sizeof *g_names * (size_t)(lines + 1));
    if (!g_names) return;
    for (char *p = g_text; *p;) {
        char *e = strchr(p, '\n'), *q;
        if (!e) break;
        *e = 0;
        g_names[g_nnames].at = strtoll(p, &q, 16);
        g_names[g_nnames++].name = *q == ' ' ? q + 1 : q;
        p = e + 1;
    }
    say("names.txt: %d functions", g_nnames);
}

static int name_of(int64_t at)
{
    int lo = 0, hi = g_nnames;
    while (lo < hi) { int m = (lo + hi) / 2; if (g_names[m].at <= at) lo = m + 1; else hi = m; }
    return lo - 1;
}

/* ---- the sampler ---- */
#define CALLS 3
#define MAX_SAMPLES 16384
struct sample { int64_t at; int64_t call[CALLS]; uint8_t cpu; uint8_t inside; };    /* inside: 1 the program, 2 the game's own code */

/* The blocks of code built from the disc (jit/src/mem.rs); a place in them is reported as block << 28 | offset. */
#define MAX_BLOCKS 256
static struct { uint64_t at, len; } g_blocks[MAX_BLOCKS];
static atomic_int g_nblocks;
void ps5_code_block(const void *at, size_t len)
{
    pthread_mutex_lock(&g_lock);
    int n = atomic_load(&g_nblocks);
    if (n < MAX_BLOCKS) {
        g_blocks[n].at = (uint64_t)(uintptr_t)at;
        g_blocks[n].len = len;
        atomic_store_explicit(&g_nblocks, n + 1, memory_order_release);
    }
    pthread_mutex_unlock(&g_lock);
}
static int64_t in_blocks(uint64_t pc)
{
    int n = atomic_load_explicit(&g_nblocks, memory_order_acquire);
    for (int i = 0; i < n; i++) if (pc - g_blocks[i].at < g_blocks[i].len) return (int64_t)i << 28 | (int64_t)(pc - g_blocks[i].at);
    return -1;
}
static struct sample g_samples[MAX_SAMPLES];
static atomic_int g_nsamples;
static atomic_ullong g_ee_cpu, g_ee_wall;

static int in_code(int64_t d) { return d > -(int64_t)CODE_SPAN && d < (int64_t)CODE_SPAN; }

static void on_sample(int sig, siginfo_t *si, void *ctx)
{
    (void)sig; (void)si;
    const mcontext_t *m = &((ucontext_t *)ctx)->uc_mcontext;
    int i = atomic_load_explicit(&g_nsamples, memory_order_relaxed);
    if (i < MAX_SAMPLES) {
        struct sample *s = &g_samples[i];
        const int64_t at = (int64_t)(uintptr_t)&main;
        s->at = (int64_t)m->mc_rip - at;
        s->cpu = (uint8_t)sceKernelGetCurrentCpu();
        s->inside = (uint8_t)in_code(s->at);
        if (!s->inside) {
            const int64_t b = in_blocks((uint64_t)m->mc_rip);
            if (b >= 0) { s->at = b; s->inside = 2; }
        }
        memset(s->call, 0, sizeof s->call);
        if (!s->inside) {
            const int64_t *sp = (const int64_t *)(uintptr_t)(m->mc_rsp & ~7ull);
            for (int k = 0, n = 0; k < 96 && n < CALLS; k++)
                if (in_code(sp[k] - at)) s->call[n++] = sp[k] - at;
        }
        atomic_store_explicit(&g_nsamples, i + 1, memory_order_release);
    }
    atomic_store(&g_ee_cpu, real_ns(CLK_THREAD));
    atomic_store(&g_ee_wall, real_ns(CLK_MONO));
}

struct count { int64_t key; int n; };
static int by_key(const void *a, const void *b) { int64_t x = *(const int64_t *)a, y = *(const int64_t *)b; return (x > y) - (x < y); }
static int by_n(const void *a, const void *b) { return ((const struct count *)b)->n - ((const struct count *)a)->n; }
static int64_t g_keys[MAX_SAMPLES];
static struct count g_counts[MAX_SAMPLES];

static void top(const char *title, int n, int total, int show, int named)
{
    if (!n) return;
    qsort(g_keys, (size_t)n, sizeof g_keys[0], by_key);
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (k && g_counts[k - 1].key == g_keys[i]) g_counts[k - 1].n++;
        else g_counts[k++] = (struct count){g_keys[i], 1};
    }
    qsort(g_counts, (size_t)k, sizeof g_counts[0], by_n);
    say(" %s", title);
    for (int i = 0; i < k && i < show; i++) {
        double pc = 100.0 * g_counts[i].n / total;
        if (pc < 0.15) break;
        if (named && g_counts[i].key >= 0 && g_counts[i].key < g_nnames) say("  %5.1f%% %s", pc, g_names[g_counts[i].key].name);
        else say("  %5.1f%% %s%llx", pc, g_counts[i].key < 0 ? "-" : "+", (unsigned long long)llabs((long long)g_counts[i].key));
    }
}

static void report(int window, const char *mode, uint64_t cpu, uint64_t wall)
{
    int n = atomic_load_explicit(&g_nsamples, memory_order_acquire), out = 0, game = 0, cpus = 0, k = 0;
    int per[64] = {0};
    if (!n) { say("== %d: no samples", window); return; }
    for (int i = 0; i < n; i++) { out += !g_samples[i].inside; game += g_samples[i].inside == 2; per[g_samples[i].cpu & 63]++; }
    char line[200];
    int u = 0;
    for (int i = 0; i < 64; i++) if (per[i]) { cpus++; if (u < 170) u += snprintf(line + u, sizeof line - (size_t)u, " %d:%d%%", i, 100 * per[i] / n); }
    say("== %d (%s): %d samples, ee busy %.0f%% of the time, %.0f%% of samples in the game's own code, %.0f%% in system code, on %d cpus:%s", window, mode, n,
        wall ? 100.0 * (double)cpu / (double)wall : 0.0, 100.0 * game / n, 100.0 * out / n, cpus, line);
    for (int i = 0; i < n; i++) if (g_samples[i].inside == 1) g_keys[k++] = g_nnames ? name_of(g_samples[i].at) : g_samples[i].at;
    top("in the program:", k, n, 45, g_nnames > 0);
    k = 0;
    for (int i = 0; i < n; i++) if (!g_samples[i].inside) g_keys[k++] = g_samples[i].at;
    top("system code, by address:", k, n, 8, 0);
    for (int c = 0; c < CALLS; c++) {
        k = 0;
        for (int i = 0; i < n; i++) if (!g_samples[i].inside && g_samples[i].call[c]) g_keys[k++] = g_nnames ? name_of(g_samples[i].call[c]) : g_samples[i].call[c];
        snprintf(line, sizeof line, "system code, called from (level %d):", c + 1);
        top(line, k, n, 12, g_nnames > 0);
    }
    k = 0;
    for (int i = 0; i < n; i++) if (g_samples[i].inside == 1) g_keys[k++] = g_samples[i].at & ~255ll;
    top("hottest places:", k, n, 60, 0);
    k = 0;
    for (int i = 0; i < n; i++) if (g_samples[i].inside == 2) g_keys[k++] = g_samples[i].at & ~255ll;
    top("the game's own code (block, place):", k, n, 40, 0);
}

/* Test: does the game thread get faster on a core of its own? */
static void own_core(int on, uint64_t all)
{
    int cpu = -1;
    for (int c = 0; c < 62; c += 2) if ((all >> c & 3) == 3) cpu = c;      /* the last whole core */
    if (cpu < 0) return;
    const uint64_t core = 3ull << cpu;
    int bad = 0;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_nthreads; i++) {
        if (!g_threads[i].name[0]) continue;
        int ee = atomic_load(&g_have_ee) && pthread_equal(g_threads[i].t, g_ee);
        bad += scePthreadSetaffinity(g_threads[i].t, !on ? all : ee ? 1ull << cpu : all & ~core) != 0;
    }
    pthread_mutex_unlock(&g_lock);
    say("ee on a core of its own: %s (cpu %d), %d refused", on ? "yes" : "no", cpu, bad);
    fprintf(stderr, "speed: ee on a core of its own: %s\n", on ? "yes" : "no");
}

static void *sampler(void *arg)
{
    (void)arg;
    const struct timespec ms = {0, 1000000L}, idle = {0, 200000000L};
    const uint64_t all = affinity(pthread_self());
    names_load();
    int window = 0, tick = 0, own = 0;
    const int own_test = access(DATA_DIR "/own-core-test.txt", F_OK) == 0;    /* made no difference in build 7 */
    uint64_t t0 = real_ns(CLK_MONO), c0 = 0, w0 = 0, steer = t0;
    double worst = 0;
    for (;;) {
        uint64_t now = real_ns(CLK_MONO);
        if (now - steer > 2000000000ull) {
            steer = now;
            double off = fabs(clock_steer());
            if (off > worst) worst = off;
        }
        if (window >= (g_fd == 2 ? 8 : 40)) { nanosleep(&idle, NULL); continue; }
        if (now - t0 > 10000000000ull) {
            const uint64_t c1 = atomic_load(&g_ee_cpu), w1 = atomic_load(&g_ee_wall);
            if (atomic_load(&g_have_ee)) {
                window++;
                report(window, own ? "own core" : "shared", c1 - c0, w0 ? w1 - w0 : 0);
                say(" clock: at most %.1f us from the system's", worst / 1e3);
                if (own_test && window >= 8 && window % 2 == 0) own_core(own = !own, all);
            }
            atomic_store(&g_nsamples, 0);
            c0 = atomic_load(&g_ee_cpu);
            w0 = atomic_load(&g_ee_wall);
            t0 = real_ns(CLK_MONO);
        }
        pthread_mutex_lock(&g_lock);
        if (atomic_load(&g_have_ee) && ++tick) pthread_kill(g_ee, SIGPROF);
        pthread_mutex_unlock(&g_lock);
        nanosleep(&ms, NULL);
    }
    return NULL;
}

static void *steer_only(void *arg)
{
    (void)arg;
    const struct timespec two = {2, 0};
    for (;;) { nanosleep(&two, NULL); clock_steer(); }
    return NULL;
}

/* ---- the self-test ---- */
static volatile uint64_t g_sink;
static double spin_ns(void)             /* 2^26 dependent additions: one per clock tick of the core */
{
    uint64_t a = __rdtsc(), x = 1, n = 1ull << 26;
    __asm__ volatile("1: add %1, %1\n add $1, %1\n add $1, %1\n add $1, %1\n sub $4, %0\n jnz 1b\n" : "+r"(n), "+r"(x) : : "cc");
    g_sink = x;
    return (double)(__rdtsc() - a) * g_rate;
}
static void *spin_thread(void *p) { *(double *)p = spin_ns(); return NULL; }

static double each(int kind)
{
    pthread_key_t k = g_key;
    struct timespec t;
    int n = 20000;
    uint64_t a = __rdtsc();
    for (int i = 0; i < n; i++) {
        if (kind == 0) __real_clock_gettime(CLK_MONO, &t);
        else if (kind == 1) __wrap_clock_gettime(CLK_MONO, &t);
        else if (kind == 2) g_sink = (uint64_t)(uintptr_t)pthread_getspecific(k);
        else { pthread_mutex_lock(&g_lock); pthread_mutex_unlock(&g_lock); }
    }
    return (double)(__rdtsc() - a) * g_rate / n;
}

static void memory_test(void)
{
    const size_t n = 32u << 20;
    uint64_t *p = malloc(n);
    if (!p) return;
    memset(p, 1, n);
    uint64_t a = __rdtsc();
    memset(p, 2, n);
    double w = (double)(__rdtsc() - a) * g_rate, r;
    __m256i s = _mm256_setzero_si256();
    a = __rdtsc();
    for (size_t i = 0; i < n / 8; i += 4) s = _mm256_xor_si256(s, _mm256_loadu_si256((const __m256i *)(p + i)));
    r = (double)(__rdtsc() - a) * g_rate;
    g_sink = (uint64_t)_mm256_extract_epi64(s, 0);
    /* a random walk over 32 KB (first-level cache) and over all of it */
    double walk[2];
    for (int k = 0; k < 2; k++) {
        const uint64_t slots = (k ? n : 32768) / 64;
        for (uint64_t i = 0; i < slots; i++) p[i * 8] = ((i * 5 + 0x2f35) % slots) * 8;
        uint64_t at = 0;
        a = __rdtsc();
        for (int i = 0; i < 200000; i++) at = p[at];
        walk[k] = (double)(__rdtsc() - a) * g_rate / 200000;
        g_sink = at;
    }
    say("memory: write %.1f GB/s, read %.1f GB/s, one read %.1f ns near, %.1f ns far", n / w, n / r, walk[0], walk[1]);
    free(p);
}

static void sleep_test(void)
{
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    (void)m;
    extern int _umtx_op(void *, int, unsigned long, void *, void *);
    static uint32_t word = 5;
    struct { struct timespec t; uint32_t flags, clock; } to = {{0, 30000000L}, 0, CLK_MONO};
    uint64_t c = real_ns(CLK_THREAD), w = real_ns(CLK_MONO);
    int r = _umtx_op(&word, 15 /* WAIT_UINT_PRIVATE */, 5, (void *)sizeof to, &to);
    say("sleeping thread: result %d after %.1f ms (30 asked), %.3f ms of work", r, (double)(real_ns(CLK_MONO) - w) / 1e6, (double)(real_ns(CLK_THREAD) - c) / 1e6);
}

void ps5_speed_start(void)
{
    /* the measurements only when asked for: an empty file speed-test.txt in the data folder */
    const int tests = access(DATA_DIR "/speed-test.txt", F_OK) == 0;
    const int measure = 1;              /* test builds: where the game thread's time goes, into stderr.txt */
    g_fd = 2;
    if (tests) g_fd = open(DATA_DIR "/speed.txt", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    uint64_t t0, n0, t1, n1;
    const struct timespec w = {0, 100000000L};
    pair(&t0, &n0);
    nanosleep(&w, NULL);
    pair(&t1, &n1);
    const double seen = (double)(n1 - n0) / (double)(t1 - t0);
    const uint64_t f = sceKernelGetTscFrequency();
    g_rate = f ? 1e9 / (double)f : seen;
    const int ok = t1 > t0 && fabs(g_rate / seen - 1.0) < 0.001;
    if (!ok) g_rate = seen;
    say("clock: counter %llu Hz, measured %.0f Hz: %s", (unsigned long long)f, 1e9 / seen, ok ? "agrees" : "differs, the measured one is used");
    publish((struct base){t1, n1, g_rate});
    pthread_t s;
    if (!measure) { pthread_create(&s, NULL, steer_only, NULL); return; }
    pthread_key_create(&g_key, thread_gone);
    if (tests) {
    say("reading the time: system %.0f ns, ours %.0f ns; thread data %.1f ns; lock %.1f ns", each(0), each(1), each(2), each(3));
    double one = spin_ns(), four[4];
    pthread_t th[4];
    int made = 0;
    uint64_t a = __rdtsc();
    for (; made < 4; made++) if (pthread_create(&th[made], NULL, spin_thread, &four[made])) break;
    for (int i = 0; i < made; i++) pthread_join(th[i], NULL);
    say("processor: %.2f GHz; four threads at once took %.2f times as long as one", 67108864.0 / one, (double)(__rdtsc() - a) * g_rate / one);
    memory_test();
    sleep_test();
    }
    say("main thread cpus %04llx priority %d", (unsigned long long)affinity(pthread_self()), priority(pthread_self()));
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sample;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    int bad = sigaction(SIGPROF, &sa, NULL);
    g_ready = 1;
    int r = pthread_create(&s, NULL, sampler, NULL);
    say("sampler: signal %d thread %d", bad, r);
}

/* The driver, waiting for a frame, looks again only every millisecond once it has waited 1.5 ms (radv_ps5_winsys.c): a
 * frame done just before the picture changes could be seen too late for it, and showed one picture later. It looks every
 * tenth of one. */
void __real_radv_ps5_sleep_us(unsigned microseconds);
void __wrap_radv_ps5_sleep_us(unsigned microseconds) { __real_radv_ps5_sleep_us(microseconds > 100 ? 100 : microseconds); }

/* The console counts 16 processors; an app's threads run on 13 of them. The game sizes its groups of threads by this. */
int32_t scePthreadGetaffinity(pthread_t t, uint64_t *mask);
long __real_sysconf(int name);
int ps5_processors(void)
{
    static volatile int known;
    uint64_t mask = 0;
    if (!known) known = scePthreadGetaffinity(pthread_self(), &mask) == 0 && mask ? __builtin_popcountll(mask) : (int)__real_sysconf(_SC_NPROCESSORS_ONLN);
    return known;
}
long __wrap_sysconf(int name) { return name == _SC_NPROCESSORS_ONLN || name == _SC_NPROCESSORS_CONF ? ps5_processors() : __real_sysconf(name); }
/* Rust's own count asks this first: no answer, so that it takes sysconf's */
int __wrap_cpuset_getaffinity(int level, int which, int64_t id, size_t size, void *set) { (void)level; (void)which; (void)id; (void)size; (void)set; errno = ENOSYS; return -1; }
