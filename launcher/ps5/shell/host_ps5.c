/* What the launcher asks of the console (launcher/src/host.h). SPDX-License-Identifier: GPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <sys/param.h>
#include <sys/mount.h>
#include <sys/sysctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../../src/host.h"

int sceSystemServiceLoadExec(const char *path, char *const argv[]);

const char *host_data_root(void) { return "/data/rac-ps5"; }
const char *host_other_images(void) { return "/data/openrac/iso\n/data/openrac"; }
const char *host_app_root(void) { return "/app0"; }
const char *host_app_places(void)
{
    return "/data/homebrew\n/data/etaHEN/games\n/data/games\n/mnt/ext0/homebrew\n/mnt/ext1/homebrew\n/mnt/usb0/homebrew\n/mnt/usb1/homebrew\n/mnt/usb2/homebrew\n/mnt/usb3/homebrew\n"
           "/mnt/ext0/etaHEN/games\n/mnt/ext1/etaHEN/games\n/mnt/usb0/etaHEN/games\n/mnt/usb1/etaHEN/games\n/user/app";
}
/* mbedTLS asks here for its random numbers (launcher/src/tls_config.h): the kernel's, by either of its two doors. */
int mbedtls_hardware_poll(void *data, unsigned char *out, size_t size, size_t *made)
{
    (void)data;
    *made = 0;
    const int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        size_t at = 0;
        for (ssize_t n; at < size && (n = read(fd, out + at, size - at)) > 0;) at += (size_t)n;
        close(fd);
        if (at == size) { *made = size; return 0; }
    }
    for (size_t at = 0; at < size;) {
        const int what[2] = {CTL_KERN, KERN_ARND};
        size_t n = size - at < 128 ? size - at : 128;
        if (sysctl(what, 2, out + at, &n, NULL, 0) != 0 || !n) return -1;
        at += n;
        *made = at;
    }
    return 0;
}
/* by write(): the console's stdio would keep it from the log file (main.c) */
void host_log(const char *line)
{
    char b[2048];
    int n = snprintf(b, sizeof b, "%s\n", line);
    if (n > 0) write(2, b, n < (int)sizeof b ? (size_t)n : sizeof b - 1);
}
static void say(const char *what, unsigned code) { char b[200]; snprintf(b, sizeof b, "%s 0x%08x", what, code); host_log(b); }

/* The kit's statvfs() makes its numbers up (16 GB free, always). The kernel's own answer, where an app gets it; else none. */
int _fstatfs(int fd, struct statfs *s);
uint64_t host_free_space(const char *folder)
{
    static int told;
    char p[700];
    snprintf(p, sizeof p, "%s/launcher.txt", folder);
    int fd = open(p, O_RDONLY);
    if (fd < 0) return 0;
    struct statfs s;
    memset(&s, 0, sizeof s);
    errno = 0;
    const int r = _fstatfs(fd, &s), e = errno;
    close(fd);
    const uint64_t all = s.f_blocks * s.f_bsize, left = s.f_bavail > 0 ? (uint64_t)s.f_bavail * s.f_bsize : 0;
    if (!told++) {
        char b[400];
        snprintf(b, sizeof b, "free space: %d/%d, version %x, blocks of %llu: %lld free of %llu, %.40s on %.80s", r, e, (unsigned)s.f_version, (unsigned long long)s.f_bsize, (long long)s.f_bavail, (unsigned long long)s.f_blocks, s.f_fstypename, s.f_mntonname);
        host_log(b);
    }
    return r == 0 && s.f_bsize >= 512 && s.f_bsize <= 1u << 24 && left <= all && all < 1ull << 45 ? left : 0;
}

int host_restart(void)
{
    char *a[1] = {NULL};
    host_log("starting again");
    const int e = sceSystemServiceLoadExec("/app0/eboot.bin", a);
    say("LoadExec:", (unsigned)e);
    if (e == 0) for (int i = 0; i < 100; i++) usleep(100000);
    return e ? e : -2;
}

int host_play(const char *program, int argc, const char *const *argv)
{
    char path[100], *a[64];
    int n = 0;
    snprintf(path, sizeof path, "/app0/%s", program);
    if (access(path, R_OK) != 0) { say(path, 0xffffffffu); return -1; }
    for (int i = 0; i < argc && n < 63; i++) a[n++] = (char *)argv[i];
    a[n] = NULL;
    host_log(path);
    int e = sceSystemServiceLoadExec(path, a);
    say("LoadExec:", (unsigned)e);
    if (e == 0) for (int i = 0; i < 100; i++) usleep(100000);    /* the system replaces this program */
    return e ? e : -2;
}
