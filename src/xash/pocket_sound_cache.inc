/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Only retired sentence words live here. Taking a word transfers ownership
 * back to sfx->cache, preserving the engine's existing IN_CACHE semantics.
 * The archive is immutable during a level; map/registration teardown drops
 * every entry. Allocation pressure may discard all entries at any time. */
#define HLP_SOUND_CACHE_BYTES (256u * 1024u)
#define HLP_SOUND_CACHE_SLOTS 32
static struct {
    char name[MAX_QPATH];
    wavdata_t *data;
    unsigned age;
} hlp_sound_cache[HLP_SOUND_CACHE_SLOTS];
static size_t hlp_sound_cache_bytes;
static unsigned hlp_sound_cache_age,hlp_sound_cache_hits,hlp_sound_cache_evictions;

static void hlp_sound_cache_drop(unsigned i)
{
    wavdata_t *data=hlp_sound_cache[i].data;
    if(!data)return;
    hlp_sound_cache_bytes-=sizeof(*data)+data->size;
    hlp_sound_cache[i].data=NULL;
    FS_FreeSound(data);
    hlp_sound_cache_evictions++;
}
void HLP_SoundCacheClear(void)
{
    for(unsigned i=0;i<HLP_SOUND_CACHE_SLOTS;i++)hlp_sound_cache_drop(i);
}
wavdata_t *HLP_SoundCacheTake(const char *name)
{
    for(unsigned i=0;i<HLP_SOUND_CACHE_SLOTS;i++){
        wavdata_t *data=hlp_sound_cache[i].data;
        if(data&&!strcmp(hlp_sound_cache[i].name,name)){
            hlp_sound_cache[i].data=NULL;
            hlp_sound_cache_bytes-=sizeof(*data)+data->size;
            hlp_sound_cache_hits++;
            return data;
        }
    }
    return NULL;
}
int HLP_SoundCacheContains(const char *name)
{
    for(unsigned i=0;i<HLP_SOUND_CACHE_SLOTS;i++)
        if(hlp_sound_cache[i].data&&!strcmp(hlp_sound_cache[i].name,name))return 1;
    return 0;
}
void HLP_SoundCacheRetire(sfx_t *sfx)
{
    wavdata_t *data=sfx->cache;
    if(!data)return;
    extern int HLP_HWAudioPins(const wavdata_t *);
    if(HLP_HWAudioPins(data))return;
    /* Another channel can still own this word. Leave its normal engine cache
     * intact; optional eviction must never free memory used by playback. */
    for(int i=0;i<snd.total_channels;i++)if(snd.channels[i].data==data)return;
    sfx->cache=NULL;
    size_t bytes=sizeof(*data)+data->size;
    if(bytes>HLP_SOUND_CACHE_BYTES){FS_FreeSound(data);return;}
    for(;;){
        unsigned oldest=0,empty=HLP_SOUND_CACHE_SLOTS;
        for(unsigned i=0;i<HLP_SOUND_CACHE_SLOTS;i++){
            if(!hlp_sound_cache[i].data){empty=i;continue;}
            if(!hlp_sound_cache[oldest].data||
               (unsigned)(hlp_sound_cache_age-hlp_sound_cache[i].age)>
               (unsigned)(hlp_sound_cache_age-hlp_sound_cache[oldest].age))oldest=i;
        }
        if(empty<HLP_SOUND_CACHE_SLOTS&&hlp_sound_cache_bytes+bytes<=HLP_SOUND_CACHE_BYTES){
            memcpy(hlp_sound_cache[empty].name,sfx->name,sizeof(sfx->name));
            hlp_sound_cache[empty].data=data;
            hlp_sound_cache[empty].age=++hlp_sound_cache_age;
            hlp_sound_cache_bytes+=bytes;
            return;
        }
        hlp_sound_cache_drop(oldest);
    }
}
