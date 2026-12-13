/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_LOD_POLICY_H
#define HLP_LOD_POLICY_H
/* Closest model-sphere depth and maximum projected extent. At 320x240 the
 * retained endpoints move by at most three screen pixels before perspective
 * depth effects. Close models always retain their original geometry. */
static unsigned HLP_LODLevel(float depth,float span,float focal,unsigned previous)
{
    unsigned level=0;
    for(unsigned next=1;next<=2;next++){
        float margin=next>previous?1.125f:1.0f;
        float error=next==1?3.0f:6.0f;
        float pixels=next==1?96.0f:56.0f;
        float minimum=next==1?128.0f:256.0f;
        if(depth>minimum*margin&&span*focal*margin<depth*pixels&&
            focal*error*margin<depth*3.0f)level=next;
    }
    return level;
}
#endif
