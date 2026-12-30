/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Writable files at rest, and the persistent checkpoint banks.
 *
 * Raw 16 KiB pages exist only while a writable file is open or modified.
 * When the last descriptor closes, a scratch/transition file (.HL1-.HL3,
 * temporary files) is packed into raw-deflate chunks in RAM, and a persistent
 * file (.cfg, .sav, .bmp) stays raw only until the next checkpoint has written
 * it to the active NV bank; from then on the bank is its only copy. Opening a
 * packed file inflates it lazily, as reads advance, and closing drops the
 * pages again. RAM therefore holds open files, packed scratch files and
 * persistent files written since the last checkpoint, not every save.
 *
 * Bank format (what every core reads): a 24-byte header, then one zlib stream
 * of the record count and (name[256], size, data) records. The header is
 * written last and CRC-protects the stream, so an interrupted bank leaves the
 * previous generation readable. New banks write each record as a stored
 * 260-byte header block followed by byte-aligned raw-deflate data blocks, and
 * append an index after the stream (outside its CRC, with its own) giving each
 * record's position. Restore then creates files that point into the bank
 * without inflating anything. A bank without a matching index (written by an
 * earlier core, or by a commit that could not write one) is decoded in full,
 * as before, and checkpointed again so its files leave RAM. */
#define SLOT_SIZE 0x40000u
#define BANK_SIZE (5u * SLOT_SIZE)
#define HEADER_SIZE 24u
/* The last 512 bytes of the second bank (the end of slot 19) hold the last
 * fatal error record. New checkpoints stop short of it; banks written by
 * earlier cores may use the whole bank and remain readable. */
#define FATAL_RECORD_SIZE 512u
#define BANK_DATA_LIMIT (BANK_SIZE - FATAL_RECORD_SIZE)
#define SNAPSHOT_LIMIT (WRITE_LIMIT + NODE_COUNT * (PATH_CAP + 4u) + 4u)
#define STAGE_BYTES 32768u
#define READ_BYTES 16384u
#define STREAM_PREFIX 11u
#define STREAM_SUFFIX 6u
#define RECORD_HEADER 265u
#define INDEX_HEADER 28u
/* One chunk, including its header, fits a 16 KiB allocation. */
#define BLOB_CHUNK_BYTES (16384u - 16u)
#include "crc_combine.h"
int __wrap_unlink(const char *path);

struct blob_chunk { struct blob_chunk *next; unsigned size, capacity; unsigned char data[]; };
struct inflater {
    tinfl_decompressor state;
    const blob_chunk *chunk; unsigned chunk_pos;   /* RAM source */
    unsigned bank_pos;                             /* NV source */
    unsigned left, in_pos, in_len, dict_pos;
    uint32_t adler;
    unsigned char in[READ_BYTES];
    unsigned char dict[TINFL_LZ_DICT_SIZE];
};
static char bank_path_storage[10][PATH_CAP];
static const char *bank_paths[10];
static int store_busy, clean_pages_present;
/* Set by a restore that decoded a bank written by an earlier core: only the
 * checkpoint that migrates it may re-pack records at the dense level. */
static int migration_pending;
static uint64_t checkpoint_compressed_bytes, checkpoint_reused_bytes;
static size_t blob_bytes;
/* Counts changes of file contents, so that a checkpoint written over several
 * frames notices one at its next step. */
static unsigned store_edits;

static uint32_t get32(const unsigned char *p)
{ return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32(unsigned char *p, uint32_t n)
{ for (unsigned i = 0; i < 4; ++i) p[i] = (unsigned char)(n >> (8 * i)); }
static int persist_node(const node *n)
{
    if (n->kind != WRITABLE || !n->name[0]) return 0;
    const char *ext = strrchr(n->name, '.');
    return ext && (!strcmp(ext, ".cfg") || !strcmp(ext, ".sav") || !strcmp(ext, ".bmp"));
}
/* Bank files are named by the caller; keep a copy, since packed files are
 * read from the active bank long after restore/commit returned. */
static void set_bank_paths(const char *const paths[10])
{
    for (unsigned i = 0; i < 10; ++i) {
        if (paths[i] != bank_path_storage[i]) snprintf(bank_path_storage[i], PATH_CAP, "%s", paths[i]);
        bank_paths[i] = bank_path_storage[i];
    }
}
static int bank_io(const char *const paths[10], int bank, unsigned offset, void *data, size_t size, int writing)
{
    prefetch_release_staging();
    unsigned char *p = data;
    size_t transferred = 0;
    int result = 0;
    if (offset > BANK_SIZE || size > BANK_SIZE - offset) return fail(EFBIG);
    if (io_observer) io_observer(1, writing, 0);
    while (size) {
        unsigned slot = offset / SLOT_SIZE, within = offset % SLOT_SIZE;
        size_t count = SLOT_SIZE - within;
        if (count > size) count = size;
        int fd = __real_open(paths[bank * 5 + slot], writing ? O_RDWR | O_CREAT : O_RDONLY, 0600);
        if (fd < 0) { result = -1; break; }
        int okay = __real_lseek(fd, within, SEEK_SET) >= 0;
        size_t done = 0;
        while (okay && done < count) {
            ssize_t n = writing ? __real_write(fd, p + done, count - done) : __real_read(fd, p + done, count - done);
            if (n <= 0) { okay = 0; break; }
            done += (size_t)n;
            transferred += (size_t)n;
        }
        if (__real_close(fd) < 0) okay = 0;
        if (!okay) { result = fail(EIO); break; }
        offset += count; p += count; size -= count;
    }
    if (io_observer) io_observer(0, writing, transferred);
    return result;
}
int hlp_vfs_checkpoint_pending(void) { return checkpoint_pending; }
unsigned hlp_vfs_checkpoint_changes(void) { return checkpoint_changes; }
void hlp_vfs_checkpoint_counters(uint64_t *compressed, uint64_t *reused, size_t *retained)
{ *compressed = checkpoint_compressed_bytes; *reused = checkpoint_reused_bytes; *retained = blob_bytes; }

/* ------------------------------------------------------------ packed data */
static void free_chunks(blob_chunk *c)
{
    while (c) {
        blob_chunk *next = c->next;
        allocated -= sizeof(*c) + c->capacity;
        checkpoint_free(c);
        c = next;
    }
}
static void free_blob(node *n)
{
    if (!n->blob) return;
    blob_bytes -= n->blob_size;
    free_chunks(n->blob);
    n->blob = NULL; n->blob_size = 0;
}
static void drop_inflater(node *n)
{
    if (!n->inf) return;
    allocated -= sizeof(*n->inf);
    checkpoint_free(n->inf);
    n->inf = NULL;
}
static void store_release(node *n)
{
    if (persist_node(n)) ++store_edits;
    drop_inflater(n);
    free_blob(n);
    n->banked = 0;
}
typedef struct { blob_chunk *first, *last; unsigned size; } blob_builder;
static mz_bool blob_output(const void *data, int length, void *context)
{
    blob_builder *b = context;
    const unsigned char *p = data;
    while (length > 0) {
        blob_chunk *c = b->last;
        if (!c || c->size == c->capacity) {
            c = checkpoint_alloc(sizeof(*c) + BLOB_CHUNK_BYTES);
            if (!c) return MZ_FALSE;
            c->next = NULL; c->size = 0; c->capacity = BLOB_CHUNK_BYTES;
            allocated += sizeof(*c) + BLOB_CHUNK_BYTES;
            if (b->last) b->last->next = c; else b->first = c;
            b->last = c;
        }
        unsigned part = c->capacity - c->size;
        if (part > (unsigned)length) part = (unsigned)length;
        memcpy(c->data + c->size, p, part);
        c->size += part; b->size += part; p += part; length -= (int)part;
    }
    return MZ_TRUE;
}
/* Return the unused tail of the last chunk: small transition files would
 * otherwise each keep most of a 16 KiB allocation. */
static void blob_trim(blob_builder *b)
{
    blob_chunk *last = b->last;
    if (!last || last->capacity - last->size < 1024) return;
    blob_chunk *exact = checkpoint_alloc(sizeof(*exact) + last->size);
    if (!exact) return;
    exact->next = NULL; exact->size = exact->capacity = last->size;
    memcpy(exact->data, last->data, last->size);
    allocated += sizeof(*exact) + exact->capacity;
    blob_chunk **link = &b->first;
    while (*link != last) link = &(*link)->next;
    *link = exact; b->last = exact;
    allocated -= sizeof(*last) + last->capacity;
    checkpoint_free(last);
}
static unsigned deflate_flags(int level)
{
    return tdefl_create_comp_flags_from_zip_params(level, -MZ_DEFAULT_WINDOW_BITS, MZ_DEFAULT_STRATEGY) | TDEFL_COMPUTE_ADLER32;
}
/* Raw deflate of the file's raw pages, ending byte-aligned (full flush). */
static int deflate_pages(tdefl_compressor *c, const node *n, tdefl_put_buf_func_ptr out, void *context,
                         int level, uint32_t *adler)
{
    if (tdefl_init(c, out, context, deflate_flags(level)) != TDEFL_STATUS_OKAY) return -1;
    size_t left = n->size;
    for (ram_page *p = n->pages; left; p = p->next) {
        size_t amount = left < RAM_PAGE_BYTES ? left : RAM_PAGE_BYTES;
        if (tdefl_compress_buffer(c, p->data, amount, TDEFL_NO_FLUSH) != TDEFL_STATUS_OKAY) return -1;
        left -= amount;
    }
    if (tdefl_compress_buffer(c, NULL, 0, TDEFL_FULL_FLUSH) != TDEFL_STATUS_OKAY) return -1;
    *adler = tdefl_get_adler32(c);
    return 0;
}
/* Pack a dirty file into RAM chunks: closed scratch files at close, and
 * persistent files at a checkpoint (so the bank is sized before it is
 * touched). Failure (no memory for the compressor or its output) only
 * leaves the file raw, exactly as earlier cores kept every file. */
static void packer_stop(const node *n);
static int pack_late;
static void pack_done(node *n, blob_builder *b, uint32_t adler)
{
    blob_trim(b);
    free_blob(n);
    n->blob = b->first; n->blob_size = b->size; n->blob_adler = adler; n->pack_level = 1;
    blob_bytes += b->size;
    n->dirty = 0; n->banked = 0;
    if (!n->opens) drop_pages(n);
    else clean_pages_present = 1;
    checkpoint_compressed_bytes += n->size;
}
static int pack_node(node *n)
{
    packer_stop(n);
    if (!n->size) { if (!n->opens) drop_pages(n); n->dirty = 0; return 0; }
    tdefl_compressor *c = checkpoint_alloc(sizeof(*c));
    if (!c) return -1;
    blob_builder b = {0};
    uint32_t adler = 1;
    ++store_busy;
    int ok = deflate_pages(c, n, blob_output, &b, 1, &adler) == 0;
    --store_busy;
    checkpoint_free(c);
    if (!ok) { free_chunks(b.first); return -1; }
    pack_done(n, &b, adler);
    return 0;
}

/* ------------------------------------------------------- packing over time
 * An autosave writes about 1 MB, close to a second of compression. While
 * hlp_vfs_pack_late(1) is in effect, closed scratch files stay raw like
 * persistent ones, and hlp_vfs_pack_tick compresses closed raw files in small
 * slices, persistent ones first. The result is the one pack_node would leave.
 * Any change to the file, a checkpoint or memory pressure abandons the slice
 * work only: the raw pages remain the authoritative copy until the end. */
#define LATE_RAW_LIMIT (1536u * 1024)
#define PACK_SLICE 4096u
static unsigned pack_chunk = PACK_SLICE;
void hlp_vfs_pack_chunk(unsigned bytes) { pack_chunk = bytes ? bytes : PACK_SLICE; }
static struct { node *n; tdefl_compressor *c; ram_page *page; size_t left; unsigned within; blob_builder b; } packer;
static void packer_stop(const node *n)
{
    if (!packer.n || (n && packer.n != n)) return;
    free_chunks(packer.b.first);
    checkpoint_free(packer.c);
    memset(&packer, 0, sizeof packer);
}
void hlp_vfs_pack_late(int on) { pack_late = on; }
static int packs_late(const node *n)
{ return n->kind == WRITABLE && n->name[0] && n->dirty && n->size && !n->opens && !n->write_failed; }
static int packer_start(void)
{
    node *next = NULL;
    for (unsigned i = 0; i < NODE_COUNT && (!next || !persist_node(next)); ++i)
        if (packs_late(&nodes[i]) && (!next || persist_node(&nodes[i]))) next = &nodes[i];
    if (!next) return 0;
    ++store_busy;
    packer.c = checkpoint_alloc(sizeof(*packer.c));
    --store_busy;
    if (!packer.c) return 0;
    packer.n = next; packer.page = next->pages; packer.left = next->size;
    if (tdefl_init(packer.c, blob_output, &packer.b, deflate_flags(1)) != TDEFL_STATUS_OKAY) { packer_stop(NULL); return 0; }
    return 1;
}
/* 1: more to do. 0: nothing left to pack, or no memory to do it in slices. */
int hlp_vfs_pack_tick(int (*expired)(void))
{
    if (store_busy) return 1;
    do {
        if (!packer.n && !packer_start()) return 0;
        size_t amount = RAM_PAGE_BYTES - packer.within;
        if (amount > pack_chunk) amount = pack_chunk;
        if (amount > packer.left) amount = packer.left;
        ++store_busy;
        int ok = !amount || tdefl_compress_buffer(packer.c, packer.page->data + packer.within, amount, TDEFL_NO_FLUSH) == TDEFL_STATUS_OKAY;
        packer.left -= amount; packer.within += (unsigned)amount;
        if (packer.within == RAM_PAGE_BYTES) { packer.page = packer.page->next; packer.within = 0; }
        int last = !packer.left;
        if (ok && last) ok = tdefl_compress_buffer(packer.c, NULL, 0, TDEFL_FULL_FLUSH) == TDEFL_STATUS_OKAY;
        --store_busy;
        if (!ok) { packer_stop(NULL); return 0; }
        if (last) {
            node *n = packer.n;
            blob_builder b = packer.b;
            uint32_t adler = tdefl_get_adler32(packer.c);
            memset(&packer.b, 0, sizeof packer.b);
            packer_stop(NULL);
            ++store_busy; pack_done(n, &b, adler); --store_busy;
        }
    } while (!expired());
    return 1;
}
/* Everything closed is packed now, as without hlp_vfs_pack_late. */
void hlp_vfs_pack_finish(void)
{
    for (unsigned i = 0; i < NODE_COUNT; ++i)
        if (packs_late(&nodes[i]) && !persist_node(&nodes[i])) (void)pack_node(&nodes[i]);
}

/* --------------------------------------------------------------- inflation */
static int inflater_init(inflater *f, const node *n)
{
    memset(f, 0, offsetof(inflater, in));
    tinfl_init(&f->state);
    f->adler = 1;
    if (n->blob) { f->chunk = n->blob; f->left = n->blob_size; return 0; }
    if (!n->banked || active_bank < 0) return fail(EIO);
    /* The stored record header names the file as it was when banked (it may
     * since have been renamed or unlinked): a mismatch means the index does
     * not describe this bank, so refuse rather than return other data. */
    unsigned char header[RECORD_HEADER];
    if (n->bank_off < RECORD_HEADER) return fail(EIO);
    if (bank_io(bank_paths, active_bank, n->bank_off - RECORD_HEADER, header, sizeof header, 0) < 0) return -1;
    if (header[0] != 0 || header[1] != 4 || header[2] != 1 || header[3] != 0xfb || header[4] != 0xfe ||
        memchr(header + 5, 0, PATH_CAP) == NULL ||
        mz_crc32(0, header + 5, strlen((const char *)header + 5)) != n->bank_name_crc ||
        get32(header + 5 + PATH_CAP) != n->size) return fail(EIO);
    f->bank_pos = n->bank_off; f->left = n->bank_size;
    return 0;
}
static int inflater_refill(inflater *f)
{
    unsigned want = f->left < READ_BYTES ? f->left : READ_BYTES;
    if (f->chunk) {
        unsigned done = 0;
        while (done < want) {
            if (f->chunk_pos == f->chunk->size) { f->chunk = f->chunk->next; f->chunk_pos = 0; if (!f->chunk) return fail(EIO); }
            unsigned part = f->chunk->size - f->chunk_pos;
            if (part > want - done) part = want - done;
            memcpy(f->in + done, f->chunk->data + f->chunk_pos, part);
            f->chunk_pos += part; done += part;
        }
    } else {
        if (bank_io(bank_paths, active_bank, f->bank_pos, f->in, want, 0) < 0) return -1;
        f->bank_pos += want;
    }
    f->left -= want; f->in_pos = 0; f->in_len = want;
    return 0;
}
/* Next run of inflated bytes (inside the circular dictionary). */
static int inflater_next(inflater *f, const unsigned char **out, size_t *length)
{
    for (;;) {
        if (f->in_pos == f->in_len && f->left && inflater_refill(f) < 0) return -1;
        size_t in_avail = f->in_len - f->in_pos, out_avail = TINFL_LZ_DICT_SIZE - f->dict_pos;
        tinfl_status status = tinfl_decompress(&f->state, f->in + f->in_pos, &in_avail, f->dict,
            f->dict + f->dict_pos, &out_avail, f->left ? TINFL_FLAG_HAS_MORE_INPUT : 0);
        f->in_pos += (unsigned)in_avail;
        if (out_avail) {
            *out = f->dict + f->dict_pos; *length = out_avail;
            f->dict_pos = (unsigned)((f->dict_pos + out_avail) & (TINFL_LZ_DICT_SIZE - 1));
            return 0;
        }
        if (status < 0 || (!in_avail && !f->left)) return fail(EIO);
    }
}
static int store_materialize(node *n, size_t upto)
{
    if (upto > n->size) upto = n->size;
    if (n->dirty || n->raw_len >= upto) return 0;
    if (!n->inf) {
        drop_pages(n);
        inflater *f = checkpoint_alloc(sizeof(*f));
        if (!f) return fail(ENOMEM);
        allocated += sizeof(*f);
        n->inf = f;
        if (inflater_init(f, n) < 0) { int e = errno; drop_inflater(n); return fail(e); }
    }
    ++store_busy;
    clean_pages_present = 1;
    while (n->raw_len < upto) {
        const unsigned char *p; size_t length;
        if (inflater_next(n->inf, &p, &length) < 0) goto failed;
        if (length > n->size - n->raw_len) length = n->size - n->raw_len;
        if (grow_pages(n, n->raw_len + length) < 0) goto failed;
        ram_transfer(n, n->raw_len, (void *)p, length, 1);
        n->inf->adler = (uint32_t)mz_adler32(n->inf->adler, p, length);
        n->raw_len += length;
    }
    if (n->raw_len == n->size) {
        int good = n->inf->adler == (n->blob ? n->blob_adler : n->bank_adler);
        drop_inflater(n);
        if (!good) { drop_pages(n); --store_busy; return fail(EIO); }
    }
    --store_busy;
    return 0;
failed:;
    int error = errno;
    drop_inflater(n); drop_pages(n);
    --store_busy;
    return fail(error);
}
/* Before modifying a file, its raw pages must hold all of it. */
static int store_make_dirty(node *n)
{
    packer_stop(n);
    if (n->dirty) return 0;
    if (persist_node(n)) ++store_edits;
    if (store_materialize(n, n->size) < 0) return -1;
    free_blob(n);
    n->banked = 0; n->dirty = 1; n->raw_len = n->size;
    return 0;
}
static void store_settle(node *n)
{
    if (n->kind != WRITABLE || !n->name[0]) return;
    drop_inflater(n);
    if (!n->dirty) { drop_pages(n); return; }
    if (!persist_node(n) && !(pack_late && allocated < LATE_RAW_LIMIT)) (void)pack_node(n);
}
/* Pressure reclamation: inflated copies are optional, packed data is not. */
void hlp_vfs_discard_checkpoint_cache(void)
{
    if (store_busy) return;
    packer_stop(NULL);
    if (!clean_pages_present) return;
    for (unsigned i = 0; i < NODE_COUNT; ++i) {
        node *n = &nodes[i];
        if (n->kind == WRITABLE && !n->dirty && (n->pages || n->inf)) { drop_inflater(n); drop_pages(n); }
    }
    clean_pages_present = 0;
}

/* -------------------------------------------------------------- checkpoint */
typedef struct {
    int bank;
    unsigned char *buffer;
    unsigned capacity, used, written, limit;
    uint32_t crc;
    int error;
} bank_writer;
static int writer_flush(bank_writer *w)
{
    if (!w->used) return 0;
    if (bank_io(bank_paths, w->bank, HEADER_SIZE + w->written, w->buffer, w->used, 1) < 0) return -1;
    w->written += w->used; w->used = 0;
    return 0;
}
static unsigned writer_position(const bank_writer *w) { return HEADER_SIZE + w->written + w->used; }
static int writer_append(bank_writer *w, const void *memory, size_t size)
{
    const unsigned char *p = memory;
    if (size > w->limit - (w->written + w->used)) return fail(ENOSPC);
    w->crc = (uint32_t)mz_crc32(w->crc, p, size);
    while (size) {
        unsigned part = w->capacity - w->used;
        if (part > size) part = (unsigned)size;
        memcpy(w->buffer + w->used, p, part);
        w->used += part; p += part; size -= part;
        if (w->used == w->capacity && writer_flush(w) < 0) return -1;
    }
    return 0;
}
static mz_bool writer_output(const void *data, int length, void *context)
{
    bank_writer *w = context;
    if (length < 0 || writer_append(w, data, (size_t)length) < 0) { w->error = length < 0 ? EIO : errno; return MZ_FALSE; }
    return MZ_TRUE;
}
static unsigned index_entry_size(const node *n) { return 18u + (unsigned)strlen(n->name); }
#define DENSE_LEVEL 6
/* Re-encode a packed file at another level without raw pages: inflate from
 * its source straight into the compressor. */
static int recompress_record(tdefl_put_buf_func_ptr out, void *context, int *error, const node *n,
                             tdefl_compressor *c, inflater *f, int level, uint32_t *adler)
{
    if (inflater_init(f, n) < 0) return -1;
    if (tdefl_init(c, out, context, deflate_flags(level)) != TDEFL_STATUS_OKAY) return fail(EIO);
    size_t produced = 0;
    while (produced < n->size) {
        const unsigned char *p; size_t length;
        if (inflater_next(f, &p, &length) < 0) return -1;
        if (length > n->size - produced) length = n->size - produced;
        f->adler = (uint32_t)mz_adler32(f->adler, p, length);
        if (tdefl_compress_buffer(c, p, length, TDEFL_NO_FLUSH) != TDEFL_STATUS_OKAY) return fail(*error ? *error : EIO);
        produced += length;
    }
    if (f->adler != (n->blob ? n->blob_adler : n->bank_adler)) return fail(EIO);
    if (tdefl_compress_buffer(c, NULL, 0, TDEFL_FULL_FLUSH) != TDEFL_STATUS_OKAY) return fail(*error ? *error : EIO);
    *adler = tdefl_get_adler32(c);
    return 0;
}
typedef struct {
    unsigned char *staging, *scratch;
    unsigned staging_size, scratch_size;
    tdefl_compressor *compressor;
    inflater *inflate;
} commit_work;
static int work_tools(commit_work *work, int inflate)
{
    if (!work->compressor && !(work->compressor = checkpoint_alloc(sizeof(*work->compressor)))) return fail(ENOMEM);
    if (inflate && !work->inflate && !(work->inflate = checkpoint_alloc(sizeof(*work->inflate)))) return fail(ENOMEM);
    return 0;
}
static int record_needs_encoding(const node *n, int level)
{ return n->size && (n->dirty || (!n->blob && !n->banked) || level != 1); }
/* Encode one record's data from raw pages (a file that could not be packed):
 * the same bytes in the sizing and the writing pass, since deflate output
 * depends only on input and settings. */
static int encode_record(node *n, int level, commit_work *work, tdefl_put_buf_func_ptr out, void *context,
                         int *error, uint32_t *adler)
{
    *error = 0;
    if (work_tools(work, 0) < 0) return -1;
    if (deflate_pages(work->compressor, n, out, context, level, adler) < 0) return fail(*error ? *error : EIO);
    return 0;
}
/* Re-pack a packed file at the dense level into RAM chunks, from its blob or
 * bank record. The result replaces the old packed copy (same raw bytes). */
static int repack_node(node *n, commit_work *work)
{
    if (work_tools(work, 1) < 0) return -1;
    blob_builder b = {0};
    int error = 0;
    uint32_t adler = 1;
    if (recompress_record(blob_output, &b, &error, n, work->compressor, work->inflate, DENSE_LEVEL, &adler) < 0) {
        error = errno; free_chunks(b.first); return fail(error);
    }
    blob_trim(&b);
    free_blob(n);
    n->blob = b.first; n->blob_size = b.size; n->blob_adler = adler;
    blob_bytes += b.size;
    n->banked = 0; n->pack_level = DENSE_LEVEL;
    checkpoint_compressed_bytes += n->size;
    return 0;
}
static unsigned packed_size(const node *n) { return n->blob ? n->blob_size : n->banked ? n->bank_size : 0; }
typedef struct { size_t bytes; int error; } byte_counter;
static mz_bool count_output(const void *data, int length, void *context)
{
    (void)data;
    byte_counter *counter = context;
    if (length < 0) { counter->error = EIO; return MZ_FALSE; }
    counter->bytes += (size_t)length;
    return MZ_TRUE;
}
/* Exact stream size before either bank is touched: a commit that cannot fit
 * (or cannot get memory) leaves both previous generations intact. */
static int stream_size(commit_work *work, size_t *total)
{
    *total = STREAM_PREFIX + STREAM_SUFFIX;
    for (unsigned i = 0; i < NODE_COUNT; ++i) {
        node *n = &nodes[i];
        if (!persist_node(n)) continue;
        *total += RECORD_HEADER;
        if (!record_needs_encoding(n, 1)) { *total += packed_size(n); continue; }
        byte_counter counter = {0};
        uint32_t adler;
        if (encode_record(n, 1, work, count_output, &counter, &counter.error, &adler) < 0) return -1;
        *total += counter.bytes;
    }
    return 0;
}
/* The bank does not fit: re-pack the largest fast-packed records at the
 * dense level, one at a time, until it does. Each record is re-encoded at
 * most once in its life (its level is kept in the index), and only as many
 * as needed. Gives up at once, without encoding, when even an optimistic
 * 20% saving on every fast record could not fit. */
static int fit_dense(commit_work *work, size_t *total, size_t room)
{
    size_t best = *total;
    for (unsigned i = 0; i < NODE_COUNT; ++i)
        if (persist_node(&nodes[i]) && nodes[i].size && !nodes[i].dirty && nodes[i].pack_level < DENSE_LEVEL)
            best -= packed_size(&nodes[i]) / 5;
    if (best > room) return fail(ENOSPC);
    while (*total > room) {
        node *largest = NULL;
        for (unsigned i = 0; i < NODE_COUNT; ++i) {
            node *n = &nodes[i];
            if (persist_node(n) && n->size && !n->dirty && n->pack_level < DENSE_LEVEL &&
                (!largest || packed_size(n) > packed_size(largest))) largest = n;
        }
        if (!largest) return fail(ENOSPC);
        size_t before = packed_size(largest);
        if (repack_node(largest, work) < 0) return -1;
        *total -= before - packed_size(largest);
    }
    return 0;
}
static uint32_t adler_combine(uint32_t first, uint32_t second, size_t length)
{
    const uint32_t base = 65521;
    uint32_t remainder = (uint32_t)(length % base);
    uint32_t low = (first & 65535) + (second & 65535) + base - 1;
    uint32_t high = (remainder * (first & 65535)) % base + (first >> 16) + (second >> 16) + base - remainder;
    return ((high % base) << 16) | (low % base);
}
/* A checkpoint is written in steps of at most STEP_BYTES. Until the header of
 * the new bank is written, as the last step, the other bank is the valid one:
 * an unfinished bank is never seen by a restore. hlp_vfs_commit runs all steps
 * at once; hlp_vfs_commit_tick some per frame, which holds as long as no file
 * changes in between (job_valid). */
#define STEP_BYTES 8192u
static struct {
    int on, bank, target, stage, data;
    unsigned changes, edits, count, index_size, node, before, done, waited;
    const blob_chunk *chunk;
    uint32_t raw_size, adler, data_adler;
    commit_work work;
    bank_writer w;
    unsigned char scratch[1024];
} job;
static void work_free(void)
{
    commit_work *work = &job.work;
    if (work->inflate) checkpoint_free(work->inflate);
    if (work->compressor) checkpoint_free(work->compressor);
    if (work->scratch && work->scratch != job.scratch + sizeof job.scratch / 2) checkpoint_free(work->scratch);
    if (work->staging && work->staging != job.scratch) checkpoint_free(work->staging);
    memset(work, 0, sizeof *work);
}
static void job_drop(void) { int error = errno; work_free(); job.on = 0; errno = error; }
static int job_valid(void)
{ return job.on && job.changes == checkpoint_changes && job.edits == store_edits && job.bank == active_bank; }
/* Everything up to the first write: -1 leaves both banks untouched. */
static int job_begin(int slices)
{
    job_drop();
    for (unsigned i = 0; i < NODE_COUNT; ++i) {
        /* Xash's save code does not check every write. Never publish a
         * checkpoint containing a file, or transition input, cut short by OOM. */
        if (nodes[i].name[0] && nodes[i].write_failed) return fail(nodes[i].write_failed);
    }
    packer_stop(NULL);
    ++store_busy;
    commit_work *work = &job.work;
    /* Partial inflations and files the new bank will not contain (renamed
     * to a scratch name, or unlinked while open) must not depend on the bank
     * this commit may later overwrite. */
    for (unsigned i = 0; i < NODE_COUNT; ++i) {
        node *n = &nodes[i];
        if (n->kind != WRITABLE) continue;
        if (n->inf) { drop_inflater(n); if (!n->dirty) drop_pages(n); }
        if (n->banked && !persist_node(n) && store_make_dirty(n) < 0) goto failed;
    }
    job.count = 0; job.index_size = INDEX_HEADER; job.raw_size = 4;
    for (unsigned i = 0; i < NODE_COUNT; ++i)
        if (persist_node(&nodes[i])) {
            ++job.count; job.index_size += index_entry_size(&nodes[i]);
            job.raw_size += PATH_CAP + 4 + (uint32_t)nodes[i].size;
        }
    work->staging_size = slices ? STEP_BYTES : STAGE_BYTES;
    work->staging = checkpoint_alloc(work->staging_size);
    if (!work->staging) { work->staging = job.scratch; work->staging_size = sizeof job.scratch / 2; }
    work->scratch_size = slices ? STEP_BYTES : READ_BYTES;
    work->scratch = checkpoint_alloc(work->scratch_size);
    if (!work->scratch) { work->scratch = job.scratch + sizeof job.scratch / 2; work->scratch_size = sizeof job.scratch / 2; }
    /* Compress new and changed files once, into RAM, so the bank size is
     * known exactly. Files that cannot be packed are encoded twice instead. */
    for (unsigned i = 0; i < NODE_COUNT; ++i)
        if (persist_node(&nodes[i]) && nodes[i].dirty) (void)pack_node(&nodes[i]);
    if (slices) for (unsigned i = 0; i < NODE_COUNT; ++i)
        if (persist_node(&nodes[i]) && record_needs_encoding(&nodes[i], 1)) { errno = ENOMEM; goto failed; }
    job.target = active_bank == 0 ? 1 : 0;
    size_t total;
    unsigned room = BANK_DATA_LIMIT - HEADER_SIZE - job.index_size;
    /* Saves are packed fast (level 1). Re-packing records at level 6 (about
     * 16% smaller on real saves) costs seconds of CPU per save once the bank
     * is nearly full, so it never runs during play: there a checkpoint that
     * does not fit fails at once (ENOSPC), both banks stay untouched and the
     * files stay packed in RAM for this session. Only the one-time migration
     * of a bank written by an earlier core (at boot, before play) re-packs
     * the largest records densely, so a bank that used to fit (earlier cores
     * fell back to level 3) stays saveable. */
    int dense = migration_pending;
    migration_pending = 0;
    if (stream_size(work, &total) < 0) goto failed;
    if (total > room && (!dense ? fail(ENOSPC) : fit_dense(work, &total, room)) < 0) goto failed;
    --store_busy;
    job.on = 1; job.bank = active_bank; job.changes = checkpoint_changes; job.edits = store_edits;
    job.stage = 0; job.node = 0; job.data = 0; job.waited = 0;
    return 0;
failed:
    --store_busy;
    job_drop();
    return -1;
}
static void job_published(void)
{
    active_bank = job.target; ++generation; checkpoint_pending = 0;
    for (unsigned i = 0; i < NODE_COUNT; ++i) {
        node *n = &nodes[i];
        if (n->kind != WRITABLE) continue;
        if (persist_node(n)) {
            /* Being read since a step before: goes on from the new bank. */
            if (n->inf) { drop_inflater(n); drop_pages(n); }
            free_blob(n);
            n->banked = 1; n->dirty = 0;
            n->bank_off = n->stage_off + RECORD_HEADER; n->bank_size = n->stage_size; n->bank_adler = n->stage_adler;
            n->bank_name_crc = (uint32_t)mz_crc32(0, (const unsigned char *)n->name, strlen(n->name));
            if (!n->opens) drop_pages(n);
            else clean_pages_present = 1;
        } else if (n->dirty && !n->opens && n->name[0]) (void)pack_node(n);
    }
}
static int job_finish(void)
{
    bank_writer *w = &job.w;
    unsigned char header[HEADER_SIZE] = {0};
    unsigned char suffix[STREAM_SUFFIX] = {3, 0};
    for (unsigned i = 0; i < 4; ++i) suffix[i + 2] = (unsigned char)(job.adler >> (24 - i * 8));
    if (writer_append(w, suffix, sizeof suffix) < 0 || writer_flush(w) < 0) return -1;
    unsigned stream = w->written;
    memcpy(header, "HLPFS01", 8);
    put32(header + 8, generation + 1);
    put32(header + 12, stream);
    put32(header + 16, job.raw_size);
    /* The index lets the next restore point files into this bank. Without
     * memory for it the bank is still complete; restore then decodes it. */
    unsigned char *index = checkpoint_alloc(job.index_size);
    if (index) {
        unsigned char *e = index + INDEX_HEADER;
        for (unsigned i = 0; i < NODE_COUNT; ++i) {
            const node *n = &nodes[i];
            if (!persist_node(n)) continue;
            unsigned length = (unsigned)strlen(n->name);
            put32(e, n->stage_off); put32(e + 4, n->stage_size); put32(e + 8, (uint32_t)n->size);
            put32(e + 12, n->stage_adler); e[16] = (unsigned char)n->pack_level; e[17] = (unsigned char)length;
            memcpy(e + 18, n->name, length); e += 18 + length;
        }
        memcpy(index, "HLPIX01", 8);
        put32(index + 8, generation + 1); put32(index + 12, stream); put32(index + 16, job.count);
        put32(index + 20, job.index_size - INDEX_HEADER);
        uint32_t crc = (uint32_t)mz_crc32(0, index + 8, 16);
        put32(index + 24, (uint32_t)mz_crc32(crc, index + INDEX_HEADER, job.index_size - INDEX_HEADER));
        int written = bank_io(bank_paths, job.target, HEADER_SIZE + stream, index, job.index_size, 1);
        checkpoint_free(index);
        if (written < 0) return -1;
    }
    put32(header + 20, hlp_crc_combine((uint32_t)mz_crc32(0, header, 20), w->crc, stream));
    return bank_io(bank_paths, job.target, 0, header, sizeof header, 1);
}
/* 1: more steps. 0: published. -1: failed, the other bank stands. */
static int job_step(void)
{
    bank_writer *w = &job.w;
    if (job.stage == 0) {
        unsigned char header[HEADER_SIZE] = {0};
        /* An unreadable target header makes an interrupted write harmless. */
        if (bank_io(bank_paths, job.target, 0, header, sizeof header, 1) < 0) return -1;
        *w = (bank_writer){.bank = job.target, .buffer = job.work.staging, .capacity = job.work.staging_size,
                           .limit = BANK_DATA_LIMIT - HEADER_SIZE - job.index_size};
        unsigned char prefix[STREAM_PREFIX] = {0x78, 0x01, 0x00, 4, 0, 0xfb, 0xff};
        put32(prefix + 7, job.count);
        if (writer_append(w, prefix, sizeof prefix) < 0) return -1;
        job.adler = (uint32_t)mz_adler32(1, prefix + 7, 4);
        job.stage = 1;
        return 1;
    }
    while (job.node < NODE_COUNT && !persist_node(&nodes[job.node])) ++job.node;
    if (job.node == NODE_COUNT) {
        if (job_finish() < 0) return -1;
        job_published();
        return 0;
    }
    node *n = &nodes[job.node];
    if (!job.data) {
        unsigned char record[RECORD_HEADER] = {0x00, 0x04, 0x01, 0xfb, 0xfe};
        strcpy((char *)record + 5, n->name);
        put32(record + 5 + PATH_CAP, (uint32_t)n->size);
        n->stage_off = writer_position(w);
        if (writer_append(w, record, sizeof record) < 0) return -1;
        job.adler = (uint32_t)mz_adler32(job.adler, record + 5, PATH_CAP + 4);
        job.before = writer_position(w);
        job.data = 1; job.done = 0; job.chunk = n->blob; job.data_adler = 1;
        if (n->size && record_needs_encoding(n, 1)) {
            if (encode_record(n, 1, &job.work, writer_output, w, &w->error, &job.data_adler) < 0) return -1;
            n->pack_level = 1;
            checkpoint_compressed_bytes += n->size;
        } else if (n->size) {
            job.data = 2;
            job.data_adler = n->blob ? n->blob_adler : n->bank_adler;
            checkpoint_reused_bytes += n->size;
            return 1;
        }
    }
    if (job.data == 2 && n->blob) {
        unsigned part = job.chunk ? job.chunk->size - job.done : 0;
        if (part > STEP_BYTES) part = STEP_BYTES;
        if (part && writer_append(w, job.chunk->data + job.done, part) < 0) return -1;
        job.done += part;
        if (job.chunk && job.done == job.chunk->size) { job.chunk = job.chunk->next; job.done = 0; }
        if (job.chunk) return 1;
    } else if (job.data == 2) {
        unsigned part = n->bank_size - job.done;
        if (part > job.work.scratch_size) part = job.work.scratch_size;
        if (bank_io(bank_paths, active_bank, n->bank_off + job.done, job.work.scratch, part, 0) < 0) return -1;
        if (writer_append(w, job.work.scratch, part) < 0) return -1;
        job.done += part;
        if (job.done < n->bank_size) return 1;
    }
    n->stage_size = writer_position(w) - job.before;
    n->stage_adler = job.data_adler;
    job.adler = adler_combine(job.adler, job.data_adler, n->size);
    ++job.node; job.data = 0;
    return 1;
}
static int job_run(void)
{
    ++store_busy;
    int more = job_step();
    --store_busy;
    if (more <= 0) job_drop();
    return more;
}
int hlp_vfs_commit(const char *const paths[10])
{
    set_bank_paths(paths);
    /* One that is being written and still describes the files is completed. */
    if (!job_valid() && job_begin(0) < 0) return -1;
    int more;
    while ((more = job_run()) > 0);
    return more;
}
int hlp_vfs_commit_begin(const char *const paths[10])
{
    set_bank_paths(paths);
    return job_begin(1);
}
int hlp_vfs_commit_tick(int (*expired)(void))
{
    if (!job_valid()) { job_drop(); return fail(EAGAIN); }
    if (store_busy) return 1;
    /* Save memory and the staging buffers of background reads are one chip,
     * with one owner. Let a transfer and the copy of its data finish first:
     * waiting for it here would stop the frame. Not forever, though. */
    if ((prefetch.pending || warm_staging_needed()) && ++job.waited < 40) return 1;
    job.waited = 0;
    int more;
    do more = job_run(); while (more > 0 && !expired());
    return more;
}

/* The number of an older quick or automatic save (autosave02.sav), else 0. */
static unsigned aged_save(const node *n)
{
    static const char *const prefix[] = {"/valve/save/autosave", "/valve/save/quick"};
    if (n->kind != WRITABLE || n->opens) return 0;
    for (unsigned i = 0; i < 2; ++i) {
        size_t length = strlen(prefix[i]);
        if (strncmp(n->name, prefix[i], length)) continue;
        const char *s = n->name + length;
        if (s[0] >= '0' && s[0] <= '9' && s[1] >= '0' && s[1] <= '9' && (!strcmp(s + 2, ".sav") || !strcmp(s + 2, ".bmp")))
            return (unsigned)(s[0] - '0') * 10 + (unsigned)(s[1] - '0');
    }
    return 0;
}
int hlp_vfs_drop_aged_save(void)
{
    node *oldest = NULL;
    for (unsigned i = 0; i < NODE_COUNT; ++i)
        if (aged_save(&nodes[i]) && (!oldest || aged_save(&nodes[i]) > aged_save(oldest))) oldest = &nodes[i];
    if (!oldest) return 0;
    char name[PATH_CAP];
    strcpy(name, oldest->name);
    char *end = strrchr(name, '.');
    strcpy(end, ".sav"); (void)__wrap_unlink(name);
    strcpy(end, ".bmp"); (void)__wrap_unlink(name);
    return 1;
}

/* ----------------------------------------------------------------- restore */
static int make_parents(const char *name)
{
    char parent[PATH_CAP]; strcpy(parent, name);
    for (char *s = parent + 1; *s; ++s) {
        if (*s != '/') continue;
        *s = 0;
        node *dir = lookup(parent);
        if ((!dir && !create(parent, DIRECTORY)) || (dir && dir->kind != DIRECTORY)) return -1;
        *s = '/';
    }
    return 0;
}
static int read_header(int bank, unsigned char header[HEADER_SIZE])
{
    if (bank_io(bank_paths, bank, 0, header, HEADER_SIZE, 0) < 0 || memcmp(header, "HLPFS01", 8)) return fail(EINVAL);
    uint32_t stream = get32(header + 12);
    if (stream < STREAM_SUFFIX || stream > BANK_SIZE - HEADER_SIZE || get32(header + 16) < 4) return fail(EINVAL);
    return 0;
}
static int verify_stream(int bank, const unsigned char *header)
{
    unsigned stream = get32(header + 12);
    unsigned char local[1024];
    unsigned char *buffer = malloc(STAGE_BYTES);
    unsigned capacity = buffer ? STAGE_BYTES : sizeof local;
    if (!buffer) buffer = local;
    uint32_t crc = (uint32_t)mz_crc32(0, header, 20);
    int result = 0;
    for (unsigned done = 0; done < stream;) {
        unsigned part = stream - done < capacity ? stream - done : capacity;
        if (bank_io(bank_paths, bank, HEADER_SIZE + done, buffer, part, 0) < 0) { result = -1; break; }
        crc = (uint32_t)mz_crc32(crc, buffer, part);
        done += part;
    }
    if (buffer != local) free(buffer);
    if (!result && crc != get32(header + 20)) result = fail(EIO);
    return result;
}
/* Index restore: files point into the bank, nothing is inflated. Anything
 * inconsistent sends the caller to the full decode of the same bank. */
static int restore_indexed(int bank, const unsigned char *header)
{
    unsigned stream = get32(header + 12);
    if (stream < STREAM_PREFIX + STREAM_SUFFIX || stream > BANK_SIZE - HEADER_SIZE - INDEX_HEADER) return fail(EINVAL);
    unsigned char ih[INDEX_HEADER], prefix[STREAM_PREFIX];
    if (bank_io(bank_paths, bank, HEADER_SIZE + stream, ih, sizeof ih, 0) < 0 ||
        bank_io(bank_paths, bank, HEADER_SIZE, prefix, sizeof prefix, 0) < 0) return -1;
    static const unsigned char expected[7] = {0x78, 0x01, 0x00, 4, 0, 0xfb, 0xff};
    unsigned count = get32(ih + 16), length = get32(ih + 20);
    if (memcmp(ih, "HLPIX01", 8) || get32(ih + 8) != get32(header + 8) || get32(ih + 12) != stream ||
        memcmp(prefix, expected, sizeof expected) || get32(prefix + 7) != count || count > NODE_COUNT ||
        length > BANK_SIZE - HEADER_SIZE - stream - INDEX_HEADER) return fail(EINVAL);
    unsigned char *entries = malloc(length ? length : 1);
    if (!entries) return fail(ENOMEM);
    int result = -1;
    if (bank_io(bank_paths, bank, HEADER_SIZE + stream + INDEX_HEADER, entries, length, 0) < 0) goto done;
    uint32_t crc = (uint32_t)mz_crc32((uint32_t)mz_crc32(0, ih + 8, 16), entries, length);
    if (crc != get32(ih + 24)) { errno = EINVAL; goto done; }
    const unsigned char *p = entries, *end = entries + length;
    unsigned next = HEADER_SIZE + STREAM_PREFIX, last = HEADER_SIZE + stream - STREAM_SUFFIX;
    uint32_t raw_size = 4;
    for (unsigned i = 0; i < count; ++i) {
        if ((size_t)(end - p) < 18) { errno = EINVAL; goto done; }
        unsigned offset = get32(p), packed = get32(p + 4), size = get32(p + 8), level = p[16], name_length = p[17];
        char name[PATH_CAP], normal[PATH_CAP];
        if (level < 1 || level > 9 || name_length < 2 || (size_t)(end - p) < 18u + name_length) { errno = EINVAL; goto done; }
        memcpy(name, p + 18, name_length); name[name_length] = 0;
        if (offset != next || offset > last || packed > last - offset || RECORD_HEADER > last - offset - packed ||
            size > WRITE_LIMIT || (!size) != (!packed) || strlen(name) != name_length || name[0] != '/' ||
            normalize(name, normal) < 0 || strcmp(name, normal) || lookup(name)) { errno = EINVAL; goto done; }
        if (make_parents(name) < 0) goto done;
        node *n = create(name, WRITABLE);
        if (!n || n->kind != WRITABLE) { errno = EINVAL; goto done; }
        n->size = size; n->banked = size != 0; n->dirty = 0;
        n->bank_off = offset + RECORD_HEADER; n->bank_size = packed; n->bank_adler = get32(p + 12);
        n->bank_name_crc = (uint32_t)mz_crc32(0, (const unsigned char *)name, name_length);
        n->pack_level = level;
        next = offset + RECORD_HEADER + packed;
        raw_size += PATH_CAP + 4 + size;
        p += 18 + name_length;
    }
    if (p != end || raw_size != get32(header + 16) || next != last) { errno = EINVAL; goto done; }
    result = 0;
done:;
    int error = errno;
    free(entries);
    errno = error;
    return result;
}
/* Full decode, checking the stream CRC itself. *corrupt: the stream could
 * not be read or failed its CRC (the bank counts as damaged). */
static unsigned char *read_bank(int bank, size_t *size, int *corrupt)
{
    unsigned char header[HEADER_SIZE];
    *corrupt = 0;
    if (read_header(bank, header) < 0) return NULL;
    uint32_t compressed_size = get32(header + 12), raw_size = get32(header + 16);
    if (!compressed_size || compressed_size > BANK_SIZE - HEADER_SIZE || raw_size < 4 || raw_size > SNAPSHOT_LIMIT) return NULL;
    unsigned char *compressed = malloc(compressed_size), *raw = malloc(raw_size);
    if (!compressed || !raw) { free(compressed); free(raw); return NULL; }
    uint32_t crc = (uint32_t)mz_crc32(0, header, 20);
    mz_ulong actual_size = raw_size;
    if (bank_io(bank_paths, bank, HEADER_SIZE, compressed, compressed_size, 0) < 0 ||
        mz_crc32(crc, compressed, compressed_size) != get32(header + 20)) {
        free(raw); raw = NULL; *corrupt = 1;
    } else if (mz_uncompress(raw, &actual_size, compressed, compressed_size) != MZ_OK || actual_size != raw_size) {
        free(raw); raw = NULL;
    }
    free(compressed);
    *size = raw_size;
    return raw;
}
static int import_snapshot(const unsigned char *raw, size_t size)
{
    unsigned count = get32(raw);
    if (count > NODE_COUNT) return fail(EINVAL);
    const unsigned char *records[NODE_COUNT], *p = raw + 4, *end = raw + size;
    size_t total_capacity = 0;
    /* Validate every record before allocating files or changing the namespace. */
    for (unsigned i = 0; i < count; ++i) {
        if ((size_t)(end - p) < PATH_CAP + 4) return fail(EINVAL);
        uint32_t bytes = get32(p + PATH_CAP);
        char name[PATH_CAP];
        if (!memchr(p, 0, PATH_CAP) || p[0] != '/' || normalize((const char *)p, name) < 0 ||
            strcmp(name, (const char *)p) || bytes > (size_t)(end - p) - PATH_CAP - 4 || bytes > WRITE_LIMIT || lookup(name)) return fail(EINVAL);
        for (unsigned j = 0; j < i; ++j) if (!strcmp((const char *)records[j], name)) return fail(EINVAL);
        records[i] = p;
        total_capacity += (((size_t)bytes + RAM_PAGE_BYTES - 1) / RAM_PAGE_BYTES) * RAM_PAGE_BYTES;
        if (total_capacity > WRITE_LIMIT) return fail(ENOSPC);
        p += PATH_CAP + 4 + bytes;
    }
    if (p != end) return fail(EINVAL);
    /* Restore is only allowed immediately after init, before writable activity. */
    for (unsigned i = 0; i < count; ++i) {
        const char *name = (const char *)records[i];
        if (make_parents(name) < 0) return -1;
        int fd = __wrap_open(name, O_CREAT | O_WRONLY, 0600);
        if (fd < 0) return -1;
        size_t bytes = get32(records[i] + PATH_CAP);
        ssize_t written = __wrap_write(fd, records[i] + PATH_CAP + 4, bytes);
        __wrap_close(fd);
        if (written != (ssize_t)bytes) return -1;
    }
    checkpoint_pending = 0;
    return 0;
}
static void drop_writable(void)
{
    /* Undo a partially imported snapshot before trying the other bank. */
    for (unsigned i = 0; i < NODE_COUNT; ++i)
        if (nodes[i].kind == WRITABLE && !nodes[i].opens) { ram_clear(&nodes[i]); memset(&nodes[i], 0, sizeof(nodes[i])); }
    ++names_generation;
    checkpoint_pending = 0;
}
int hlp_vfs_restore(const char *const paths[10])
{
    for (unsigned i = 0; i < NODE_COUNT; ++i)
        if (nodes[i].kind == WRITABLE) return fail(EBUSY);
    set_bank_paths(paths);
    unsigned char headers[2][HEADER_SIZE];
    int valid[2];
    /* Only the bank that is restored is read in full, once: an indexed bank
     * is CRC-checked after its index is read, an earlier core's bank while it
     * is decoded. A bank that fails its CRC counts as absent, as before. */
    for (int b = 0; b < 2; ++b) valid[b] = read_header(b, headers[b]) == 0;
    int order[2] = {0, 1};
    if (valid[0] && valid[1] && (int32_t)(get32(headers[1] + 8) - get32(headers[0] + 8)) > 0) { order[0] = 1; order[1] = 0; }
    else if (!valid[0]) { order[0] = 1; order[1] = 0; }
    int restored = -1, decoded = 0, error = 0;
    for (int k = 0; k < 2 && restored < 0; ++k) {
        int b = order[k];
        if (!valid[b]) continue;
        if (restore_indexed(b, headers[b]) == 0) {
            if (verify_stream(b, headers[b]) == 0) { restored = b; break; }
            drop_writable(); valid[b] = 0; continue;
        }
        drop_writable();
        size_t size = 0;
        int corrupt;
        unsigned char *raw = read_bank(b, &size, &corrupt);
        if (raw && import_snapshot(raw, size) == 0) { restored = b; decoded = 1; }
        else if (corrupt) { valid[b] = 0; drop_writable(); }
        else { error = raw ? errno : EIO; drop_writable(); }
        free(raw);
    }
    int result = 0;
    if (restored >= 0) {
        generation = get32(headers[restored] + 8); active_bank = restored;
        /* Decoded files are raw in RAM: the next checkpoint banks them. */
        if (decoded) {
            checkpoint_pending = 0;
            for (unsigned i = 0; i < NODE_COUNT; ++i) if (persist_node(&nodes[i])) checkpoint_pending = 1;
            migration_pending = checkpoint_pending;
        }
    } else if (valid[0] || valid[1]) { errno = error ? error : EINVAL; result = -1; }
    /* The next commit must outrank every bank on the card that is not known
     * to be damaged, or a restart keeps selecting the old (or unimportable)
     * one and drops it. */
    int have = restored >= 0;
    for (int b = 0; b < 2; ++b)
        if (valid[b] && (!have || (int32_t)(get32(headers[b] + 8) - generation) > 0)) {
            generation = get32(headers[b] + 8); have = 1;
        }
    return result;
}

/* Last fatal error record: "HLPERR1\0", CRC-32 of the rest, text length, text.
 * Shown records keep their text under "HLPERR0\0". The record is trusted only
 * while bank 1's own checkpoint leaves the reserved tail unused. */
static int fatal_tail_free(const char *const paths[10])
{
    unsigned char header[HEADER_SIZE];
    if (bank_io(paths, 1, 0, header, sizeof(header), 0) < 0 || memcmp(header, "HLPFS01", 8)) return 1;
    return HEADER_SIZE + get32(header + 12) <= BANK_DATA_LIMIT;
}
int hlp_vfs_fatal_store(const char *const paths[10], const char *text)
{
    unsigned char record[FATAL_RECORD_SIZE] = {0};
    size_t length = strlen(text);
    if (length > FATAL_RECORD_SIZE - 16) length = FATAL_RECORD_SIZE - 16;
    if (!fatal_tail_free(paths)) return fail(ENOSPC);
    memcpy(record, "HLPERR1", 8);
    put32(record + 12, (uint32_t)length);
    memcpy(record + 16, text, length);
    put32(record + 8, mz_crc32(0, record + 12, FATAL_RECORD_SIZE - 12));
    return bank_io(paths, 1, BANK_DATA_LIMIT, record, sizeof(record), 1);
}
int hlp_vfs_fatal_take(const char *const paths[10], char *out, size_t capacity)
{
    unsigned char record[FATAL_RECORD_SIZE];
    if (!capacity || !fatal_tail_free(paths) ||
        bank_io(paths, 1, BANK_DATA_LIMIT, record, sizeof(record), 0) < 0 ||
        memcmp(record, "HLPERR1", 8) || get32(record + 12) > FATAL_RECORD_SIZE - 16 ||
        get32(record + 8) != mz_crc32(0, record + 12, FATAL_RECORD_SIZE - 12)) return 0;
    size_t length = get32(record + 12);
    if (length >= capacity) length = capacity - 1;
    memcpy(out, record + 16, length);
    out[length] = 0;
    /* Print once: retire the record before the caller shows it. */
    memcpy(record, "HLPERR0", 8);
    if (bank_io(paths, 1, BANK_DATA_LIMIT, record, 8, 1) < 0) return -1;
    return 1;
}
