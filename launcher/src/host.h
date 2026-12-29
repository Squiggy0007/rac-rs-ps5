// What the launcher asks of the machine it runs on. SPDX-License-Identifier: GPL-3.0-or-later
// The console's side is ps5/shell/host_ps5.c; host_mock.cpp is a computer's, for tests and pictures.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// Starts a program of the app's folder ("rac1.bin") in the launcher's place, with these arguments. Returns only on failure,
// with the system's error number.
int host_play(const char* program, int argc, const char* const* argv);
const char* host_data_root(void);     // the player's files: /data/rac-ps5
const char* host_app_root(void);      // the app's own folder
const char* host_other_images(void);  // more folders with disc images, a line each
int host_restart(void);               // this launcher again, as it is on the disk now; returns only on failure
const char* host_app_places(void);    // the folders apps are kept in, a line each: this one's own is in one of them
uint64_t host_free_space(const char *folder);   // bytes; 0: the system does not say
void host_log(const char* line);
#ifdef __cplusplus
}
#endif
