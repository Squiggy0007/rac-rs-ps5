/* What AMD's code expects from the Windows C library. SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <mutex>
#include <new>
/* Tells the game what went wrong and where (vk_calls.cpp); gives `code` back. */
extern "C" int ffx_failed(const char* file, int line, const char* what, int code);
#ifndef _countof
template <class T, size_t N> constexpr size_t ffx_countof(T const (&)[N]) { return N; }
#define _countof(a) ffx_countof(a)
#endif
/* The console's own wide-text functions take 2-byte characters; these are for the 4-byte ones used here. */
static inline int ffx_wcscmp(const wchar_t* a, const wchar_t* b) { while (*a && *a == *b) a++, b++; return *a < *b ? -1 : *a > *b; }
static inline size_t ffx_wcslen(const wchar_t* a) { size_t n = 0; while (a[n]) n++; return n; }
#define wcscmp ffx_wcscmp
#define wcslen ffx_wcslen
static inline int ffx_wcopy(wchar_t* d, size_t n, const wchar_t* s) { size_t i = 0; if (!n) return 1; for (; s && s[i] && i + 1 < n; i++) d[i] = s[i]; d[i] = 0; return 0; }
static inline void ffx_widen(wchar_t* d, size_t n, const char* s) { size_t i = 0; if (!n) return; for (; s && s[i] && i + 1 < n; i++) d[i] = (unsigned char)s[i]; d[i] = 0; }
static inline void ffx_narrow(char* d, size_t n, const wchar_t* s) { size_t i = 0; if (!n) return; for (; s && s[i] && i + 1 < n; i++) d[i] = s[i] < 128 ? (char)s[i] : '?'; d[i] = 0; }
#undef wcscpy_s
#undef strcpy_s
#undef wcstombs_s
template <size_t N> static inline int wcscpy_s(wchar_t (&d)[N], const wchar_t* s) { return ffx_wcopy(d, N, s); }
static inline int wcscpy_s(wchar_t* d, size_t n, const wchar_t* s) { return ffx_wcopy(d, n, s); }
template <size_t N> static inline int strcpy_s(char (&d)[N], const char* s) { snprintf(d, N, "%s", s); return 0; }
static inline int strcpy_s(char* d, size_t n, const char* s) { snprintf(d, n, "%s", s); return 0; }
static inline int wcstombs_s(size_t* r, char* d, size_t n, const wchar_t* s, size_t) { ffx_narrow(d, n, s); if (r) *r = strlen(d) + 1; return 0; }
template <size_t N, class... A> static inline int sprintf_s(char (&d)[N], const char* f, A... a) { return snprintf(d, N, f, a...); }
template <class... A> static inline int sprintf_s(char* d, size_t n, const char* f, A... a) { return snprintf(d, n, f, a...); }
static inline void ffx_numbered(wchar_t* d, size_t n, const wchar_t* s, unsigned i) { ffx_wcopy(d, n, s); size_t k = wcslen(d); if (k + 2 < n) { d[k] = L'0' + (wchar_t)(i % 10); d[k + 1] = 0; } }
#ifndef FFX_UNUSED
#define FFX_UNUSED(x) ((void)(x))
#endif
