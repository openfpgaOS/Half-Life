/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_RIGID_POSE_H
#define HLP_RIGID_POSE_H
#ifdef __cplusplus
extern "C" {
#endif
/* Debris, shell casings, gibs and pickups have one sequence that never moves,
 * although many files store it as up to 101 equal frames. Their bones are
 * posed once, relative to the model, and kept until models are reloaded. */
#define HLP_RIGID_MODELS 32
#define HLP_RIGID_MATRICES 128
#define HLP_RIGID_BONES 16
typedef struct {
    const void *header;
    int length;
    unsigned short first;
    unsigned char bones,rigid;
} hlp_rigid_pose;
void HLP_RigidPoseReset(void);
/* NULL when this model has not been looked at yet. */
const hlp_rigid_pose *HLP_RigidPoseFind(const void *header,int length);
/* rigid=0 remembers that the model moves and returns NULL. Otherwise returns
 * room for the bones; a full store starts again. */
float (*HLP_RigidPoseAdd(const void *header,int length,int bones,int rigid))[3][4];
float (*HLP_RigidPoseMatrices(const hlp_rigid_pose *pose))[3][4];
/* One bone's six channels: offsets into run-length coded values. 1: every
 * frame has the same value in every channel. */
int HLP_RigidBone(const void *anim,const void *end,int frames);
#ifdef __cplusplus
}
#endif
#endif
