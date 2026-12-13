/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "visual_pose.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
static int entities[30],headers[2];
static hlp_visual_pose_key key(void)
{
    return (hlp_visual_pose_key){.entity=entities,.header=headers,.sequence=1,.bones=40,.rate=0x3f800000};
}
static void fill(hlp_visual_pose *p)
{
    assert(p&&!p->ready);
    p->pos[39][2]=123.0f;p->q[39][3]=-0.25f;p->ready=1;
}
int main(void)
{
    HLP_VisualPoseReset();
    hlp_visual_pose_key k=key();
    hlp_visual_pose *p=HLP_VisualPoseGet(&k,1,0,0.15);fill(p);
    assert(HLP_VisualPoseGet(&k,1.1,3.9f,0.15)==p&&p->ready);
    assert(p->pos[39][2]==123&&p->q[39][3]==-0.25f);
    fill(HLP_VisualPoseGet(&k,1.151,4.0f,0.15)); /* time expiry */
    fill(HLP_VisualPoseGet(&k,1.2,8.1f,0.15)); /* large frame jump */
    fill(HLP_VisualPoseGet(&k,0.5,8.1f,0.15)); /* restore/time reversal */
    HLP_VisualPoseReset();
    for(unsigned field=0;field<17;field++){
        k=key();fill(HLP_VisualPoseGet(&k,1,1,0.25));
        if(field==0)k.sequence++;
        else if(field==1)k.bones++;
        else if(field==2)k.rate++;
        else if(field==3)k.mouth++;
        else if(field<12)k.controller[field-4]++;
        else if(field<16)k.blending[field-12]++;
        else k.header=headers+1;
        fill(HLP_VisualPoseGet(&k,1.01,1.1f,0.25));
        HLP_VisualPoseReset();
    }
    k=key();assert(!HLP_VisualPoseGet(&k,NAN,1,0.15));
    assert(!HLP_VisualPoseGet(&k,1,INFINITY,0.15));
    assert(!HLP_VisualPoseGet(&k,1,1,NAN));
    assert(!HLP_VisualPoseGet(&k,1,1,0));
    k.bones=HLP_VISUAL_POSE_BONES+1;assert(!HLP_VisualPoseGet(&k,1,1,0.15));
    k=key();fill(HLP_VisualPoseGet(&k,1,1,0.15));
    for(unsigned i=1;i<30;i++){
        k.entity=entities+i;fill(HLP_VisualPoseGet(&k,1,1,0.15));
    }
    k=key();fill(HLP_VisualPoseGet(&k,1.01,1,0.15)); /* bounded eviction */
    HLP_VisualPoseReset();fill(HLP_VisualPoseGet(&k,1.01,1,0.15));
    puts("Visual pose: keys, expiry, discontinuities, limits, eviction and reset passed");
}
