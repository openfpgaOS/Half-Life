/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_POCKET_EARLY_FLIP_H
#define HLP_POCKET_EARLY_FLIP_H

/* A successful acquire notifies the OS refresh controller. Keep the returned
 * index private until the normal draw site binds it and retires resources.
 * All access is on the main thread. The timer only pumps the command queue. */
typedef struct {
    uint32_t fence;              /* zero when no acquisition is cached */
    int next;
} hlp_flip_cache;

static inline void hlp_try_acquire(hlp_flip_cache *cache, int index, uint32_t fence)
{
    if (!fence || cache->fence || !OFQ2_FlipReached(fence))
        return;
    /* The GPU completed the flip, so this cannot wait for queue progress.
     * Preserve even an invalid result for normal error handling at draw. */
    cache->next = of_video_acquire_next(index, fence);
    cache->fence = fence;
}

static inline int hlp_take_buffer(hlp_flip_cache *cache, int index, uint32_t fence)
{
    uint32_t acquired = cache->fence;
    cache->fence = 0;
    if (acquired)
        return acquired == fence ? cache->next : -1;
    return of_video_acquire_next(index, fence);
}
#endif
