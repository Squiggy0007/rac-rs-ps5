/* RAC-RS for PS5, the launcher's start-up code. SPDX-License-Identifier: GPL-3.0-or-later
 * The launcher's own main (src/main.cpp) is linked as launcher_main. From the OpenRAC PS5 port; the start-up order and system
 * calls follow RUFFLE5's shell/main.c (GPL-3.0-or-later). */
#include "pack.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <pthread_np.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#define DATA_DIR "/data/rac-ps5"
#define CODE_SPAN 0x40000000ull
#ifndef PORT_BUILD
#define PORT_BUILD "?"
#endif

void ps5_fp_ieee(void);
int32_t sceAgcInit(uint32_t version);
int sceSystemServiceHideSplashScreen(void);
int sceSystemServiceLoadExec(const char *path, char *const argv[]);
void *vk_icdGetInstanceProcAddr(void *instance, const char *name);
int launcher_main(int argc, char **argv);
int ps5_import_count(void);
const char *ps5_import_null(int i);
void ps5_speed_start(void);

/* SDL's PS5 video part takes the driver from here */
const void *ps5_vk_get_instance_proc_addr(void) { return (const void *)vk_icdGetInstanceProcAddr; }

typedef struct { char head[45]; char message[3075]; } notify_t;
int sceKernelSendNotificationRequest(int, notify_t *, size_t, int);
static void toast(const char *msg)
{
    static notify_t r;
    memset(&r, 0, sizeof r);
    strncpy(r.message, msg, sizeof r.message - 1);
    sceKernelSendNotificationRequest(0, &r, sizeof r, 0);
}

/* What the program writes to descriptors 1 and 2 goes to stderr.txt (the console refuses dup2; linked with --wrap). */
static int g_errfd = -1;
ssize_t __real_write(int fd, const void *p, size_t n);
ssize_t __real_writev(int fd, const struct iovec *v, int n);
static int out_fd(int fd) { return (fd == 1 || fd == 2) && g_errfd >= 0 ? g_errfd : fd; }
ssize_t pack_write(int fd, const void *p, size_t n);      /* pack.c */
ssize_t __wrap_write(int fd, const void *p, size_t n) { const ssize_t packed = pack_write(fd, p, n); return packed != -2 ? packed : __real_write(out_fd(fd), p, n); }
ssize_t __wrap_writev(int fd, const struct iovec *v, int n) { return __real_writev(out_fd(fd), v, n); }

static int g_log = -1;
static void say(const char *fmt, ...)
{
    char b[600];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b - 1, fmt, ap);
    va_end(ap);
    if (n < 0 || g_log < 0) return;
    if (n > (int)sizeof b - 2) n = (int)sizeof b - 2;
    b[n++] = '\n';
    __real_write(g_log, b, (size_t)n);
}
/* the kit's name-lookup code logs through this */
void evo_boot_log(const char *fmt, ...) { (void)fmt; }

/* ---- crashes. launcher-crash.txt gets the signal, the place and the calls that led
 * there, as distances from main() (tools/crash.py turns them into names). Only write(): the program's state is unknown. */
int main(int argc, char **argv);
static struct sigaction g_next[32];

static void put(int fd, const char *name, uint64_t v)
{
    char b[64];
    int n = 0;
    while (name[n] && n < 40) { b[n] = name[n]; n++; }
    b[n++] = '0'; b[n++] = 'x';
    for (int i = 60; i >= 0; i -= 4) b[n++] = "0123456789abcdef"[(v >> i) & 15];
    b[n++] = '\n';
    __real_write(fd, b, (size_t)n);
}

static void on_crash(int sig, siginfo_t *si, void *ctx)
{
    static volatile int once;
    if (!once++) {
        const mcontext_t *m = &((ucontext_t *)ctx)->uc_mcontext;
        const uint64_t at = (uint64_t)(uintptr_t)&main;
        int fd = open(DATA_DIR "/launcher-crash.txt", O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd < 0) fd = g_errfd;
        put(fd, "signal ", (uint64_t)sig);
        put(fd, "address ", (uint64_t)(uintptr_t)si->si_addr);
        put(fd, "main ", at);
        put(fd, "rip ", (uint64_t)m->mc_rip);
        put(fd, "rsp ", (uint64_t)m->mc_rsp);
        put(fd, "rip-main ", (uint64_t)m->mc_rip - at);
        const uint64_t *sp = (const uint64_t *)(uintptr_t)(m->mc_rsp & ~7ull);
        for (int i = 0, found = 0; i < 4096 && found < 64; i++) {
            uint64_t d = sp[i] - at + CODE_SPAN;    /* code before main too */
            if (d < 2 * CODE_SPAN) { put(fd, "call ", sp[i] - at); found++; }
        }
        fsync(fd);
        toast("The RAC-RS launcher crashed. Please send all the .txt files from /data/rac-ps5");
    }
    if (sig < 32 && g_next[sig].sa_sigaction) g_next[sig].sa_sigaction(sig, si, ctx);
    _exit(3);
}

int __real_sigaction(int sig, const struct sigaction *act, struct sigaction *old);
static int is_fault(int s) { return s == SIGSEGV || s == SIGBUS || s == SIGILL || s == SIGFPE || s == SIGABRT || s == SIGSYS || s == SIGTRAP; }
/* the program's own handlers for these run after on_crash */
int __wrap_sigaction(int sig, const struct sigaction *act, struct sigaction *old)
{
    if (!is_fault(sig)) return __real_sigaction(sig, act, old);
    if (old) *old = g_next[sig];
    if (act) {
        g_next[sig] = *act;
        if (!(act->sa_flags & SA_SIGINFO)) g_next[sig].sa_sigaction = NULL;    /* SIG_DFL, SIG_IGN */
    }
    return 0;
}

static void crash_setup(void)
{
    static char stack[65536] __attribute__((aligned(16)));
    stack_t ss = {.ss_sp = stack, .ss_size = sizeof stack, .ss_flags = 0};
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    rename(DATA_DIR "/launcher-crash.txt", DATA_DIR "/before-launcher-crash.txt");
    int bad = sigaltstack(&ss, NULL) != 0;
    for (int s = 1; s < 32; s++) if (is_fault(s)) bad += __real_sigaction(s, &sa, NULL) != 0;
    say("crash report: %s", bad ? "not fully available" : "on");
}

#define LOG_NAME "launcher.txt"
#define ERR_NAME "launcher-errors.txt"
#define NEXT "exit"

/* ---- the end: exit() runs the program's own handlers, then this one, and the system closes the app (going on past it can
 * crash while driver threads run) */
static void leave(int seconds)
{
    const struct timespec wait = {seconds, 100000000L}, ten = {10, 0};
    fsync(g_log);
    nanosleep(&wait, NULL);
    int e = sceSystemServiceLoadExec(NEXT, NULL);
    say("LoadExec " NEXT ": 0x%08x", (unsigned)e);
    sceSystemServiceLoadExec("exit", NULL);
    nanosleep(&ten, NULL);
}
static void at_end(void) { say("finished"); leave(1); }

void __real_exit(int code) __attribute__((noreturn));
void __wrap_exit(int code) __attribute__((noreturn));
void __wrap_exit(int code)
{
    say("exit code %d", code);
    if (code) toast("The RAC-RS launcher stopped with an error. Please send " LOG_NAME " and " ERR_NAME " from /data/rac-ps5");
    __real_exit(code);
}

/* ---- what runs */
struct run { int argc; char *argv[64]; };
static struct run g_run;
static void add(const char *a) { if (g_run.argc < 63) g_run.argv[g_run.argc++] = strdup(a); }

static void *program_thread(void *p)
{
    (void)p;
    ps5_fp_ieee();
    int rc = launcher_main(g_run.argc, g_run.argv);
    say("the program ended with %d", rc);
    exit(rc);
}

int main(int argc, char **argv)
{
    ps5_fp_ieee();
    umask(0);       /* what the app makes can be deleted by the player's file tools, which run as someone else */
    mkdir(DATA_DIR, 0777);
    /* the logs of the time before stay, as before-... */
    rename(DATA_DIR "/" LOG_NAME, DATA_DIR "/before-" LOG_NAME);
    rename(DATA_DIR "/" ERR_NAME, DATA_DIR "/before-" ERR_NAME);
    g_log = open(DATA_DIR "/" LOG_NAME, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    g_errfd = open(DATA_DIR "/" ERR_NAME, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    setvbuf(stderr, NULL, _IONBF, 0);
    say("RAC-RS for PS5, build " PORT_BUILD ", launcher");
    crash_setup();
    for (int i = 0; i < argc && argv && argv[i]; i++) say("argument %d: %s", i, argv[i]);
    int missing = 0;
    for (int i = 0; i < ps5_import_count(); i++) {
        const char *n = ps5_import_null(i);
        if (n) { missing++; say("missing on this console: %s", n); }
    }
    say("%d system functions checked, %d missing", ps5_import_count(), missing);
    say("graphics init = 0x%08x", (unsigned)sceAgcInit(8));
    setenv("HOME", DATA_DIR, 1);
    atexit(at_end);
    static const char *const own[] = {"", "/iso", "/launcher", "/player"};
    for (unsigned i = 0; i < sizeof own / sizeof own[0]; i++) { char d[200]; snprintf(d, sizeof d, DATA_DIR "%s", own[i]); mkdir(d, 0777); chmod(d, 0777); }
    add("/app0/launcher");
    ps5_speed_start();
    say("hide splash = 0x%08x", (unsigned)sceSystemServiceHideSplashScreen());
    /* on a thread with a large stack: the programs' functions nest deeper than the main thread allows */
    pthread_attr_t at;
    pthread_t t;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 64u << 20);
    int e = pthread_create(&t, &at, program_thread, NULL);
    say("starting the launcher: %d", e);
    if (e) program_thread(NULL);
    pthread_join(t, NULL);
    for (;;) pause();
}
