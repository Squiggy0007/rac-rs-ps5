/* Large thread stacks in the console's big (direct) memory. SPDX-License-Identifier: GPL-3.0-or-later
 * The system takes a stack out of the small (flexible) memory, 1 GB in all, and counts all of it at once. The game's threads ask
 * for 16 to 256 MB each, Going Commando's and its level builder's for more than there is: nothing was left for the code built from
 * the disc, and the slow interpreter ran it. */
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define MB (1024u * 1024u)
#define SMALL (2 * MB)          /* up to here the platform's own way */
#define UNIT 0x10000u
#define GUARD 0x10000u
#define PROTECTION 3            /* read, write */

int ps5p_reserve_placed(size_t bytes, uintptr_t hint, size_t alignment, int no_place, void **address);
int64_t sceKernelGetDirectMemorySize(void);
int32_t sceKernelAllocateDirectMemory(int64_t lo, int64_t hi, size_t n, size_t align, int type, int64_t *at);
int32_t sceKernelMapDirectMemory(void **at, size_t n, int prot, int flags, int64_t start, size_t align);
int32_t sceKernelReleaseDirectMemory(int64_t start, size_t n);
int32_t sceKernelMunmap(void *at, size_t n);

enum { FREE, GIVEN, RUNNING, ENDED };
static struct { char *base; size_t n; int state; time_t ended; } g_stacks[128];
static int g_count;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static pthread_key_t g_key;

static time_t seconds(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec; }

/* the thread's last steps still run on its stack: it is used again a few seconds later */
static void ended(void *slot)
{
    const intptr_t i = (intptr_t)slot - 1;
    pthread_mutex_lock(&g_lock);
    g_stacks[i].state = ENDED;
    g_stacks[i].ended = seconds();
    pthread_mutex_unlock(&g_lock);
}
static void once(void) { pthread_key_create(&g_key, ended); }

static bool map(char **base, size_t n)
{
    void *all = NULL;
    if (ps5p_reserve_placed(n + GUARD, 0, UNIT, -1, &all) != 0) return false;
    int64_t start = -1;
    void *at = (char *)all + GUARD, *mapped = at;
    if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), n, UNIT, 12 /* processor memory */, &start) != 0) { sceKernelMunmap(all, n + GUARD); return false; }
    if (sceKernelMapDirectMemory(&mapped, n, PROTECTION, 0x10 /* there */, start, UNIT) != 0 || mapped != at) {
        sceKernelReleaseDirectMemory(start, n);
        sceKernelMunmap(all, n + GUARD);
        return false;
    }
    *base = at;
    return true;
}

/* A thread that names itself (every named Rust thread does, first thing): its stack is known by its address. */
void ps5_stack_mine(void)
{
    char here;
    pthread_once(&g_once, once);
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_count; i++)
        if (g_stacks[i].state == GIVEN && &here >= g_stacks[i].base && &here < g_stacks[i].base + g_stacks[i].n) {
            g_stacks[i].state = RUNNING;
            pthread_setspecific(g_key, (void *)(intptr_t)(i + 1));
        }
    pthread_mutex_unlock(&g_lock);
}

int __real_pthread_attr_setstacksize(pthread_attr_t *a, size_t n);
int __wrap_pthread_attr_setstacksize(pthread_attr_t *a, size_t n)
{
    if (n <= SMALL) return __real_pthread_attr_setstacksize(a, n);
    /* 256 and 64 MB are a computer's figures, where only what is touched counts */
    n = n >= 256 * MB ? 64 * MB : n >= 64 * MB ? 32 * MB : (n + UNIT - 1) & ~(size_t)(UNIT - 1);
    pthread_once(&g_once, once);
    pthread_mutex_lock(&g_lock);
    int i = 0;
    while (i < g_count && !(g_stacks[i].state == ENDED && g_stacks[i].n == n && seconds() - g_stacks[i].ended > 3)) i++;
    if (i == g_count && i < 128 && map(&g_stacks[i].base, n)) g_stacks[g_count++].n = n;
    const bool have = i < g_count;
    if (have) g_stacks[i].state = GIVEN;
    char *base = have ? g_stacks[i].base : NULL;
    pthread_mutex_unlock(&g_lock);
    if (have && pthread_attr_setstack(a, base, n) == 0) return 0;
    if (have) { pthread_mutex_lock(&g_lock); g_stacks[i].state = ENDED; g_stacks[i].ended = seconds(); pthread_mutex_unlock(&g_lock); }
    return __real_pthread_attr_setstacksize(a, n);
}
