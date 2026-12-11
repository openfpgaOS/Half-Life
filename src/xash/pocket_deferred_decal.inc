/* SPDX-License-Identifier: GPL-3.0-or-later
 * The first use of a decal read its picture from SD inside the frame. Ask for
 * it in the background instead and place the mark when it has arrived, a few
 * frames later. CL_DecalIndex hands out a marked id for such a decal; the only
 * consumer of that value is CL_FireCustomDecal, which queues the mark. */
#define HLP_DECAL_PENDING 0x40000000
#define HLP_DECAL_QUEUE 32
static struct { int id,entity,model,flags; unsigned attempts; float scale; vec3_t pos; } hlp_decals[HLP_DECAL_QUEUE];
static unsigned hlp_decal_count;
static int hlp_decal_replaying;
extern int HLP_PrefetchEnabled(void);
extern int hlp_filesystem_HLP_PrefetchAsset(const char *,int);
static int hlp_decal_waits(int id)
{
    if(hlp_decal_replaying||cls.state!=ca_active||!HLP_PrefetchEnabled()||!host.draw_decals[id][0]||
       Mod_AllowMaterials()||ref.dllFuncs.GL_FindTexture(host.draw_decals[id]))return 0;
    char name[MAX_QPATH+8];
    Q_snprintf(name,sizeof name,"%s.mip",host.draw_decals[id]);
    if(hlp_filesystem_HLP_PrefetchAsset(name,3)!=0)return 0; /* ready, or not readable ahead */
    hlp_filesystem_HLP_PrefetchAsset(name,1);
    return hlp_filesystem_HLP_PrefetchAsset(name,3)==0;
}
static int hlp_decal_load(int id)
{
    hlp_decal_replaying=1;
    int texture=CL_DecalIndex(id);
    hlp_decal_replaying=0;
    return texture;
}
/* Returns the texture to draw with now, or 0 when the mark was queued. */
static int hlp_decal_queue(int texture,int entity,int model,const float *pos,int flags,float scale)
{
    int id=texture&~HLP_DECAL_PENDING;
    if(hlp_decal_count==HLP_DECAL_QUEUE)return hlp_decal_load(id);
    hlp_decals[hlp_decal_count].id=id;hlp_decals[hlp_decal_count].entity=entity;
    hlp_decals[hlp_decal_count].model=model;hlp_decals[hlp_decal_count].flags=flags;
    hlp_decals[hlp_decal_count].scale=scale;hlp_decals[hlp_decal_count].attempts=0;
    VectorCopy(pos,hlp_decals[hlp_decal_count].pos);hlp_decal_count++;
    return 0;
}
void HLP_DeferredDecalTick(void)
{
    if(cls.state!=ca_active){hlp_decal_count=0;return;}
    unsigned kept=0;
    for(unsigned i=0;i<hlp_decal_count;i++){
        /* Order is kept, so overlapping marks stack as they were made. After
         * 60 frames the original loader decides about a missing picture. */
        if(kept||(hlp_decals[i].attempts++<60&&hlp_decal_waits(hlp_decals[i].id))){
            if(kept!=i)hlp_decals[kept]=hlp_decals[i];
            kept++;continue;
        }
        int texture=hlp_decal_load(hlp_decals[i].id);
        ref.dllFuncs.R_DecalShoot(texture,hlp_decals[i].entity,hlp_decals[i].model,
            hlp_decals[i].pos,hlp_decals[i].flags,hlp_decals[i].scale);
    }
    hlp_decal_count=kept;
}
