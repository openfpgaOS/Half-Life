/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_VISUAL_POSE_H
#define HLP_VISUAL_POSE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    const void *entity,*header;
    int sequence,bones;
    uint32_t rate;
    unsigned char controller[8],blending[4],mouth;
} hlp_visual_pose_key;
/* 20 distant monsters at a time, of up to 80 bones (the most in the retail
 * models is 76): 45 KiB, 16 more than the earlier 8 of 128. */
#define HLP_VISUAL_POSES 20
#define HLP_VISUAL_POSE_BONES 80
typedef struct {
    hlp_visual_pose_key key;
    double time;
    float frame;
    unsigned ready,age;
    float pos[HLP_VISUAL_POSE_BONES][3],q[HLP_VISUAL_POSE_BONES][4];
} hlp_visual_pose;
void HLP_VisualPoseReset(void);
hlp_visual_pose *HLP_VisualPoseGet(const hlp_visual_pose_key *,double,float,double);
#ifdef __cplusplus
}
#endif
#endif
