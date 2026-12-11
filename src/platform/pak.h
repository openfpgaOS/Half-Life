/* SPDX-License-Identifier: Apache-2.0 */
#ifndef HLP_PAK_H
#define HLP_PAK_H
#include <stdint.h>
#include <stdio.h>

/* Streaming PACK reader for slot-backed data: no whole-archive allocation. */
typedef struct {
    FILE *file;
    uint32_t directory, entries;
} hlp_pak;
typedef struct { uint32_t offset, size; } hlp_pak_entry;
int hlp_pak_open(hlp_pak *pak, const char *filename);
void hlp_pak_close(hlp_pak *pak);
int hlp_pak_find(hlp_pak *pak, const char *name, hlp_pak_entry *entry);
size_t hlp_pak_read(hlp_pak *pak, const hlp_pak_entry *entry,
                    uint32_t offset, void *buffer, size_t bytes);
#endif
