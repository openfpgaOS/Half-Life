/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by the client StudioModelRenderer overlay. StudioCalcRotations'
 * per-bone loop reads only the model's bones, the animation block, the frame,
 * its fraction and the controller adjustments: repeat that exact input and
 * the local pose is the same (pose_memo.h). Motion clamps still run after.
 * Without memo storage (memo_storage.h) the loop always runs. */
#include "memo_storage.h"
static hlp_pose_tag_t *HLP_RotationMemo(uint32_t *key,const studiohdr_t *header,const mstudioanim_t *panim,
    int frame,float s,const float *adj,int *hit)
{
    *hit=0;
    if(!hlp_memo||header->numbones<1||header->numbones>HLP_ROTATION_RECORDS/8||
       header->numbonecontrollers<0||header->numbonecontrollers>8)return NULL;
    memset(key,0,HLP_POSE_MEMO_WORDS*sizeof *key);
    key[0]=hlp_studio_generation;key[1]=(uint32_t)(uintptr_t)header;key[2]=(uint32_t)(uintptr_t)panim;
    key[3]=(uint32_t)header->numbones;key[4]=(uint32_t)frame;memcpy(&key[5],&s,4);
    key[6]=(uint32_t)header->numbonecontrollers;
    memcpy(&key[7],adj,header->numbonecontrollers*sizeof *adj);
    return HLP_PoseMemoFind(&hlp_memo->rotation_ring,key,header->numbones,hit);
}
static void HLP_RotationCopy(const hlp_pose_tag_t *t,int bones,float (*pos)[3],vec4_t *q,int to_memo)
{
    hlp_pose_word *r=(hlp_pose_word *)(hlp_memo->rotation_records+HLP_PoseMemoRecord(&hlp_memo->rotation_ring,t));
    hlp_pose_word *p=(hlp_pose_word *)pos,*o=(hlp_pose_word *)q;
    for(int i=0;i<bones;i++,r+=7,p+=3,o+=4){
        if(to_memo){r[0]=p[0];r[1]=p[1];r[2]=p[2];r[3]=o[0];r[4]=o[1];r[5]=o[2];r[6]=o[3];}
        else{p[0]=r[0];p[1]=r[1];p[2]=r[2];o[0]=r[3];o[1]=r[4];o[2]=r[5];o[3]=r[6];}
    }
}
