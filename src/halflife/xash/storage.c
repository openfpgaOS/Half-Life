/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../fs/vfs.h"
#include "../platform/platform.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

static const char *const slots[10] = {"slot:10", "slot:11", "slot:12", "slot:13", "slot:14",
    "slot:15", "slot:16", "slot:17", "slot:18", "slot:19"};
int hlp_storage_commit(void);
int hlp_storage_restore(void)
{
    int result = hlp_vfs_restore(slots);
    if (result < 0) fprintf(stderr, "HLP_ERROR: restoring persistent files: %s\n", strerror(errno));
    /* A bank written by an earlier core was decoded into RAM; checkpointing
     * it now moves those files into the bank and out of RAM. */
    else if (hlp_vfs_checkpoint_pending()) (void)hlp_storage_commit();
    return result;
}
/* Full: an older automatic save goes before a new save is refused. */
static int checkpoint(int (*write)(const char *const [10]))
{
    int result = write(slots);
    while (result < 0 && errno == ENOSPC && hlp_vfs_drop_aged_save()) {
        printf("HLP_STORAGE: removed an older automatic save to make room\n");
        result = write(slots);
    }
    return result;
}
static void checkpoint_report(int result)
{
    if (result < 0) {
        int error = errno;
        fprintf(stderr, "HLP_SAVE_ERROR: persistent files were not updated: %s\n", strerror(error));
        extern void HLP_SaveNotice(int);
        HLP_SaveNotice(error == ENOSPC);
        errno = error;
    } else {
        uint64_t compressed,reused;size_t retained;
        hlp_vfs_checkpoint_counters(&compressed,&reused,&retained);
        printf("HLP_STORAGE: checkpoint committed compressed=%llu reused=%llu retained=%zu\n",
            (unsigned long long)compressed,(unsigned long long)reused,retained);
    }
}
int hlp_storage_commit(void)
{
    extern void HLP_ProfileSave(int);
    HLP_ProfileSave(1);
    int result = checkpoint(hlp_vfs_commit);
    HLP_ProfileSave(0);
    checkpoint_report(result);
    return result;
}
int hlp_storage_fatal_store(const char *text) { return hlp_vfs_fatal_store(slots, text); }
int hlp_storage_fatal_take(char *out, size_t capacity) { return hlp_vfs_fatal_take(slots, out, capacity); }
/* An autosave is compressed over the next frames and then written to the
 * save memory over some more, some seconds in all; until its last step the
 * previous checkpoint stands. Writing is slow: the system's copy takes 11.5 ms
 * per 32 KiB on the 100 MHz core, reading back 4.7, and a checkpoint rewrites
 * about 1 MiB. A save the player asks for is written at once. */
#define SLICE_US 10000
static uint64_t slice_end;
static int slice_expired(void) { return hlp_time_us() >= slice_end; }
static enum { NOT_LATE, PACKING, WRITING } late;
static int at_once = 1; /* the next checkpoint is one the player waits for */
void HLP_SaveBegin(int autosave) { late = autosave ? PACKING : NOT_LATE; at_once = !autosave; hlp_vfs_pack_late(autosave); }
void HLP_SaveEnd(void) { hlp_vfs_pack_late(0); }
/* Before a level's memory is needed. */
void HLP_SaveSettle(void)
{
    if (!late) return;
    late = NOT_LATE;
    if (hlp_vfs_checkpoint_pending()) (void)hlp_storage_commit();
    hlp_vfs_pack_finish();
}
static int late_failed; /* only possible at once */
/* 1: the frame's share is done. 0: nothing is left to do late. */
/* Autosave packing compresses sv_pocket_savechunk bytes a call (default 1024;
 * 0: 4096 as before): the same deflate stream and bytes, a quarter of the work
 * per frame (each frame packs at least one chunk), over four times as many
 * frames. Registered with the engine's cvars (HLP_StorageRegisterCvars). */
typedef struct convar_s hlp_convar;
extern hlp_convar *Cvar_Get(const char *name, const char *value, unsigned flags, const char *description);
extern float Cvar_VariableValue(const char *name);
void HLP_StorageRegisterCvars(void); /* engine cvar init (voice.c), before the command line */
static void pack_chunk_register(void)
{
    static int done;
    if (!done) { done = 1; (void)Cvar_Get("sv_pocket_savechunk", "1024", 0, "autosave bytes compressed a step (0: 4096)"); }
}
void HLP_StorageRegisterCvars(void) { pack_chunk_register(); }
static void pack_chunk_update(void)
{
    float v = Cvar_VariableValue("sv_pocket_savechunk");
    hlp_vfs_pack_chunk(v >= 256.0f && v <= 4096.0f ? (unsigned)v : 4096u);
}
static int late_poll(void)
{
    slice_end = hlp_time_us() + SLICE_US;
    if (late == PACKING) {
        pack_chunk_register();
        pack_chunk_update();
        if (hlp_vfs_pack_tick(slice_expired)) return 1;
        late = NOT_LATE;
        if (!hlp_vfs_checkpoint_pending()) return 1;
        if (checkpoint(hlp_vfs_commit_begin) < 0) { late_failed = 1; return 0; }
        late = WRITING;
        return 1;
    }
    int more = hlp_vfs_commit_tick(slice_expired);
    if (more > 0) return 1;
    late = NOT_LATE;
    if (more == 0) { checkpoint_report(0); return 1; }
    if (errno != EAGAIN) { late_failed = 1; return 0; }
    late = PACKING; /* a file changed: again, from its packing on */
    return 1;
}
void hlp_storage_poll(void)
{
    if (late && late_poll()) return;
    static uint64_t next_retry;
    static unsigned full_changes = ~0u;
    if (!hlp_vfs_checkpoint_pending()) return;
    /* A full bank cannot take the checkpoint until a save is deleted or
     * replaced: retrying (re-encoding every save) would only stall frames. */
    if (hlp_vfs_checkpoint_changes() == full_changes) return;
    uint64_t now = hlp_time_us();
    if (now < next_retry) return;
    /* The picture of a save follows it by a frame. Its checkpoint is a second
     * one of the whole bank: the save itself is safe, so not at once. */
    extern int HLP_InPlay(void);
    if (!at_once && !late_failed && HLP_InPlay()) { late = PACKING; return; }
    at_once = late_failed = 0;
    if (hlp_storage_commit() < 0) {
        if (errno == ENOSPC) full_changes = hlp_vfs_checkpoint_changes();
        else next_retry = now + 10000000;
    }
}
