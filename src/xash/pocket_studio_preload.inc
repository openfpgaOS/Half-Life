/* SPDX-License-Identifier: GPL-3.0-or-later
 * Warm complete animation groups during registration, using the same cache
 * read by both server hull animation and the client StudioModelRenderer.
 * A level budget and allocator headroom test keep this optional. */
static unsigned hlp_studio_preloaded;
#define HLP_STUDIO_HINTS 24
static struct { model_t *model; int group; } hlp_studio_hints[HLP_STUDIO_HINTS];
static unsigned hlp_studio_hint_count,hlp_studio_hint_next,hlp_studio_hint_wait;
void HLP_StudioPreloadReset(void)
{
    extern void HLP_VisualPoseReset(void);
    extern void HLP_RigidPoseReset(void);
    extern void hlp_vfs_prefetch_cancel(void);
    extern void HLP_PrefetchLevelReset(void);
    HLP_PrefetchLevelReset();
    HLP_VisualPoseReset();HLP_RigidPoseReset();hlp_vfs_prefetch_cancel();
    hlp_studio_preloaded=hlp_studio_hint_count=hlp_studio_hint_next=hlp_studio_hint_wait=0;
}
void HLP_StudioPrefetchTick(void)
{
    /* One group at a time: read it in the background, then keep it like the
     * groups loaded with the level. A copy of the raw bytes alone could be
     * pushed out by sounds before its character needed it. */
    extern int hlp_vfs_prefetch_idle(void);
    extern int HLP_ZoneCanWarm(size_t);
    if(hlp_studio_hint_next==hlp_studio_hint_count)return;
    if(!hlp_studio_hint_wait&&!hlp_vfs_prefetch_idle())return;
    unsigned i=hlp_studio_hint_next;
    if(hlp_studio_hint_wait++>120){hlp_studio_hint_next++;hlp_studio_hint_wait=0;return;}
    model_t *model=hlp_studio_hints[i].model;
    cache_user_t *sequences=(void *)model->submodels;
    int group=hlp_studio_hints[i].group;
    studiohdr_t *hdr=model->cache.data;
    if(!hdr||(sequences&&Mod_CacheCheck(sequences+group))){hlp_studio_hint_next++;hlp_studio_hint_wait=0;return;}
    mstudioseqgroup_t *groups=(void *)((byte *)hdr+hdr->seqgroupindex);
    char name[sizeof groups[group].name];
    Q_strncpy(name,groups[group].name,sizeof name);COM_FixSlashes(name);
    extern int hlp_filesystem_HLP_PrefetchAsset(const char *,int);
    int ready=hlp_filesystem_HLP_PrefetchAsset(name,3);
    if(ready==0){hlp_filesystem_HLP_PrefetchAsset(name,1);return;}
    fs_offset_t bytes=ready>0?FS_FileSize(name,false):0;
    if(bytes>0&&HLP_ZoneCanWarm(bytes)){
        if(!sequences){
            sequences=Mem_Calloc(com_studiocache,MAXSTUDIOGROUPS*sizeof(*sequences));
            model->submodels=(void *)sequences;
        }
        Mod_LoadCacheFile(name,sequences+group);
    }
    hlp_studio_hint_next++;hlp_studio_hint_wait=0;
}
unsigned HLP_StudioPreloadBytes(void){return hlp_studio_preloaded;}
void HLP_StudioPreloadModel(model_t *model)
{
    if(!model||model->type!=mod_studio||!model->cache.data)return;
    studiohdr_t *hdr=model->cache.data;
    if(hdr->numseqgroups<2||hdr->numseqgroups>MAXSTUDIOGROUPS||
       hdr->seqgroupindex<0||hdr->seqgroupindex>hdr->length||
       (unsigned)(hdr->length-hdr->seqgroupindex)/sizeof(mstudioseqgroup_t)<(unsigned)hdr->numseqgroups)return;
    mstudioseqgroup_t *groups=(void *)((byte *)hdr+hdr->seqgroupindex);
    extern int HLP_ZoneCanPreload(size_t);
    for(int i=1;i<hdr->numseqgroups;i++){
        cache_user_t *sequences=(void *)model->submodels;
        if(sequences&&Mod_CacheCheck(sequences+i))continue;
        /* Use the client renderer's actual name/search order. Missing files
         * remain ordinary demand-load errors; a hint must not abort startup. */
        if(!memchr(groups[i].name,0,sizeof groups[i].name))continue;
        char name[sizeof groups[i].name];
        Q_strncpy(name,groups[i].name,sizeof name);COM_FixSlashes(name);
        fs_offset_t bytes=FS_FileSize(name,false);
        if(bytes<=0)continue;
        if(bytes>1024*1024-hlp_studio_preloaded||!HLP_ZoneCanPreload(bytes)){
            /* Startup warming remains preferable. For skipped groups, keep
             * a finite, low-priority queue; never scan every model per frame. */
            if(bytes<=256*1024&&hlp_studio_hint_count<HLP_STUDIO_HINTS){
                unsigned j;
                for(j=0;j<hlp_studio_hint_count;j++)
                    if(hlp_studio_hints[j].model==model&&hlp_studio_hints[j].group==i)break;
                if(j==hlp_studio_hint_count){
                    hlp_studio_hints[j].model=model;hlp_studio_hints[j].group=i;hlp_studio_hint_count++;
                }
            }
            continue;
        }
        if(!sequences){
            sequences=Mem_Calloc(com_studiocache,MAXSTUDIOGROUPS*sizeof(*sequences));
            model->submodels=(void *)sequences;
        }
        Mod_LoadCacheFile(name,sequences+i);
        hlp_studio_preloaded+=bytes;
    }
}
