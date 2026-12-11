/* SPDX-License-Identifier: MIT-0 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MAX_QPATH 64
typedef struct {size_t size;unsigned char buffer[];} wavdata_t;
typedef struct {char name[MAX_QPATH];wavdata_t *cache;} sfx_t;
typedef struct {wavdata_t *data;} channel_t;
static channel_t channels[8];
static struct {channel_t *channels;int total_channels;} snd={channels,8};
static unsigned created,released;
static const wavdata_t *pinned;
int HLP_HWAudioPins(const wavdata_t *wave){return wave==pinned;}
static void FS_FreeSound(wavdata_t *data){assert(data);released++;free(data);}
#include "../src/xash/pocket_sound_cache.inc"
static sfx_t sound(unsigned id,size_t size)
{
    sfx_t s={0};snprintf(s.name,sizeof(s.name),"word/%u",id);
    s.cache=malloc(sizeof(*s.cache)+size);assert(s.cache);created++;
    s.cache->size=size;memset(s.cache->buffer,id,size);return s;
}
int main(void)
{
    sfx_t first=sound(1,32768);wavdata_t *data=first.cache;
    HLP_SoundCacheRetire(&first);assert(!first.cache);
    first.cache=HLP_SoundCacheTake(first.name);assert(first.cache==data);
    assert(!HLP_SoundCacheTake(first.name));
    for(size_t i=0;i<data->size;i++)assert(data->buffer[i]==1);
    channels[3].data=data;
    HLP_SoundCacheRetire(&first);assert(first.cache==data&&!hlp_sound_cache_bytes);
    channels[3].data=NULL;HLP_SoundCacheRetire(&first);assert(!first.cache);
    first.cache=HLP_SoundCacheTake(first.name);pinned=first.cache;
    HLP_SoundCacheRetire(&first);assert(first.cache==pinned);
    pinned=NULL;HLP_SoundCacheRetire(&first);assert(!first.cache);
    /* Capacity and LRU order, including generation wrap. */
    hlp_sound_cache_age=UINT32_MAX-3;
    for(unsigned i=2;i<50;i++){
        sfx_t s=sound(i,20000);HLP_SoundCacheRetire(&s);
        assert(!s.cache&&hlp_sound_cache_bytes<=HLP_SOUND_CACHE_BYTES);
    }
    assert(!HLP_SoundCacheTake("word/1"));
    data=HLP_SoundCacheTake("word/49");assert(data&&data->buffer[100]==49);FS_FreeSound(data);
    HLP_SoundCacheClear();assert(!hlp_sound_cache_bytes&&created==released);
    for(unsigned i=0;i<40;i++){sfx_t s=sound(i,0);HLP_SoundCacheRetire(&s);}
    assert(!HLP_SoundCacheTake("word/0"));
    HLP_SoundCacheClear();
    sfx_t large=sound(99,HLP_SOUND_CACHE_BYTES);HLP_SoundCacheRetire(&large);
    assert(!large.cache&&!hlp_sound_cache_bytes&&created==released);
    assert(!HLP_SoundCacheTake("word/49"));
    puts("Sound cache: ownership, PCM parity, live-channel protection, byte/slot bounds, LRU wrap and reset passed");
}
