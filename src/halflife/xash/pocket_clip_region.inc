/* SPDX-License-Identifier: GPL-3.0-or-later
 * The same short traces also ask for the solid entities around them. While
 * nothing is linked or unlinked, the ones near the first trace serve the
 * next, in the order of the upstream walk. Every test on them stays live. */
#define HLP_CLIP_NEAR 32
static unsigned hlp_clip_serial=~0u;
static float hlp_clip_lo[3],hlp_clip_hi[3];
static edict_t *hlp_clip_near[HLP_CLIP_NEAR];
static int hlp_clip_count; /* -1: too many, walk */
static void hlp_clip_gather(areanode_t *node)
{
    for(link_t *l=node->solid_edicts.next;l!=&node->solid_edicts;l=l->next){
        edict_t *touch=EDICT_FROM_AREA(l);
        if(touch->v.solid!=SOLID_TRIGGER&&!BoundsIntersect(hlp_clip_lo,hlp_clip_hi,touch->v.absmin,touch->v.absmax))continue;
        if(hlp_clip_count==HLP_CLIP_NEAR||hlp_clip_count<0){hlp_clip_count=-1;return;}
        hlp_clip_near[hlp_clip_count++]=touch;
    }
    if(node->axis==-1)return;
    if(hlp_clip_hi[node->axis]>node->dist)hlp_clip_gather(node->children[0]);
    if(hlp_clip_lo[node->axis]<node->dist)hlp_clip_gather(node->children[1]);
}
/* 1: done. The caller has checked that its bounds test has no side effects. */
static int hlp_clip_region(moveclip_t *clip)
{
    const float *lo=clip->boxmins,*hi=clip->boxmaxs;
    if(hlp_clip_serial!=hlp_link_serial||
       !(lo[0]>=hlp_clip_lo[0]&&hi[0]<=hlp_clip_hi[0]&&lo[1]>=hlp_clip_lo[1]&&hi[1]<=hlp_clip_hi[1]&&
         lo[2]>=hlp_clip_lo[2]&&hi[2]<=hlp_clip_hi[2])){
        if(!(hi[0]-lo[0]<=192)||!(hi[1]-lo[1]<=192)||!(hi[2]-lo[2]<=192))return 0;
        for(int k=0;k<3;k++){hlp_clip_lo[k]=lo[k]-64;hlp_clip_hi[k]=hi[k]+64;}
        hlp_clip_serial=hlp_link_serial;hlp_clip_count=0;
        hlp_clip_gather(sv_areanodes);
    }
    if(hlp_clip_count<0)return 0;
    for(int i=0;i<hlp_clip_count;i++){
        edict_t *touch=hlp_clip_near[i];
        if(touch->v.solid!=SOLID_TRIGGER&&!BoundsIntersect(lo,hi,touch->v.absmin,touch->v.absmax))continue;
        if(!SV_ClipToEntity(touch,clip))break;
    }
    return 1;
}
