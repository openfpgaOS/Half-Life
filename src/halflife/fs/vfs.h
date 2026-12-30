/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_VFS_H
#define HLP_VFS_H
#include <stddef.h>
#include <stdint.h>
/* Physical archive reads, excluding cache hits and writable save storage. */
void hlp_vfs_read_counters(uint32_t *calls, uint64_t *bytes);
size_t hlp_vfs_writable_bytes(void);
void hlp_vfs_set_read_observer(void (*observer)(int begin));
enum { HLP_IO_READ, HLP_IO_WRITE, HLP_IO_DMA_WAIT, HLP_IO_BACKGROUND };
/* End notifications report successfully transferred bytes. READ/WRITE time
 * includes open/seek/close; DMA_WAIT measures a synchronous consumer's wait.
 * BACKGROUND reports completed bytes only and must not count as blocked time. */
void hlp_vfs_set_io_observer(void (*observer)(int begin, int kind, size_t bytes));
/* Writable file pages and the synchronous checkpoint compressor share this
 * allocator. Set it before mounting; change only after shutdown. Returned
 * POSIX buffers retain libc ownership. NULL restores libc. */
void hlp_vfs_set_storage_allocator(void *(*allocate)(size_t),void (*release)(void *));
/* Up to four immutable archive ranges in DMA staging. Callbacks only publish status;
 * main-thread demand reads consume it. Reconfiguration/shutdown drains DMA.
 * start returns a token, -EAGAIN for transient busy (retry on a later tick),
 * or another negative error to abandon the speculative request. */
void hlp_vfs_set_prefetch_io(void *buffer,unsigned capacity,
    int (*start)(int,uint32_t,void *,uint32_t,void (*)(int,int)),void (*poll)(void));
void hlp_vfs_prefetch_fd(int fd,uint32_t offset,uint32_t length);
void hlp_vfs_prefetch_tick(void);
/* Cooperative raw-asset warming: at most 256 KiB from optional CPU memory,
 * copied in at most 16 KiB per frame. A failed allocation leaves normal reads.
 * Reset/reclaim is safe during DMA: the transfer targets staging, never these
 * buffers. A complete demand read releases its speculative copy. */
void hlp_vfs_set_warm_allocator(void *(*allocate)(size_t),void (*release)(void *));
void hlp_vfs_warm_fd(int fd,uint32_t offset,uint32_t length);
/* Up to nine common first-use ranges reuse one of the existing 32 KiB archive
 * pages, within the same 256 KiB raw-asset cap. No additional heap or static
 * data buffer. Consumption/level reset release them; heap reclamation only
 * drops transient copies, because this page cannot satisfy heap requests. */
void hlp_vfs_warm_common_fd(int fd,uint32_t offset,uint32_t length);
/* Nonblocking whole-range readiness: 1 readable now, 0 unfinished/missing,
 * -1 unsupported. Polls completion without issuing another transfer. */
int hlp_vfs_ready_fd(int fd,uint32_t offset,uint32_t length);
void hlp_vfs_warm_reset(void);
void hlp_vfs_prefetch_frame(void);
/* Drop queued hints and optional copies without waiting for active staging. */
void hlp_vfs_prefetch_cancel(void);
/* Query/reclaim speculative CPU buffers before required arenas grow. */
int hlp_vfs_reclaim_warm(int discard);
int hlp_vfs_prefetch_idle(void);
void hlp_vfs_warm_counters(unsigned *,unsigned *,unsigned *,unsigned *);
void hlp_vfs_prefetch_counters(unsigned *started,unsigned *hits,unsigned *failed);
/* Archive paths are OS data-slot names on Pocket, host paths in native tests.
 * Assets stay in their backing slots; only newly written files occupy RAM. */
int hlp_vfs_init(const char *game_archive, const char *extras_archive);
void hlp_vfs_shutdown(void);
/* Ten 256 KiB nonvolatile slots form two independent checkpoint banks.
 * Paths are passed explicitly so the same implementation is testable on host. */
int hlp_vfs_restore(const char *const paths[10]);
int hlp_vfs_commit(const char *const paths[10]);
/* The same checkpoint, written over several frames. begin: 0, or -1 with both
 * banks untouched (ENOSPC, or ENOMEM when it can only be written at once).
 * tick: 1 while there is more to write, 0 when it is published, -1 when it was
 * given up and the previous checkpoint stands: EAGAIN after a file changed.
 * hlp_vfs_commit in between completes it, or starts over if files changed. */
int hlp_vfs_commit_begin(const char *const paths[10]);
int hlp_vfs_commit_tick(int (*expired)(void));
/* Makes room after a commit failed with ENOSPC (which changes neither bank):
 * removes the oldest numbered quick or automatic save and its picture. 0: none
 * left. Saves the player named are never touched. */
int hlp_vfs_drop_aged_save(void);
int hlp_vfs_checkpoint_pending(void);
/* Counts persistent-file changes (writes, unlinks, renames) since startup. */
unsigned hlp_vfs_checkpoint_changes(void);
/* Writable files are packed at rest: scratch/transition files as deflate
 * chunks in RAM, persistent files (.cfg/.sav/.bmp) only in the active bank
 * after the checkpoint that wrote them; open files are inflated lazily.
 * Pressure reclamation drops inflated copies only, never packed data. After
 * restoring a bank without an index (earlier cores), hlp_vfs_checkpoint_pending
 * is set so the caller can checkpoint those files out of RAM.
 * Counters: bytes compressed, bytes copied from packed form, RAM packed bytes. */
void hlp_vfs_discard_checkpoint_cache(void);
/* Compression of closed files in slices (autosaves): late(1) leaves files
 * closed from now on to tick, which works until expired() returns nonzero and
 * returns 1 while there is more to do; finish packs what late left at once.
 * hlp_vfs_commit never depends on it: it packs what is still raw itself. */
void hlp_vfs_pack_late(int on);
int hlp_vfs_pack_tick(int (*expired)(void));
/* Bytes compressed per step of hlp_vfs_pack_tick (default 4096). */
void hlp_vfs_pack_chunk(unsigned bytes);
void hlp_vfs_pack_finish(void);
void hlp_vfs_checkpoint_counters(uint64_t *compressed,uint64_t *reused,size_t *retained);
/* Last fatal error text in a reserved record at the end of the second bank.
 * store: 0 or -1 (errno ENOSPC when an older full bank owns that space).
 * take: 1 and retires the record (shown once), 0 when there is none, -1 when
 * it was read but could not be retired. Neither touches checkpoint data. */
int hlp_vfs_fatal_store(const char *const paths[10], const char *text);
int hlp_vfs_fatal_take(const char *const paths[10], char *out, size_t capacity);
#endif
