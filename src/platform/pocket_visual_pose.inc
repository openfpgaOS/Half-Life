/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by the client StudioModelRenderer overlay. Only visual local
 * poses are retained. World matrices, event processing and server collision
 * bones are still evaluated from current state. */
#include "visual_pose.h"
static cvar_t *hlp_anim_lod;
static double HLP_VisualPoseInterval(const cl_entity_t *e,const studiohdr_t *h,
    const float *origin,const float *forward,double now)
{
    if(!hlp_anim_lod||!hlp_anim_lod->value||!e||!h||e->index<=0||
       e==gEngfuncs.GetViewModel()||e->player||e->curstate.renderfx!=kRenderFxNone||
       e->curstate.rendermode!=kRenderNormal||e->curstate.movetype==MOVETYPE_FOLLOW||
       e->curstate.scale>1||e->curstate.scale<0||h->numbones<8||h->numbones>HLP_VISUAL_POSE_BONES||
       e->curstate.sequence<0||e->curstate.sequence>=h->numseq||
       (e->latched.sequencetime&&now<e->latched.sequencetime+0.2)||
       (gHUD.m_iFOV>0&&gHUD.m_iFOV<60))return 0;
    if(!strncmp(e->model->name,"models/v_",9)||!strncmp(e->model->name,"models/p_",9)||
       !strncmp(e->model->name,"models/w_",9))return 0;
    const mstudioseqdesc_t *seq=(const mstudioseqdesc_t *)((const byte *)h+h->seqindex)+e->curstate.sequence;
    float depth=0,radius2=0,span=0;
    for(unsigned k=0;k<3;k++){
        depth+=(e->origin[k]-origin[k])*forward[k];
        float r=fmaxf(fabsf(seq->bbmin[k]),fabsf(seq->bbmax[k]));
        radius2+=r*r;span=fmaxf(span,seq->bbmax[k]-seq->bbmin[k]);
    }
    depth-=sqrtf(radius2);
    /* 320 exceeds the focal length at the supported 320px / >=60 degree
     * horizontal FOV. Use the complete sequence box, including scripted motion. */
    if(depth<384||320.0f*span>56.0f*depth)return 0;
    return depth>=768&&320.0f*span<=32.0f*depth?0.25:0.15;
}
