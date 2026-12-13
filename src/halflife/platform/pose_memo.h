/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_POSE_MEMO_H
#define HLP_POSE_MEMO_H
#include <stdint.h>
#include <string.h>
/* Local animation poses are pure functions of model data, the animation
 * block, the frame and the controller/blend inputs. Monsters that share an
 * animation state, models holding a frame, and looping sequences sampled at
 * a period that divides their length repeat them exactly. Keys hold every
 * input bit; model and sequence-group memory is identified by address plus a
 * generation the engine bumps whenever such memory is freed, so a model
 * loaded later at the same address never matches an old entry.
 *
 * Memory is tight (the zone pool gets what static data leaves), so pose
 * data lives in a ring of per-bone records sized to each model: an entry
 * owns `count` consecutive records and stays valid until the ring wraps
 * over them. Tags are 4-way set associative and least recently used. */
#ifdef __cplusplus
extern "C" {
#endif
extern unsigned hlp_studio_generation;
#ifdef __cplusplus
}
#endif
/* Pose copies move float bits as words (no memcpy call per bone). */
typedef uint32_t __attribute__((may_alias)) hlp_pose_word;
#define HLP_POSE_MEMO_WORDS 16
#define HLP_POSE_MEMO_WAYS 4
typedef struct {
    uint32_t hash,age,start,count; /* count 0: invalid */
    uint32_t key[HLP_POSE_MEMO_WORDS];
} hlp_pose_tag_t;
typedef struct {
    hlp_pose_tag_t *tags;
    unsigned sets,records; /* both powers of two */
    uint32_t head,age;     /* head: records ever allocated (wraps at 2^32) */
} hlp_pose_ring_t;
static inline uint32_t HLP_PoseMemoHash(const uint32_t *key)
{
    uint32_t h=2166136261u;
    for(unsigned i=0;i<HLP_POSE_MEMO_WORDS;i++)h=(h^key[i])*16777619u;
    return h^(h>>15);
}
static inline int HLP_PoseMemoLive(const hlp_pose_ring_t *ring,const hlp_pose_tag_t *t)
{
    return t->count&&(uint32_t)(ring->head-t->start)<=ring->records;
}
/* Index of the record where tag t's data starts. */
static inline unsigned HLP_PoseMemoRecord(const hlp_pose_ring_t *ring,const hlp_pose_tag_t *t)
{
    return t->start&(ring->records-1);
}
/* Returns the tag holding this key (*hit=1), or a fresh tag owning `count`
 * records (*hit=0), invalid until HLP_PoseMemoStore. key[0] must be nonzero;
 * count must not exceed the ring. */
static inline hlp_pose_tag_t *HLP_PoseMemoFind(hlp_pose_ring_t *ring,const uint32_t *key,unsigned count,int *hit)
{
    uint32_t h=HLP_PoseMemoHash(key);
    hlp_pose_tag_t *set=ring->tags+(h&(ring->sets-1))*HLP_POSE_MEMO_WAYS,*best=set;
    for(unsigned i=0;i<HLP_POSE_MEMO_WAYS;i++){
        hlp_pose_tag_t *t=set+i;
        if(!HLP_PoseMemoLive(ring,t)){best=t;continue;}
        if(t->hash==h&&t->count==count&&!memcmp(t->key,key,sizeof t->key)){
            t->age=++ring->age;*hit=1;return t;
        }
        if(HLP_PoseMemoLive(ring,best)&&t->age<best->age)best=t;
    }
    unsigned offset=ring->head&(ring->records-1);
    if(offset+count>ring->records)ring->head+=ring->records-offset;
    best->start=ring->head;ring->head+=count;
    best->count=0;best->hash=h;best->age=++ring->age;
    *hit=0;return best;
}
static inline void HLP_PoseMemoStore(hlp_pose_tag_t *t,const uint32_t *key,unsigned count)
{
    memcpy(t->key,key,sizeof t->key);t->count=count;
}
#endif
