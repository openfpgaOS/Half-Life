/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "visual_pose.h"
#include "memo_storage.h"
#include <math.h>
#include <string.h>
/* Bumped by the engine whenever model or sequence-group memory is released
 * (pose_memo.h). Starts nonzero: an all-zero memo key never matches. */
unsigned hlp_studio_generation=1;
/* Memo storage; NULL while no block is held (memo_storage.c). */
hlp_memo_storage_t *hlp_memo;
hlp_trace_memo_t *hlp_trace_memo;
unsigned hlp_trace_memo_serial;
static hlp_visual_pose poses[HLP_VISUAL_POSES];
static unsigned age;
void HLP_VisualPoseReset(void){memset(poses,0,sizeof poses);age=0;}
hlp_visual_pose *HLP_VisualPoseGet(const hlp_visual_pose_key *key,double time,float frame,double interval)
{
    if(!key->entity||!key->header||key->bones<1||key->bones>HLP_VISUAL_POSE_BONES||
       !isfinite(time)||!isfinite(frame)||!(interval>0&&interval<=0.25))return NULL;
    unsigned best=0;
    for(unsigned i=0;i<HLP_VISUAL_POSES;i++){
        hlp_visual_pose *p=poses+i;
        if(p->key.entity==key->entity&&p->key.header==key->header){
            best=i;break;
        }
        if(!p->key.entity||p->age<poses[best].age)best=i;
    }
    hlp_visual_pose *p=poses+best;
    int match=p->key.entity==key->entity&&p->key.header==key->header&&
        p->key.sequence==key->sequence&&p->key.bones==key->bones&&
        p->key.rate==key->rate&&p->key.mouth==key->mouth&&
        !memcmp(p->key.controller,key->controller,sizeof key->controller)&&
        !memcmp(p->key.blending,key->blending,sizeof key->blending);
    if(!match||!p->ready||time<p->time||time-p->time>=interval||fabsf(frame-p->frame)>4.0f){
        p->key=*key;p->time=time;p->frame=frame;p->ready=0;
    }
    p->age=++age;return p;
}
