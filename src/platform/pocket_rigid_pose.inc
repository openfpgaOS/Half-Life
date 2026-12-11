/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by the client StudioModelRenderer overlay after its helpers. */
#include "rigid_pose.h"
static cvar_t *hlp_rigid_cv;
/* Poses a model whose single sequence never moves from the store, and only
 * the bones its selected body uses. 0: the model needs the normal path. */
static int HLP_RigidPose(CStudioModelRenderer *r,cl_entity_t *e,studiohdr_t *h)
{
    if(!hlp_rigid_cv||!hlp_rigid_cv->value||h->numseq!=1||h->numbodyparts!=1||h->numbones<1||
       h->numbones>HLP_RIGID_BONES||h->numbonecontrollers||h->numattachments||h->numseqgroups>1||
       e->player||e==gEngfuncs.GetViewModel()||e->curstate.movetype==MOVETYPE_FOLLOW||!IEngineStudio.IsHardware())return 0;
    switch(e->curstate.renderfx){
    case kRenderFxDistort:case kRenderFxHologram:case kRenderFxExplode:return 0;
    }
    const hlp_rigid_pose *pose=HLP_RigidPoseFind(h,h->length);
    if(!pose){
        mstudioseqdesc_t *seq=(mstudioseqdesc_t *)((byte *)h+h->seqindex);
        mstudioanim_t *anim=r->StudioGetAnim(r->m_pRenderModel,seq);
        mstudiobone_t *bones=(mstudiobone_t *)((byte *)h+h->boneindex);
        int rigid=seq->numblends<=1&&seq->numevents==0;
        for(int i=0;rigid&&i<h->numbones;i++)
            rigid=bones[i].parent<i&&HLP_RigidBone(anim+i,(byte *)h+h->length,seq->numframes);
        float (*out)[3][4]=HLP_RigidPoseAdd(h,h->length,h->numbones,rigid);
        if(!out)return 0;
        static float pos[MAXSTUDIOBONES][3];static vec4_t q[MAXSTUDIOBONES];
        r->StudioCalcRotations(pos,q,seq,anim,0);
        for(int i=0;i<h->numbones;i++){
            float local[3][4];
            QuaternionMatrix(q[i],local);
            for(int k=0;k<3;k++)local[k][3]=pos[i][k];
            if(bones[i].parent==-1)memcpy(out[i],local,sizeof local);
            else ConcatTransforms(out[bones[i].parent],local,out[i]);
        }
        pose=HLP_RigidPoseFind(h,h->length);
    }
    if(!pose->rigid)return 0;
    mstudiobodyparts_t *part=(mstudiobodyparts_t *)((byte *)h+h->bodypartindex);
    int body=part->base>0?e->curstate.body/part->base:0;
    if(part->nummodels<1)return 0;
    mstudiomodel_t *model=(mstudiomodel_t *)((byte *)h+part->modelindex)+(unsigned)body%(unsigned)part->nummodels;
    unsigned used=0;
    const byte *b=(const byte *)h+model->vertinfoindex;
    for(int i=0;i<model->numverts;i++)used|=1u<<(b[i]&31);
    b=(const byte *)h+model->norminfoindex;
    for(int i=0;i<model->numnorms;i++)used|=1u<<(b[i]&31);
    float (*from)[3][4]=HLP_RigidPoseMatrices(pose);
    for(int i=0;i<h->numbones;i++)if(used&(1u<<i)){
        ConcatTransforms(*r->m_protationmatrix,from[i],(*r->m_pbonetransform)[i]);
        memcpy((*r->m_plighttransform)[i],(*r->m_pbonetransform)[i],sizeof(from[i]));
    }
    e->curstate.sequence=0;
    return 1;
}
