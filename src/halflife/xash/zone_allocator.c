/* SPDX-License-Identifier: MIT-0 */
/* Segregate engine, renderer, world and file-buffer lifetimes inside shared
 * page regions. The kernel only unmaps whole original mappings and does
 * not merge adjacent free mappings when address space is exhausted. Manage
 * zone pages here so freed neighbors are reusable for large BSP buffers. */
#define _GNU_SOURCE 1
#include <stdint.h>
#include <errno.h>
#include <sys/mman.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define ZONE_PAGE 4096u
/* The pool is one region, sized at the first allocation: everything the OS
 * has except ZONE_OTHER_BYTES for libc's other users (stdio, file handles,
 * directory listings: 270 KiB measured across the whole campaign). Growing it on demand in small OS mappings lost memory
 * for good, because the OS never merges their freed neighbors, and let the
 * pool starve libc on the heaviest maps. */
#define ZONE_BYTES (42u * 1024 * 1024)
#define ZONE_BASE_BYTES (32u * 1024 * 1024)
#define ZONE_OTHER_BYTES (640u * 1024)
#define ZONE_PAGES (ZONE_BYTES / ZONE_PAGE)
#define ZONE_REGIONS 1
struct zone_region {
    unsigned char *base;
    size_t pages, used;
    unsigned char bits[ZONE_PAGES / 8];
};
static struct zone_region regions[ZONE_REGIONS];
unsigned hlp_zone_map_failures;

/* Optional asset warming must leave room for live game allocations. The pool
 * is one region with everything the OS has, so free pages are the measure: a
 * median map plays with 7 MiB free, the heaviest two with less than 0.5.
 * (The former test also kept everything above 32 MiB free. Since the pool
 * grew to 42 MiB that was never true, and nothing was warmed on any map.) */
static int zone_room(size_t bytes,size_t keep)
{
    size_t spare=0;
    for(unsigned i=0;i<ZONE_REGIONS;i++)spare+=(regions[i].pages-regions[i].used)*ZONE_PAGE;
    return bytes<=1024*1024 && spare>=keep+2*bytes;
}
int HLP_ZoneCanPreload(size_t bytes){return zone_room(bytes,5*1024*1024);} /* with the level */
int HLP_ZoneCanWarm(size_t bytes){return zone_room(bytes,3*1024*1024);}    /* during play */

/* Optional page block for play-time data (memo_storage.c): granted under the
 * HLP_ZoneCanWarm rule, from the top of the pool like other level-lifetime
 * data, and never counted as a mapping failure. The owner returns it whole. */
static void *arena_map(size_t size, int segment);
static int arena_unmap(void *memory, size_t size);
void *hlp_zone_optional_pages(size_t bytes)
{
    /* Keeps 1.5 MiB plus twice the block free: the memos return it to any
     * required allocation that runs short (the memo reclaimer). */
    if(!zone_room(bytes,1536*1024))return NULL;
    unsigned failures=hlp_zone_map_failures;
    void *memory=arena_map(bytes,0);
    if(memory==MAP_FAILED){hlp_zone_map_failures=failures;return NULL;}
    return memory;
}
void hlp_zone_optional_pages_free(void *memory,size_t bytes){arena_unmap(memory,bytes);}

static int page_used(const struct zone_region *region, size_t page)
{
    return (region->bits[page / 8] >> (page % 8)) & 1;
}

/* First page from i on that is used (or free), region->pages if there is none.
 * Eight pages at a time where they are all of the other kind. */
static size_t next_page(const struct zone_region *region, size_t i, int used)
{
    const unsigned char other = used ? 0 : 0xff;
    while (i < region->pages) {
        if (!(i & 7) && region->bits[i / 8] == other) { i += 8; continue; }
        if (page_used(region, i) == used) return i;
        ++i;
    }
    return region->pages;
}

static int reserve_region(struct zone_region *region, size_t pages)
{
    /* The prefix separates independent OS regions. dlmalloc may merge
     * neighboring page runs within a region, but never across this boundary. */
    void *base = mmap(NULL, (pages + 1) * ZONE_PAGE, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) return 0;
    memset(region, 0, sizeof(*region));
    region->base = (unsigned char *)base + ZONE_PAGE;
    region->pages = pages;
    return 1;
}

static int reserve_pool(void)
{
    for (size_t bytes = ZONE_BYTES; bytes >= ZONE_BASE_BYTES; bytes -= 64u * 1024) {
        /* Probe with the reserve included, then map without it. Nothing else
         * lives in the OS heap yet, so the reserve stays one free block. */
        void *probe = mmap(NULL, bytes + ZONE_PAGE + ZONE_OTHER_BYTES, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (probe == MAP_FAILED) continue;
        munmap(probe, bytes + ZONE_PAGE + ZONE_OTHER_BYTES);
        return reserve_region(&regions[0], bytes / ZONE_PAGE);
    }
    /* A smaller heap than any release build has: take the base size or fail. */
    return reserve_region(&regions[0], ZONE_BASE_BYTES / ZONE_PAGE);
}

/* Free runs in existing regions only grow when pages are released or a
 * region is added. Once a scan finds no run of N pages, a request for N or
 * more pages cannot succeed there until then: skip the bitmap scan (it costs
 * thousands of cycles and repeats for every failing growth under pressure).
 * Reserving a new region is still attempted exactly as before. */
static unsigned pool_generation = 1, scan_failed_generation;
static size_t scan_failed_pages;
/* Placement keeps map changes from stranding the pool. An arena segment of up
 * to ZONE_PIN_PAGES holds small objects, and one survivor pins all of it across
 * levels: pack those from the bottom, lowest hole first. Everything else (map
 * arrays, textures, staging buffers) goes away as a unit: take it from the
 * separate growth regions, then from the top of the main one. Best-fit used to
 * drop 64 KiB segments into the holes of freed map buffers; after six On A
 * Rail maps 13 MiB were free without a 1.5 MiB run for the next surface array. */
#define ZONE_PIN_PAGES 64u
static void *arena_map(size_t size, int segment)
{
    if (!size || size > ZONE_BYTES) { errno = ENOMEM; return MAP_FAILED; }
    if (!regions[0].base && !reserve_pool()) return MAP_FAILED;
    size_t pages = (size + ZONE_PAGE - 1) / ZONE_PAGE;
    size_t best = 0, best_size = ZONE_PAGES + 1;
    struct zone_region *chosen = NULL;
    int pin = segment && pages <= ZONE_PIN_PAGES;
    int scan = scan_failed_generation != pool_generation || pages < scan_failed_pages;
    for (unsigned n = 0; scan && n < ZONE_REGIONS && !chosen; ++n) {
        /* Pins start in the main region, everything else ends there. */
        struct zone_region *region = &regions[pin ? n : (n + 1) % ZONE_REGIONS];
        if (region->pages - region->used < pages) continue;
        for (size_t i = 0; (i = next_page(region, i, 0)) < region->pages;) {
            size_t start = i;
            i = next_page(region, i, 1);
            size_t count = i - start;
            if (count < pages) continue;
            if (pin) { chosen = region; best = start; break; }
            if (region == &regions[0]) { chosen = region; best = i - pages; }
            else if (count < best_size) { chosen = region; best = start; best_size = count; }
        }
    }
    if (!chosen && scan) { scan_failed_generation = pool_generation; scan_failed_pages = pages; }
    if (!chosen) {
        for (unsigned r = 1; r < ZONE_REGIONS; ++r) {
            if (regions[r].base) continue;
            size_t reserve = pages < 256 ? 256 : pages;
            if (!reserve_region(&regions[r], reserve) &&
                (reserve == pages || !reserve_region(&regions[r], pages))) break;
            chosen = &regions[r];
            best = 0;
            ++pool_generation;
            break;
        }
    }
    if (!chosen) { hlp_zone_map_failures++; errno = ENOMEM; return MAP_FAILED; }
    for (size_t i = best; i < best + pages; ++i)
        chosen->bits[i / 8] |= 1u << (i % 8);
    chosen->used += pages;
    return chosen->base + best * ZONE_PAGE;
}
static int arena_unmap(void *memory, size_t size)
{
    for (unsigned r = 0; r < ZONE_REGIONS; ++r) {
        struct zone_region *region = &regions[r];
        uintptr_t offset = (uintptr_t)memory - (uintptr_t)region->base;
        size_t bytes = region->pages * ZONE_PAGE;
        if (!region->base || offset >= bytes) continue;
        if (offset % ZONE_PAGE || !size || size > bytes - offset) abort();
        size_t first = offset / ZONE_PAGE, pages = (size + ZONE_PAGE - 1) / ZONE_PAGE;
        for (size_t i = first; i < first + pages; ++i) {
            if (!page_used(region, i)) abort();
            region->bits[i / 8] &= ~(1u << (i % 8));
        }
        region->used -= pages;
        ++pool_generation;
        if (r && !region->used) {
            munmap(region->base - ZONE_PAGE, bytes + ZONE_PAGE);
            memset(region, 0, sizeof(*region));
        }
        return 0;
    }
    abort();
}
#define MMAP(size) arena_map(size, 1)
#define DIRECT_MMAP(size) arena_map(size, 0)
#define MUNMAP(memory, size) arena_unmap(memory, size)
/* Recycled pages contain old data, just like ordinary malloc chunks. */
#define MMAP_CLEARS 0
#define HAVE_MREMAP 0
#define ONLY_MSPACES 1
#define MSPACES 1
#define HAVE_MORECORE 0
#define HAVE_MMAP 1
#define USE_LOCKS 0
#define FOOTERS 1
#define MALLOC_INSPECT_ALL 1
#define NO_MALLINFO 1
#define NO_MALLOC_STATS 1
#define DEFAULT_GRANULARITY (64 * 1024)
#define DEFAULT_MMAP_THRESHOLD (32 * 1024)
#define DEFAULT_TRIM_THRESHOLD MAX_SIZE_T
#define MAX_RELEASE_CHECK_RATE MAX_SIZE_T
#include "../vendor/dlmalloc/dlmalloc.c"

static mspace engine_arena, file_arena, world_arena, render_arena, save_arena, cache_arena;
static mspace sound_arena,model_arena;
static void *cache_backing;
static mspace world_extra_arena;
static void *world_extra_backing;
static size_t world_extra_allocations;
static size_t workspace_allocations;
static size_t world_allocations;
static size_t cache_allocations;
static void (*zone_reclaimer)(void);
static void (*memo_reclaimer)(void);
static void (*sound_reclaimer)(void);
static void (*storage_reclaimer)(void);
static int (*prefetch_reclaimer)(int);
static int zone_reclaiming;
void hlp_zone_set_reclaimer(void (*callback)(void)) { zone_reclaimer=callback; }
void hlp_zone_set_sound_reclaimer(void (*callback)(void)) { sound_reclaimer=callback; }
void hlp_zone_set_storage_reclaimer(void (*callback)(void)) { storage_reclaimer=callback; }
void hlp_zone_set_prefetch_reclaimer(int (*callback)(int)) { prefetch_reclaimer=callback; }
void hlp_zone_set_memo_reclaimer(void (*callback)(void)) { memo_reclaimer=callback; }
/* While the zone reclaimer runs: can freeing blocks of the optional cache
 * arena help the failing request? When that arena is nested in the save
 * workspace its memory never returns to the shared page pool, so only the
 * workspace itself (a save/BSP buffer, or the world arena's borrowed half)
 * benefits. Dropping it for other requests discards caches every frame. */
static int reclaim_cache_helps = 1;
int hlp_zone_reclaim_cache_helps(void) { return reclaim_cache_helps; }
static int reclaim_save_workspace(void)
{
    /* Only the GPU cache borrows the contiguous save arena. Evicting decoded
     * speech or compressed save records in other arenas cannot make this
     * allocation fit, and defeats their reuse on every SaveGameState call. */
    if(!zone_reclaimer||zone_reclaiming)return 0;
    zone_reclaiming=1;zone_reclaimer();zone_reclaiming=0;
    return 1;
}
/* Pressure counters for the state report and the on-device readout. */
unsigned hlp_zone_reclaim_calls,hlp_zone_failures;
static int reclaim_caches(int workspace)
{
    if((!zone_reclaimer&&!sound_reclaimer&&!storage_reclaimer&&!memo_reclaimer)||zone_reclaiming)return 0;
    hlp_zone_reclaim_calls++;
    zone_reclaiming=1;
    if(memo_reclaimer)memo_reclaimer(); /* returns its whole page block */
    if(sound_reclaimer)sound_reclaimer();
    if(storage_reclaimer)storage_reclaimer();
    reclaim_cache_helps=workspace||!cache_backing;
    if(zone_reclaimer)zone_reclaimer();
    reclaim_cache_helps=1;
    zone_reclaiming=0;
    return 1;
}
static int reclaim_optional_caches(void) { return reclaim_caches(0); }

static void *borrow_free_chunk(mspace exclude,size_t size)
{
    /* Segregated lifetimes should not make a required allocation fail while
     * another persistent arena has a suitable free chunk. Borrow only under
     * pressure, without growing the donor or consuming the reserved save
     * workspace. FOOTERS routes the eventual free/realloc to its real owner.
     * World and optional-cache arenas cannot lend: they are reset wholesale. */
    mspace donors[]={engine_arena,render_arena,file_arena,sound_arena,model_arena};
    for(unsigned i=0;i<sizeof(donors)/sizeof(donors[0]);i++){
        mspace donor=donors[i];
        if(!donor||donor==exclude)continue;
        mstate state=(mstate)donor;
        size_t limit=state->footprint_limit;
        /* The public setter rounds up to a mapping granule. Use the exact
         * current footprint here so borrowing cannot create another mapping. */
        state->footprint_limit=state->footprint;
        void *memory=mspace_malloc(donor,size);
        state->footprint_limit=limit;
        if(memory)return memory;
    }
    return NULL;
}

/* Speculative buffers borrow persistent CPU holes. Letting a required block
 * grow its arena while those holes are occupied strands mappings across map
 * changes. Reclaim speculation before growth, not just at final OOM. */
static void *required_cpu_malloc(mspace arena,size_t size)
{
    if(prefetch_reclaimer&&!zone_reclaiming&&prefetch_reclaimer(0)){
        mstate state=(mstate)arena;
        size_t limit=state->footprint_limit;
        state->footprint_limit=state->footprint;
        void *memory=mspace_malloc(arena,size);
        state->footprint_limit=limit;
        if(memory)return memory;
        prefetch_reclaimer(1);
    }
    return mspace_malloc(arena,size);
}

/* Algorithm metadata may use existing holes in persistent CPU arenas, but
 * may neither map more pages nor displace render/save/world caches. A failed
 * optional allocation must also be cheap: no page-pool scan or reclamation. */
void *hlp_zone_algorithm_malloc(size_t size)
{
    mspace donors[]={engine_arena,file_arena,sound_arena,model_arena};
    for(unsigned i=0;i<sizeof donors/sizeof *donors;i++){
        mstate state=(mstate)donors[i];
        if(!state)continue;
        size_t limit=state->footprint_limit;
        state->footprint_limit=state->footprint;
        void *memory=mspace_malloc(state,size);
        state->footprint_limit=limit;
        if(memory)return memory;
    }
    return NULL;
}

int hlp_zone_reserve_save(void)
{
    /* Keep a shared contiguous workspace before textures fragment the page
     * pool. Stock SaveInit needs 2 MiB plus its header; campaign BSP staging
     * needs up to 3.6 MiB. SaveFinish releases its buffer before the next BSP.
     * The renderer opts in; smaller builds do not reserve extra space. */
    if(!save_arena){
        save_arena=create_mspace(4*1024*1024+256*1024,0);
        if(save_arena){
            mspace_track_large_chunks(save_arena,1);
            ((mstate)save_arena)->footprint_limit=((mstate)save_arena)->footprint;
        }
    }
    return save_arena!=NULL;
}

static void *world_workspace_malloc(size_t size)
{
    /* Small BSP/polygon allocations die before the next BSP is read. Lend
     * them at most two MiB of the loading workspace, preserving over two
     * contiguous MiB for a save while this world is still running. This
     * avoids leaving half a four-MiB workspace idle throughout gameplay. */
    if(!save_arena||size>256*1024)return NULL;
    if(!world_extra_arena){
        /* A BSP occupying the front of the workspace must not push this
         * long-lived block into its middle. After the BSP is freed that
         * would leave two holes, neither large enough for SaveInit. */
        if(cache_backing||workspace_allocations)return NULL;
        size_t bytes=2*1024*1024;
        world_extra_backing=mspace_malloc(save_arena,bytes);
        if(!world_extra_backing)return NULL;
        world_extra_arena=create_mspace_with_base(world_extra_backing,bytes,0);
        if(!world_extra_arena){mspace_free(save_arena,world_extra_backing);world_extra_backing=NULL;return NULL;}
        mspace_track_large_chunks(world_extra_arena,1);
        ((mstate)world_extra_arena)->footprint_limit=((mstate)world_extra_arena)->footprint;
    }
    void *memory=mspace_malloc(world_extra_arena,size);
    if(memory)world_extra_allocations++;
    return memory;
}

static void release_empty_world_workspace(void)
{
    if(world_extra_arena&&!world_extra_allocations){
        destroy_mspace(world_extra_arena);world_extra_arena=NULL;
        mspace_free(save_arena,world_extra_backing);world_extra_backing=NULL;
    }
}

static void prepare_world_workspace(void)
{
    /* Reserve the front half before reading a small BSP. Larger BSPs can
     * release this empty reservation and use the whole contiguous region. */
    void *reservation=world_workspace_malloc(1);
    if(reservation){
        mspace_free(world_extra_arena,reservation);
        --world_extra_allocations;
    }
}

void *hlp_zone_cache_malloc(size_t size,size_t capacity)
{
    /* Baking surfaces between streamed model/sound allocations must not
     * scatter an evictable cache over the shared page pool. One region
     * returns as a contiguous run when the last in-flight texture retires. */
    if(!cache_arena){
        size_t bytes=capacity+128*1024;
        if(save_arena){
            /* The contiguous loading workspace is idle during rendering.
             * Lend it to an evictable cache in a nested arena. A save/BSP
             * request retires GPU readers and recovers the whole block. */
            cache_backing=mspace_malloc(save_arena,bytes);
            if(!cache_backing)return NULL;
            cache_arena=create_mspace_with_base(cache_backing,bytes,0);
            if(!cache_arena){mspace_free(save_arena,cache_backing);cache_backing=NULL;return NULL;}
            ((mstate)cache_arena)->footprint_limit=((mstate)cache_arena)->footprint;
        }else cache_arena=create_mspace(bytes,0);
        if(!cache_arena)return NULL;
        mspace_track_large_chunks(cache_arena,1);
    }
    void *memory=mspace_malloc(cache_arena,size);
    if(memory)cache_allocations++;
    return memory;
}

static int reserve_world_arena(void)
{
    /* Grow for this BSP's actual arrays. Reserving the largest map's working
     * set for every level wastes several MiB needed by chapter save files. */
    world_arena = create_mspace(512 * 1024 - 8192, 0);
    if (!world_arena) return 0;
    mspace_track_large_chunks(world_arena, 1);
    return 1;
}

struct free_stats { size_t bytes, largest, blocks; };
static void inspect_free(void *start, void *end, size_t used, void *context)
{
    struct free_stats *stats = context;
    if (!used) {
        size_t size = (char *)end - (char *)start;
        stats->bytes += size;
        if (size > stats->largest) stats->largest = size;
        ++stats->blocks;
    }
}

static void report_failure(mspace arena, size_t request)
{
    hlp_zone_failures++;
    struct free_stats stats = {0};
    mspace_inspect_all(arena, inspect_free, &stats);
    fprintf(stderr, "HLP_HEAP: request=%zu reserved=%zu free=%zu largest=%zu blocks=%zu\n",
            request, mspace_footprint(arena), stats.bytes, stats.largest, stats.blocks);
}

void *hlp_zone_malloc(size_t size)
{
    if (!engine_arena) {
        /* Persistent client state starts together. Map arrays and renderer
         * buffers have independent arenas and can return their pages. */
        engine_arena = create_mspace(8 * 1024 * 1024 - 8192, 0);
        if (!engine_arena) return NULL;
        /* Large blocks remain in the arena and coalesce on free, too. */
        mspace_track_large_chunks(engine_arena, 1);
    }
    void *memory = required_cpu_malloc(engine_arena, size);
    if(!memory&&reclaim_optional_caches())memory=mspace_malloc(engine_arena,size);
    if(!memory)memory=borrow_free_chunk(engine_arena,size);
    if (!memory) report_failure(engine_arena, size);
    return memory;
}

void *hlp_zone_pool_malloc(size_t size, const char *pool)
{
    /* BSP pool names are "^2maps/<name>.bsp^7". Console logging removes
     * those color codes, so the plain printed name is not the actual key. */
    while (pool[0] == '^' && pool[1] >= '0' && pool[1] <= '9') pool += 2;
    if(save_arena&&size<=4*1024*1024&&
       ((size>=2*1024*1024&&!strcmp(pool,"Zone Engine"))||
        (size>=512*1024&&!strcmp(pool,"FileSystem Pool")))){
        void *memory=mspace_malloc(save_arena,size);
        if(!memory&&cache_backing&&reclaim_save_workspace())memory=mspace_malloc(save_arena,size);
        if(!memory&&world_extra_arena&&!world_extra_allocations){
            release_empty_world_workspace();
            memory=mspace_malloc(save_arena,size);
        }
        if(memory){++workspace_allocations;return memory;}
    }
    if(!strcmp(pool,"SoundLib Pool")||!strcmp(pool,"Studio Cache")||
       !strncmp(pool,"models/",7)||!strncmp(pool,"sprites/",8)){
        /* Streamed samples and model data are discarded between levels.
         * Mixing them into the persistent client arena stranded several
         * megabytes in small holes after a sequence of different maps.
         * Animation groups have the same lifetime, including eager loads. */
        mspace *arena=!strcmp(pool,"SoundLib Pool")?&sound_arena:&model_arena;
        if(!*arena){*arena=create_mspace(128*1024-8192,0);if(!*arena)return NULL;}
        void *memory=required_cpu_malloc(*arena,size);
        if(!memory&&reclaim_optional_caches())memory=mspace_malloc(*arena,size);
        if(!memory)memory=borrow_free_chunk(*arena,size);
        if(!memory)report_failure(*arena,size);
        return memory;
    }
    /* Small renderer objects with another lifetime than the map's textures
     * would each pin a 64 KiB texture segment across level changes: decal
     * polygons, and the decal, HUD and menu pictures kept for the session.
     * They fit the free space inside the persistent client arena. */
    if(!strcmp(pool,"Pocket GPU keep")){
        if(size<32*1024)return hlp_zone_malloc(size);
        pool="Pocket GPU";
    }
    if(size<=1024&&!strcmp(pool,"Render Zone"))return hlp_zone_malloc(size);
    if (!strcmp(pool, "ref_soft zone") || !strcmp(pool, "Pocket GPU") || !strcmp(pool, "Pocket GPU cache") || !strcmp(pool, "Render Zone")) {
        /* Map textures must not strand many megabytes between long-lived
         * client allocations. Large pixel buffers return their pages
         * independently; small renderer objects share a compact arena. */
        if (!render_arena) {
            render_arena = create_mspace(256 * 1024 - 8192, 0);
            if (!render_arena) return NULL;
        }
        void *memory = mspace_malloc(render_arena, size);
        if(!memory&&strcmp(pool,"Pocket GPU cache")&&reclaim_optional_caches())memory=mspace_malloc(render_arena,size);
        if(!memory&&strcmp(pool,"Pocket GPU cache"))memory=borrow_free_chunk(render_arena,size);
        if (!memory) report_failure(render_arena, size);
        return memory;
    }
    if (!strncmp(pool, "maps/", 5)) {
        /* BSP arrays die together. Keeping textures and persistent client
         * data out of this arena lets the whole world coalesce on unload. */
        if (!world_arena && !reserve_world_arena()) return NULL;
        void *memory=world_workspace_malloc(size);
        if(!memory)memory=mspace_malloc(world_arena,size);
        if(!memory&&reclaim_caches(1)){
            memory=world_workspace_malloc(size);
            if(!memory)memory=mspace_malloc(world_arena,size);
        }
        if(!memory)memory=borrow_free_chunk(world_arena,size);
        if (!memory) report_failure(world_arena, size);
        /* The engine's model pool still frees borrowed blocks normally.
         * Count only blocks owned by the arena destroyed at world reset. */
        else if(get_mstate_for(mem2chunk(memory))==(mstate)world_arena) ++world_allocations;
        return memory;
    }
    if (strcmp(pool, "FileSystem Pool") &&
        !(size >= 2 * 1024 * 1024 && !strcmp(pool, "Zone Engine")))
        return hlp_zone_malloc(size);
    /* Whole-file staging and save workspaces are short lived. Large blocks
     * use individual page runs so they become reusable immediately;
     * retaining a 4 MiB workspace starves live-map save files of memory. */
    if (!file_arena) {
        file_arena = create_mspace(256 * 1024 - 8192, 0);
        if (!file_arena) return NULL;
        mspace_track_large_chunks(file_arena, 0);
    }
    void *memory = required_cpu_malloc(file_arena, size);
    if(!memory&&reclaim_optional_caches())memory=mspace_malloc(file_arena,size);
    /* A previous heavy map can leave reusable space inside the engine arena
     * while the shared page pool has no large free run. FOOTERS keeps
     * ownership correct when a temporary buffer borrows that free space. */
    if (!memory) memory = hlp_zone_malloc(size);
    if (!memory) {
        report_failure(file_arena, size);
        if(save_arena)report_failure(save_arena,size);
        if(render_arena)report_failure(render_arena,size);
        if(world_arena)report_failure(world_arena,size);
        for(unsigned r=0;r<ZONE_REGIONS;r++)if(regions[r].base)
            fprintf(stderr,"HLP_REGION: slot=%u pages=%zu used=%zu\n",r,regions[r].pages,regions[r].used);
    }
    return memory;
}

void hlp_zone_free(void *memory);
void *hlp_zone_realloc(void *memory, size_t size)
{
    if (!memory) return hlp_zone_malloc(size);
    /* FOOTERS routes frees/reallocations to the block's owning arena. */
    void *result=NULL;
    if(size&&prefetch_reclaimer&&!zone_reclaiming&&prefetch_reclaimer(0)){
        mstate state=get_mstate_for(mem2chunk(memory));
        size_t limit=state->footprint_limit;
        state->footprint_limit=state->footprint;
        result=mspace_realloc(engine_arena,memory,size);
        state->footprint_limit=limit;
        if(result)return result;
        prefetch_reclaimer(1);
    }
    result=mspace_realloc(engine_arena,memory,size);
    if(!result&&reclaim_optional_caches())result=mspace_realloc(engine_arena,memory,size);
    if(!result&&size){
        mstate owner=get_mstate_for(mem2chunk(memory));
        result=borrow_free_chunk(owner,size);
        if(result){
            size_t old_size=mspace_usable_size(memory);
            memcpy(result,memory,old_size<size?old_size:size);
            hlp_zone_free(memory);
        }
    }
    return result;
}

void hlp_zone_free(void *memory)
{
    if (!memory) return;
    mstate owner = get_mstate_for(mem2chunk(memory));
    size_t size = chunksize(mem2chunk(memory));
    if (owner == world_arena) --world_allocations;
    if (owner == world_extra_arena) --world_extra_allocations;
    if (owner == cache_arena) --cache_allocations;
    if (owner == save_arena) --workspace_allocations;
    mspace_free(engine_arena, memory);
    if(owner==world_extra_arena&&!world_extra_allocations){
        destroy_mspace(world_extra_arena);world_extra_arena=NULL;
        mspace_free(save_arena,world_extra_backing);world_extra_backing=NULL;
        return;
    }
    if(owner==cache_arena&&!cache_allocations){
        destroy_mspace(cache_arena);cache_arena=NULL;
        if(cache_backing){mspace_free(save_arena,cache_backing);cache_backing=NULL;}
        return;
    }
    if ((owner == file_arena || owner == render_arena || owner==sound_arena || owner==model_arena) && size >= 32 * 1024)
        release_unused_segments(owner);
}

/* Allocator of the game modules (see GAME_ALLOCATOR in tools/build_hlsdk.py).
 * The big blocks are a map's navigation graph and go with its models. */
void *hlp_game_malloc(size_t size)
{
    if(!size)size=1;
    return size>=4096?hlp_zone_pool_malloc(size,"models/graph"):hlp_zone_malloc(size);
}
void *hlp_game_calloc(size_t count,size_t size)
{
    if(size&&count>SIZE_MAX/size)return NULL;
    void *memory=hlp_game_malloc(count*size);
    if(memory)memset(memory,0,count*size);
    return memory;
}
void *hlp_game_realloc(void *memory,size_t size)
{
    return memory?hlp_zone_realloc(memory,size):hlp_game_malloc(size);
}
void hlp_game_free(void *memory){hlp_zone_free(memory);}
void *hlp_game_new(size_t size){return hlp_game_malloc(size);}
void *hlp_game_new_array(size_t size){return hlp_game_malloc(size);}
void hlp_game_delete(void *memory){hlp_zone_free(memory);}
void hlp_game_delete_array(void *memory){hlp_zone_free(memory);}

size_t hlp_zone_reset_world(void)
{
    if (world_allocations||world_extra_allocations) {
        fprintf(stderr, "HLP_ERROR: world reset with %zu live allocations\n", world_allocations+world_extra_allocations);
        abort();
    }
    size_t released = world_arena ? destroy_mspace(world_arena) : 0;
    world_arena = NULL;
    release_empty_world_workspace();
    /* Return empty growth segments to the shared pool for other lifetimes. */
    if (engine_arena) release_unused_segments(engine_arena);
    if (file_arena) release_unused_segments(file_arena);
    if (render_arena) release_unused_segments(render_arena);
    if (sound_arena) release_unused_segments(sound_arena);
    if (model_arena) release_unused_segments(model_arena);
    /* Establish the next world's small base before FS_LoadFile stages its
     * BSP. Growth mappings are returned in full at the following reset. */
    if (!reserve_world_arena()) {
        fprintf(stderr, "HLP_ERROR: unable to reserve the world arena\n");
        abort();
    }
    prepare_world_workspace();
    return released;
}
/* Page regions currently mapped (at most ZONE_REGIONS). */
unsigned hlp_zone_regions(void)
{
    unsigned n=0;
    for(unsigned r=0;r<ZONE_REGIONS;r++)n+=regions[r].base!=NULL;
    return n;
}
/* Pages mapped from the shared pool (all regions) and each arena's footprint,
 * in KiB. Cheap: no heap walk. */
void hlp_zone_usage(unsigned *pool_used_k,unsigned *pool_reserved_k,unsigned arena_k[8])
{
    size_t used=0,reserved=0;
    for(unsigned r=0;r<ZONE_REGIONS;r++)if(regions[r].base){used+=regions[r].used;reserved+=regions[r].pages;}
    *pool_used_k=(unsigned)(used*ZONE_PAGE/1024);*pool_reserved_k=(unsigned)(reserved*ZONE_PAGE/1024);
    mspace arenas[8]={engine_arena,render_arena,world_arena,file_arena,sound_arena,model_arena,save_arena,cache_arena};
    for(unsigned i=0;i<8;i++)arena_k[i]=arenas[i]?(unsigned)(mspace_footprint(arenas[i])/1024):0;
}
#ifdef HLP_ZONE_TESTING
size_t hlp_zone_test_engine_footprint(void){return mspace_footprint(engine_arena);}
#endif
