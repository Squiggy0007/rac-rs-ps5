// host.h on a computer, for tests and pictures: RACRS_DATA, RACRS_APP, RACRS_PLACES and RACRS_IMAGES name the folders.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/statvfs.h>

namespace {
const char* env(const char* name, const char* otherwise) { const char* v = std::getenv(name); return v ? v : otherwise; }
}  // namespace

extern "C" {
const char* host_data_root(void) { return env("RACRS_DATA", "/tmp/racrs/data"); }
const char* host_app_root(void) { return env("RACRS_APP", "/tmp/racrs/app"); }
const char* host_other_images(void) { return env("RACRS_IMAGES", ""); }
const char* host_app_places(void) { return env("RACRS_PLACES", "/tmp/racrs/places"); }
int host_restart(void) { host_log("host_restart"); return -1; }
uint64_t host_free_space(const char *folder) { struct statvfs s; return statvfs(folder, &s) == 0 ? uint64_t(s.f_bavail) * s.f_frsize : 0; }
void host_log(const char* line) { std::fprintf(stderr, "%s\n", line); }
int host_play(const char* program, int argc, const char* const* argv) {
    std::string said = std::string("host_play ") + program;
    for (int i = 0; i < argc; i++) said += std::string(" ") + argv[i];
    host_log(said.c_str());
    return int(0x80940005);
}
}
