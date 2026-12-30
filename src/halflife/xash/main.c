/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "common.h"
#include "platform/platform.h"
#include "../platform/platform.h"
#include "../fs/vfs.h"
#include <errno.h>

unsigned hlp_engine_frames;
unsigned hlp_engine_frame_limit;
extern unsigned hlp_active_frame_limit, hlp_report_interval;
int hlp_storage_restore(void);
int hlp_storage_commit(void);
void HLP_FatalReport(void);
void HLP_FatalSaveError(int error);
void HLP_FatalBootReport(void);
#ifdef HLP_GPU_RENDERER
extern void *hlp_zone_pool_malloc(size_t,const char *);
extern void hlp_zone_free(void *);
static void *checkpoint_workspace(size_t bytes)
{
    return hlp_zone_pool_malloc(bytes,"FileSystem Pool");
}
#endif

int main(int argc, char **argv)
{
    if (hlp_init() < 0) return 1;
#ifdef HLP_GPU_RENDERER
    /* The GPU textures and checkpoint compressor reuse the same pages,
     * including after renderer shutdown. A separate libc heap cannot see
     * free space inside the engine's reserved region. */
    hlp_vfs_set_storage_allocator(checkpoint_workspace,hlp_zone_free);
    extern void hlp_zone_set_storage_reclaimer(void (*)(void));
    hlp_zone_set_storage_reclaimer(hlp_vfs_discard_checkpoint_cache);
#endif
    puts("HLP_BOOT: mounting game data (slots 4/5)");
    fflush(stdout);
    if (hlp_vfs_init("slot:4", "slot:5") < 0) {
        perror("HLP_ERROR: mount game/extras PACK data slots 4/5");
        return 1;
    }
    puts("HLP_BOOT: restoring saves (slots 10-19)");
    fflush(stdout);
    if (hlp_storage_restore() < 0) return 1;
    HLP_FatalBootReport();
    extern void HLP_PrefetchInit(void);
    HLP_PrefetchInit();
    for (int i = 1; i + 1 < argc; ++i) {
        if (!strcmp(argv[i], "-pocket-async-assets")) {
            extern void HLP_PrefetchStartup(int);
            HLP_PrefetchStartup(atoi(argv[i + 1]));
        }
        if (!strcmp(argv[i], "-pocket-frames")) hlp_engine_frame_limit = strtoul(argv[i + 1], NULL, 10);
        if (!strcmp(argv[i], "-pocket-active-frames")) hlp_active_frame_limit = strtoul(argv[i + 1], NULL, 10);
        if (!strcmp(argv[i], "-pocket-report")) hlp_report_interval = strtoul(argv[i + 1], NULL, 10);
    }
    setenv("XASH3D_BASEDIR", "/.", 1);
    setenv("XASH3D_EXTRAS_PAK1", "/extras.pak", 1);
    const char *defaults[] = {"halflife", "-ref", DEFAULT_ACCELERATED_RENDERER, "-noip", "-noip6", "-noch", "-dev", "0", "-console", "-nointro"};
    int count = sizeof(defaults) / sizeof(defaults[0]);
    char **args = calloc((size_t)argc + count + 1, sizeof(*args));
    if (!args) return 1;
    for (int i = 0; i < count; ++i) args[i] = (char *)defaults[i];
    for (int i = 1; i < argc; ++i) args[count++] = argv[i];
    puts("HLP_ENGINE_START: Xash3D + Half-Life static modules");
    fflush(stdout);
    /* The top of the stack and the small variables are the busiest data of the
     * game, and the data cache holds only two lines per set (two ways of
     * 32 KB). Let the engine's part of the stack begin right below the small
     * data there, so that the two never compete for the same sets. It costs
     * at most 32 KB of the 512 KB stack. */
    extern char __small_data_start[];   /* tools/link_order.py */
    volatile char *gap = __builtin_alloca((((uintptr_t)__builtin_frame_address(0) - (uintptr_t)__small_data_start) & 0x7fff) + 16);
    *gap = 0;
    int result = Host_Main(count, args, "valve", 0, NULL);
    /* A fatal error may have interrupted a save before its file was complete. */
    if (!result && hlp_storage_commit() < 0) { result = 1; HLP_FatalSaveError(errno); }
    printf("HLP_ENGINE_EXIT code=%d frames=%u\n", result, hlp_engine_frames);
    /* The renderer's shutdown statistics have scrolled the error away. */
    if (result) HLP_FatalReport();
    free(args);
    hlp_vfs_shutdown();
    return result;
}
