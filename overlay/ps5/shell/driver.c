/* Between the graphics driver and the console (linked with --wrap). SPDX-License-Identifier: GPL-3.0-or-later
 * - Handing work to the graphics chip: the console's call returned only once much of the work before was done (10 to 16 ms a frame
 *   with frame generation), and the driver's and wgpu's queue locks are held meanwhile, so the HUD's thread and the next frame stood
 *   behind it. A thread of its own makes the call now, in the same order. RAC_SUBMIT_THREAD=0: as before.
 * - The display's real refresh rate, measured.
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

static void *submitter(void *unused)
{
    (void)unused;
    uint64_t since = now_ns(), in_submit = 0, in_suspend = 0, worst = 0;
    unsigned n = 0, points = 0;
    pthread_mutex_lock(&g_lock);
    for (;;) {
        while (!g_count) pthread_cond_wait(&g_more, &g_lock);
        while (g_count) {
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
            const uint64_t t = now_ns() - a;
            in_submit += t;
            if (t > worst) worst = t;
            n++;
            if (r != 0) { atomic_store(&g_failed, r); say("driver: a submission failed: 0x%08x\n", (unsigned)r); }
            pthread_mutex_lock(&g_lock);
            g_head = (g_head + 1) % QUEUE;
            g_count--;
            pthread_cond_signal(&g_less);
        }
        pthread_mutex_unlock(&g_lock);
        /* without it the console starts the work up to a refresh late (radv_ps5_platform.c) */
        const uint64_t a = now_ns();
        const int32_t r = __real_sceAgcSuspendPoint();
        const uint64_t b = now_ns();
        in_suspend += b - a;
        points++;
        if (r != 0) say("driver: suspend point: 0x%08x\n", (unsigned)r);
        if (b - since > 10000000000ull) {
            const double s = (double)(b - since) / 1e9;
            say("driver: %.0f submissions a second, %.2f ms each (worst %.1f), %.0f suspend points of %.2f ms\n", n / s, (double)in_submit / 1e6 / (n ? n : 1), (double)worst / 1e6, points / s, (double)in_suspend / 1e6 / (points ? points : 1));
            since = b; in_submit = in_suspend = worst = 0; n = points = 0;
        }
        pthread_mutex_lock(&g_lock);
    }
    return NULL;
}
static void submit_start(void)
{
    const char *e = getenv("RAC_SUBMIT_THREAD");
    pthread_t t;
    if (e && *e == '0') return;
    if (pthread_create(&t, NULL, submitter, NULL) == 0) { pthread_detach(t); atomic_store(&g_threaded, 1); }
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

int32_t __real_sceVideoOutOpen(int32_t user, int32_t bus, int32_t index, const void *param);
int32_t __real_sceVideoOutConfigureOutput(int32_t handle, uint32_t mode, const void *a, const void *b, const void *c);
int32_t sceVideoOutWaitVblank(int32_t handle);
void ps5_winit_set_refresh(uint32_t millihertz);
static atomic_int g_display = -1;
static int g_changed;

int32_t __wrap_sceVideoOutConfigureOutput(int32_t handle, uint32_t mode, const void *a, const void *b, const void *c)
{
    const int32_t r = __real_sceVideoOutConfigureOutput(handle, mode, a, b, c);
    say("display: output mode %u: 0x%08x\n", mode, (unsigned)r);
    /* A display takes a moment to change over. The driver times the refresh at once, saw the old 60 Hz and took the mode back. */
    if (r == 0 && !g_changed) {
        g_changed = 1;
        const uint64_t start = now_ns();
        int fast = 0;
        double ms = 0;
        while (fast < 8 && now_ns() - start < 1500000000ull) {
            const uint64_t t = now_ns();
            if (sceVideoOutWaitVblank(handle) != 0) break;
            ms = (double)(now_ns() - t) / 1e6;
            fast = ms < 12.5 ? fast + 1 : 0;
        }
        say("display: %s after %.0f ms (last refresh %.2f ms)\n", fast >= 8 ? "changed over" : "still at the old rate", (double)(now_ns() - start) / 1e6, ms);
    }
    return r;
}
/* The rate is measured, not asked for: the display may need a second after a change of mode, and the mode the driver names was
 * 59.94 Hz on a display that showed 120 pictures a second. */
static void *measure(void *unused)
{
    (void)unused;
    uint32_t last = 0;
    for (int round = 0; round < 6; round++) {
        const struct timespec wait = {round < 2 ? 1 : 5, 0};
        nanosleep(&wait, NULL);
        const int32_t h = atomic_load(&g_display);
        if (sceVideoOutWaitVblank(h) != 0) continue;
        const uint64_t a = now_ns();
        int n = 0;
        while (n < 60 && sceVideoOutWaitVblank(h) == 0) n++;
        const double ms = (double)(now_ns() - a) / 1e6 / (n ? n : 1);
        if (n < 60 || ms < 3 || ms > 45) continue;
        /* the rates a console sends */
        const uint32_t rate = ms < 9.5 ? 119880 : ms > 15 && ms < 18.5 ? 59940 : (uint32_t)(1e6 / ms);
        if (rate != last) { say("display: a refresh every %.3f ms: %.2f Hz\n", ms, rate / 1000.0); ps5_winit_set_refresh(rate); last = rate; }
    }
    return NULL;
}
int32_t __wrap_sceVideoOutOpen(int32_t user, int32_t bus, int32_t index, const void *param)
{
    const int32_t h = __real_sceVideoOutOpen(user, bus, index, param);
    pthread_t t;
    if (h >= 0 && atomic_exchange(&g_display, h) < 0 && pthread_create(&t, NULL, measure, NULL) == 0) pthread_detach(t);
    return h;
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
