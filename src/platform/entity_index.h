/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_ENTITY_INDEX_H
#define HLP_ENTITY_INDEX_H
#ifdef __cplusplus
extern "C" {
#endif
void HLP_EntityStringStore(void *,int);
void HLP_EntityIndexInvalidate(void);
void HLP_EntityIndexSuspend(int);
int HLP_EntityIndexSuspended(void);
void HLP_PhysicsChanged(void);
void HLP_BlockersChanged(void);
void HLP_BlockersStore(const void *,int);
void HLP_PusherInvalidate(void);
void HLP_PusherFieldChanged(const void *);
void HLP_SpatialInvalidate(void);
void HLP_SpatialFieldChanged(const void *);
void HLP_SpatialFlagsChanged(const void *);
void HLP_EntityFlagsChanged(const void *,unsigned);
int HLP_EntityBoxQuery(const float *,const float *,int,unsigned short *,unsigned);
void HLP_ScheduleInvalidate(void);
void HLP_ScheduleFieldChanged(const void *);
int HLP_SpatialReclaim(void);
int HLP_ScheduleReclaim(void);
void HLP_SpatialResetMemory(void);
void HLP_ScheduleResetMemory(void);
void HLP_AlgorithmMapReset(void);
void HLP_PackInvalidate(void);
void HLP_PackFieldChanged(const void *);
#define HLP_PACK_HIDDEN 1
#define HLP_PACK_QUIET 2
struct edict_s;
unsigned char *HLP_PackSkip(void);
int HLP_PackSkipCheck(const struct edict_s *,int,int);
extern int hlp_pack_verify;
#define HLP_PACK_SKIP(cache,ent,e,fact) ((cache) && ((cache)[e] & (fact)) && (!hlp_pack_verify || HLP_PackSkipCheck(ent,e,fact)))
#define HLP_PACK_WRITE(address,op,value) ({ \
    __typeof__(address) hlp_write_dst=(address); \
    __typeof__(*hlp_write_dst) hlp_old_pack=*hlp_write_dst; \
    *hlp_write_dst op (value); \
    if(hlp_old_pack!=*hlp_write_dst)HLP_PackFieldChanged(hlp_write_dst); \
    *hlp_write_dst; \
})
void HLP_AimInvalidate(void);
void HLP_AimFieldChanged(const void *);
int HLP_AimNext(int after,int limit);
#define HLP_AIM_WRITE(address,op,value) ({ \
    __typeof__(address) hlp_write_dst=(address); \
    __typeof__(*hlp_write_dst) hlp_old_aim=*hlp_write_dst; \
    *hlp_write_dst op (value); \
    if(hlp_old_aim!=*hlp_write_dst)HLP_AimFieldChanged(hlp_write_dst); \
    *hlp_write_dst; \
})
#define HLP_SCHEDULE_WRITE(address,op,value) ({ \
    __typeof__(address) hlp_write_dst=(address); \
    *hlp_write_dst op (value); HLP_ScheduleFieldChanged(hlp_write_dst); *hlp_write_dst; \
})
#define HLP_FLAGS_WRITE(address,op,value) ({ \
    __typeof__(address) hlp_write_dst=(address); \
    __typeof__(value) hlp_write_rhs=(value); \
    __typeof__(*hlp_write_dst) hlp_old_flags=*hlp_write_dst; \
    *hlp_write_dst op hlp_write_rhs; \
    if(hlp_old_flags!=*hlp_write_dst)HLP_EntityFlagsChanged(hlp_write_dst,(unsigned)hlp_old_flags^(unsigned)*hlp_write_dst); \
    *hlp_write_dst; \
})
#define HLP_THINK_WRITE(address,op,value) ({ \
    __typeof__(address) hlp_write_dst=(address); \
    __typeof__(value) hlp_write_rhs=(value); \
    __typeof__(*hlp_write_dst) hlp_old_think=*hlp_write_dst; \
    *hlp_write_dst op hlp_write_rhs; \
    if(hlp_old_think!=*hlp_write_dst)HLP_ScheduleFieldChanged(hlp_write_dst); \
    *hlp_write_dst; \
})
#define HLP_SPATIAL_WRITE(address,op,value) ({ \
    __typeof__(address) hlp_write_dst=(address); \
    *hlp_write_dst op (value); HLP_SpatialFieldChanged(hlp_write_dst); *hlp_write_dst; \
})
#define HLP_MOVETYPE_STORE(address,value) do { \
    __typeof__(address) hlp_dst=(address); \
    __typeof__(*hlp_dst) hlp_value=(value); \
    if(*hlp_dst!=hlp_value){*hlp_dst=hlp_value;HLP_PusherFieldChanged(hlp_dst);HLP_ScheduleFieldChanged(hlp_dst); \
        if(hlp_value==7||hlp_value==13)HLP_BlockersStore(hlp_dst,1); /* MOVETYPE_PUSH/PUSHSTEP */ } \
} while(0)
#define HLP_PHYSICS_STORE(address,value) do { \
    __typeof__(address) hlp_dst=(address); \
    __typeof__(*hlp_dst) hlp_value=(value); \
    if(*hlp_dst!=hlp_value){ \
        int hlp_water_changed=(*hlp_dst==0 || hlp_value==0); \
        *hlp_dst=hlp_value; \
        if(hlp_water_changed)HLP_PhysicsChanged(); \
        if(hlp_value==1||hlp_value==4||hlp_value==5)HLP_BlockersStore(hlp_dst,0); /* SOLID_TRIGGER/BSP/CUSTOM */ \
    } \
} while(0)
#ifdef __cplusplus
}
struct HLP_EntityIndexBulk {
    HLP_EntityIndexBulk(){HLP_EntityIndexSuspend(1);}
    ~HLP_EntityIndexBulk(){HLP_EntityIndexSuspend(-1);}
};
#endif
#endif
