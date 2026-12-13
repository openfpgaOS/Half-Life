/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_MEMO_STORAGE_H
#define HLP_MEMO_STORAGE_H
#include <stdint.h>
#include <string.h>
#include "pose_memo.h"
/* Storage of the exact animation and trig memos (pose rings, slerp angles,
 * quaternions, MakeVectors). Code and static data share memory with the
 * level, so none of it is static: memo_storage.c takes one block from the
 * zone pool during play, only with room to spare, and returns it before the
 * next level loads or when a required allocation runs short. While
 * hlp_memo is NULL every memo computes its result as the original code does. */
#define HLP_ROTATION_SETS 32
#define HLP_ROTATION_RECORDS 4096
#define HLP_BONE_POSE_SETS 32
#define HLP_BONE_POSE_RECORDS 4096
#define HLP_BONE_POSE_BONES 128 /* MAXSTUDIOBONES */
#define HLP_SERVER_POSE_SETS 16
#define HLP_SERVER_POSE_RECORDS 1024
#define HLP_RENDER_SLERP_SLOTS 512
#define HLP_RENDER_QUAT_SLOTS 512
#define HLP_SLERP_ANGLE_SLOTS 512
#define HLP_MAKE_VECTORS_SLOTS 128
#define HLP_WORLD_TRACE_SLOTS 2048 /* power of two */
#define HLP_WORLD_TRACE_BOXES 8
#define HLP_BLOCK_MAX 256
#define HLP_BLOCK_NODES 32 /* AREA_NODES */
typedef struct {float pos[3],q[4];} hlp_pose_record_t;
typedef struct hlp_memo_storage {
    /* Client StudioCalcRotations local poses (pocket_rotation_memo.inc). */
    hlp_pose_ring_t rotation_ring;
    hlp_pose_tag_t rotation_tags[HLP_ROTATION_SETS*HLP_POSE_MEMO_WAYS];
    hlp_pose_record_t rotation_records[HLP_ROTATION_RECORDS];
    /* Engine per-bone results (pocket_server_bones.inc). */
    hlp_pose_ring_t bone_ring;
    hlp_pose_tag_t bone_tags[HLP_BONE_POSE_SETS*HLP_POSE_MEMO_WAYS];
    uint32_t bone_valid[HLP_BONE_POSE_SETS*HLP_POSE_MEMO_WAYS][(HLP_BONE_POSE_BONES+31)/32];
    hlp_pose_record_t bone_records[HLP_BONE_POSE_RECORDS];
    /* SV_StudioSetupBones world bones (pocket_server_pose.inc). */
    hlp_pose_ring_t server_ring;
    hlp_pose_tag_t server_tags[HLP_SERVER_POSE_SETS*HLP_POSE_MEMO_WAYS];
    float server_records[HLP_SERVER_POSE_RECORDS][3][4];
    /* Client slerp angles and AngleQuaternion results (render_slerp.h). */
    struct {uint32_t key,valid;float omega,sine;} render_slerp[HLP_RENDER_SLERP_SLOTS];
    struct {uint32_t key[3],valid;float q[4];} render_quat[HLP_RENDER_QUAT_SLOTS];
    /* Engine slerp angles per trig mode (trig_cache.c). */
    struct {uint32_t key,valid;float omega,sine;} slerp_angles[2][HLP_SLERP_ANGLE_SLOTS];
    /* pfnMakeVectors (pocket_make_vectors.inc). */
    struct {uint32_t key[3],mode;float v[3][3];} make_vectors[HLP_MAKE_VECTORS_SLOTS];
} hlp_memo_storage_t;
/* Engine world traces (pocket_world_trace.inc), a second optional block
 * taken after the first, so that it never costs a level the block above.
 * One cache line per trace: tag (generation, box, trace flags), start, end,
 * fraction, endpos, plane. */
typedef struct hlp_trace_memo {
    struct {uint32_t tag,start[3],end[3],fraction,endpos[3],plane[4],frame;} world_trace[HLP_WORLD_TRACE_SLOTS] __attribute__((aligned(64)));
    /* The distinct mins/maxs pairs of the current generation. */
    struct {uint32_t gen,count,box[HLP_WORLD_TRACE_BOXES][6];} world_trace_boxes;
    /* MOVE_NOMONSTERS entity pass (pocket_blockers.inc): member bounds and
     * edicts per area node, and the area tree. */
    struct {float lo[3],hi[3];void *e;uint32_t pad;} block_ent[HLP_BLOCK_MAX];
    unsigned short block_first[HLP_BLOCK_NODES+1];
    struct {float dist;int axis;unsigned char child[2];} block_node[HLP_BLOCK_NODES];
} hlp_trace_memo_t;
#ifdef __cplusplus
extern "C" {
#endif
extern hlp_memo_storage_t *hlp_memo;
extern hlp_trace_memo_t *hlp_trace_memo;
extern unsigned hlp_trace_memo_serial; /* changes whenever hlp_trace_memo is taken or returned */
#ifdef __cplusplus
}
#endif
/* A fresh block: every tag, slot and ring empty. */
static inline void HLP_MemoInit(hlp_memo_storage_t *m)
{
    memset(m,0,sizeof *m);
    m->rotation_ring.tags=m->rotation_tags;m->rotation_ring.sets=HLP_ROTATION_SETS;
    m->rotation_ring.records=HLP_ROTATION_RECORDS;
    m->bone_ring.tags=m->bone_tags;m->bone_ring.sets=HLP_BONE_POSE_SETS;
    m->bone_ring.records=HLP_BONE_POSE_RECORDS;
    m->server_ring.tags=m->server_tags;m->server_ring.sets=HLP_SERVER_POSE_SETS;
    m->server_ring.records=HLP_SERVER_POSE_RECORDS;
}
#endif
