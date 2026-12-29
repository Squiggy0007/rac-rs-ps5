/* Thousands of small files in one. SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A game's levels are some 16000 small files, and the console takes longer to make a file the more were made before it: 5 ms at first,
 * 150 ms later, 40 minutes for one game. OpenRAC's scripts and programs are left as they are. Their file functions come here first
 * (link.sh, --wrap): what the scripts write below a pack_memory() prefix is kept in memory, and when they rename the finished
 * folder to its place it is written there as one file, levels.pack. Below a folder with such a file, its contents answer.
 * Files made later in such a folder are ordinary ones on the disk and come before the pack's. */
#include "pack.h"
#define LINK_NAME "disc.link"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <stdarg.h>

#ifdef __FreeBSD__      /* the kit has its own of these four, and link.sh puts ours in front of them by name */
#define __real_opendir ps5_opendir
#define __real_readdir ps5_readdir
#define __real_closedir ps5_closedir
#define __real_access ps5_access
#define __wrap_opendir pack_opendir
#define __wrap_readdir pack_readdir
#define __wrap_closedir pack_closedir
#define __wrap_access pack_access
#endif
#define REAL(ret, name, ...) ret __real_##name(__VA_ARGS__); ret __wrap_##name(__VA_ARGS__)
REAL(int, close, int); REAL(ssize_t, read, int, void *, size_t); REAL(off_t, lseek, int, off_t, int);
REAL(ssize_t, pread, int, void *, size_t, off_t); REAL(int, fstat, int, struct stat *); REAL(int, stat, const char *, struct stat *);
int __real_access(const char *, int); int __wrap_access(const char *, int); REAL(int, mkdir, const char *, mode_t); REAL(int, rmdir, const char *); REAL(int, unlink, const char *);
REAL(int, rename, const char *, const char *); DIR *__real_opendir(const char *); DIR *__wrap_opendir(const char *);
struct dirent *__real_readdir(DIR *); struct dirent *__wrap_readdir(DIR *); int __real_closedir(DIR *); int __wrap_closedir(DIR *);
FILE *__real_fopen(const char *, const char *); FILE *__wrap_fopen(const char *, const char *); REAL(int, remove, const char *); REAL(int, chmod, const char *, mode_t); REAL(int, ftruncate, int, off_t);
REAL(int, isatty, int); REAL(int, fsync, int);
int __real_open(const char *, int, ...);
int __wrap_open(const char *, int, ...);
int pack_lstat(const char *path, struct stat *st);          /* 1: answered here (0) or not at all; see below */
ssize_t pack_write(int fd, const void *p, size_t n);        /* -2: not one of these */

typedef struct node {
    char *path;                         /* whole */
    struct node *parent, *child, *next, *same;      /* same: the next with this hash */
    struct mount *in;                   /* whose; NULL: memory */
    uint8_t *data;
    size_t size, room, queued;          /* queued: its size when it joined the queue to the disk */
    uint64_t at;                        /* in the pack */
    time_t when;
    uint32_t number, opened, change;     /* change: counts the times it was opened to write */
    uint8_t dir, gone, spilt, waiting;   /* spilt: its bytes are in the file being written; waiting: to be */
} node;
typedef struct mount { struct mount *next; char *root; size_t len; int fd; int users; time_t when; } mount;
typedef struct { node *n; off_t pos; int flags; uint8_t *near; size_t near_n; off_t near_at; } handle;
typedef struct folder { struct folder *next; int n, at; struct dirent *list; } folder;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static mount *g_mounts;
static char *g_memory[8];
static int g_memories;
/* every root and prefix, to be looked at without the lock: a pack being written holds that for seconds */
#define ROOTS 48
static struct { char path[1024]; _Atomic int len; } g_root[ROOTS];
static _Atomic int g_any;
#define HASH 65536u
static node *g_hash[HASH];
static uint32_t g_number = 1000;
#define FIRST (1 << 20)
#define HANDLES 4096
static handle g_handle[HANDLES];
static folder *g_folders;
static _Atomic int g_folder_n;
static char g_why[400];            /* what went wrong last, for the log */
#define WHY(...) snprintf(g_why, sizeof g_why, __VA_ARGS__)
const char *pack_why(void) { return g_why; }
#define NEAR ((size_t)1 << 20)

/* The kit's own opendir and access use open and stat, which come back here: from the thread that holds the lock they are for the system. */
static _Atomic(pthread_t) g_holder;
static void hold(void) { pthread_mutex_lock(&g_lock); g_holder = pthread_self(); }
static void let(void) { g_holder = (pthread_t)0; pthread_mutex_unlock(&g_lock); }

/* The console answers EINVAL, among others, for a file to delete or move that is not there: ENOENT, which everyone expects. */
static int absent(const char *path, int r)
{
    if (r == 0 || errno == ENOENT) return r;
    const int was = errno;
    struct stat st;
    errno = __real_stat(path, &st) == 0 ? was : ENOENT;
    return r;
}

/* PATH without doubled or last slashes, "." and "..": 0 when it is not from the top or too long */
static int tidy(const char *path, char *out)
{
    size_t n = 0;
    if (!path || path[0] != '/') return 0;
    for (const char *p = path; *p;) {
        while (*p == '/') p++;
        const char *e = p;
        while (*e && *e != '/') e++;
        const size_t len = (size_t)(e - p);
        if (len == 2 && p[0] == '.' && p[1] == '.') { while (n && out[n - 1] != '/') n--; if (n) n--; }
        else if (len && !(len == 1 && p[0] == '.')) {
            if (n + len + 2 > 1024) return 0;
            out[n++] = '/';
            memcpy(out + n, p, len);
            n += len;
        }
        p = e;
    }
    if (!n) out[n++] = '/';
    out[n] = 0;
    return 1;
}

static uint32_t hash_of(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (uint8_t)*s++) * 16777619u; return (h ^ h >> 16) % HASH; }
static node *find(const char *path) { for (node *n = g_hash[hash_of(path)]; n; n = n->same) if (!n->gone && !strcmp(n->path, path)) return n; return NULL; }

/* Not strdup: the system library's own takes its memory from its private heap, a few MB that the system needs too. A file's name each time
 * used it up at some 31 of Deadlocked's levels, with gigabytes free. malloc here is the kit's, in direct memory. */
static char *copy_of(const char *s) { const size_t n = strlen(s) + 1; char *c = malloc(n); if (c) memcpy(c, s, n); return c; }
__attribute__((weak)) void host_log(const char *);
struct ps5_heap_stats { uintptr_t base; size_t range, mapped, peak; unsigned segments; unsigned long long libc; unsigned arenas; };    /* ps5platform/heap.h */
__attribute__((weak)) void ps5_heap_stats(struct ps5_heap_stats *);
static void memory_text(char *t, size_t n)
{
    struct ps5_heap_stats m = {0};
    if (ps5_heap_stats) ps5_heap_stats(&m);
    snprintf(t, n, "%zu MB taken, %zu MB at most, %llu blocks from the system library; %u names made", m.mapped >> 20, m.peak >> 20, m.libc, g_number);
}
static void no_memory(void) { static int said; char t[240]; if (said++ || !host_log) return; memcpy(t, "memory: ", 8); memory_text(t + 8, sizeof t - 8); host_log(t); errno = ENOMEM; }
static node *add(const char *path, node *parent, int dir, mount *in)
{
    node *n = calloc(1, sizeof *n);
    if (!n || !(n->path = copy_of(path))) { free(n); no_memory(); errno = ENOMEM; return NULL; }     /* the console's malloc does not say it */
    const uint32_t h = hash_of(path);
    n->dir = (uint8_t)dir; n->in = in; n->number = g_number++; n->when = in ? in->when : time(NULL);
    n->same = g_hash[h]; g_hash[h] = n;
    if ((n->parent = parent)) { n->next = parent->child; parent->child = n; }
    return n;
}
static void unhash(node *n) { for (node **p = &g_hash[hash_of(n->path)]; *p; p = &(*p)->same) if (*p == n) { *p = n->same; return; } }
/* out of sight; its memory goes with the last who has it open */
static void drop(node *n)
{
    unhash(n);
    if (n->parent) for (node **p = &n->parent->child; *p; p = &(*p)->next) if (*p == n) { *p = n->next; break; }
    n->parent = NULL; n->gone = 1;
    if (!n->opened) { free(n->data); free(n->path); free(n); }
}
static void drop_tree(node *n) { while (n->child) drop_tree(n->child); drop(n); }

static int in_memory(const char *p) { for (int i = 0; i < g_memories; i++) if (!strncmp(p, g_memory[i], strlen(g_memory[i]))) return 1; return 0; }
static mount *mount_of(const char *p) { for (mount *m = g_mounts; m; m = m->next) if (!strncmp(p, m->root, m->len) && (p[m->len] == '/' || !p[m->len])) return m; return NULL; }
static void root_add(const char *path) { for (int i = 0; i < ROOTS; i++) if (!g_root[i].len) { snprintf(g_root[i].path, sizeof g_root[i].path, "%s", path); g_root[i].len = (int)strlen(path); g_any = 1; return; } }
static void root_drop(const char *path) { for (int i = 0; i < ROOTS; i++) if (g_root[i].len && !strcmp(g_root[i].path, path)) { g_root[i].len = 0; return; } }
/* whether PATH can be one of ours: most are not, and go to the system at once */
static int maybe(const char *path)
{
    char p[1100];
    if (!g_any || g_holder == pthread_self() || !tidy(path, p)) return 0;
    for (int i = 0; i < ROOTS; i++) { const int n = g_root[i].len; if (n && !strncmp(p, g_root[i].path, (size_t)n)) return 1; }
    return 0;
}
/* 0: not here, 1: memory, 2: a pack's folder */
static int kind_of(const char *path, char *out, mount **m)
{
    *m = NULL;
    if (!tidy(path, out)) return 0;
    if (in_memory(out)) return 1;
    return (*m = mount_of(out)) ? 2 : 0;
}

static void unmount(mount *m)
{
    for (mount **p = &g_mounts; *p; p = &(*p)->next) if (*p == m) { *p = m->next; break; }
    root_drop(m->root);
    node *top = find(m->root);
    if (top && top->in == m) drop_tree(top);
    if (!m->users) { __real_close(m->fd); free(m->root); free(m); } else m->len = 0;
}

static int copy_out(node *n, const char *to);
static void spill_start(node *top);
static void spill_end(int keep);
static void spill_add(node *n);
static void spill_wait(void);
static int spill_back(node *n);
static int spill_fd(void);
static void spill_gone(void);
static node *g_spill_top;

/* folders of the pack that a new file on the disk needs */
static void real_parents(const char *path, size_t from)
{
    char p[1100];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + from + 1; (s = strchr(s, '/')); s++) { *s = 0; __real_mkdir(p, 0777); *s = '/'; }
}

static void fill(const node *n, struct stat *st)
{
    memset(st, 0, sizeof *st);
    st->st_mode = n->dir ? S_IFDIR | 0777 : S_IFREG | 0666;
    st->st_size = (off_t)n->size;
    st->st_nlink = 1;
    st->st_ino = n->number;
    st->st_dev = 0x4f52;
    st->st_blksize = 65536;
    st->st_blocks = (blkcnt_t)((n->size + 511) / 512);
    st->st_mtime = st->st_atime = st->st_ctime = n->when;
}

static int take_handle(node *n, int flags)
{
    for (int i = 0; i < HANDLES; i++) if (!g_handle[i].n) {
        g_handle[i] = (handle){.n = n, .flags = flags};
        n->opened++;
        if (n->in) n->in->users++;
        return FIRST + i;
    }
    errno = EMFILE;
    return -1;
}
static handle *handle_of(int fd) { return fd >= FIRST && fd < FIRST + HANDLES && g_handle[fd - FIRST].n ? &g_handle[fd - FIRST] : NULL; }

static node *parent_of(const char *path)
{
    char p[1100];
    snprintf(p, sizeof p, "%s", path);
    char *s = strrchr(p, '/');
    if (!s) return NULL;
    *s = 0;
    return find(p);
}
/* the folder a memory prefix itself is in is the disk's */
static int has_parent(const char *path, node **up)
{
    *up = parent_of(path);
    if (*up) return (*up)->dir ? 1 : (errno = ENOTDIR, 0);
    char p[1100];
    snprintf(p, sizeof p, "%s", path);
    *strrchr(p, '/') = 0;
    if (in_memory(p)) { errno = ENOENT; return 0; }
    return 1;
}

int __wrap_open(const char *path, int flags, ...)
{
    int mode = 0;
    if (flags & O_CREAT) { va_list a; va_start(a, flags); mode = va_arg(a, int); va_end(a); }
    char p[1100];
    mount *m;
    if (!maybe(path)) return __real_open(path, flags, mode);
    hold();
    const int kind = kind_of(path, p, &m);
    if (!kind) { let(); return __real_open(path, flags, mode); }
    node *n = find(p), *up;
    const int writes = (flags & O_ACCMODE) != O_RDONLY || flags & O_TRUNC;
    int fd = -1;
    if (n && n->dir) errno = EISDIR;
    else if (n && (flags & O_CREAT) && (flags & O_EXCL)) errno = EEXIST;
    else if (kind == 1) {
        if (!n && !(flags & O_CREAT)) errno = ENOENT;
        else if (n || (has_parent(p, &up) && (n = add(p, up, 0, NULL)))) {
            if (flags & O_TRUNC) { n->size = 0; n->spilt = 0; n->when = time(NULL); }
            if (writes) n->change++;
            if (!writes || !n->spilt || spill_back(n) == 0) fd = take_handle(n, flags);
        }
    } else if (n && !writes) fd = take_handle(n, flags);
    else {      /* the disk's: a new file, or one that comes before the pack's */
        const size_t len = m->len;
        if (writes) real_parents(p, len);
        if (n && (flags & O_TRUNC || copy_out(n, p) == 0)) drop(n);
        let();
        return __real_open(path, n ? flags | O_CREAT : flags, mode ? mode : 0666);
    }
    let();
    return fd;
}

int __wrap_close(int fd)
{
    if (fd < FIRST) return __real_close(fd);
    hold();
    handle *h = handle_of(fd);
    if (!h) { let(); errno = EBADF; return -1; }
    node *n = h->n;
    mount *m = n->in;
    const int flags = h->flags;
    free(h->near);
    *h = (handle){0};
    if (!m && n->room > n->size + 4096 && n->opened == 1) { uint8_t *d = realloc(n->data, n->size ? n->size : 1); if (d) { n->data = d; n->room = n->size ? n->size : 1; } }
    (void)flags;
    if (!m && n->opened == 1 && !n->gone) spill_add(n);       /* also after reading: it may have been passed over while it was read */
    if (!m) spill_wait();
    if (!--n->opened && n->gone) { free(n->data); free(n->path); free(n); }
    if (m && !--m->users && !m->len) { __real_close(m->fd); free(m->root); free(m); }
    let();
    return 0;
}

static ssize_t from_pack(handle *h, void *to, size_t want, off_t pos)
{
    const node *n = h->n;
    if (pos < 0) { errno = EINVAL; return -1; }
    if ((size_t)pos >= n->size) return 0;
    if (want > n->size - (size_t)pos) want = n->size - (size_t)pos;
    if (!n->in && !n->spilt) { memcpy(to, n->data + pos, want); return (ssize_t)want; }
    const int from = n->in ? n->in->fd : spill_fd();
    if (want >= (n->size > 64 * NEAR ? NEAR / 8 : NEAR)) return __real_pread(from, to, want, (off_t)n->at + pos);
    /* small reads come from a piece of the pack read at once */
    if (!(h->near_n && pos >= h->near_at && (size_t)(pos - h->near_at) + want <= h->near_n)) {
        const size_t size = n->size < NEAR ? n->size : n->size > 64 * NEAR ? NEAR / 8 : NEAR;
        if (!h->near && !(h->near = malloc(size))) return __real_pread(from, to, want, (off_t)n->at + pos);
        h->near_at = n->size <= NEAR ? 0 : pos;
        const size_t left = n->size - (size_t)h->near_at;
        const ssize_t got = __real_pread(from, h->near, left < size ? left : size, (off_t)n->at + h->near_at);
        h->near_n = got > 0 ? (size_t)got : 0;
        if (got <= 0) return got ? got : (errno = EIO, -1);
        if ((size_t)(pos - h->near_at) >= h->near_n) { errno = EIO; return -1; }
        if (want > h->near_n - (size_t)(pos - h->near_at)) want = h->near_n - (size_t)(pos - h->near_at);
    }
    memcpy(to, h->near + (pos - h->near_at), want);
    return (ssize_t)want;
}
ssize_t __wrap_read(int fd, void *to, size_t n)
{
    handle *h = fd < FIRST ? NULL : handle_of(fd);
    if (!h) return __real_read(fd, to, n);
    const ssize_t got = from_pack(h, to, n, h->pos);
    if (got > 0) h->pos += got;
    return got;
}
ssize_t __wrap_pread(int fd, void *to, size_t n, off_t at) { handle *h = fd < FIRST ? NULL : handle_of(fd); return h ? from_pack(h, to, n, at) : __real_pread(fd, to, n, at); }

static int room_for(node *n, size_t size)
{
    if (size <= n->room) return 0;
    size_t room = n->room * 2 > size ? n->room * 2 : size;
    uint8_t *d = realloc(n->data, room);
    if (!d) { errno = ENOSPC; return -1; }
    n->data = d; n->room = room;
    return 0;
}
ssize_t pack_write(int fd, const void *p, size_t n)
{
    handle *h = fd < FIRST ? NULL : handle_of(fd);
    if (!h) return -2;
    if ((h->flags & O_ACCMODE) == O_RDONLY || h->n->in) { errno = EBADF; return -1; }
    if (h->flags & O_APPEND) h->pos = (off_t)h->n->size;
    const size_t end = (size_t)h->pos + n;
    if (room_for(h->n, end)) return -1;
    if ((size_t)h->pos > h->n->size) memset(h->n->data + h->n->size, 0, (size_t)h->pos - h->n->size);
    memcpy(h->n->data + h->pos, p, n);
    h->pos = (off_t)end;
    if (end > h->n->size) h->n->size = end;
    return (ssize_t)n;
}
int __wrap_ftruncate(int fd, off_t size)
{
    handle *h = fd < FIRST ? NULL : handle_of(fd);
    if (!h) return __real_ftruncate(fd, size);
    if (h->n->in || size < 0) { errno = EINVAL; return -1; }
    if (room_for(h->n, (size_t)size)) return -1;
    if ((size_t)size > h->n->size) memset(h->n->data + h->n->size, 0, (size_t)size - h->n->size);
    h->n->size = (size_t)size;
    return 0;
}
off_t __wrap_lseek(int fd, off_t by, int from)
{
    handle *h = fd < FIRST ? NULL : handle_of(fd);
    if (!h) return __real_lseek(fd, by, from);
    const off_t to = by + (from == SEEK_SET ? 0 : from == SEEK_CUR ? h->pos : (off_t)h->n->size);
    if (to < 0) { errno = EINVAL; return -1; }
    return h->pos = to;
}
int __wrap_fstat(int fd, struct stat *st) { handle *h = fd < FIRST ? NULL : handle_of(fd); if (!h) return __real_fstat(fd, st); fill(h->n, st); return 0; }
int __wrap_isatty(int fd) { if (fd < FIRST) return __real_isatty(fd); errno = ENOTTY; return 0; }
int __wrap_fsync(int fd) { return fd < FIRST ? __real_fsync(fd) : 0; }

/* 0: here, -1: not anywhere, 1: ask the disk */
static int look(const char *path, struct stat *st)
{
    char p[1100];
    mount *m;
    if (!maybe(path)) return 1;
    hold();
    const int kind = kind_of(path, p, &m);
    const node *n = kind ? find(p) : NULL;
    if (n && st) fill(n, st);
    let();
    if (kind == 1 && !n) errno = ENOENT;
    return n ? 0 : kind == 1 ? -1 : 1;
}
int __wrap_stat(const char *path, struct stat *st) { const int r = look(path, st); return r == 1 ? __real_stat(path, st) : r; }
int pack_lstat(const char *path, struct stat *st) { return look(path, st); }
int __wrap_access(const char *path, int how) { const int r = look(path, NULL); return r == 1 ? __real_access(path, how) : r; }
int __wrap_chmod(const char *path, mode_t mode) { const int r = look(path, NULL); return r == 1 ? __real_chmod(path, mode) : r; }

int __wrap_mkdir(const char *path, mode_t mode)
{
    char p[1100];
    mount *m;
    if (!maybe(path)) return __real_mkdir(path, mode);
    hold();
    const int kind = kind_of(path, p, &m);
    int r = 1;
    if (kind && find(p)) { errno = EEXIST; r = -1; }
    else if (kind == 1) { node *up; node *made; r = has_parent(p, &up) && (made = add(p, up, 1, NULL)) ? 0 : -1; if (!r && !up) spill_start(made); }
    else if (kind) real_parents(p, m->len);
    let();
    return r == 1 ? __real_mkdir(path, mode) : r;
}
int __wrap_rmdir(const char *path)
{
    char p[1100];
    mount *m;
    if (!maybe(path)) return absent(path, __real_rmdir(path));
    hold();
    const int kind = kind_of(path, p, &m);
    node *n = kind ? find(p) : NULL;
    int r = 1;
    if (n && !n->dir) { errno = ENOTDIR; r = -1; }
    else if (n && n->child) { errno = ENOTEMPTY; r = -1; }
    else if (n) {
        if (m && !strcmp(p, m->root)) unmount(m); else { if (n == g_spill_top) spill_end(0); drop(n); r = 0; if (kind == 2) __real_rmdir(p); }
    } else if (kind == 1) { errno = ENOENT; r = -1; }
    let();
    return r == 1 ? absent(path, __real_rmdir(path)) : r;
}
int __wrap_unlink(const char *path)
{
    char p[1100];
    mount *m;
    if (!maybe(path)) return absent(path, __real_unlink(path));
    hold();
    const int kind = kind_of(path, p, &m);
    node *n = kind ? find(p) : NULL;
    int r = 1;
    if (n && n->dir) { errno = EPERM; r = -1; }
    else if (n) { drop(n); r = 0; }
    else if (kind == 1) { errno = ENOENT; r = -1; }
    else if (kind == 2 && (!strcmp(p + m->len, "/" PACK_NAME) || !strcmp(p + m->len, "/" LINK_NAME))) unmount(m);
    let();
    return r == 1 ? absent(path, __real_unlink(path)) : r;
}
int __wrap_remove(const char *path)
{
    struct stat st;
    const int r = look(path, &st);
    return r == 1 ? absent(path, __real_remove(path)) : r ? r : S_ISDIR(st.st_mode) ? __wrap_rmdir(path) : __wrap_unlink(path);
}

/* ---- the pack: "ORPACK1\n", the files, then for each file and folder: folder?, its path's length, place, size, path; last where that begins and how many */
struct out { int fd; uint8_t *b; size_t n; uint64_t at; int bad; };
extern ssize_t __real_write(int, const void *, size_t);
static void flush(struct out *o) { for (size_t d = 0; d < o->n && !o->bad;) { const ssize_t w = __real_write(o->fd, o->b + d, o->n - d); if (w <= 0) { o->bad = w ? errno : ENOSPC; WHY("writing at %llu MB: error %d", (unsigned long long)(o->at >> 20), o->bad); } else d += (size_t)w; } o->n = 0; }
#define OUT ((size_t)8 << 20)
static void put(struct out *o, const void *p, size_t n)
{
    o->at += n;
    for (const uint8_t *s = p; n && !o->bad;) { const size_t k = n < OUT - o->n ? n : OUT - o->n; memcpy(o->b + o->n, s, k); o->n += k; s += k; n -= k; if (o->n == OUT) flush(o); }
}
static uint64_t put_files(struct out *o, node *n)
{
    uint64_t all = 0;
    for (node *c = n->child; c; c = c->next) {
        if (c->dir) all += put_files(o, c);
        else if (!c->spilt) { static const uint8_t none[64]; if (o->at % 64) put(o, none, 64 - o->at % 64); c->at = o->at; put(o, c->data, c->size); }
        all++;
    }
    return all;
}
static void put_index(struct out *o, node *n, size_t skip)      /* a folder before what is in it */
{
    for (node *c = n->child; c; c = c->next) {
        const uint32_t dir = c->dir, len = (uint32_t)(strlen(c->path) - skip);
        const uint64_t place[2] = {c->at, c->size};
        put(o, &dir, 4); put(o, &len, 4); put(o, place, 16); put(o, c->path + skip, len);
        if (c->dir) put_index(o, c, skip);
    }
}
static int g_written_fd;
static uint64_t g_written_at;
static char g_written_path[1200];
static int write_pack(node *n, const char *dest)
{
    char p[1200], to[1200];
    const int begun = n == g_spill_top;       /* most of it is in a file already */
    if (__real_mkdir(dest, 0777) != 0) { DIR *d = __real_opendir(dest); if (!d) return -1; int full = 0; for (struct dirent *e; (e = __real_readdir(d));) full |= strcmp(e->d_name, ".") && strcmp(e->d_name, ".."); __real_closedir(d); if (full) { errno = ENOTEMPTY; return -1; } }
    snprintf(p, sizeof p, "%s/" PACK_NAME ".new", dest);
    snprintf(to, sizeof to, "%s/" PACK_NAME, dest);
    if (begun) { spill_end(1); snprintf(p, sizeof p, "%s", g_written_path); }
    struct out o = {.fd = begun ? g_written_fd : __real_open(p, O_WRONLY | O_CREAT | O_TRUNC, 0666), .b = malloc(OUT)};
    if (o.fd < 0 || !o.b) { const int e = o.fd < 0 ? errno : ENOMEM; if (o.fd >= 0) __real_close(o.fd); free(o.b); __real_rmdir(dest); errno = e; return -1; }
    if (begun) { o.at = g_written_at; if (o.fd >= 0 && __real_lseek(o.fd, (off_t)o.at, SEEK_SET) < 0) o.bad = errno; }
    else put(&o, "ORPACK1\n", 8);
    uint64_t end[2];
    end[1] = put_files(&o, n);
    end[0] = o.at;
    put_index(&o, n, strlen(n->path) + 1);
    put(&o, end, 16);
    flush(&o);
    if (!o.bad && __real_fsync(o.fd) != 0) WHY("fsync: error %d (gone on)", errno);     /* what counts is that it reads back, below */
    if (__real_close(o.fd) != 0 && !o.bad) { o.bad = errno; WHY("closing: error %d", o.bad); }
    free(o.b);
    if (!o.bad && __real_rename(p, to) != 0) { o.bad = errno; WHY("renaming %s: error %d", p, o.bad); }
    if (begun) spill_gone();
    if (o.bad) { __real_unlink(p); __real_rmdir(dest); errno = o.bad; return -1; }
    return 0;
}

/* ---- written while it is made: a thread of its own takes the files that were closed, 16 MB at a time, and gives their memory back.
 * A file that another has the bytes of is written once. */
#define CHUNK ((size_t)16 << 20)
#define WAITING ((uint64_t)1 << 30)
static struct { int on, fd, stop, bad, running; uint64_t at, saved, said, held; pthread_t thread; pthread_cond_t more, less; node **queue; size_t n, room; } g_spill = {.fd = -1, .more = PTHREAD_COND_INITIALIZER, .less = PTHREAD_COND_INITIALIZER};
typedef struct { uint64_t a, b, size, at; } known;
static known *g_known;
static size_t g_known_n, g_known_room;

static void digest(const uint8_t *p, size_t n, uint64_t *a, uint64_t *b)
{
    uint64_t x = 0x9e3779b97f4a7c15ull ^ n, y = 0xc2b2ae3d27d4eb4full + n, w;
    for (; n >= 8; p += 8, n -= 8) {
        memcpy(&w, p, 8);
        x = (x ^ w) * 0xff51afd7ed558ccdull; x ^= x >> 32;
        y = (y + w) * 0xc4ceb9fe1a85ec53ull; y ^= y >> 29;
    }
    for (w = 0; n; n--) w = w << 8 | p[n - 1];
    x = (x ^ w) * 0xff51afd7ed558ccdull; *a = x ^ x >> 33;
    y = (y + w) * 0xc4ceb9fe1a85ec53ull; *b = y ^ y >> 31;
}
/* where those bytes are already, or the empty place for them */
static known *known_of(uint64_t a, uint64_t b, uint64_t size)
{
    if ((g_known_n + 1) * 2 > g_known_room) {
        const size_t room = g_known_room ? g_known_room * 2 : 32768;
        known *k = calloc(room, sizeof *k);
        if (!k) return NULL;
        for (size_t i = 0; i < g_known_room; i++) if (g_known[i].size) { size_t at = g_known[i].a % room; while (k[at].size) at = (at + 1) % room; k[at] = g_known[i]; }
        free(g_known); g_known = k; g_known_room = room;
    }
    size_t i = a % g_known_room;
    while (g_known[i].size && !(g_known[i].a == a && g_known[i].b == b && g_known[i].size == size)) i = (i + 1) % g_known_room;
    return &g_known[i];
}
static int spill_fd(void) { return g_spill.fd; }
static void spill_gone(void) { g_spill.fd = -1; }
static int below(const node *n, const node *top) { while (n && n != top) n = n->parent; return n != NULL; }
static void release(node *n) { if (!--n->opened && n->gone) { free(n->data); free(n->path); free(n); } }

typedef struct { node *n; uint64_t at; uint32_t change; } moved;
/* A file larger than CHUNK, piece by piece; the lock is held on both ends and for each piece's copy, as its writer may come back to it. */
static int spill_large(node *n, uint32_t change, uint8_t *b)
{
    const uint64_t at = (g_spill.at + 63) & ~(uint64_t)63, size = n->size;
    static const uint8_t none[64];
    int bad = 0;
    if (at > g_spill.at && __real_write(g_spill.fd, none, (size_t)(at - g_spill.at)) != (ssize_t)(at - g_spill.at)) bad = errno ? errno : ENOSPC;
    g_spill.at = at;
    for (uint64_t d = 0; d < size && !bad;) {
        if (n->gone || n->change != change || n->size != size) break;       /* what was written stays, unused */
        const size_t k = size - d < CHUNK ? (size_t)(size - d) : CHUNK;
        memcpy(b, n->data + d, k);
        let();
        for (size_t w = 0; w < k && !bad;) { const ssize_t r = __real_write(g_spill.fd, b + w, k - w); if (r <= 0) bad = r ? errno : ENOSPC; else w += (size_t)r; }
        hold();
        g_spill.at += k; d += k;
    }
    if (bad) { g_spill.bad = bad; WHY("writing at %llu MB, on the way: error %d", (unsigned long long)(g_spill.at >> 20), bad); return 0; }
    if (!n->gone && n->opened == 1 && n->change == change && n->size == size && g_spill.at == at + size) { free(n->data); n->data = NULL; n->room = 0; n->at = at; n->spilt = 1; }
    return 1;
}
/* for the log, each 256 MB: what is still in memory */
static uint64_t held(const node *n) { uint64_t all = n->dir || n->spilt ? 0 : n->room; for (const node *c = n->child; c; c = c->next) all += held(c); return all; }
static void spill_say(void)
{
    if (!host_log || !g_spill_top || (g_spill.at >> 28 == g_spill.said && !g_spill.bad)) return;
    char t[240];
    snprintf(t, sizeof t, "the levels' file: %llu MB written, %llu MB in memory, %zu files wait%s", (unsigned long long)(g_spill.at >> 20), (unsigned long long)(held(g_spill_top) >> 20), g_spill.n, g_spill.bad ? "; the disk takes no more" : "");
    g_spill.said = g_spill.at >> 28;
    host_log(t);
    memcpy(t, "memory: ", 8); memory_text(t + 8, sizeof t - 8);
    host_log(t);
}
/* with the lock held on both ends; it is let go while the disk works */
static int spill_some(uint8_t *b)
{
    size_t used = 0, taken = 0, out = 0;
    int large = 0;
    moved *m = malloc(sizeof *m * (g_spill.n ? g_spill.n : 1));
    if (!m) return 0;
    const uint64_t place = g_spill.at;
    for (; taken < g_spill.n && out < 20000; taken++) {
        if (g_spill.queue[taken]->size > CHUNK && out) break;       /* the small ones first */
        node *n = g_spill.queue[taken];
        n->waiting = 0; g_spill.held -= n->queued;
        if (n->gone || n->spilt || n->opened > 1 || !n->size || !below(n, g_spill_top)) { release(n); continue; }
        const size_t pad = (size_t)(-(place + used) & 63);
        if (used + pad + n->size > CHUNK && used) { n->waiting = 1; g_spill.held += n->queued; break; }
        if (n->size > CHUNK) { m[0] = (moved){n, place, n->change}; taken++; large = 1; break; }      /* by itself: `used` is 0 here */
        uint64_t x, y;
        digest(n->data, n->size, &x, &y);
        known *k = known_of(x, y, n->size);
        if (k && k->size) { g_spill.saved += n->size; m[out++] = (moved){n, k->at, n->change}; continue; }
        memset(b + used, 0, pad);
        used += pad;
        memcpy(b + used, n->data, n->size);
        if (k) { *k = (known){x, y, n->size, place + used}; g_known_n++; }
        m[out++] = (moved){n, place + used, n->change};
        used += n->size;
    }
    memmove(g_spill.queue, g_spill.queue + taken, (g_spill.n - taken) * sizeof *g_spill.queue);
    g_spill.n -= taken;
    if (large) { const int ok = spill_large(m[0].n, m[0].change, b); release(m[0].n); free(m); spill_say(); return ok; }
    g_spill.at += used;
    let();
    int bad = 0;
    for (size_t d = 0; d < used && !bad;) { const ssize_t w = __real_write(g_spill.fd, b + d, used - d); if (w <= 0) bad = w ? errno : ENOSPC; else d += (size_t)w; }
    hold();
    if (bad) { g_spill.bad = bad; WHY("writing at %llu MB, on the way: error %d", (unsigned long long)(place >> 20), bad); }
    for (size_t i = 0; i < out; i++) {
        node *n = m[i].n;
        if (!bad && !n->gone && n->opened == 1 && n->change == m[i].change) { free(n->data); n->data = NULL; n->room = 0; n->at = m[i].at; n->spilt = 1; }
        release(n);
    }
    free(m);
    spill_say();
    return taken > 0 && !bad;
}
static void *spill_thread(void *unused)
{
    (void)unused;
    uint8_t *b = malloc(CHUNK);
    hold();
    while (b && !g_spill.bad) {
        size_t bytes = 0;
        for (size_t i = 0; i < g_spill.n && bytes < CHUNK; i++) bytes += g_spill.queue[i]->size;
        if (g_spill.stop && !g_spill.n) break;
        if (bytes >= CHUNK || g_spill.stop) { spill_some(b); if (g_spill.held < WAITING) pthread_cond_broadcast(&g_spill.less); continue; }
        g_holder = (pthread_t)0;
        pthread_cond_wait(&g_spill.more, &g_lock);
        g_holder = pthread_self();
    }
    if (!b) g_spill.bad = ENOMEM;
    g_spill.held = 0;
    pthread_cond_broadcast(&g_spill.less);
    let();
    free(b);
    return NULL;
}
/* The makers wait while this much is on its way to the disk. The lock is held. */
static void spill_wait(void)
{
    while (g_spill.on && !g_spill.bad && !g_spill.stop && g_spill.held >= WAITING) {
        pthread_cond_signal(&g_spill.more);
        g_holder = (pthread_t)0;
        pthread_cond_wait(&g_spill.less, &g_lock);
        g_holder = pthread_self();
    }
}
static void spill_add(node *n)         /* closed after writing */
{
    if (!g_spill.on || g_spill.bad || n->waiting || n->spilt || !n->size || !below(n, g_spill_top)) return;
    if (g_spill.n == g_spill.room) { const size_t room = g_spill.room ? g_spill.room * 2 : 4096; node **q = realloc(g_spill.queue, room * sizeof *q); if (!q) return; g_spill.queue = q; g_spill.room = room; }
    g_spill.queue[g_spill.n++] = n;
    n->waiting = 1; n->queued = n->size; g_spill.held += n->queued;
    n->opened++;        /* the queue's hold on it */
    if (g_spill.n % 16 == 0 || n->size > (1 << 20)) pthread_cond_signal(&g_spill.more);
}
static int spill_back(node *n)          /* opened to change what is in the file: into memory again */
{
    uint8_t *d = malloc(n->size ? n->size : 1);
    if (!d) { errno = ENOSPC; return -1; }
    for (size_t at = 0; at < n->size;) { const ssize_t r = __real_pread(g_spill.fd, d + at, n->size - at, (off_t)(n->at + at)); if (r <= 0) { free(d); errno = EIO; return -1; } at += (size_t)r; }
    n->data = d; n->room = n->size ? n->size : 1; n->spilt = 0;
    return 0;
}
static void spill_start(node *top)      /* the lock is held */
{
    if (g_spill.on) return;
    char p[1200];
    snprintf(p, sizeof p, "%s", top->path);
    char *s = strrchr(p, '/');
    snprintf(s, sizeof p - (size_t)(s - p), "/.levels-new");
    const int fd = __real_open(p, O_RDWR | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    if (__real_write(fd, "ORPACK1\n", 8) != 8) { __real_close(fd); __real_unlink(p); return; }
    snprintf(g_written_path, sizeof g_written_path, "%s", p);
    g_spill.fd = fd; g_spill.at = 8; g_spill.saved = 0; g_spill.said = 0; g_spill.stop = 0; g_spill.bad = 0; g_spill.n = 0; g_spill.held = 0;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 4u << 20);
    if (pthread_create(&g_spill.thread, &a, spill_thread, NULL) != 0) { __real_close(fd); __real_unlink(p); g_spill.fd = -1; }
    else { g_spill.on = 1; g_spill_top = top; }
    pthread_attr_destroy(&a);
}
/* keep: the file goes on as the pack (write_pack), else it is thrown away. The lock is held, and let go while the thread ends. */
static void spill_end(int keep)
{
    if (!g_spill.on) return;
    if (!keep) { for (size_t i = 0; i < g_spill.n; i++) { g_spill.queue[i]->waiting = 0; release(g_spill.queue[i]); } g_spill.n = 0; }
    g_spill.stop = 1;
    pthread_cond_signal(&g_spill.more);
    let();
    pthread_join(g_spill.thread, NULL);
    hold();
    for (size_t i = 0; i < g_spill.n; i++) { g_spill.queue[i]->waiting = 0; release(g_spill.queue[i]); }
    g_spill.n = 0; g_spill.on = 0; g_spill_top = NULL;
    free(g_known); g_known = NULL; g_known_n = g_known_room = 0;
    g_written_fd = g_spill.fd; g_written_at = g_spill.at;
    if (!keep) { __real_close(g_spill.fd); __real_unlink(g_written_path); g_spill.fd = -1; }
}

/* files on the disk beside the pack come before its own */
static void hide(const char *dir, int top)
{
    DIR *d = __real_opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = __real_readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || (top && (!strcmp(e->d_name, PACK_NAME) || !strcmp(e->d_name, LINK_NAME)))) continue;
        char p[1400];
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (__real_stat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) hide(p, 0);
        else { node *n = find(p); if (n && !n->dir) drop(n); }
    }
    __real_closedir(d);
}

static void hide(const char *dir, int top);
static int mount_link(const char *dir, const char *link, time_t when, mount *old)
{
    struct stat st;
    int fd = __real_open(link, O_RDONLY);
    const size_t most = 1 << 18;
    char *text = malloc(most + 1);
    const ssize_t n = fd < 0 || !text ? -1 : __real_pread(fd, text, most, 0);
    if (fd >= 0) __real_close(fd);
    if (old) unmount(old);
    if (n <= 0) { free(text); return 0; }
    text[n] = 0;
    char *line = strchr(text, '\n');
    if (line) *line++ = 0;
    if (__real_stat(text, &st) != 0 || (fd = __real_open(text, O_RDONLY)) < 0) { free(text); return 0; }
    mount *m = calloc(1, sizeof *m);
    if (!m) { free(text); __real_close(fd); return 0; }
    m->root = copy_of(dir); m->len = strlen(dir); m->fd = fd; m->when = when;
    m->next = g_mounts; g_mounts = m;
    node *top = add(dir, NULL, 1, m);
    char name[1200];
    snprintf(name, sizeof name, "%s/disc.iso", dir);
    node *d = top ? add(name, top, 0, m) : NULL;
    if (!d) { free(text); unmount(m); return 0; }
    d->size = (size_t)st.st_size;
    d->when = st.st_mtime;
    while (line && *line) {
        char *end = strchr(line, '\n'), *a, *b;
        if (end) *end++ = 0;
        const unsigned long long at = strtoull(line, &a, 10), size = *a == '\t' ? strtoull(a + 1, &b, 10) : 0;
        if (*a == '\t' && *b == '\t' && at <= d->size && size <= d->size - at && strlen(b + 1) < 200) {
            snprintf(name, sizeof name, "%s/%s", dir, b + 1);
            node *up = top;
            for (char *s = name + m->len + 1; up && (s = strchr(s, '/')); s++) { *s = 0; node *f = find(name); up = f ? f : add(name, up, 1, m); *s = '/'; }
            node *f = up && !find(name) ? add(name, up, 0, m) : NULL;
            if (f) { f->at = at; f->size = (size_t)size; }
        }
        line = end;
    }
    free(text);
    root_add(dir);
    hide(dir, 1);
    return 1;
}

static int mount_held(const char *dir)
{
    char p[1200];
    struct stat st;
    mount *old = NULL;
    for (mount *m = g_mounts; m; m = m->next) if (!strcmp(m->root, dir)) old = m;
    snprintf(p, sizeof p, "%s/" LINK_NAME, dir);
    if (__real_stat(p, &st) == 0) return mount_link(dir, p, st.st_mtime, old);
    snprintf(p, sizeof p, "%s/" PACK_NAME, dir);
    if (__real_stat(p, &st) != 0) { if (old) unmount(old); return 0; }
    if (old && old->when == st.st_mtime) return 1;
    if (old) unmount(old);
    const int fd = __real_open(p, O_RDONLY);
    if (fd < 0) { WHY("%s: open: error %d", p, errno); return 0; }
    char head[8];
    uint64_t end[2] = {0, 0};
    uint8_t *index = NULL;
    size_t len = 0;
    int ok = st.st_size >= 24 && __real_pread(fd, head, 8, 0) == 8 && !memcmp(head, "ORPACK1\n", 8) && __real_pread(fd, end, 16, st.st_size - 16) == 16 && end[0] >= 8 && end[0] <= (uint64_t)st.st_size - 16;
    if (!ok) WHY("%s: %lld bytes, its ends do not read (error %d; index at %llu)", p, (long long)st.st_size, errno, (unsigned long long)end[0]);
    if (ok) { len = (size_t)((uint64_t)st.st_size - 16 - end[0]); ok = (index = malloc(len + 1)) != NULL; }
    for (size_t d = 0; ok && d < len;) { const ssize_t r = __real_pread(fd, index + d, len - d, (off_t)(end[0] + d)); if (r <= 0) { ok = 0; WHY("%s: reading the index at %llu of %llu: %lld, error %d", p, (unsigned long long)d, (unsigned long long)len, (long long)r, errno); } else d += (size_t)r; }
    mount *m = ok ? calloc(1, sizeof *m) : NULL;
    if (!m) { free(index); __real_close(fd); return 0; }
    m->root = copy_of(dir); m->len = strlen(dir); m->fd = fd; m->when = st.st_mtime;
    m->next = g_mounts; g_mounts = m;
    node *top = add(dir, NULL, 1, m);
    size_t at = 0;
    for (uint64_t i = 0; ok && i < end[1]; i++) {
        uint32_t w[2];
        uint64_t place[2];
        if (len - at < 24) { ok = 0; break; }
        memcpy(w, index + at, 8); memcpy(place, index + at + 8, 16); at += 24;
        if (w[1] > 900 || len - at < w[1] || (!w[0] && (place[0] > end[0] || place[1] > end[0] - place[0]))) { ok = 0; break; }
        char name[2100];
        snprintf(name, sizeof name, "%s/%.*s", dir, (int)w[1], (const char *)index + at);
        at += w[1];
        node *up = parent_of(name), *n = up ? add(name, up, (int)w[0], m) : NULL;
        if (!n) { ok = 0; break; }
        n->at = place[0]; n->size = w[0] ? 0 : (size_t)place[1];
    }
    free(index);
    (void)top;
    if (!ok) { WHY("%s: the index ends or is wrong at %llu of %llu (%llu entries)", p, (unsigned long long)at, (unsigned long long)len, (unsigned long long)end[1]); unmount(m); return 0; }
    root_add(dir);
    hide(dir, 1);
    return 1;
}
int pack_mount(const char *dir)
{
    char p[1100];
    if (!tidy(dir, p)) return 0;
    hold();
    const int r = mount_held(p);
    let();
    return r;
}
void pack_memory(const char *prefix)
{
    hold();
    int have = 0;
    for (int i = 0; i < g_memories; i++) have |= !strcmp(g_memory[i], prefix);
    if (!have && g_memories < 8 && (g_memory[g_memories] = copy_of(prefix))) { g_memories++; root_add(prefix); }
    let();
}

static int copy_out(node *n, const char *to)
{
    char p[1200];
    snprintf(p, sizeof p, "%s.new", to);
    const int fd = __real_open(p, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return -1;
    handle h = {.n = n};
    uint8_t b[16384];
    int bad = 0;
    for (off_t at = 0; !bad && at < (off_t)n->size;) { const ssize_t r = from_pack(&h, b, sizeof b, at); if (r <= 0 || __real_write(fd, b, (size_t)r) != r) bad = errno ? errno : EIO; else at += r; }
    free(h.near);
    if (__real_close(fd) != 0 && !bad) bad = errno;
    if (!bad && __real_rename(p, to) != 0) bad = errno;
    if (bad) { __real_unlink(p); errno = bad; return -1; }
    return 0;
}

static int rename_paths(node *n, const char *from, const char *to)
{
    char p[2200];
    snprintf(p, sizeof p, "%s%s", to, n->path + strlen(from));
    char *path = copy_of(p);
    if (!path) { errno = ENOMEM; return -1; }
    unhash(n);
    free(n->path);
    n->path = path;
    const uint32_t h = hash_of(path);
    n->same = g_hash[h]; g_hash[h] = n;
    for (node *c = n->child; c; c = c->next) if (rename_paths(c, from, to)) return -1;
    return 0;
}
int __wrap_rename(const char *a, const char *b)
{
    char p[1100], q[1100];
    mount *ma, *mb;
    if (!maybe(a) && !maybe(b)) return absent(a, __real_rename(a, b));
    hold();
    const int ka = kind_of(a, p, &ma), kb = kind_of(b, q, &mb);
    node *n = ka ? find(p) : NULL, *was = kb ? find(q) : NULL, *up;
    int r = -1;
    if (ka == 2 && !strcmp(p, ma->root)) { unmount(ma); n = NULL; r = 1; }        /* the folder with its pack moves as it is */
    else if (ka == 1 && !n) errno = ENOENT;
    else if (ka == 1 && kb == 1) {
        if (was && was != n && was->dir && was->child) errno = ENOTEMPTY;
        else if (has_parent(q, &up)) {
            if (was && was != n) drop(was);
            if (n->parent) for (node **c = &n->parent->child; *c; c = &(*c)->next) if (*c == n) { *c = n->next; break; }
            n->next = NULL;
            if ((n->parent = up)) { n->next = up->child; up->child = n; }
            char from[1100];
            snprintf(from, sizeof from, "%s", n->path);
            r = rename_paths(n, from, q);
        }
    } else if (n && n->dir) {
        if (ka == 2) errno = EXDEV;
        else if (write_pack(n, q) == 0) { drop_tree(n); r = 0; if (!mount_held(q)) { errno = EIO; r = -1; } }
    } else {
        if (kb == 2) real_parents(q, mb->len);
        if (kb == 1) errno = EXDEV;
        else if (n) { if ((r = copy_out(n, q)) == 0) { drop(n); if (was) drop(was); } }
        else if ((r = __real_rename(a, b)) == 0 && was) drop(was);
    }
    let();
    return r == 1 ? absent(a, __real_rename(a, b)) : r;
}

/* ---- folders */
static int by_name(const void *a, const void *b) { return strcmp(((const struct dirent *)a)->d_name, ((const struct dirent *)b)->d_name); }
static int note(folder *f, int *room, const char *name, int dir, uint32_t number)
{
    if (f->n == *room) { struct dirent *l = realloc(f->list, sizeof *l * (size_t)(*room = *room ? *room * 2 : 32)); if (!l) return -1; f->list = l; }
    struct dirent *e = &f->list[f->n++];
    memset(e, 0, sizeof *e);
    e->d_type = dir ? DT_DIR : DT_REG;
    e->d_reclen = sizeof *e;
#ifdef __FreeBSD__
    e->d_fileno = number;
    e->d_namlen = (__typeof__(e->d_namlen))strlen(name);
#else
    e->d_ino = number;
#endif
    snprintf(e->d_name, sizeof e->d_name, "%s", name);
    return 0;
}
DIR *__wrap_opendir(const char *path)
{
    char p[1100];
    mount *m;
    if (!maybe(path)) return __real_opendir(path);
    hold();
    const int kind = kind_of(path, p, &m);
    node *n = kind ? find(p) : NULL;
    if (!kind || (kind == 2 && !n)) { let(); return __real_opendir(path); }
    folder *f = NULL;
    int room = 0;
    if (!n) errno = ENOENT;
    else if (!n->dir) errno = ENOTDIR;
    else if ((f = calloc(1, sizeof *f))) {
        note(f, &room, ".", 1, n->number); note(f, &room, "..", 1, n->number);
        for (node *c = n->child; c; c = c->next) note(f, &room, strrchr(c->path, '/') + 1, c->dir, c->number);
        DIR *d = kind == 2 ? __real_opendir(p) : NULL;
        for (struct dirent *e; d && (e = __real_readdir(d));) {
            char q[1400];
            struct stat st;
            snprintf(q, sizeof q, "%s/%s", p, e->d_name);
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && !find(q)) note(f, &room, e->d_name, __real_stat(q, &st) == 0 && S_ISDIR(st.st_mode), g_number++);
        }
        if (d) __real_closedir(d);
        qsort(f->list, (size_t)f->n, sizeof *f->list, by_name);
        f->next = g_folders; g_folders = f; g_folder_n++;
    }
    let();
    return (DIR *)f;
}
static folder **ours(DIR *d) { for (folder **f = &g_folders; *f; f = &(*f)->next) if (*f == (folder *)d) return f; return NULL; }
struct dirent *__wrap_readdir(DIR *d)
{
    if (!g_folder_n) return __real_readdir(d);
    hold();
    folder **f = ours(d);
    struct dirent *e = f && (*f)->at < (*f)->n ? &(*f)->list[(*f)->at++] : NULL;
    let();
    return f ? e : __real_readdir(d);
}
int __wrap_closedir(DIR *d)
{
    if (!g_folder_n) return __real_closedir(d);
    hold();
    folder **f = ours(d);
    if (f) { folder *gone = *f; *f = gone->next; g_folder_n--; free(gone->list); free(gone); }
    let();
    return f ? 0 : __real_closedir(d);
}

/* ---- FILE, to read. The console's library cannot be given one of someone else's making, so its functions come here as well, and
 * know ours by where they are. Python writes through descriptors; nothing writes these files through a FILE. */
typedef struct { FILE f; int fd, eof, bad; } stream;
#define STREAMS 512
static stream g_stream[STREAMS];
#define OURS(p) ((uintptr_t)(p) >= (uintptr_t)g_stream && (uintptr_t)(p) < (uintptr_t)(g_stream + STREAMS))
#define S(p) ((stream *)(void *)(p))
REAL(size_t, fread, void *, size_t, size_t, FILE *); REAL(size_t, fwrite, const void *, size_t, size_t, FILE *); REAL(int, fseek, FILE *, long, int);
REAL(int, fseeko, FILE *, off_t, int); REAL(long, ftell, FILE *); REAL(off_t, ftello, FILE *); REAL(void, rewind, FILE *); REAL(int, feof, FILE *);
REAL(int, ferror, FILE *); REAL(void, clearerr, FILE *); REAL(int, fgetc, FILE *); REAL(int, getc, FILE *); REAL(int, ungetc, int, FILE *);
REAL(char *, fgets, char *, int, FILE *); REAL(int, fileno, FILE *); REAL(int, setvbuf, FILE *, char *, int, size_t);
int kit_fclose(FILE *);         /* the kit's own of these two (memstream.c), renamed by link.sh */
int kit_fflush(FILE *);

static void mark(stream *s, int eof, int bad)
{
    s->eof = eof; s->bad = bad;
#ifdef __SEOF       /* the header's own feof() and ferror() look here */
    s->f._flags = (short)((eof ? __SEOF : 0) | (bad ? __SERR : 0) | __SRD);
#endif
}
static int next(stream *s)
{
    unsigned char c;
    const ssize_t r = __wrap_read(s->fd, &c, 1);
    if (r == 1) return c;
    mark(s, r == 0 || s->eof, r < 0 || s->bad);
    return EOF;
}
FILE *__wrap_fopen(const char *path, const char *how)
{
    char p[1100];
    mount *m;
    if (!how || !maybe(path)) return __real_fopen(path, how);
    const int plus = strchr(how, '+') != NULL, reads = how[0] == 'r' && !plus;
    hold();
    const int kind = kind_of(path, p, &m), here = kind == 1 || (kind == 2 && reads && find(p));
    let();
    if (!kind) return __real_fopen(path, how);
    if (!here) {        /* on the disk: made ready there, then opened as asked */
        const int fd = __wrap_open(path, how[0] == 'r' ? plus ? O_RDWR : O_RDONLY : (plus ? O_RDWR : O_WRONLY) | O_CREAT | (how[0] == 'a' ? O_APPEND : O_TRUNC), 0666);
        if (fd < 0) return NULL;
        __wrap_close(fd);
        return __real_fopen(path, how);
    }
    if (!reads) { errno = EROFS; return NULL; }
    const int fd = __wrap_open(path, O_RDONLY);
    if (fd < 0) return NULL;
    hold();
    stream *s = NULL;
    for (int i = 0; i < STREAMS && !s; i++) if (!g_stream[i].fd) s = &g_stream[i];
    if (s) { memset(s, 0, sizeof *s); s->fd = fd; mark(s, 0, 0); }
    let();
    if (!s) { __wrap_close(fd); errno = EMFILE; }
    return (FILE *)(void *)s;
}
int __wrap_fclose(FILE *f)
{
    if (!OURS(f)) return kit_fclose(f);
    const int fd = S(f)->fd;
    const int r = __wrap_close(fd);
    hold(); S(f)->fd = 0; let();
    return r;
}
int __wrap_fflush(FILE *f) { return f && OURS(f) ? 0 : kit_fflush(f); }
size_t __wrap_fread(void *to, size_t size, size_t n, FILE *f)
{
    if (!OURS(f)) return __real_fread(to, size, n, f);
    const size_t want = size * n;
    size_t got = 0;
    while (got < want) {
        const ssize_t r = __wrap_read(S(f)->fd, (char *)to + got, want - got);
        if (r <= 0) { mark(S(f), r == 0 || S(f)->eof, r < 0 || S(f)->bad); break; }
        got += (size_t)r;
    }
    return size ? got / size : 0;
}
size_t __wrap_fwrite(const void *p, size_t size, size_t n, FILE *f) { if (!OURS(f)) return __real_fwrite(p, size, n, f); errno = EBADF; mark(S(f), S(f)->eof, 1); return 0; }
int __wrap_fseeko(FILE *f, off_t by, int from) { if (!OURS(f)) return __real_fseeko(f, by, from); if (__wrap_lseek(S(f)->fd, by, from) < 0) return -1; mark(S(f), 0, S(f)->bad); return 0; }
int __wrap_fseek(FILE *f, long by, int from) { return OURS(f) ? __wrap_fseeko(f, by, from) : __real_fseek(f, by, from); }
off_t __wrap_ftello(FILE *f) { return OURS(f) ? __wrap_lseek(S(f)->fd, 0, SEEK_CUR) : __real_ftello(f); }
long __wrap_ftell(FILE *f) { return OURS(f) ? (long)__wrap_lseek(S(f)->fd, 0, SEEK_CUR) : __real_ftell(f); }
void __wrap_rewind(FILE *f) { if (!OURS(f)) { __real_rewind(f); return; } __wrap_lseek(S(f)->fd, 0, SEEK_SET); mark(S(f), 0, 0); }
int __wrap_feof(FILE *f) { return OURS(f) ? S(f)->eof : __real_feof(f); }
int __wrap_ferror(FILE *f) { return OURS(f) ? S(f)->bad : __real_ferror(f); }
void __wrap_clearerr(FILE *f) { if (OURS(f)) mark(S(f), 0, 0); else __real_clearerr(f); }
int __wrap_fgetc(FILE *f) { return OURS(f) ? next(S(f)) : __real_fgetc(f); }
int __wrap_getc(FILE *f) { return OURS(f) ? next(S(f)) : __real_getc(f); }
int __wrap_ungetc(int c, FILE *f) { if (!OURS(f)) return __real_ungetc(c, f); if (c == EOF || __wrap_lseek(S(f)->fd, -1, SEEK_CUR) < 0) return EOF; mark(S(f), 0, S(f)->bad); return c; }
char *__wrap_fgets(char *to, int n, FILE *f)
{
    if (!OURS(f)) return __real_fgets(to, n, f);
    int i = 0;
    for (int c; i < n - 1 && (c = next(S(f))) != EOF;) { to[i++] = (char)c; if (c == '\n') break; }
    if (n > 0) to[i] = 0;
    return i ? to : NULL;
}
int __wrap_fileno(FILE *f) { return OURS(f) ? S(f)->fd : __real_fileno(f); }
int __wrap_setvbuf(FILE *f, char *b, int how, size_t n) { return OURS(f) ? 0 : __real_setvbuf(f, b, how, n); }
#ifdef __FreeBSD__
/* the header's getc_unlocked() comes here when a FILE's own buffer is empty, as ours always is */
int __real___srget(FILE *f);
int __wrap___srget(FILE *f);
int __wrap___srget(FILE *f) { if (!OURS(f)) return __real___srget(f); f->_r = 0; return next(S(f)); }
#endif

#ifdef __linux__        /* the test on a computer: its other names for the same functions */
int __real_fclose(FILE *);
int __real_fflush(FILE *);
int kit_fclose(FILE *f) { return __real_fclose(f); }
int kit_fflush(FILE *f) { return __real_fflush(f); }
int __wrap_fseeko64(FILE *f, off_t b, int w) { return __wrap_fseeko(f, b, w); }
off_t __wrap_ftello64(FILE *f) { return __wrap_ftello(f); }
int __wrap_open64(const char *p, int f, ...) { va_list a; va_start(a, f); const int m = f & O_CREAT ? va_arg(a, int) : 0; va_end(a); return __wrap_open(p, f, m); }
int __wrap_stat64(const char *p, struct stat *s) { return __wrap_stat(p, s); }
int __wrap_fstat64(int f, struct stat *s) { return __wrap_fstat(f, s); }
int __wrap_lstat64(const char *p, struct stat *s) { const int r = pack_lstat(p, s); return r == 1 ? fstatat(AT_FDCWD, p, s, AT_SYMLINK_NOFOLLOW) : r; }
off_t __wrap_lseek64(int f, off_t b, int w) { return __wrap_lseek(f, b, w); }
int __wrap_ftruncate64(int f, off_t n) { return __wrap_ftruncate(f, n); }
FILE *__wrap_fopen64(const char *p, const char *h) { return __wrap_fopen(p, h); }
struct dirent *__wrap_readdir64(DIR *d) { return __wrap_readdir(d); }
ssize_t __wrap_pread64(int f, void *b, size_t n, off_t at) { return __wrap_pread(f, b, n, at); }
ssize_t __wrap_write(int f, const void *p, size_t n) { const ssize_t w = pack_write(f, p, n); return w == -2 ? __real_write(f, p, n) : w; }
#endif
