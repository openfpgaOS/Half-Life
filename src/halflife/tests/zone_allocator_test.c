/* SPDX-License-Identifier: MIT-0 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void *hlp_zone_malloc(size_t size);
void *hlp_zone_algorithm_malloc(size_t size);
void *hlp_zone_pool_malloc(size_t size, const char *pool);
void *hlp_zone_realloc(void *memory, size_t size);
void hlp_zone_free(void *memory);
size_t hlp_zone_reset_world(void);
void hlp_zone_set_reclaimer(void (*callback)(void));
void hlp_zone_set_prefetch_reclaimer(int (*callback)(int));
size_t hlp_zone_test_engine_footprint(void);
int hlp_zone_reserve_save(void);
void *hlp_zone_cache_malloc(size_t size,size_t capacity);
void *hlp_game_calloc(size_t count,size_t size);
void *hlp_game_realloc(void *memory,size_t size);
void hlp_game_free(void *memory);
void *hlp_game_new_array(size_t size);
void hlp_game_delete_array(void *memory);
void *hlp_zone_optional_pages(size_t bytes);
void hlp_zone_optional_pages_free(void *memory,size_t bytes);
void hlp_zone_set_memo_reclaimer(void (*callback)(void));
extern unsigned hlp_zone_map_failures;
#define MEMO_BYTES (350u*1024)
static void *memo_block;
static unsigned memo_reclaims;
static void reclaim_memo(void)
{
    ++memo_reclaims;
    hlp_zone_optional_pages_free(memo_block,MEMO_BYTES);memo_block=NULL;
    hlp_zone_set_memo_reclaimer(NULL);
}
static void *discardable;
static unsigned reclaims;
static void *speculative;
static unsigned prefetch_reclaims;
static int reclaim_prefetch(int discard)
{
    int present=speculative!=NULL;
    if(discard&&present){hlp_zone_free(speculative);speculative=NULL;prefetch_reclaims++;}
    return present;
}
static void reclaim(void)
{
    ++reclaims;
    hlp_zone_free(discardable);discardable=NULL;
}

int main(void)
{
    /* Optional metadata cannot create an arena or map a new page. */
    assert(!hlp_zone_algorithm_malloc(16));
    unsigned char *anchor=hlp_zone_malloc(1000);assert(anchor);memset(anchor,0x62,1000);
    size_t footprint=hlp_zone_test_engine_footprint();
    hlp_zone_set_prefetch_reclaimer(reclaim_prefetch);
    speculative=hlp_zone_algorithm_malloc(256*1024);assert(speculative);
    void *needed=hlp_zone_malloc(8*1024*1024-64*1024);
    assert(needed&&!speculative&&prefetch_reclaims==1&&hlp_zone_test_engine_footprint()==footprint);
    hlp_zone_free(needed);
    needed=hlp_zone_malloc(8*1024*1024-512*1024);assert(needed);memset(needed,0x18,65536);
    speculative=hlp_zone_algorithm_malloc(256*1024);assert(speculative);
    needed=hlp_zone_realloc(needed,8*1024*1024-64*1024);
    assert(needed&&!speculative&&prefetch_reclaims==2&&hlp_zone_test_engine_footprint()==footprint);
    for(unsigned i=0;i<65536;i++)assert(((unsigned char *)needed)[i]==0x18);
    for(unsigned i=0;i<1000;i++)assert(anchor[i]==0x62);
    hlp_zone_free(needed);hlp_zone_free(anchor);hlp_zone_set_prefetch_reclaimer(NULL);
    puts("Speculative buffers: reclaim before malloc/realloc mapping growth, required contents preserved");
    /* Long-lived engine blocks must survive reuse of large file buffers,
     * including realloc/free routed through the block's owning arena. */
    unsigned char *persistent[512];
    for (unsigned i = 0; i < 512; ++i) {
        persistent[i] = hlp_zone_malloc(1000 + i * 31);
        assert(persistent[i]);
        memset(persistent[i], i, 1000 + i * 31);
    }
    /* A huge optional request must fail even when the host has spare RAM;
     * small requests can borrow existing CPU holes and survive map resets. */
    assert(!hlp_zone_algorithm_malloc(32*1024*1024));
    unsigned char *algorithm=hlp_zone_algorithm_malloc(8192);
    assert(algorithm);memset(algorithm,0x2b,8192);
    for (unsigned round = 0; round < 32; ++round) {
        size_t size = 3000000 + round * 1000;
        unsigned char *file = hlp_zone_pool_malloc(size, "FileSystem Pool");
        unsigned char *texture = hlp_zone_pool_malloc(262144, "ref_soft zone");
        unsigned char *model = hlp_zone_pool_malloc(2100000, "^2maps/test.bsp^7");
        unsigned char *large_model = hlp_zone_pool_malloc(7000000, "^2maps/test.bsp^7");
        unsigned char *sound=hlp_zone_pool_malloc(2100000,"SoundLib Pool");
        unsigned char *studio=hlp_zone_pool_malloc(2100000,"models/test.mdl");
        unsigned char *animations=hlp_zone_pool_malloc(437572,"Studio Cache");
        assert(file && texture && model && large_model && sound && studio && animations);
        memset(animations,0xa3,437572);
        memset(sound,0x93,2100000);memset(studio,0x14,2100000);
        memset(texture, 0x72, 262144);
        memset(large_model, 0x33, 7000000);
        memset(file, 0xa5, size);
        memset(model, 0x5a, 2100000);
        /* A block that takes most of what is left must not disturb the rest,
         * live or freed around it. */
        unsigned char *overflow = hlp_zone_pool_malloc(10 * 1024 * 1024, "FileSystem Pool");
        assert(overflow);
        for (size_t j = 0; j < 10 * 1024 * 1024; j += 4096) overflow[j] = 0x49;
        file = hlp_zone_realloc(file, size + 100000);
        assert(file);
        for (size_t j = 0; j < size; j += 127) assert(file[j] == 0xa5);
        for (size_t j = 0; j < 2100000; j += 127) assert(model[j] == 0x5a);
        hlp_zone_free(model);
        for (size_t j = 0; j < 7000000; j += 127) assert(large_model[j] == 0x33);
        hlp_zone_free(large_model);
        for(unsigned j=0;j<2100000;j+=127)assert(sound[j]==0x93&&studio[j]==0x14);
        hlp_zone_free(sound);hlp_zone_free(studio);
        for(unsigned j=0;j<437572;j+=127)assert(animations[j]==0xa3);
        hlp_zone_free(animations);
        /* All mappings of a colored BSP pool must actually be reclaimed,
         * including growth segments, while engine/file allocations survive. */
        assert(hlp_zone_reset_world() >= 9100000);
        for (size_t j = 0; j < size; j += 127) assert(file[j] == 0xa5);
        for (size_t j = 0; j < 262144; j += 127) assert(texture[j] == 0x72);
        for (size_t j = 0; j < 10 * 1024 * 1024; j += 4096) assert(overflow[j] == 0x49);
        hlp_zone_free(overflow);
        hlp_zone_free(texture);
        hlp_zone_free(file);
    }
    for (unsigned i = 0; i < 512; ++i) {
        for (size_t j = 0; j < 1000 + i * 31; ++j)
            assert(persistent[i][j] == (unsigned char)i);
        hlp_zone_free(persistent[i]);
    }
    for(unsigned i=0;i<8192;i++)assert(algorithm[i]==0x2b);
    hlp_zone_free(algorithm);
    hlp_zone_free(NULL);
    /* Small cache metadata and large pixels share one reclaimable region;
     * freeing either first must leave the other's contents intact. */
    for(unsigned round=0;round<4;round++){
        unsigned char *meta=hlp_zone_cache_malloc(4096,4*1024*1024);
        unsigned char *pixels=hlp_zone_cache_malloc(3*1024*1024,4*1024*1024);
        assert(meta&&pixels);memset(meta,0x36,4096);memset(pixels,0x87,3*1024*1024);
        hlp_zone_free(meta);
        for(unsigned j=0;j<3*1024*1024;j+=127)assert(pixels[j]==0x87);
        hlp_zone_free(pixels);
    }
    /* Fill the pool, then recover a required allocation by
     * releasing an optional renderer cache. Retained data must survive. */
    void *full[8];
    unsigned occupied=0;
    while(occupied<8){
        full[occupied]=hlp_zone_pool_malloc(4*1024*1024,"Pocket GPU cache");
        if(!full[occupied])break;
        memset(full[occupied],occupied+1,4096);occupied++;
    }
    assert(occupied>=6);
    /* Exhaust remaining renderer chunks/pages without invoking borrowing.
     * A required texture must then reuse another arena's free space, and
     * keep its contents through realloc and owner-routed free. */
    void *slack[4096];unsigned nslack=0;
    while(nslack<4096){
        slack[nslack]=hlp_zone_pool_malloc(16384,"Pocket GPU cache");
        if(!slack[nslack])break;
        memset(slack[nslack],0x4d,16384);nslack++;
    }
    assert(nslack>0&&nslack<4096);
    unsigned char *borrowed=hlp_zone_pool_malloc(16384,"Pocket GPU");
    assert(borrowed);memset(borrowed,0x91,16384);
    borrowed=hlp_zone_realloc(borrowed,32768);
    assert(borrowed);
    for(unsigned j=0;j<16384;j++)assert(borrowed[j]==0x91);
    unsigned char *borrowed_world=hlp_zone_pool_malloc(2*1024*1024,"^2maps/borrowed.bsp^7");
    assert(borrowed_world);memset(borrowed_world,0x64,2*1024*1024);
    hlp_zone_free(borrowed_world);
    assert(hlp_zone_reset_world()>=500000);
    for(unsigned j=0;j<16384;j++)assert(borrowed[j]==0x91);
    hlp_zone_free(borrowed);
    for(unsigned i=0;i<nslack;i++){
        for(unsigned j=0;j<16384;j+=127)assert(((unsigned char *)slack[i])[j]==0x4d);
        hlp_zone_free(slack[i]);
    }
    discardable=full[occupied-1];hlp_zone_set_reclaimer(reclaim);
    void *required=hlp_zone_pool_malloc(4*1024*1024,"FileSystem Pool");
    assert(required&&reclaims==1&&!discardable);
    for(unsigned i=0;i+1<occupied;i++){
        for(unsigned j=0;j<4096;j++)assert(((unsigned char *)full[i])[j]==i+1);
        hlp_zone_free(full[i]);
    }
    hlp_zone_set_reclaimer(NULL);hlp_zone_free(required);
    /* Texture fragmentation must not consume the contiguous transition
     * workspace reserved at renderer initialization. Fill the remaining
     * pool and exercise repeated save/free cycles under pressure. */
    assert(hlp_zone_reserve_save());
    /* The renderer can occupy the reserved workspace between level loads.
     * A required BSP allocation must retire that cache, recover the same
     * contiguous space and leave unrelated live buffers untouched. */
    discardable=hlp_zone_cache_malloc(3900000,4*1024*1024);
    assert(discardable);memset(discardable,0x63,3900000);
    unsigned before_reclaims=reclaims;
    hlp_zone_set_reclaimer(reclaim);
    unsigned char *bsp=hlp_zone_pool_malloc(3900000,"FileSystem Pool");
    assert(bsp&&!discardable&&reclaims==before_reclaims+1);
    memset(bsp,0x71,3900000);hlp_zone_free(bsp);
    hlp_zone_set_reclaimer(NULL);
    unsigned char *world_scratch[8];
    for(unsigned i=0;i<8;i++){
        world_scratch[i]=hlp_zone_pool_malloc(200000,"maps/workspace.bsp");
        assert(world_scratch[i]);memset(world_scratch[i],0x19+i,200000);
    }
    /* World data may use only half the workspace. A smaller lighting cache
     * shares the rest, but a save must be able to evict it without touching
     * that live world; freeing the world restores full BSP capacity. */
    assert(!hlp_zone_cache_malloc(1000,4*1024*1024));
    discardable=hlp_zone_cache_malloc(1500000,2*1024*1024);
    assert(discardable);memset(discardable,0x25,1500000);
    hlp_zone_set_reclaimer(reclaim);
    unsigned char *live_save=hlp_zone_pool_malloc(2*1024*1024+2048,"Zone Engine");
    assert(live_save&&!discardable);memset(live_save,0x77,2*1024*1024+2048);
    for(unsigned i=0;i<8;i++){
        for(unsigned j=0;j<200000;j+=127)assert(world_scratch[i][j]==0x19+i);
        hlp_zone_free(world_scratch[i]);
    }
    assert(hlp_zone_reset_world()>=500000);
    for(unsigned j=0;j<2*1024*1024+2048;j+=127)assert(live_save[j]==0x77);
    hlp_zone_free(live_save);hlp_zone_set_reclaimer(NULL);
    bsp=hlp_zone_pool_malloc(3900000,"FileSystem Pool");
    assert(bsp);memset(bsp,0x71,3900000);hlp_zone_free(bsp);
    unsigned filled=0;
    while(filled<8){
        full[filled]=hlp_zone_pool_malloc(4*1024*1024,"Pocket GPU cache");
        if(!full[filled])break;
        memset(full[filled],0x73,4096);filled++;
    }
    assert(filled>=6);
    /* Loading a small BSP and building its world at the same time must not
     * split the reserved save capacity. The pool has no other space here. */
    assert(hlp_zone_reset_world()>=500000);
    unsigned char *small_bsp=hlp_zone_pool_malloc(1200000,"FileSystem Pool");
    unsigned char *live_world=hlp_zone_pool_malloc(200000,"maps/transition.bsp");
    assert(small_bsp&&live_world);memset(live_world,0x94,200000);
    hlp_zone_free(small_bsp);
    live_save=hlp_zone_pool_malloc(2*1024*1024+2048,"Zone Engine");
    assert(live_save);memset(live_save,0x17,2*1024*1024+2048);
    for(unsigned j=0;j<200000;j+=127)assert(live_world[j]==0x94);
    hlp_zone_free(live_save);hlp_zone_free(live_world);
    assert(hlp_zone_reset_world()>=500000);
    for(unsigned i=0;i<8;i++){
        unsigned char *save=hlp_zone_pool_malloc(2*1024*1024+2048,"Zone Engine");
        assert(save);memset(save,0xa5,2*1024*1024+2048);hlp_zone_free(save);
        unsigned char *staging=hlp_zone_pool_malloc(1024000,"FileSystem Pool");
        assert(staging);memset(staging,0x6a,1024000);hlp_zone_free(staging);
        staging=hlp_zone_pool_malloc(3900000,"FileSystem Pool");
        assert(staging);memset(staging,0x82,3900000);hlp_zone_free(staging);
    }
    for(unsigned i=0;i<filled;i++){
        for(unsigned j=0;j<4096;j++)assert(((unsigned char *)full[i])[j]==0x73);
        hlp_zone_free(full[i]);
    }
    /* Game modules use the same pool; new[] of a zero size is a valid block. */
    unsigned char *graph=hlp_game_calloc(1024,88);assert(graph);
    for(unsigned i=0;i<1024*88;i++)assert(!graph[i]);
    graph[5]=7;graph=hlp_game_realloc(graph,200000);assert(graph&&graph[5]==7);hlp_game_free(graph);
    void *empty=hlp_game_new_array(0);assert(empty);hlp_game_delete_array(empty);
    assert(!hlp_game_calloc((size_t)-1/2,4));
    puts("Pocket arenas: repeated large buffers, separate lifetimes and realloc routing passed");
    /* Optional memo storage: granted only with room to spare, never counted
     * as a mapping failure, and handed back when a required block runs short. */
    memo_block=hlp_zone_optional_pages(MEMO_BYTES);assert(memo_block);
    memset(memo_block,0x3c,MEMO_BYTES);
    hlp_zone_set_memo_reclaimer(reclaim_memo);
    void *blocks[64];unsigned held=0;
    while(held<64){
        blocks[held]=hlp_zone_pool_malloc(1024*1024,"FileSystem Pool");
        if(!blocks[held])break;
        memset(blocks[held],0x5d,4096);held++;
        if(memo_reclaims)break;
    }
    assert(held&&memo_reclaims==1&&!memo_block&&blocks[held-1]); /* the short request got the pages */
    unsigned failures=hlp_zone_map_failures;
    void *refused=NULL;
    for(unsigned i=0;i<held&&!refused;i++){
        refused=hlp_zone_optional_pages(MEMO_BYTES);
        if(refused)break;
        hlp_zone_free(blocks[--held]);
    }
    assert(hlp_zone_map_failures==failures); /* refusals are not failures */
    if(refused)hlp_zone_optional_pages_free(refused,MEMO_BYTES);
    while(held)hlp_zone_free(blocks[--held]);
    memo_block=hlp_zone_optional_pages(MEMO_BYTES);assert(memo_block);
    hlp_zone_optional_pages_free(memo_block,MEMO_BYTES);
    puts("Optional memo pages: room rule, no counted failures, reclaimed for required blocks passed");
    return 0;
}
