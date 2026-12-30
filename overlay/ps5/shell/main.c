/* rac-rs for PS5: start-up code. SPDX-License-Identifier: GPL-3.0-or-later
 * The start-up order and system calls follow RUFFLE5's shell/main.c (GPL-3.0-or-later). */
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#ifndef DATA_DIR
#define DATA_DIR "/data/rac-ps5"
#endif
#define CODE_SPAN 0x20000000ull
#ifndef PORT_BUILD
#define PORT_BUILD "?"
#endif
#define LOG_PATH DATA_DIR "/start.txt"

void ps5_fp_ieee(void);
int32_t sceAgcInit(uint32_t version);
int sceSystemServiceHideSplashScreen(void);
int sceSystemServiceLoadExec(const char *path, char *const argv[]);
void *vk_icdGetInstanceProcAddr(void *instance, const char *name);
int rac_ps5_main(void);
int ps5_import_count(void);
void ps5_speed_start(void);
const char *ps5_import_null(int i);

const void *ps5_vk_get_instance_proc_addr(void) { return (const void *)vk_icdGetInstanceProcAddr; }

typedef struct { char head[45]; char message[3075]; } notify_t;
int sceKernelSendNotificationRequest(int, notify_t *, size_t, int);
void ps5_notify(const char *msg)
{
    static notify_t r;
    memset(&r, 0, sizeof r);
    strncpy(r.message, msg, sizeof r.message - 1);
    sceKernelSendNotificationRequest(0, &r, sizeof r, 0);
}

/* Whatever the program writes to descriptor 2 goes to stderr.txt (the console refuses dup2; linked with --wrap). */
static int g_errfd = -1;
ssize_t __real_write(int fd, const void *p, size_t n);
ssize_t __real_writev(int fd, const struct iovec *v, int n);

/* One write to the console's disk takes about a millisecond, and Rust's error output makes one for every piece of a line: the
 * game thread stood still for 36 ms whenever it logged. The text waits here; a thread of its own writes it out. */
#define RING (1u << 20)
static char g_ring[RING];
static uint64_t g_in, g_out;            /* bytes ever put in and taken out */
static pthread_mutex_t g_ring_lock = PTHREAD_MUTEX_INITIALIZER, g_out_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int g_ring_on;

static void ring_write_out(int locked)
{
    if (locked) pthread_mutex_lock(&g_out_lock);
    for (;;) {
        if (locked) pthread_mutex_lock(&g_ring_lock);
        const uint64_t from = g_out, to = g_in;
        if (locked) pthread_mutex_unlock(&g_ring_lock);
        if (from == to) break;
        const size_t at = from % RING, n = to - from < RING - at ? (size_t)(to - from) : RING - at;
        const ssize_t w = __real_write(g_errfd, g_ring + at, n);
        if (locked) pthread_mutex_lock(&g_ring_lock);
        g_out = w > 0 ? from + (uint64_t)w : to;
        if (locked) pthread_mutex_unlock(&g_ring_lock);
        if (w <= 0) break;
    }
    if (locked) pthread_mutex_unlock(&g_out_lock);
}
static void ring_finish(void) { if (atomic_load(&g_ring_on)) ring_write_out(1); }
static void *ring_thread(void *p)
{
    (void)p;
    const struct timespec quarter = {0, 250000000L};
    for (;;) { nanosleep(&quarter, NULL); ring_write_out(1); }
    return NULL;
}
static void ring_start(void)
{
    pthread_t t;
    if (g_errfd < 0 || pthread_create(&t, NULL, ring_thread, NULL) != 0) return;
    atomic_store(&g_ring_on, 1);
    atexit(ring_finish);
}
/* 0: does not fit now */
static int ring_put(const struct iovec *v, int n)
{
    size_t all = 0;
    for (int i = 0; i < n; i++) all += v[i].iov_len;
    pthread_mutex_lock(&g_ring_lock);
    const int fits = all <= RING - (size_t)(g_in - g_out);
    if (fits) for (int i = 0; i < n; i++) {
        const char *p = v[i].iov_base;
        for (size_t left = v[i].iov_len; left;) {
            const size_t at = g_in % RING, part = left < RING - at ? left : RING - at;
            memcpy(g_ring + at, p, part);
            p += part; left -= part; g_in += part;
        }
    }
    pthread_mutex_unlock(&g_ring_lock);
    return fits;
}
static ssize_t to_errors(const struct iovec *v, int n)
{
    if (!atomic_load(&g_ring_on)) return __real_writev(g_errfd, v, n);
    if (!ring_put(v, n)) { ring_write_out(1); if (!ring_put(v, n)) return __real_writev(g_errfd, v, n); }
    ssize_t all = 0;
    for (int i = 0; i < n; i++) all += (ssize_t)v[i].iov_len;
    return all;
}
ssize_t __wrap_write(int fd, const void *p, size_t n)
{
    const struct iovec v = {(void *)(uintptr_t)p, n};
    return fd == 2 && g_errfd >= 0 ? to_errors(&v, 1) : __real_write(fd, p, n);
}
ssize_t __wrap_writev(int fd, const struct iovec *v, int n) { return fd == 2 && g_errfd >= 0 ? to_errors(v, n) : __real_writev(fd, v, n); }

static FILE *g_log;
void ps5_log(const char *msg)
{
    if (g_log) { fprintf(g_log, "%s\n", msg); fflush(g_log); }
}

/* the name-lookup code logs through this */
void evo_boot_log(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    ps5_log(line);
}

/* A crash report: the signal, the place and the calls that led there, as distances from main()
 * (tools/crash.py turns them into names). Only write() is used: the program is in an unknown state. */
#define CRASH_PATH DATA_DIR "/crash.txt"
int main(int argc, char **argv);
static char g_altstack[65536] __attribute__((aligned(16)));

static void put(int fd, const char *name, uint64_t v)
{
    char b[64];
    int n = 0;
    while (name[n] && n < 40) { b[n] = name[n]; n++; }
    b[n++] = '0'; b[n++] = 'x';
    for (int i = 60; i >= 0; i -= 4) b[n++] = "0123456789abcdef"[(v >> i) & 15];
    b[n++] = '\n';
    write(fd, b, (size_t)n);
}

static void on_crash(int sig, siginfo_t *si, void *ctx)
{
    static volatile int once;
    if (once++) _exit(3);
    const mcontext_t *m = &((ucontext_t *)ctx)->uc_mcontext;
    const uint64_t at = (uint64_t)(uintptr_t)&main;
    int fd = open(CRASH_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (atomic_exchange(&g_ring_on, 0)) ring_write_out(0);
    if (fd < 0) fd = 2;
    put(fd, "signal ", (uint64_t)sig);
    put(fd, "address ", (uint64_t)(uintptr_t)si->si_addr);
    put(fd, "main ", at);
    put(fd, "rip ", (uint64_t)m->mc_rip);
    put(fd, "rsp ", (uint64_t)m->mc_rsp);
    put(fd, "rip-main ", (uint64_t)m->mc_rip - at);
    ps5_notify("RAC-RS crashed: please send crash.txt, start.txt and stderr.txt");
    /* values on the stack that point into the program's code */
    const uint64_t *sp = (const uint64_t *)(uintptr_t)(m->mc_rsp & ~7ull);
    int found = 0;
    for (int i = 0; i < 4096 && found < 64; i++) {
        uint64_t d = sp[i] - at;
        if (d < CODE_SPAN) { put(fd, "call ", d); found++; }
    }
    fsync(fd);
    _exit(3);
}

static void crash_setup(void)
{
    unlink(CRASH_PATH);
    stack_t ss = {.ss_sp = g_altstack, .ss_size = sizeof g_altstack, .ss_flags = 0};
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    int bad = sigaltstack(&ss, NULL) != 0;
    const int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGSYS, SIGTRAP};
    for (unsigned i = 0; i < sizeof sigs / sizeof sigs[0]; i++) bad += sigaction(sigs[i], &sa, NULL) != 0;
    ps5_log(bad ? "crash report: not fully available" : "crash report: on");
}

/* sigaltstack is per thread: the game thread asks for its own */
void ps5_thread_altstack(void)
{
    static char other[65536] __attribute__((aligned(16)));
    stack_t ss = {.ss_sp = other, .ss_size = sizeof other, .ss_flags = 0};
    sigaltstack(&ss, NULL);
}

int main(int argc, char **argv)
{
    char line[200];
    ps5_fp_ieee();
    mkdir("/data/rac-ps5", 0777);
    mkdir(DATA_DIR, 0777);
    g_log = fopen(LOG_PATH, "w");
    /* by descriptor: the console's FILE is laid out differently from the SDK's, so fileno() is not to be trusted */
    int efd = open(DATA_DIR "/stderr.txt", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    g_errfd = efd;
    ps5_log("RAC-RS for PS5 started, program of build " PORT_BUILD);
    snprintf(line, sizeof line, "error output: %d", efd);
    ps5_log(line);
    crash_setup();
    ring_start();
    /* what the launcher says (launcher/src/app.cpp, play): the disc image, and the frame rate on the screen */
    for (int i = 0; argv && i + 1 < argc && argv[i] && argv[i + 1]; i++) {
        if (!strcmp(argv[i], "--disc")) setenv("ORACLE_ISO", argv[i + 1], 1);
        if (!strcmp(argv[i], "--build")) { snprintf(line, sizeof line, "app build %.20s", argv[i + 1]); ps5_log(line); }
        if (!strcmp(argv[i], "--meter")) setenv("RAC_FPS_METER", strcmp(argv[i + 1], "off") ? "log" : "0", 1);
    }
    int missing = 0;
    for (int i = 0; i < ps5_import_count(); i++) {
        const char *n = ps5_import_null(i);
        if (n) { missing++; snprintf(line, sizeof line, "missing on this console: %s", n); ps5_log(line); }
    }
    snprintf(line, sizeof line, "%d system functions checked, %d missing", ps5_import_count(), missing);
    ps5_log(line);
    snprintf(line, sizeof line, "graphics init = 0x%08x", (unsigned)sceAgcInit(8));
    ps5_log(line);
    snprintf(line, sizeof line, "hide splash = 0x%08x", (unsigned)sceSystemServiceHideSplashScreen());
    ps5_log(line);

    ps5_speed_start();
    ps5_log("starting the game thread");
    int rc = rac_ps5_main();
    snprintf(line, sizeof line, "finished with %d", rc);
    ps5_log(line);
    ring_finish();
    const struct timespec wait = {rc ? 6 : 0, 100000000L};
    nanosleep(&wait, NULL);
    /* the system ends the app; returning from main can crash while driver threads run */
    snprintf(line, sizeof line, "back to the launcher: 0x%08x", (unsigned)sceSystemServiceLoadExec("/app0/eboot.bin", NULL));
    ps5_log(line);
    sceSystemServiceLoadExec("exit", NULL);
    const struct timespec ten = {10, 0};
    nanosleep(&ten, NULL);
    return rc;
}
