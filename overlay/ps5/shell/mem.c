/* memset, memcpy, memmove, memcmp and bcmp for the PS5's processor (Zen 2, AVX2). SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The console's own are reached through an import and take long to get going: clearing 1 KB for every vector program was 4 % of
 * the game thread. Defined in the program, these win over the system's (as realpath in libc_fixes.c).
 * Built with -fno-builtin, or the compiler would turn the loops below into calls of themselves. Nothing outside the given bytes
 * is read or written. */
#include <immintrin.h>
#include <stddef.h>
#include <stdint.h>

typedef unsigned char u8;
#define L32(p) _mm256_loadu_si256((const __m256i *)(p))
#define S32(p, v) _mm256_storeu_si256((__m256i *)(p), (v))
#define L16(p) _mm_loadu_si128((const __m128i *)(p))
#define S16(p, v) _mm_storeu_si128((__m128i *)(p), (v))
typedef uint64_t __attribute__((aligned(1), may_alias)) u64u;
typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
typedef uint16_t __attribute__((aligned(1), may_alias)) u16u;

/* From here the processor's own fill is as fast; from the second size on a copy goes past the caches (they hold 4 MB a side). */
#define FILL_LARGE 4096
#define COPY_LARGE ((size_t)2 << 20)

void *memset(void *dst, int c, size_t n)
{
    u8 *d = dst;
    if (n < 16) {
        const uint64_t v = 0x0101010101010101ull * (u8)c;
        if (n >= 8) { *(u64u *)d = v; *(u64u *)(d + n - 8) = v; }
        else if (n >= 4) { *(u32u *)d = (uint32_t)v; *(u32u *)(d + n - 4) = (uint32_t)v; }
        else if (n) { d[0] = (u8)v; d[n / 2] = (u8)v; d[n - 1] = (u8)v; }
        return dst;
    }
    if (n <= 32) {
        const __m128i v = _mm_set1_epi8((char)c);
        S16(d, v); S16(d + n - 16, v);
        return dst;
    }
    if (n >= FILL_LARGE) {
        void *p = d;
        __asm__ volatile("rep stosb" : "+D"(p), "+c"(n) : "a"(c) : "memory", "cc");
        return dst;
    }
    const __m256i v = _mm256_set1_epi8((char)c);
    u8 *const end = d + n;
    S32(d, v);
    S32(end - 32, v);
    if (n <= 64) return dst;
    for (d = (u8 *)(((uintptr_t)d + 32) & ~(uintptr_t)31); d + 128 <= end; d += 128) {
        S32(d, v); S32(d + 32, v); S32(d + 64, v); S32(d + 96, v);
    }
    for (; d + 32 <= end; d += 32) S32(d, v);
    return dst;
}

/* The two may overlap: the ends are read before anything is written, and the middle goes in the direction that reads first. */
void *memmove(void *dst, const void *src, size_t n)
{
    u8 *d = dst;
    const u8 *s = src;
    if (n <= 16) {
        if (n >= 8) { const uint64_t a = *(const u64u *)s, b = *(const u64u *)(s + n - 8); *(u64u *)d = a; *(u64u *)(d + n - 8) = b; }
        else if (n >= 4) { const uint32_t a = *(const u32u *)s, b = *(const u32u *)(s + n - 4); *(u32u *)d = a; *(u32u *)(d + n - 4) = b; }
        else if (n >= 2) { const uint16_t a = *(const u16u *)s, b = *(const u16u *)(s + n - 2); *(u16u *)d = a; *(u16u *)(d + n - 2) = b; }
        else if (n) *d = *s;
        return dst;
    }
    if (n <= 32) {
        const __m128i a = L16(s), b = L16(s + n - 16);
        S16(d, a); S16(d + n - 16, b);
        return dst;
    }
    const __m256i first = L32(s), last = L32(s + n - 32);
    if (n <= 64) { S32(d, first); S32(d + n - 32, last); return dst; }
    if (n <= 128) {
        const __m256i a = L32(s + 32), b = L32(s + n - 64);
        S32(d, first); S32(d + 32, a); S32(d + n - 64, b); S32(d + n - 32, last);
        return dst;
    }
    u8 *const dend = d + n;
    if ((uintptr_t)d - (uintptr_t)s >= n) {                 /* forwards: d is below s, or past its end */
        const size_t skip = 32 - ((uintptr_t)d & 31);
        u8 *p = d + skip;
        const u8 *q = s + skip;
        size_t left = n - skip;
        if (n >= COPY_LARGE && (uintptr_t)s - (uintptr_t)d >= n) {      /* they do not touch */
            for (; left >= 128; left -= 128, p += 128, q += 128) {
                _mm_prefetch((const char *)q + 512, _MM_HINT_NTA);
                _mm_prefetch((const char *)q + 576, _MM_HINT_NTA);
                const __m256i a = L32(q), b = L32(q + 32), c = L32(q + 64), e = L32(q + 96);
                _mm256_stream_si256((__m256i *)p, a); _mm256_stream_si256((__m256i *)(p + 32), b);
                _mm256_stream_si256((__m256i *)(p + 64), c); _mm256_stream_si256((__m256i *)(p + 96), e);
            }
            _mm_sfence();
        }
        for (; left >= 128; left -= 128, p += 128, q += 128) {
            const __m256i a = L32(q), b = L32(q + 32), c = L32(q + 64), e = L32(q + 96);
            S32(p, a); S32(p + 32, b); S32(p + 64, c); S32(p + 96, e);
        }
        for (; left > 32; left -= 32, p += 32, q += 32) S32(p, L32(q));
    } else {                                                /* backwards */
        const size_t cut = (uintptr_t)dend & 31 ? (uintptr_t)dend & 31 : 32;
        u8 *p = dend - cut;
        const u8 *q = s + n - cut;
        size_t left = n - cut;
        for (; left >= 128; left -= 128) {
            p -= 128; q -= 128;
            const __m256i a = L32(q), b = L32(q + 32), c = L32(q + 64), e = L32(q + 96);
            S32(p + 96, e); S32(p + 64, c); S32(p + 32, b); S32(p, a);
        }
        for (; left > 32; left -= 32) { p -= 32; q -= 32; S32(p, L32(q)); }
    }
    S32(d, first);
    S32(dend - 32, last);
    return dst;
}

void *memcpy(void *restrict dst, const void *restrict src, size_t n) __attribute__((alias("memmove")));

static inline int order(const u8 *a, const u8 *b, unsigned at) { return (int)a[at] - (int)b[at]; }

int memcmp(const void *x, const void *y, size_t n)
{
    const u8 *a = x, *b = y;
    if (n < 16) {
        if (n >= 8) {
            uint64_t p = *(const u64u *)a, q = *(const u64u *)b;
            if (p == q) { p = *(const u64u *)(a + n - 8); q = *(const u64u *)(b + n - 8); }
            p = __builtin_bswap64(p); q = __builtin_bswap64(q);
            return (p > q) - (p < q);
        }
        if (n >= 4) {
            uint32_t p = *(const u32u *)a, q = *(const u32u *)b;
            if (p == q) { p = *(const u32u *)(a + n - 4); q = *(const u32u *)(b + n - 4); }
            p = __builtin_bswap32(p); q = __builtin_bswap32(q);
            return (p > q) - (p < q);
        }
        for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return order(a, b, (unsigned)i);
        return 0;
    }
    if (n < 32) {
        unsigned m = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(L16(a), L16(b))) ^ 0xffffu;
        if (!m) {
            a += n - 16; b += n - 16;
            m = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(L16(a), L16(b))) ^ 0xffffu;
            if (!m) return 0;
        }
        return order(a, b, (unsigned)__builtin_ctz(m));
    }
    const u8 *const last = a + n - 32;
    const ptrdiff_t off = b - a;
    for (;; a += 32) {
        if (a > last) a = last;
        const unsigned m = ~(unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(L32(a), L32(a + off)));
        if (m) return order(a, a + off, (unsigned)__builtin_ctz(m));
        if (a == last) return 0;
    }
}

int bcmp(const void *, const void *, size_t) __attribute__((alias("memcmp")));
