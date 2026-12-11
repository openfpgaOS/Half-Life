/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rigid_pose.h"
#include <stdint.h>
#include <string.h>
static hlp_rigid_pose models[HLP_RIGID_MODELS];
static float matrices[HLP_RIGID_MATRICES][3][4];
static unsigned model_count,matrix_count,last;
void HLP_RigidPoseReset(void){model_count=matrix_count=last=0;}
const hlp_rigid_pose *HLP_RigidPoseFind(const void *header,int length)
{
    if(last<model_count&&models[last].header==header&&models[last].length==length)return models+last;
    for(unsigned i=0;i<model_count;i++)
        if(models[i].header==header&&models[i].length==length){last=i;return models+i;}
    return NULL;
}
float (*HLP_RigidPoseAdd(const void *header,int length,int bones,int rigid))[3][4]
{
    if(rigid&&(bones<1||bones>HLP_RIGID_BONES))rigid=0;
    unsigned need=rigid?(unsigned)bones:0;
    if(model_count==HLP_RIGID_MODELS||need>HLP_RIGID_MATRICES-matrix_count)HLP_RigidPoseReset();
    hlp_rigid_pose *p=models+model_count;
    *p=(hlp_rigid_pose){header,length,(unsigned short)matrix_count,(unsigned char)need,(unsigned char)(rigid!=0)};
    last=model_count++;matrix_count+=need;
    return rigid?matrices+p->first:NULL;
}
float (*HLP_RigidPoseMatrices(const hlp_rigid_pose *pose))[3][4]{return matrices+pose->first;}
int HLP_RigidBone(const void *anim,const void *end,int frames)
{
    const unsigned char *base=anim,*limit=end;
    for(unsigned j=0;j<6;j++){
        uint16_t offset;memcpy(&offset,base+2*j,2);
        if(!offset)continue;
        const unsigned char *p=base+offset;int have=0;int16_t value=0;
        for(int frame=0;frame<frames;){
            if(p+2>limit)return 0;
            unsigned valid=p[0],total=p[1];
            if(!valid||!total||p+2+2*valid>limit)return 0;
            for(unsigned i=0;i<valid&&frame+(int)i<frames;i++){
                int16_t v;memcpy(&v,p+2+2*i,2);
                if(have&&v!=value)return 0;
                value=v;have=1;
            }
            frame+=total;p+=2+2*valid;
        }
    }
    return 1;
}
