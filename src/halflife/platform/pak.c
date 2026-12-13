/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include "pak.h"
#include <string.h>

static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int valid_name(const char *name)
{
    if (!*name || *name == '/' || strlen(name) >= 56) return 0;
    const char *component = name;
    for (const char *p = name;; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c && (c < 32 || c >= 127 || c == '\\' || c == ':')) return 0;
        if (c == '/' || c == 0) {
            size_t length = (size_t)(p - component);
            if (!length || (length == 1 && component[0] == '.') ||
                (length == 2 && component[0] == '.' && component[1] == '.')) return 0;
            component = p + 1;
        }
        if (!c) return 1;
    }
}

int hlp_pak_open(hlp_pak *pak, const char *filename)
{
    unsigned char header[12], record[64];
    memset(pak, 0, sizeof(*pak));
    pak->file = fopen(filename, "rb");
    if (!pak->file) return -1;
    if (fread(header, 1, sizeof(header), pak->file) != sizeof(header) || memcmp(header, "PACK", 4)) goto invalid;
    pak->directory = le32(header + 4);
    uint32_t directory_size = le32(header + 8);
    if (pak->directory < 12 || directory_size % 64 || directory_size / 64 > 65536) goto invalid;
    if (fseeko(pak->file, 0, SEEK_END)) goto invalid;
    off_t file_size = ftello(pak->file);
    if (file_size < 0 || (uint64_t)pak->directory + directory_size != (uint64_t)file_size) goto invalid;
    pak->entries = directory_size / 64;
    if (fseeko(pak->file, pak->directory, SEEK_SET)) goto invalid;
    for (uint32_t i = 0; i < pak->entries; ++i) {
        if (fread(record, 1, sizeof(record), pak->file) != sizeof(record)) goto invalid;
        if (!memchr(record, 0, 56) || !valid_name((const char *)record)) goto invalid;
        uint32_t start = le32(record + 56), size = le32(record + 60);
        if (start < 12 || start > pak->directory || size > pak->directory - start) goto invalid;
    }
    return 0;
invalid:
    hlp_pak_close(pak);
    return -1;
}

void hlp_pak_close(hlp_pak *pak)
{
    if (pak->file) fclose(pak->file);
    memset(pak, 0, sizeof(*pak));
}

int hlp_pak_find(hlp_pak *pak, const char *name, hlp_pak_entry *entry)
{
    unsigned char record[64];
    if (!pak->file || !valid_name(name) || !entry || fseeko(pak->file, pak->directory, SEEK_SET)) return -1;
    for (uint32_t i = 0; i < pak->entries; ++i) {
        if (fread(record, 1, sizeof(record), pak->file) != sizeof(record) || !memchr(record, 0, 56)) return -1;
        if (!strcmp((const char *)record, name)) {
            entry->offset = le32(record + 56);
            entry->size = le32(record + 60);
            return 0;
        }
    }
    return -1;
}

size_t hlp_pak_read(hlp_pak *pak, const hlp_pak_entry *entry,
                    uint32_t offset, void *buffer, size_t bytes)
{
    if (!pak->file || !entry || !buffer || entry->offset < 12 ||
        entry->offset > pak->directory || entry->size > pak->directory - entry->offset ||
        offset > entry->size) return 0;
    size_t remaining = entry->size - offset;
    if (bytes > remaining) bytes = remaining;
    if (fseeko(pak->file, (off_t)entry->offset + offset, SEEK_SET)) return 0;
    return fread(buffer, 1, bytes, pak->file);
}
