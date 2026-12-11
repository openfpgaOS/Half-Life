/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Reuse exact local bone results across hull/attachment queries and across
 * ticks: monsters holding a frame, sharing an animation state, or looping a
 * sequence whose length the tick divides repeat them exactly. World
 * transforms and blend interpolation remain upstream operations. Keys include
 * every input to R_StudioCalcBones (and the trig kernel mode it runs under);
 * only requested bones are materialized. Model and sequence-group memory is
 * identified by address plus hlp_studio_generation (pose_memo.h). Without
 * memo storage (memo_storage.h) every bone is computed. */
#include "memo_storage.h"
extern unsigned hlp_trig_visual_math; /* trig_cache.c */
typedef struct {hlp_pose_tag_t *tag;uint32_t *valid;hlp_pose_record_t *bones;} hlp_bone_pose_ref;
typedef hlp_bone_pose_ref hlp_bone_pose_t;
static hlp_bone_pose_ref hlp_bone_current;
/* Every entry goes; without memo storage there are none. */
static inline void HLP_ServerBonesClear(void)
{
    if(hlp_memo)for(unsigned i=0;i<HLP_BONE_POSE_SETS*HLP_POSE_MEMO_WAYS;i++)hlp_memo->bone_tags[i].count=0;
}
/* Mod_StudioCalcBoneAdj reads a controller byte by its index (the mouth
 * and indices past MAXSTUDIOCONTROLLERS are skipped). Keys hold the four
 * bytes an edict has; other indices return 0 and the caller stays uncached. */
static int HLP_ServerControls(const byte *controller,unsigned *controls)
{
    const mstudiobonecontroller_t *c=(const mstudiobonecontroller_t *)((const byte *)mod_studiohdr+mod_studiohdr->bonecontrollerindex);
    *controls=0;
    for(int k=0;k<mod_studiohdr->numbonecontrollers;k++){
        int index=c[k].index;
        if(index==STUDIO_MOUTH||index>=MAXSTUDIOCONTROLLERS)continue;
        if(index<0||index>3)return 0;
        *controls|=(0x100u|controller[index])<<(index*8);
    }
    return 1;
}
static hlp_bone_pose_t *HLP_ServerBonePose(const mstudioanim_t *animation,
    int frame,float fraction,const byte *controller)
{
    unsigned controls;
    int count=mod_studiohdr->numbones,hit;
    if(!hlp_memo||count<1||count>HLP_BONE_POSE_BONES||!HLP_ServerControls(controller,&controls))return NULL;
    uint32_t key[HLP_POSE_MEMO_WORDS]={hlp_studio_generation,1u+hlp_trig_visual_math,
        (uint32_t)(uintptr_t)mod_studiohdr,(uint32_t)(uintptr_t)animation,(uint32_t)frame,0,controls};
    memcpy(&key[5],&fraction,4);
    hlp_pose_tag_t *t=HLP_PoseMemoFind(&hlp_memo->bone_ring,key,count,&hit);
    hlp_bone_current.tag=t;hlp_bone_current.valid=hlp_memo->bone_valid[t-hlp_memo->bone_tags];
    hlp_bone_current.bones=hlp_memo->bone_records+HLP_PoseMemoRecord(&hlp_memo->bone_ring,t);
    if(!hit){
        memset(hlp_bone_current.valid,0,sizeof hlp_memo->bone_valid[0]);
        HLP_PoseMemoStore(t,key,count);
    }
    return &hlp_bone_current;
}
static void HLP_ServerBone(hlp_bone_pose_t *cache,int bone,int frame,float s,
    const mstudiobone_t *definition,const mstudioanim_t *animation,const float *adj,float *pos,float *q)
{
    if(!cache){R_StudioCalcBones(frame,s,definition,animation,adj,pos,q);return;}
    uint32_t mask=1u<<(bone&31);
    hlp_pose_record_t *b=cache->bones+bone;
    if(!(cache->valid[bone>>5]&mask)){
        R_StudioCalcBones(frame,s,definition,animation,adj,b->pos,b->q);
        cache->valid[bone>>5]|=mask;
    }
    const hlp_pose_word *r=(const hlp_pose_word *)b;hlp_pose_word *p=(hlp_pose_word *)pos,*o=(hlp_pose_word *)q;
    p[0]=r[0];p[1]=r[1];p[2]=r[2];o[0]=r[3];o[1]=r[4];o[2]=r[5];o[3]=r[6];
}
