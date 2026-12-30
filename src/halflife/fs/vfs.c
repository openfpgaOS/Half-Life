/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE 1
#include "vfs.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES 1
#include "miniz.h"

/* A directory view over the two read-only PACK slots and bounded writable
 * storage. Xash's own filesystem handles archive indices and asset streaming.
 * The descriptor layer preserves POSIX dup/shared-offset and unlink semantics. */
#define PATH_CAP 256
#define NODE_COUNT 512
#define FD_BASE 1024
#define FD_COUNT 128
/* Largest single writable file (a checkpoint record's size field is 32-bit;
 * the bank, not this, bounds what can be persisted). */
#define WRITE_LIMIT (4u * 1024 * 1024)
/* Fits one musl 16 KiB allocation including links and allocator overhead. */
#define RAM_PAGE_BYTES 16352u
typedef struct ram_page {
    struct ram_page *next;
    unsigned char data[RAM_PAGE_BYTES];
} ram_page;
enum { DIRECTORY = 1, CONSTANT, ARCHIVE, WRITABLE };
typedef struct blob_chunk blob_chunk;
typedef struct inflater inflater;
/* A writable file's bytes live in exactly one authoritative place:
 *   dirty      raw pages (open or modified since it was last packed);
 *   blob       raw-deflate chunks in RAM (closed scratch/transition files);
 *   banked     a record of the active NV bank (closed persistent files).
 * Clean files may also hold raw pages for the bytes [0, raw_len) that a
 * reader has inflated; those are dropped when the last descriptor closes. */
typedef struct {
    char name[PATH_CAP];
    unsigned kind, opens, write_failed;
    unsigned char *data;
    ram_page *pages, *last_page;
    size_t size, capacity, raw_len;
    int backing, slot;
    int dirty, banked;
    blob_chunk *blob;
    unsigned blob_size, bank_off, bank_size;
    uint32_t blob_adler, bank_adler, bank_name_crc;
    unsigned pack_level;	/* deflate level of the blob/bank copy */
    unsigned stage_off, stage_size;
    uint32_t stage_adler;
    inflater *inf;
} node;
typedef struct { node *file; off_t position; int flags; unsigned refs; } description;
typedef struct { unsigned next; char path[PATH_CAP]; struct dirent entry; int cached; unsigned cursor, names_generation; } directory;
static node nodes[NODE_COUNT];
/* Directory listings. readdir walks the whole node table; the engine lists the
 * same directories thousands of times (every case-fixing miss re-lists). A
 * listing depends only on the node names/kinds, which change only through the
 * mutation points that bump names_generation, so a listing taken at the same
 * generation is the same entries in the same order. A stream whose generation
 * changes mid-walk continues with the live walk from its position. */
static unsigned names_generation = 1;
#define LISTING_CACHE 8
typedef struct { unsigned short index; unsigned char type; } listing_entry;
static struct {
    char path[PATH_CAP];
    unsigned generation, count, capacity, stamp;
    listing_entry *entries;
} listings[LISTING_CACHE];
static unsigned listing_clock;
static description *descriptors[FD_COUNT];
static size_t allocated;
static char current[PATH_CAP] = "/";
static uint32_t generation;
static int active_bank = -1, checkpoint_pending;
static unsigned checkpoint_changes;
static int persist_node(const node *n);
static void *(*checkpoint_alloc)(size_t)=malloc;
static void (*checkpoint_free)(void *)=free;
static void store_release(node *n);
static int store_materialize(node *n, size_t upto);
static int store_make_dirty(node *n);
static void store_settle(node *n);
static void packer_stop(const node *n);
/* Music decoding makes small sequential reads. Amortize the Pocket's SD
 * request/bridge handshake without enlarging every Xash file descriptor.
 * Three immutable archive pages also tolerate interleaved effects/model loads.
 * Keep this at 96 KiB: the shared heap needs the recovered page to retain
 * geometry caches on the largest maps as executable code grows.
 * Large asset reads bypass this cache; writable save files never enter it. */
#define ARCHIVE_PAGE_SIZE 32768u
#define ARCHIVE_PAGE_COUNT 3u
static struct {
    const node *file;
    size_t offset, length;
    uint32_t age;
    unsigned char data[ARCHIVE_PAGE_SIZE];
} archive_pages[ARCHIVE_PAGE_COUNT];
static uint32_t archive_age, archive_reads;
static uint64_t archive_read_bytes;
static void (*archive_observer)(int);
static void (*io_observer)(int, int, size_t);
void hlp_vfs_set_read_observer(void (*observer)(int)) { archive_observer = observer; }
void hlp_vfs_set_io_observer(void (*observer)(int, int, size_t)) { io_observer = observer; }
/* RAM held by writable files (saves, transitions, config): restored at boot. */
size_t hlp_vfs_writable_bytes(void) { return allocated; }
void hlp_vfs_read_counters(uint32_t *calls, uint64_t *bytes)
{ *calls = archive_reads; *bytes = archive_read_bytes; }
void hlp_vfs_set_storage_allocator(void *(*allocate)(size_t),void (*release)(void *))
{
    checkpoint_alloc=allocate&&release?allocate:malloc;
    checkpoint_free=allocate&&release?release:free;
}

extern int __real_open(const char *, int, ...);
extern int __real_close(int);
extern ssize_t __real_read(int, void *, size_t);
extern ssize_t __real_write(int, const void *, size_t);
extern off_t __real_lseek(int, off_t, int);
extern int __real_dup(int);
extern int __real_fstat(int, struct stat *);
extern int __real_fsync(int);

static int fail(int error) { errno = error; return -1; }

#include "archive_prefetch.inc"

static ssize_t archive_physical_read(node *n, size_t offset, void *buffer, size_t count)
{
    prefetch_wait(); /* the Pocket bridge accepts only one file transfer */
    if (archive_observer) archive_observer(1);
    if (io_observer) io_observer(1, 0, 0);
    ssize_t got = __real_lseek(n->backing, offset, SEEK_SET) < 0
        ? -1 : __real_read(n->backing, buffer, count);
    ++archive_reads;
    if (got > 0) archive_read_bytes += (size_t)got;
    if (archive_observer) archive_observer(0);
    if (io_observer) io_observer(0, 0, got > 0 ? (size_t)got : 0);
    return got;
}

static ssize_t archive_read_cached(node *n, size_t offset, void *buffer, size_t count)
{
    size_t done = 0;
    while (done < count) {
        unsigned slot = 0;
        size_t at = offset + done;
        unsigned warmed=warm_copy(n,at,(unsigned char *)buffer+done,count-done);
        if(warmed){done+=warmed;continue;}
        for (unsigned i = 0; i < archive_page_count(); ++i) {
            if (archive_pages[i].file == n && at >= archive_pages[i].offset &&
                at - archive_pages[i].offset < archive_pages[i].length) {
                slot = i;
                goto cached;
            }
            if (!archive_pages[i].file || archive_pages[i].age < archive_pages[slot].age) slot = i;
        }
        unsigned prefetched=prefetch_copy(n,at,(unsigned char *)buffer+done,count-done);
        if(prefetched){done+=prefetched;continue;}
        if (count - done >= ARCHIVE_PAGE_SIZE) {
            ssize_t got = archive_physical_read(n, at, (unsigned char *)buffer + done, count - done);
            return got < 0 ? (done ? (ssize_t)done : -1) : (ssize_t)done + got;
        }
        size_t base = at & ~(size_t)(ARCHIVE_PAGE_SIZE - 1);
        size_t amount = n->size - base;
        if (amount > ARCHIVE_PAGE_SIZE) amount = ARCHIVE_PAGE_SIZE;
        archive_pages[slot].file = NULL;
        ssize_t got = archive_physical_read(n, base, archive_pages[slot].data, amount);
        if (got <= 0) return done ? (ssize_t)done : got;
        archive_pages[slot].offset = base;
        archive_pages[slot].length = got;
        archive_pages[slot].file = n;
        /* A short physical read must never expose unread cache bytes. */
        if (at - base >= (size_t)got) return done;
cached:
        archive_pages[slot].age = ++archive_age;
        size_t within = at - archive_pages[slot].offset;
        size_t part = archive_pages[slot].length - within;
        if (part > count - done) part = count - done;
        memcpy((unsigned char *)buffer + done, archive_pages[slot].data + within, part);
        done += part;
    }
    return done;
}

static ssize_t archive_read(node *n,size_t offset,void *buffer,size_t count)
{
    ssize_t got=archive_read_cached(n,offset,buffer,count);
    if(got>0)warm_consumed(n,offset,got);
    return got;
}

static int fail_write(node *n, int error, size_t requested)
{
    if (!n->write_failed)
        fprintf(stderr, "HLP_SAVE_ERROR: write %s, capacity=%zu requested=%zu writable=%zu: %s\n",
                n->name, n->capacity, requested, allocated, strerror(error));
    n->write_failed = error;
    return fail(error);
}

static void drop_pages(node *n)
{
    packer_stop(n);
    ram_page *page = n->pages;
    while (page) { ram_page *next = page->next; checkpoint_free(page); page = next; }
    allocated -= n->capacity;
    n->pages = n->last_page = NULL;
    n->capacity = n->raw_len = 0;
}
/* Empty the file: raw pages, packed copies and any partial inflation. */
static void ram_clear(node *n)
{
    store_release(n);
    drop_pages(n);
    n->size = 0;
    n->dirty = 1;
}
static int grow_pages(node *n, size_t end)
{
    while (n->capacity < end) {
        ram_page *page = checkpoint_alloc(sizeof(*page));
        if (!page) return fail(ENOMEM);
        page->next = NULL; /* bytes past the size are never read: writes fill gaps */
        if (n->last_page) n->last_page->next = page;
        else n->pages = page;
        n->last_page = page;
        n->capacity += RAM_PAGE_BYTES;
        allocated += RAM_PAGE_BYTES;
    }
    return 0;
}

static void ram_transfer(node *n, size_t position, void *buffer, size_t count, int writing)
{
    ram_page *page = n->pages;
    while (position >= RAM_PAGE_BYTES) { page = page->next; position -= RAM_PAGE_BYTES; }
    unsigned char *bytes = buffer;
    while (count) {
        size_t part = RAM_PAGE_BYTES - position;
        if (part > count) part = count;
        if (!writing) memcpy(bytes, page->data + position, part);
        else if (bytes) memcpy(page->data + position, bytes, part);
        else memset(page->data + position, 0, part);
        if (bytes) bytes += part;
        count -= part;
        position = 0;
        page = page->next;
    }
}

static int normalize(const char *path, char out[PATH_CAP])
{
    if (!path || !*path) return fail(ENOENT);
    char joined[PATH_CAP * 2];
    int count = snprintf(joined, sizeof(joined), "%s%s%s", path[0] == '/' ? "" : current,
                         path[0] == '/' || !strcmp(current, "/") ? "" : "/", path);
    if (count < 0 || count >= (int)sizeof(joined)) return fail(ENAMETOOLONG);
    size_t length = 1;
    out[0] = '/'; out[1] = 0;
    for (const char *p = joined; *p;) {
        while (*p == '/') ++p;
        const char *part = p;
        while (*p && *p != '/') ++p;
        size_t n = (size_t)(p - part);
        if (!n || (n == 1 && part[0] == '.')) continue;
        if (n == 2 && !memcmp(part, "..", 2)) {
            if (length == 1) return fail(EACCES);
            while (length > 1 && out[--length] != '/') {}
            if (!length) length = 1;
            out[length] = 0;
            continue;
        }
        if (length + n + 1 >= PATH_CAP) return fail(ENAMETOOLONG);
        if (length > 1) out[length++] = '/';
        for (size_t i = 0; i < n; ++i) {
            unsigned char c = (unsigned char)part[i];
            if (c < 32 || c >= 127 || c == ':' || c == '\\') return fail(EINVAL);
            out[length++] = (char)tolower(c);
        }
        out[length] = 0;
    }
    return 0;
}
/* Name index over the node table, rebuilt after any namespace mutation (the
 * same names_generation the listing cache uses). Live names are unique, so
 * the indexed node is the one the linear scan would return. */
#define LOOKUP_HASH 1024
static unsigned short lookup_table[LOOKUP_HASH];   /* node index + 1; 0 = empty */
static unsigned lookup_generation;
static unsigned name_hash(const char *s)
{
    unsigned h = 2166136261u;
    while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
    return h ^ (h >> 16);
}
static void lookup_rebuild(void)
{
    memset(lookup_table, 0, sizeof(lookup_table));
    for (unsigned i = 0; i < NODE_COUNT; ++i) {
        if (!nodes[i].kind || !nodes[i].name[0]) continue;
        unsigned h = name_hash(nodes[i].name);
        int dup = 0;
        for (; lookup_table[h & (LOOKUP_HASH - 1)]; ++h)
            if (!strcmp(nodes[lookup_table[h & (LOOKUP_HASH - 1)] - 1].name, nodes[i].name)) { dup = 1; break; }
        if (!dup) lookup_table[h & (LOOKUP_HASH - 1)] = (unsigned short)(i + 1);   /* first wins */
    }
    lookup_generation = names_generation;
}
static node *lookup(const char *name)
{
    if (lookup_generation != names_generation) lookup_rebuild();
    for (unsigned h = name_hash(name); lookup_table[h & (LOOKUP_HASH - 1)]; ++h) {
        node *n = &nodes[lookup_table[h & (LOOKUP_HASH - 1)] - 1];
        if (!strcmp(n->name, name)) return n;
    }
    errno = ENOENT;
    return NULL;
}
static int has_parent(const char *name)
{
    char parent[PATH_CAP];
    strcpy(parent, name);
    char *slash = strrchr(parent, '/');
    if (slash == parent) slash[1] = 0; else *slash = 0;
    node *n = lookup(parent);
    return n && n->kind == DIRECTORY;
}
static node *create(const char *name, unsigned kind)
{
    if (strcmp(name, "/") && !has_parent(name)) { errno = ENOENT; return NULL; }
    for (unsigned i = 0; i < NODE_COUNT; ++i) {
        if (nodes[i].kind) continue;
        nodes[i].kind = kind;
        nodes[i].backing = -1;
        strcpy(nodes[i].name, name);
        ++names_generation;
        return &nodes[i];
    }
    errno = ENOSPC;
    return NULL;
}
static void release_node(node *n)
{
    if (n->opens || n->name[0]) return;
    if (n->kind == WRITABLE) ram_clear(n);
    memset(n, 0, sizeof(*n));
    ++names_generation;
}
static description *get_fd(int fd)
{
    if (fd < FD_BASE || fd >= FD_BASE + FD_COUNT || !descriptors[fd - FD_BASE]) {
        errno = EBADF; return NULL;
    }
    return descriptors[fd - FD_BASE];
}
static int new_fd(description *d)
{
    for (unsigned i = 0; i < FD_COUNT; ++i)
        if (!descriptors[i]) { descriptors[i] = d; ++d->refs; return FD_BASE + i; }
    return fail(EMFILE);
}
static int mount_archive(const char *name, const char *path,int slot)
{
    if (!path) return 0;
    int fd = __real_open(path, O_RDONLY);
    if (fd < 0) return -1;
    off_t size = __real_lseek(fd, 0, SEEK_END);
    unsigned char header[4];
    if (size < 12 || size > INT32_MAX || __real_lseek(fd, 0, SEEK_SET) < 0 ||
        __real_read(fd, header, 4) != 4 || memcmp(header, "PACK", 4)) {
        __real_close(fd); return fail(EINVAL);
    }
    node *n = create(name, ARCHIVE);
    if (!n) { __real_close(fd); return -1; }
    n->backing = fd;
    n->slot = slot;
    n->size = (size_t)size;
    return 0;
}
int hlp_vfs_init(const char *game_archive, const char *extras_archive)
{
    /* Run Pocket defaults before the configuration restored from NV storage.
     * Temporarily disable music after restoring config so older saves cannot
     * re-enable its streaming/decoding cost. Keep effects and speech enabled.
     * Steam's valve.rc starts desktop controller scripts and skips default.cfg. */
    /* All 31 hardware voices (16 on kernels without cached samples, see
     * hlp_hw_voice_limit): what they cannot take is mixed by the CPU, and that
     * grows with the frame time, so most in a slow fight. Applied after
     * config.cfg so an archived 8 or 16 from older builds does not win;
     * +s_pocket_voices in halflife.ini ARGS (stuffcmds) still overrides it.
     * con_notifytime 0 keeps engine log lines off the game picture.
     * sv_allow_autoaim only permits auto-aim (an archived 0 would win); the
     * menu's auto-aim option, sv_aim, turns it on and off. */
    static const char startup[] = "exec default.cfg\nexec pocket.cfg\nexec config.cfg\nMP3Volume 0\ns_pocket_voices 31\ncon_notifytime 0\nsv_allow_autoaim 1\nstuffcmds\n";
    static const char defaults[] =
        /* One physics step per rendered frame, as long as the frame. A fixed
         * 40 ms step ran zero, one or two times per frame: the camera (taken
         * from the local server) and everything that moves stood still in
         * some frames and jumped in others, worst just under 40 ms. */
        "fps_max 30\nsv_fps 0\nsensitivity 3\nvolume 0.7\nhud_fastswitch 1\n"
        "crosshair 1\ncl_himodels 0\nr_decals 128\nscr_drawversion 0\n+mlook\n";
    static const char gameinfo[] =
        "title \"Half-Life\"\nstartmap c0a0\ntrainmap t0a0\n"
        "gamedll dlls/hl.so\ngamedll_linux dlls/hl.so\n"
        "gamemode singleplayer_only\ninternal_vgui_support 1\n"
        "render_picbutton_text 1\nmax_edicts 900\nmax_particles 1024\n"
        "quicksave_aged_count 0\nautosave_aged_count 1\n";
    hlp_vfs_shutdown();
    create("/", DIRECTORY);
    create("/valve", DIRECTORY);
    node *info = create("/valve/gameinfo.txt", CONSTANT);
    if (!info) return -1;
    info->data = (unsigned char *)gameinfo;
    info->size = sizeof(gameinfo) - 1;
    node *rc = create("/valve/valve.rc", CONSTANT);
    node *cfg = create("/valve/pocket.cfg", CONSTANT);
    if (!rc || !cfg) { hlp_vfs_shutdown(); return -1; }
    rc->data = (unsigned char *)startup; rc->size = sizeof(startup) - 1;
    cfg->data = (unsigned char *)defaults; cfg->size = sizeof(defaults) - 1;
    if (mount_archive("/valve/pak0.pak", game_archive,4) < 0 ||
        mount_archive("/extras.pak", extras_archive,5) < 0) {
        int error = errno; hlp_vfs_shutdown(); errno = error; return -1;
    }
    return 0;
}
static void job_drop(void);
void hlp_vfs_shutdown(void)
{
    job_drop();
    prefetch_clear();
    for (unsigned i = 0; i < ARCHIVE_PAGE_COUNT; ++i) archive_pages[i].file = NULL;
    archive_age = archive_reads = 0;
    archive_read_bytes = 0;
    for (unsigned i = 0; i < FD_COUNT; ++i) {
        description *d = descriptors[i];
        if (d && !--d->refs) free(d);
        descriptors[i] = NULL;
    }
    for (unsigned i = 0; i < NODE_COUNT; ++i) {
        if (nodes[i].kind == WRITABLE) ram_clear(&nodes[i]);
        if (nodes[i].kind == ARCHIVE) __real_close(nodes[i].backing);
    }
    memset(nodes, 0, sizeof(nodes));
    ++names_generation;
    allocated = 0;
    generation = 0; active_bank = -1; checkpoint_pending = 0;
    strcpy(current, "/");
}
int __wrap_open(const char *path, int flags, ...)
{
    char name[PATH_CAP];
    if (normalize(path, name) < 0) return -1;
    node *n = lookup(name);
    if (n && (flags & O_EXCL) && (flags & O_CREAT)) return fail(EEXIST);
    if (!n && (flags & O_CREAT)) n = create(name, WRITABLE);
    if (!n) return -1;
    if (n->kind == DIRECTORY) return fail(EISDIR);
    if ((flags & (O_TRUNC | O_APPEND)) || (flags & O_ACCMODE) != O_RDONLY)
        if (n->kind != WRITABLE) return fail(EROFS);
    description *d = calloc(1, sizeof(*d));
    if (!d) return -1;
    d->file = n; d->flags = flags;
    int fd = new_fd(d);
    if (fd < 0) { free(d); return -1; }
    ++n->opens;
    if ((flags & O_TRUNC) && (flags & O_ACCMODE) != O_RDONLY) { ram_clear(n); n->write_failed = 0; }
    if (flags & O_APPEND) d->position = n->size;
    return fd;
}
int __wrap_close(int fd)
{
    if (fd < FD_BASE) return __real_close(fd);
    description *d = get_fd(fd);
    if (!d) return -1;
    descriptors[fd - FD_BASE] = NULL;
    if (!--d->refs) {
        if (persist_node(d->file) && (d->flags & O_ACCMODE) != O_RDONLY) checkpoint_pending = 1, ++checkpoint_changes;
        if (!--d->file->opens) store_settle(d->file);
        release_node(d->file); free(d);
    }
    return 0;
}
int __wrap_dup(int fd)
{
    if (fd < FD_BASE) return __real_dup(fd);
    description *d = get_fd(fd);
    return d ? new_fd(d) : -1;
}
ssize_t __wrap_read(int fd, void *buffer, size_t count)
{
    if (fd < FD_BASE) return __real_read(fd, buffer, count);
    description *d = get_fd(fd);
    if (!d) return -1;
    if ((d->flags & O_ACCMODE) == O_WRONLY) return fail(EBADF);
    node *n = d->file;
    if ((uint64_t)d->position >= n->size) return 0;
    if (count > n->size - (size_t)d->position) count = n->size - (size_t)d->position;
    if (n->kind == ARCHIVE) {
        ssize_t read_bytes = archive_read(n, d->position, buffer, count);
        if (read_bytes > 0) d->position += read_bytes;
        return read_bytes;
    }
    if (count && n->kind == WRITABLE) {
        if (store_materialize(n, (size_t)d->position + count) < 0) return -1;
        ram_transfer(n, d->position, buffer, count, 0);
    }
    else if (count) memcpy(buffer, n->data + d->position, count);
    d->position += count;
    return (ssize_t)count;
}
ssize_t __wrap_write(int fd, const void *buffer, size_t count)
{
    if (fd < FD_BASE) return __real_write(fd, buffer, count);
    description *d = get_fd(fd);
    if (!d) return -1;
    if ((d->flags & O_ACCMODE) == O_RDONLY) return fail(EBADF);
    if (!count) return 0;
    node *n = d->file;
    if (d->flags & O_APPEND) d->position = n->size;
    if (d->position > WRITE_LIMIT || count > WRITE_LIMIT - (size_t)d->position) {
        return fail_write(n, ENOSPC, count);
    }
    /* Writable RAM is no longer capped as a whole: closed files are packed
     * and persistent ones leave RAM at the next checkpoint. Only a real
     * allocation failure (or the per-file limit above) fails a write. */
    if (store_make_dirty(n) < 0) return fail_write(n, errno, count);
    size_t end = (size_t)d->position + count;
    if (end > n->capacity) {
        size_t capacity = ((end + RAM_PAGE_BYTES - 1) / RAM_PAGE_BYTES) * RAM_PAGE_BYTES;
        if (grow_pages(n, capacity) < 0) return fail_write(n, ENOMEM, capacity);
    }
    if (count) {
        if ((size_t)d->position > n->size) ram_transfer(n, n->size, NULL, (size_t)d->position - n->size, 1);
        ram_transfer(n, d->position, (void *)buffer, count, 1);
        d->position = end;
        if (end > n->size) n->size = end;
        n->raw_len = n->size;
    }
    return (ssize_t)count;
}
off_t __wrap_lseek(int fd, off_t offset, int whence)
{
    if (fd < FD_BASE) return __real_lseek(fd, offset, whence);
    description *d = get_fd(fd);
    if (!d) return -1;
    off_t base;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = d->position;
    else if (whence == SEEK_END) base = (off_t)d->file->size;
    else return fail(EINVAL);
    if (offset < -base || offset > INT32_MAX - base) return fail(EINVAL);
    return d->position = base + offset;
}
static int node_stat(node *n, struct stat *out)
{
    memset(out, 0, sizeof(*out));
    out->st_mode = n->kind == DIRECTORY ? S_IFDIR | 0755 : S_IFREG | (n->kind == WRITABLE ? 0644 : 0444);
    out->st_size = n->size; out->st_nlink = 1; out->st_mtime = 1;
    out->st_ino = (ino_t)(n - nodes + 1);
    return 0;
}
int __wrap_stat(const char *path, struct stat *out)
{
    char name[PATH_CAP];
    if (normalize(path, name) < 0) return -1;
    node *n = lookup(name);
    return n ? node_stat(n, out) : -1;
}
int __wrap_fstat(int fd, struct stat *out)
{
    if (fd < FD_BASE) return __real_fstat(fd, out);
    description *d = get_fd(fd);
    return d ? node_stat(d->file, out) : -1;
}
int __wrap_fsync(int fd)
{ return fd < FD_BASE ? __real_fsync(fd) : get_fd(fd) ? 0 : -1; }
int __wrap_mkdir(const char *path, mode_t mode)
{
    (void)mode;
    char name[PATH_CAP];
    if (normalize(path, name) < 0) return -1;
    if (lookup(name)) return fail(EEXIST);
    return create(name, DIRECTORY) ? 0 : -1;
}
int __wrap_unlink(const char *path)
{
    char name[PATH_CAP];
    if (normalize(path, name) < 0) return -1;
    node *n = lookup(name);
    if (!n) return -1;
    if (n->kind != WRITABLE) return fail(EROFS);
    if (persist_node(n)) checkpoint_pending = 1, ++checkpoint_changes;
    n->name[0] = 0; ++names_generation; release_node(n);
    return 0;
}
int __wrap_remove(const char *path) { return __wrap_unlink(path); }
int __wrap_rename(const char *from, const char *to)
{
    char old[PATH_CAP], name[PATH_CAP];
    if (normalize(from, old) < 0 || normalize(to, name) < 0) return -1;
    node *n = lookup(old), *dest = lookup(name);
    if (!n) return fail(ENOENT);
    if (n->kind != WRITABLE || (dest && dest->kind != WRITABLE)) return fail(EROFS);
    if (!has_parent(name)) return fail(ENOENT);
    if (n == dest) return 0;
    if (persist_node(n) || (dest && persist_node(dest))) checkpoint_pending = 1, ++checkpoint_changes;
    if (dest) { dest->name[0] = 0; ++names_generation; release_node(dest); }
    strcpy(n->name, name);
    ++names_generation;
    if (persist_node(n)) checkpoint_pending = 1, ++checkpoint_changes;
    return 0;
}
int __wrap_chdir(const char *path)
{
    char name[PATH_CAP];
    if (normalize(path, name) < 0) return -1;
    node *n = lookup(name);
    if (!n) return -1;
    if (n->kind != DIRECTORY) return fail(ENOTDIR);
    strcpy(current, name);
    return 0;
}
char *__wrap_getcwd(char *out, size_t size)
{
    size_t required = strlen(current) + 1;
    if (!out) {
        if (size && size < required) { errno = ERANGE; return NULL; }
        out = malloc(size ? size : required);
        if (!out) return NULL;
    } else if (size < required) { errno = ERANGE; return NULL; }
    strcpy(out, current);
    return out;
}
/* The live walk: next directory entry of `path` at or after node *next. */
static node *listing_next(const char *path, unsigned *next)
{
    size_t prefix = strlen(path);
    while (*next < NODE_COUNT) {
        node *n = &nodes[(*next)++];
        if (!n->kind || strncmp(n->name, path, prefix)) continue;
        const char *name = n->name + prefix;
        if (prefix > 1) { if (*name != '/') continue; ++name; }
        if (!*name || strchr(name, '/')) continue;
        return n;
    }
    return NULL;
}
static int listing_lookup(const char *path)
{
    int slot = -1;
    for (int i = 0; i < LISTING_CACHE; ++i)
        if (listings[i].generation == names_generation && !strcmp(listings[i].path, path)) slot = i;
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < LISTING_CACHE; ++i)
            if (listings[i].stamp < listings[slot].stamp) slot = i;
        listings[slot].count = 0;
        unsigned next = 0;
        for (node *n; (n = listing_next(path, &next)); ) {
            if (listings[slot].count == listings[slot].capacity) {
                unsigned capacity = listings[slot].capacity ? listings[slot].capacity * 2 : 32;
                listing_entry *entries = realloc(listings[slot].entries, capacity * sizeof(*entries));
                if (!entries) { listings[slot].generation = 0; return -1; }
                listings[slot].entries = entries; listings[slot].capacity = capacity;
            }
            listings[slot].entries[listings[slot].count].index = (unsigned short)(n - nodes);
            listings[slot].entries[listings[slot].count++].type = n->kind == DIRECTORY ? DT_DIR : DT_REG;
        }
        strcpy(listings[slot].path, path);
        listings[slot].generation = names_generation;
    }
    listings[slot].stamp = ++listing_clock;
    return slot;
}
DIR *__wrap_opendir(const char *path)
{
    char name[PATH_CAP];
    if (normalize(path, name) < 0) return NULL;
    node *n = lookup(name);
    if (!n) return NULL;
    if (n->kind != DIRECTORY) { errno = ENOTDIR; return NULL; }
    directory *dir = calloc(1, sizeof(*dir));
    if (dir) {
        strcpy(dir->path, name);
        int slot = listing_lookup(name);
        dir->cached = slot + 1;   /* 0: live walk */
        dir->names_generation = names_generation;
    }
    return (DIR *)dir;
}
static struct dirent *listing_entry_of(directory *dir, node *n)
{
    size_t prefix = strlen(dir->path);
    const char *name = n->name + prefix + (prefix > 1);
    memset(&dir->entry, 0, sizeof(dir->entry));
    strcpy(dir->entry.d_name, name);
    dir->entry.d_ino = (ino_t)(n - nodes + 1);
    dir->entry.d_type = n->kind == DIRECTORY ? DT_DIR : DT_REG;
    return &dir->entry;
}
struct dirent *__wrap_readdir(DIR *stream)
{
    directory *dir = (directory *)stream;
    if (dir->cached) {
        int slot = dir->cached - 1;
        if (dir->names_generation == names_generation && listings[slot].generation == names_generation &&
            !strcmp(listings[slot].path, dir->path)) {
            if (dir->cursor >= listings[slot].count) { dir->next = NODE_COUNT; return NULL; }
            unsigned index = listings[slot].entries[dir->cursor++].index;
            dir->next = index + 1;
            return listing_entry_of(dir, &nodes[index]);
        }
        dir->cached = 0;   /* names changed mid-walk: continue live from dir->next */
    }
    node *n = listing_next(dir->path, &dir->next);
    return n ? listing_entry_of(dir, n) : NULL;
}
int __wrap_closedir(DIR *stream) { free(stream); return 0; }
static ssize_t cookie_read(void *cookie, char *p, size_t n)
{ return __wrap_read((int)(intptr_t)cookie, p, n); }
static ssize_t cookie_write(void *cookie, const char *p, size_t n)
{ return __wrap_write((int)(intptr_t)cookie, p, n); }
static int cookie_seek(void *cookie, off_t *offset, int whence)
{
    off_t result = __wrap_lseek((int)(intptr_t)cookie, *offset, whence);
    if (result < 0) return -1;
    *offset = result; return 0;
}
static int cookie_close(void *cookie) { return __wrap_close((int)(intptr_t)cookie); }
FILE *__wrap_fopen(const char *path, const char *mode)
{
    int flags;
    if (mode[0] == 'r') flags = O_RDONLY;
    else if (mode[0] == 'w') flags = O_WRONLY | O_CREAT | O_TRUNC;
    else if (mode[0] == 'a') flags = O_WRONLY | O_CREAT | O_APPEND;
    else { errno = EINVAL; return NULL; }
    if (strchr(mode, '+')) flags = (flags & ~O_ACCMODE) | O_RDWR;
    if (strchr(mode, 'x')) flags |= O_EXCL;
    int fd = __wrap_open(path, flags, 0644);
    if (fd < 0) return NULL;
    cookie_io_functions_t io = {cookie_read, cookie_write, cookie_seek, cookie_close};
    FILE *stream = fopencookie((void *)(intptr_t)fd, mode, io);
    if (!stream) __wrap_close(fd);
    return stream;
}

#include "store.inc"
