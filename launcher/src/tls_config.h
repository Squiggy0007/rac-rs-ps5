/* What mbedTLS is told for the launcher. SPDX-License-Identifier: GPL-3.0-or-later */
#ifdef OPENRAC_PS5
#define MBEDTLS_NO_PLATFORM_ENTROPY     /* the console's random numbers: ps5/shell/host_ps5.c */
#define MBEDTLS_ENTROPY_HARDWARE_ALT
#endif
