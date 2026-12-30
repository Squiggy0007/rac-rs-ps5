/* Between the graphics driver and the console (linked with --wrap). SPDX-License-Identifier: GPL-3.0-or-later
 * - Handing work to the graphics chip: the console's call returned only once much of the work before was done (10 to 16 ms a frame
 *   with frame generation), and the driver's and wgpu's queue locks are held meanwhile, so the HUD's thread and the next frame stood
 *   behind it. A thread of its own makes the call now, in the same order. RAC_SUBMIT_THREAD=0: as before.
 * - The display: 120 Hz with VRR, which the driver took for 48 Hz, and evenly spaced pictures.
 * - What the driver prints to stderr goes to stderr.txt. */
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

static void say(const char *f, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *f, ...)
{
    char b[512];
    va_list v;
    va_start(v, f);
    int n = vsnprintf(b, sizeof b, f, v);
    va_end(v);
    if (n > (int)sizeof b - 1) n = sizeof b - 1;
    if (n > 0) (void)!write(2, b, (size_t)n);
}

/* ---- work for the graphics chip */

struct dcb { uint32_t w[16]; };                 /* as large as any description the call takes */
struct submit { void *words; uint32_t count; }; /* radv_ps5_platform.c, struct ps5_agc_submit_description */
int32_t __real_sceAgcDriverSubmitDcb(void *description);
int32_t __real_sceAgcSuspendPoint(void);

#define QUEUE 256
static struct dcb g_queue[QUEUE];
static unsigned g_head, g_count;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_more = PTHREAD_COND_INITIALIZER, g_less = PTHREAD_COND_INITIALIZER;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static atomic_int g_threaded, g_failed;

static uint64_t g_suspend_ns, g_suspend_worst;       /* since the last line in the log */
static unsigned g_points, g_kick;                    /* under g_lock */
static pthread_cond_t g_kicked = PTHREAD_COND_INITIALIZER;

/* Without a suspend point the console starts the work up to a refresh late (radv_ps5_platform.c). One can take as long as the work
 * before it: on a thread of its own no submission stands behind it. */
static void *kicker(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&g_lock);
    for (;;) {
        while (!g_kick) pthread_cond_wait(&g_kicked, &g_lock);
        g_kick = 0;
        pthread_mutex_unlock(&g_lock);
        const uint64_t a = now_ns();
        const int32_t r = __real_sceAgcSuspendPoint();
        const uint64_t t = now_ns() - a;
        if (r != 0) say("driver: suspend point: 0x%08x\n", (unsigned)r);
        pthread_mutex_lock(&g_lock);
        g_suspend_ns += t;
        if (t > g_suspend_worst) g_suspend_worst = t;
        g_points++;
    }
    return NULL;
}
static void *submitter(void *unused)
{
    (void)unused;
    uint64_t since = now_ns(), in_submit = 0, worst = 0;
    unsigned n = 0;
    pthread_mutex_lock(&g_lock);
    for (;;) {
        while (!g_count) pthread_cond_wait(&g_more, &g_lock);
        struct dcb d = g_queue[g_head];
        pthread_mutex_unlock(&g_lock);
        const uint64_t a = now_ns();
        int32_t r = __real_sceAgcDriverSubmitDcb(&d);
        /* nobody could wait for work that never went: once more, after a moment */
        for (int again = 0; r != 0 && again < 5; again++) {
            const struct timespec w = {0, 2000000};
            nanosleep(&w, NULL);
            r = __real_sceAgcDriverSubmitDcb(&d);
        }
        const uint64_t b = now_ns();
        in_submit += b - a;
        if (b - a > worst) worst = b - a;
        n++;
        if (r != 0) { atomic_store(&g_failed, r); say("driver: a submission failed: 0x%08x\n", (unsigned)r); }
        pthread_mutex_lock(&g_lock);
        g_head = (g_head + 1) % QUEUE;
        g_count--;
        g_kick = 1;
        pthread_cond_signal(&g_kicked);
        pthread_cond_signal(&g_less);
        if (b - since > 10000000000ull) {
            const double s = (double)(b - since) / 1e9;
            const unsigned p = g_points;
            const uint64_t sn = g_suspend_ns, sw = g_suspend_worst;
            g_points = 0; g_suspend_ns = g_suspend_worst = 0;
            pthread_mutex_unlock(&g_lock);
            say("driver: %.0f submissions a second, %.2f ms each (worst %.1f), %.0f suspend points of %.2f ms (worst %.1f)\n", n / s, (double)in_submit / 1e6 / (n ? n : 1), (double)worst / 1e6, p / s, (double)sn / 1e6 / (p ? p : 1), (double)sw / 1e6);
            since = b; in_submit = worst = 0; n = 0;
            pthread_mutex_lock(&g_lock);
        }
    }
    return NULL;
}
static void submit_start(void)
{
    const char *e = getenv("RAC_SUBMIT_THREAD");
    pthread_t t;
    if (e && *e == '0') return;
    if (pthread_create(&t, NULL, kicker, NULL) == 0) {
        pthread_detach(t);
        if (pthread_create(&t, NULL, submitter, NULL) == 0) { pthread_detach(t); atomic_store(&g_threaded, 1); }
    }
    say("driver: submissions on a thread of their own: %s\n", atomic_load(&g_threaded) ? "yes" : "no");
}
int32_t __wrap_sceAgcDriverSubmitDcb(void *description)
{
    pthread_once(&g_once, submit_start);
    if (!atomic_load(&g_threaded)) return __real_sceAgcDriverSubmitDcb(description);
    const int32_t bad = atomic_exchange(&g_failed, 0);
    if (bad) return bad;
    struct dcb d = {{0}};
    memcpy(&d, description, sizeof(struct submit));
    pthread_mutex_lock(&g_lock);
    while (g_count == QUEUE) pthread_cond_wait(&g_less, &g_lock);
    g_queue[(g_head + g_count) % QUEUE] = d;
    g_count++;
    pthread_cond_signal(&g_more);
    pthread_mutex_unlock(&g_lock);
    return 0;
}
/* the thread above makes them */
int32_t __wrap_sceAgcSuspendPoint(void) { return atomic_load(&g_threaded) ? 0 : __real_sceAgcSuspendPoint(); }

/* ---- the display */

/* With VRR the display refreshes when a picture comes, 8.34 ms after the last one at the earliest, and by itself only after 20.9 ms.
 * The driver times the refresh while nothing is shown yet, sees 48 Hz, and gave the 120 Hz mode back. */
int32_t __real_sceVideoOutConfigureOutput(int32_t handle, uint32_t mode, const void *a, const void *b, const void *c);
int32_t __real_sceVideoOutWaitVblank(int32_t handle);
void ps5_winit_set_refresh(uint32_t millihertz);
#define HIGH 15u
static atomic_int g_vrr, g_pass;
static int g_changed;

int ps5_display_vrr(void) { return atomic_load(&g_vrr); }

int32_t __wrap_sceVideoOutConfigureOutput(int32_t handle, uint32_t mode, const void *a, const void *b, const void *c)
{
    const int32_t r = __real_sceVideoOutConfigureOutput(handle, mode, a, b, c);
    say("display: output mode %u: 0x%08x\n", mode, (unsigned)r);
    if (r != 0 || mode != HIGH || g_changed) return r;
    g_changed = 1;
    const uint64_t start = now_ns();
    int fast = 0, own = 0;
    double ms = 0;
    /* a display takes up to a second to change over */
    while (fast < 8 && own < 24 && now_ns() - start < 1500000000ull) {
        const uint64_t t = now_ns();
        if (__real_sceVideoOutWaitVblank(handle) != 0) break;
        ms = (double)(now_ns() - t) / 1e6;
        fast = ms > 6 && ms < 9.5 ? fast + 1 : 0;
        own = ms > 18.5 && ms < 22.5 ? own + 1 : 0;       /* no fixed rate: 60 Hz is 16.7, 50 Hz is not sent with this mode */
    }
    if (own >= 24) atomic_store(&g_vrr, 1);
    say("display: %s after %.0f ms (last refresh %.2f ms)\n", fast >= 8 ? "120 Hz" : own >= 24 ? "120 Hz with VRR" : "still at the old rate", (double)(now_ns() - start) / 1e6, ms);
    if (fast >= 8 || own >= 24) {
        ps5_winit_set_refresh(119880);
        atomic_store(&g_pass, 7);                          /* the driver's own measurement, answered at once: it keeps the mode */
    }
    return r;
}
int32_t __wrap_sceVideoOutWaitVblank(int32_t handle)
{
    if (atomic_load(&g_pass) > 0 && atomic_fetch_sub(&g_pass, 1) > 0) {
        const struct timespec w = {0, 100000};
        nanosleep(&w, NULL);
        return 0;
    }
    return __real_sceVideoOutWaitVblank(handle);
}

/* Pictures in pairs (frame generation: the in-between one, then the frame): a VRR display shows the second 8.34 ms after the first and
 * holds it for the rest, so at 45 frames a second the steps were 8 and 14 ms. The second one waits until half of the frame's time is
 * over. On a thread of its own: the driver holds its lock around the call. */
int32_t __real_sceVideoOutSubmitFlip(int32_t handle, int32_t buffer, uint32_t mode, int64_t argument);
struct flip { int32_t handle, buffer; uint32_t mode; int64_t argument; int second; };
#define FLIPS 32
static struct flip g_flips[FLIPS];
static unsigned g_fhead, g_fcount;
static unsigned char g_tags[64];
static unsigned g_thead, g_tcount;
static pthread_mutex_t g_flock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_fmore = PTHREAD_COND_INITIALIZER;
static uint64_t g_first, g_shown;                          /* when the last pair's first picture went, and the last picture */
static double g_every;                                     /* ms between pairs, smoothed */
static struct { unsigned n; double sum, worst; uint64_t since; } g_steps;

/* The next picture handed to the driver is a pair's first (0) or second (1); 2: no pairs any more. */
void ps5_flip_next(int which)
{
    pthread_mutex_lock(&g_flock);
    if (which > 1) g_tcount = 0;
    else if (g_tcount < sizeof g_tags) g_tags[(g_thead + g_tcount++) % sizeof g_tags] = (unsigned char)(which + 1);
    pthread_mutex_unlock(&g_flock);
}
static int32_t flip(const struct flip *f)
{
    int32_t r = __real_sceVideoOutSubmitFlip(f->handle, f->buffer, f->mode, f->argument);
    for (int again = 0; r != 0 && again < 20; again++) {   /* its queue is full for a moment */
        const struct timespec w = {0, 1000000};
        nanosleep(&w, NULL);
        r = __real_sceVideoOutSubmitFlip(f->handle, f->buffer, f->mode, f->argument);
    }
    if (r != 0) say("display: a picture was refused: 0x%08x\n", (unsigned)r);
    const uint64_t t = now_ns();
    const double ms = g_shown ? (double)(t - g_shown) / 1e6 : 0;
    g_shown = t;
    if (ms > 0 && ms < 200) { g_steps.n++; g_steps.sum += ms; if (ms > g_steps.worst) g_steps.worst = ms; }
    if (!g_steps.since) g_steps.since = t;
    if (t - g_steps.since > 10000000000ull) {
        if (g_steps.n) say("display: %u pictures in 10 s, %.2f ms apart (worst %.1f)\n", g_steps.n, g_steps.sum / g_steps.n, g_steps.worst);
        g_steps.n = 0; g_steps.sum = g_steps.worst = 0; g_steps.since = t;
    }
    return r;
}
static void *flipper(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&g_flock);
    for (;;) {
        while (!g_fcount) pthread_cond_wait(&g_fmore, &g_flock);
        const struct flip f = g_flips[g_fhead];
        pthread_mutex_unlock(&g_flock);
        const uint64_t now = now_ns();
        if (f.second == 1) {
            const double ms = g_first ? (double)(now - g_first) / 1e6 : 0;
            if (ms > 5 && ms < 60) g_every = g_every > 0 ? g_every + (ms - g_every) * 0.15 : ms;
            g_first = now;
        } else if (f.second == 2 && g_first && g_every > 17.5) {
            const double half = g_every * 0.5 < 14 ? g_every * 0.5 : 14, gone = (double)(now - g_first) / 1e6;
            if (gone < half) {
                const struct timespec w = {0, (long)((half - gone) * 1e6)};
                nanosleep(&w, NULL);
            }
        }
        flip(&f);
        pthread_mutex_lock(&g_flock);
        g_fhead = (g_fhead + 1) % FLIPS;
        g_fcount--;
    }
    return NULL;
}
int32_t __wrap_sceVideoOutSubmitFlip(int32_t handle, int32_t buffer, uint32_t mode, int64_t argument)
{
    static int started;                                     /* only the driver's one flip thread comes here */
    struct flip f = {handle, buffer, mode, argument, 0};
    if (!atomic_load(&g_vrr)) return flip(&f);
    if (!started) {
        pthread_t t;
        started = pthread_create(&t, NULL, flipper, NULL) == 0 ? 1 : -1;
        if (started == 1) pthread_detach(t);
    }
    if (started < 0) return flip(&f);
    pthread_mutex_lock(&g_flock);
    if (g_tcount) { f.second = g_tags[g_thead]; g_thead = (g_thead + 1) % sizeof g_tags; g_tcount--; }
    g_flips[(g_fhead + g_fcount) % FLIPS] = f;              /* the driver has 15 buffers at most, so never more on their way */
    g_fcount++;
    pthread_cond_signal(&g_fmore);
    pthread_mutex_unlock(&g_flock);
    return 0;
}

/* ---- the driver's words */

int __real_vfprintf(FILE *f, const char *format, va_list v);
int __wrap_vfprintf(FILE *f, const char *format, va_list v)
{
    if (f != stderr) return __real_vfprintf(f, format, v);
    char b[1024];
    int n = vsnprintf(b, sizeof b, format, v);
    if (n > 0) (void)!write(2, b, (size_t)(n < (int)sizeof b ? n : (int)sizeof b - 1));
    return n;
}
int __wrap_fprintf(FILE *f, const char *format, ...)
{
    va_list v;
    va_start(v, format);
    const int n = __wrap_vfprintf(f, format, v);
    va_end(v);
    return n;
}
