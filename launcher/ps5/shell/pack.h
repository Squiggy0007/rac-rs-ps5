/* Thousands of small files in one (pack.c). SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
#define PACK_NAME "levels.pack"
/* Every path that begins with this lives in memory. A folder renamed from there to a place on the disk becomes DEST/levels.pack. */
void pack_memory(const char *prefix);
/* DIR's levels.pack, when it has one: its files are then there for every file function of the program. 1: yes.
 * Or its disc.link: the path of the player's disc image, which is then there as DIR/disc.iso, and for each
 * line "offset TAB size TAB name" after it that piece of the image as DIR/name. */
int pack_mount(const char *dir);
#ifdef __cplusplus
}
#endif
