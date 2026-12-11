/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rigid_pose.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static struct {uint16_t offset[6];unsigned char data[64];} anim;
static void run(unsigned *at,unsigned valid,unsigned total,const int16_t *values)
{
    anim.data[(*at)++]=(unsigned char)valid;anim.data[(*at)++]=(unsigned char)total;
    memcpy(anim.data+*at,values,2*valid);*at+=2*valid;
}
static int rigid(int frames){return HLP_RigidBone(&anim,anim.data+sizeof anim.data,frames);}
int main(void)
{
    /* No channel data at all, then one value held for 101 frames. */
    assert(rigid(101));
    const int16_t same[4]={-700,-700,-700,-700},move[4]={5,5,6,5};
    unsigned at=0;run(&at,1,101,same);anim.offset[4]=12;assert(rigid(101));
    /* The same value in two runs, and literal repeats. */
    at=0;run(&at,3,50,same);run(&at,1,51,same);assert(rigid(101));
    /* A change within a run counts only if a frame shows it. */
    at=0;run(&at,4,4,move);assert(!rigid(4)&&rigid(2)&&!rigid(3));
    /* A change in the second run. */
    at=0;run(&at,1,50,same);run(&at,1,51,move);assert(!rigid(101)&&rigid(50));
    /* Broken streams are not rigid: empty runs and data past the end. */
    at=0;run(&at,0,10,same);assert(!rigid(101));
    at=0;run(&at,1,0,same);assert(!rigid(101));
    at=0;run(&at,1,10,same);assert(!HLP_RigidBone(&anim,anim.data+3,10));
    /* The store: hits, misses, moving models, and a fresh start when full. */
    static char headers[HLP_RIGID_MODELS+40];
    HLP_RigidPoseReset();assert(!HLP_RigidPoseFind(headers,9));
    float (*m)[3][4]=HLP_RigidPoseAdd(headers,9,2,1);assert(m);m[1][2][3]=42;
    assert(!HLP_RigidPoseAdd(headers+1,9,2,0));
    assert(!HLP_RigidPoseAdd(headers+2,9,HLP_RIGID_BONES+1,1));
    const hlp_rigid_pose *p=HLP_RigidPoseFind(headers,9);
    assert(p&&p->rigid&&p->bones==2&&HLP_RigidPoseMatrices(p)[1][2][3]==42);
    assert(!HLP_RigidPoseFind(headers,10)); /* another model at the same address */
    assert(!HLP_RigidPoseFind(headers+1,9)->rigid&&!HLP_RigidPoseFind(headers+2,9)->rigid);
    for(int i=0;i<HLP_RIGID_MATRICES/HLP_RIGID_BONES+4;i++){
        m=HLP_RigidPoseAdd(headers+10+i,9,HLP_RIGID_BONES,1);assert(m);
        memset(m,i,sizeof(*m)*HLP_RIGID_BONES);
        p=HLP_RigidPoseFind(headers+10+i,9);assert(p&&HLP_RigidPoseMatrices(p)==m);
    }
    HLP_RigidPoseReset();
    for(int i=0;i<HLP_RIGID_MODELS+5;i++){HLP_RigidPoseAdd(headers+i,9,1,i&1);assert(HLP_RigidPoseFind(headers+i,9));}
    HLP_RigidPoseReset();assert(!HLP_RigidPoseFind(headers,9));
    puts("Rigid pose checks passed");return 0;
}
