/* SPDX-License-Identifier: GPL-3.0-or-later
 * Local entity snapshots are typed patches over the exact client baseline.
 * Only changed fields are quantized, once; no bit stream is produced for
 * entity data. The original packet merge, visibility, callbacks, interpolation
 * and baseline selection remain authoritative. One pending immutable slot
 * prevents overwriting a delayed reader; saturation uses the wire path.
 */
#include "pocket_local_snapshot.h"
#define HLP_LOCAL_RECORDS 1024u
#define HLP_LOCAL_FIELDS 32768u
typedef struct {unsigned short offset,size;uint32_t value;}hlp_local_field;
typedef struct {unsigned short number,fields;unsigned first;short baseline,type;unsigned char remove;}hlp_local_record;
extern void *hlp_zone_algorithm_malloc(size_t);
extern void hlp_zone_free(void *);
static hlp_local_record *hlp_local_records;
static hlp_local_field *hlp_local_fields;
static unsigned hlp_local_count,hlp_local_used,hlp_local_cursor,hlp_local_generation;
static int hlp_local_writing,hlp_local_reading,hlp_local_pending,hlp_local_record_waiting;
static convar_t *hlp_local_cv;

static uint32_t hlp_local_bits(uint32_t value,unsigned bits,int sign)
{
    if(bits==32)return value;
    uint32_t mask=(1u<<bits)-1;value&=mask;
    if(sign&&(value&(1u<<(bits-1))))value|=~mask;
    return value;
}
/* Numerically identical to Delta_WriteField_ followed by Delta_ReadField_.
 * Server time is double; the receiving svc_time is rounded to float. */
static uint32_t hlp_local_value(delta_t *f,const void *to,double timebase)
{
    const byte *src=(const byte *)to+f->offset;
    int sign=(f->flags&DT_SIGNED)!=0;uint32_t value;float number;
    if(f->flags&(DT_BYTE|DT_SHORT|DT_INTEGER)){
        if(f->flags&DT_BYTE)value=sign?*(const int8_t *)src:*(const uint8_t *)src;
        else if(f->flags&DT_SHORT)value=sign?*(const int16_t *)src:*(const uint16_t *)src;
        else memcpy(&value,src,4);
        value=Delta_PreMultiplyInteger(f,value,sign);
        value=Delta_ClampIntegerField(f,value,sign,f->bits);
        return Delta_PostMultiplyInteger(f,hlp_local_bits(value,f->bits,sign),sign);
    }
    memcpy(&number,src,4);
    if(f->flags&DT_FLOAT){
        value=HLP_TruncFloatProduct(number,f->multiplier);
        value=Delta_ClampIntegerField(f,value,sign,f->bits);
        value=hlp_local_bits(value,f->bits,sign);
        number=sign?(float)(int)value:(float)value;
        if(!HLP_UnitMultiplier(f->multiplier))number/=f->multiplier;
        if(!HLP_UnitMultiplier(f->post_multiplier))number*=f->post_multiplier;
    }else if(f->flags&DT_ANGLE){
        number=HLP_EncodeBitAngle(number,f->bits)*(360.0f/(float)(1u<<f->bits));
    }else{
        double scale=f->flags&DT_TIMEWINDOW_8?100.0:(double)f->multiplier;
        int dt=Q_rint((timebase-number)*scale);
        dt=Delta_ClampIntegerField(f,dt,1,f->bits);
        dt=(int)hlp_local_bits(dt,f->bits,1);
        number=((double)(float)timebase*scale-dt)/scale;
    }
    memcpy(&value,&number,4);return value;
}
int HLP_LocalSnapshotBegin(int allowed,unsigned maximum_records)
{
    if(!hlp_local_cv)hlp_local_cv=Cvar_FindVar("cl_pocket_snapshot");
    if(!hlp_local_cv)hlp_local_cv=Cvar_Get("cl_pocket_snapshot","1",0,"direct local entity snapshots");
    hlp_local_writing=0;
    /* Before ca_active the client spools every packet into the startup
     * header of a future demo, even when it is not recording yet. */
    if(!allowed||cls.state!=ca_active||!hlp_local_cv->value||hlp_local_pending||hlp_local_record_waiting||cls.demorecording||cls.demoplayback||maximum_records>HLP_LOCAL_RECORDS)return 0;
    unsigned maximum_fields=0;
    for(unsigned kind=0;kind<3;kind++){
        delta_info_t *dt=Delta_FindStructByIndex(kind==0?DT_ENTITY_STATE_T:kind==1?DT_ENTITY_STATE_PLAYER_T:DT_CUSTOM_ENTITY_STATE_T);
        if(!dt||!dt->bInitialized||!dt->pFields)return 0;
        if((unsigned)dt->numFields>maximum_fields)maximum_fields=dt->numFields;
        for(int i=0;i<dt->numFields;i++){
            delta_t *f=dt->pFields+i;
            unsigned size=f->flags&DT_BYTE?1:f->flags&DT_SHORT?2:4;
            if((f->flags&DT_STRING)||f->bits<1||f->bits>32||
               (f->bits==1&&(f->flags&(DT_SIGNED|DT_TIMEWINDOW_8|DT_TIMEWINDOW_BIG)))||
               ((f->flags&DT_ANGLE)&&f->bits>=31)||
               f->offset<0||(unsigned)f->offset+size>sizeof(entity_state_t))return 0;
        }
    }
    if(maximum_fields&&maximum_records>HLP_LOCAL_FIELDS/maximum_fields)return 0;
    /* Borrow existing CPU-arena holes only, and release them during parsing.
     * Growing or trimming the render arena here can evict useful geometry on
     * every frame even though the snapshot itself is very short lived. */
    hlp_local_records=hlp_zone_algorithm_malloc((maximum_records?maximum_records:1)*sizeof(*hlp_local_records));
    hlp_local_fields=hlp_zone_algorithm_malloc((maximum_records*maximum_fields?maximum_records*maximum_fields:1)*sizeof(*hlp_local_fields));
    if(!hlp_local_records||!hlp_local_fields){hlp_zone_free(hlp_local_records);hlp_zone_free(hlp_local_fields);hlp_local_records=NULL;hlp_local_fields=NULL;return 0;}
    hlp_local_count=hlp_local_used=0;
    if(!++hlp_local_generation)++hlp_local_generation;
    return hlp_local_writing=1;
}
void HLP_LocalSnapshotHeader(sizebuf_t *msg,int command)
{
    MSG_BeginServerCmd(msg,hlp_local_writing?(command==svc_packetentities?HLP_SVC_LOCAL_ENTITIES:HLP_SVC_LOCAL_DELTA):command);
    if(hlp_local_writing)MSG_WriteLong(msg,hlp_local_generation);
}
void HLP_LocalSnapshotFinish(sizebuf_t *msg)
{
    if(hlp_local_writing){hlp_local_writing=0;hlp_local_pending=1;}
    else MSG_WriteUBitLong(msg,LAST_EDICT,MAX_ENTITY_BITS);
}
static void hlp_local_write(const entity_state_t *from,const entity_state_t *to,int force,int kind,double timebase,int baseline)
{
    if(!to&&!from)return;
    if(to&&(to->number<0||to->number>=GI->max_edicts))Host_Error("Invalid local snapshot entity\n");
    hlp_local_record *r=hlp_local_records+hlp_local_count;
    r->number=to?to->number:from->number;r->remove=to?0:force?2:1;
    r->fields=0;r->first=hlp_local_used;r->baseline=baseline;r->type=-1;
    if(!to){hlp_local_count++;return;}
    if(force||to->entityType!=from->entityType)r->type=to->entityType&3;
    delta_info_t *dt=Delta_FindStructByIndex((to->entityType&ENTITY_BEAM)?DT_CUSTOM_ENTITY_STATE_T:kind==DELTA_PLAYER?DT_ENTITY_STATE_PLAYER_T:DT_ENTITY_STATE_T);
    /* Byte-identical states: every field would compare equal and no type
     * changed, so no record is kept. The game callback only selects active
     * fields for the comparison below (the mask is rebuilt before each use). */
    if(!force&&r->type==-1&&!memcmp(from,to,sizeof(*to)))return;
    Delta_CustomEncode(dt,from,to);
    for(int i=0;i<dt->numFields;i++){
        delta_t *f=dt->pFields+i;
        if(Delta_CompareField(f,from,to))continue;
        hlp_local_field *p=hlp_local_fields+hlp_local_used++;
        p->offset=f->offset;p->size=f->flags&DT_BYTE?1:f->flags&DT_SHORT?2:4;
        p->value=hlp_local_value(f,to,timebase);r->fields++;
    }
    if(force||r->type!=-1||r->fields)hlp_local_count++;
}
void HLP_LocalSnapshotRead(sizebuf_t *msg)
{
    unsigned generation=MSG_ReadLong(msg);
    if(cls.netchan.remote_address.type!=NA_LOOPBACK||!hlp_local_pending||generation!=hlp_local_generation||hlp_local_reading)
        Host_Error("Invalid local snapshot generation\n");
    hlp_local_cursor=0;hlp_local_reading=1;
}
void HLP_LocalSnapshotEndRead(void)
{
    hlp_local_reading=hlp_local_pending=0;
    hlp_zone_free(hlp_local_records);hlp_zone_free(hlp_local_fields);hlp_local_records=NULL;hlp_local_fields=NULL;
}
void HLP_LocalSnapshotReset(void)
{
    HLP_LocalSnapshotEndRead();hlp_local_writing=hlp_local_record_waiting=0;
    ++hlp_local_generation;
}
int HLP_LocalSnapshotWaitRecord(void)
{
    /* A queued local token cannot enter a portable demo. Let the reader
     * consume it before recording, while preventing another local publish. */
    hlp_local_record_waiting=hlp_local_pending;
    return hlp_local_pending;
}
int HLP_LocalSnapshotNumber(int *number)
{
    if(!hlp_local_reading)return -1;
    if(hlp_local_cursor==hlp_local_count)return 0;
    *number=hlp_local_records[hlp_local_cursor].number;return 1;
}
static int hlp_local_read(const entity_state_t *from,entity_state_t *to,int number)
{
    if(hlp_local_cursor>=hlp_local_count)Host_Error("Local snapshot overrun\n");
    const hlp_local_record *r=hlp_local_records+hlp_local_cursor++;
    if(r->number!=number)Host_Error("Local snapshot entity mismatch\n");
    if(r->remove){memset(to,0,sizeof(*to));if(r->remove==2)to->number=-1;return 0;}
    if(r->baseline>0)from=&cls.packet_entities[(cls.next_client_entities-r->baseline)%cls.num_client_entities];
    else if(r->baseline<0&&-r->baseline-1<cl.instanced_baseline_count)from=&cl.instanced_baseline[-r->baseline-1];
    *to=*from;to->number=number;if(r->type!=-1)to->entityType=r->type;
    for(unsigned i=0;i<r->fields;i++){
        const hlp_local_field *p=hlp_local_fields+r->first+i;
        memcpy((byte *)to+p->offset,&p->value,p->size);
    }
    return 1;
}
