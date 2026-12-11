/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SV_StudioSetupBones repeats whole results across ticks: a monster holding
 * still in a held or repeating frame asks for the same bones again. The key
 * holds every input the requested bones depend on (model, animation block,
 * sequence, frame, controllers, blends, requested chain, trig kernel mode,
 * angles and origin); an entry keeps the requested bones' world matrices.
 * The entity transform itself is still rebuilt (other code reads it).
 * Without memo storage (memo_storage.h) everything is computed. */
static hlp_pose_tag_t *HLP_ServerPoseMemo(uint32_t *key,const mstudioseqdesc_t *pseqdesc,const mstudioanim_t *panim,
    int sequence,float f,int numbones,int iBone,const byte *pcontroller,const byte *pblending,
    const float *angles,const float *origin,int *hit)
{
    unsigned controls;
    *hit=0;
    if(!hlp_memo||mod_studiohdr->numbones>HLP_SERVER_POSE_RECORDS/8||!HLP_ServerControls(pcontroller,&controls))return NULL;
    key[0]=hlp_studio_generation;key[1]=1u+hlp_trig_visual_math;
    key[2]=(uint32_t)(uintptr_t)mod_studiohdr;key[3]=(uint32_t)(uintptr_t)panim;key[4]=(uint32_t)sequence;
    memcpy(&key[5],&f,4);key[6]=(uint32_t)numbones|(uint32_t)iBone<<16;key[7]=controls;
    key[8]=pseqdesc->numblends>1?0x10000u|pblending[0]|(pseqdesc->numblends==4?(unsigned)pblending[1]<<8:0u):0u;
    key[9]=0;memcpy(&key[10],angles,12);memcpy(&key[13],origin,12);
    return HLP_PoseMemoFind(&hlp_memo->server_ring,key,mod_studiohdr->numbones,hit);
}
/* Copies of the requested bones. */
static void HLP_ServerPoseCopy(const hlp_pose_tag_t *t,const int *boneused,int numbones,matrix3x4 *bones,int to_memo)
{
    hlp_pose_word *memo=(hlp_pose_word *)(hlp_memo->server_records+HLP_PoseMemoRecord(&hlp_memo->server_ring,t));
    for(int k=0;k<numbones;k++){
        hlp_pose_word *m=memo+boneused[k]*12,*b=(hlp_pose_word *)bones[boneused[k]];
        if(to_memo)for(int w=0;w<12;w++)m[w]=b[w];
        else for(int w=0;w<12;w++)b[w]=m[w];
    }
}
