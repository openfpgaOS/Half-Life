/* SPDX-License-Identifier: GPL-3.0-or-later
 * A bounded, refitted BVH for the stock game's ordered box queries. Leaves
 * include free slots: free/flags are tested live, without membership updates.
 * Bounds writes mark leaves dirty. Bulk restore and pool growth rebuild it.
 * No callback is invoked while collecting candidates. Oversized pools and
 * suspended indexing retain the upstream scan. */
#define HLP_SPATIAL_LIMIT 512u
#define HLP_SPATIAL_FLAG_LIMIT 4096u
static uint32_t hlp_spatial_flags[3][HLP_SPATIAL_FLAG_LIMIT/32];
static edict_t *hlp_spatial_flag_pool;
static unsigned hlp_spatial_flag_count,hlp_spatial_flag_valid;
static void hlp_spatial_flag_update(unsigned id)
{
    unsigned mask=1u<<(id&31),flags=svgame.edicts[id].v.flags;
    const unsigned flag[3]={FL_MONSTER,FL_CLIENT,FL_ONGROUND};
    for(unsigned k=0;k<3;k++){
        if(flags&flag[k])hlp_spatial_flags[k][id>>5]|=mask;
        else hlp_spatial_flags[k][id>>5]&=~mask;
    }
}
void HLP_SpatialFlagsChanged(const void *address)
{
    if(!hlp_spatial_flag_valid)return;
    if(hlp_spatial_flag_pool!=svgame.edicts||hlp_spatial_flag_count!=(unsigned)svgame.numEntities){hlp_spatial_flag_valid=0;return;}
    uintptr_t delta=(uintptr_t)address-(uintptr_t)hlp_spatial_flag_pool;
    if(delta>=(uintptr_t)hlp_spatial_flag_count*sizeof(edict_t)||delta%sizeof(edict_t)!=offsetof(edict_t,v.flags))return;
    hlp_spatial_flag_update(delta/sizeof(edict_t));
}
static int hlp_spatial_flag_query(const float *lo,const float *hi,int flags,unsigned short *ids,unsigned capacity)
{
    unsigned count=svgame.numEntities,found=0;
    if(!hlp_spatial_flag_valid||hlp_spatial_flag_count!=count||hlp_spatial_flag_pool!=svgame.edicts){
        hlp_spatial_flag_pool=svgame.edicts;hlp_spatial_flag_count=count;
        memset(hlp_spatial_flags,0,sizeof hlp_spatial_flags);
        for(unsigned i=1;i<count;i++)hlp_spatial_flag_update(i);
        hlp_spatial_flag_valid=1;
    }
    for(unsigned word=0;word<(count+31)/32;word++){
        uint32_t bits=0;
        if(flags&FL_MONSTER)bits|=hlp_spatial_flags[0][word];
        if(flags&FL_CLIENT)bits|=hlp_spatial_flags[1][word];
        if(flags&FL_ONGROUND)bits|=hlp_spatial_flags[2][word];
        while(bits){
            unsigned id=word*32+__builtin_ctz(bits);bits&=bits-1;
            const edict_t *e=svgame.edicts+id;
            if(e->free)continue;
            if(lo[0]>e->v.absmax[0]||lo[1]>e->v.absmax[1]||lo[2]>e->v.absmax[2]||hi[0]<e->v.absmin[0]||hi[1]<e->v.absmin[1]||hi[2]<e->v.absmin[2])continue;
            if(found==capacity)return -1;
            ids[found++]=id;
        }
    }
    return found;
}
typedef struct { float lo[3],hi[3]; unsigned short parent,left,right,id; } hlp_spatial_node;
extern void *hlp_zone_algorithm_malloc(size_t);
extern void hlp_zone_free(void *);
static struct {
    hlp_spatial_node nodes[HLP_SPATIAL_LIMIT*2];
    unsigned short leaf[HLP_SPATIAL_LIMIT],ids[HLP_SPATIAL_LIMIT];
    uint32_t dirty[HLP_SPATIAL_LIMIT/32];
} *hlp_spatial_storage;
#define hlp_spatial_nodes (hlp_spatial_storage->nodes)
#define hlp_spatial_leaf (hlp_spatial_storage->leaf)
#define hlp_spatial_ids (hlp_spatial_storage->ids)
#define hlp_spatial_dirty (hlp_spatial_storage->dirty)
static int hlp_spatial_blocked;
static edict_t *hlp_spatial_pool;
static unsigned hlp_spatial_count,hlp_spatial_used,hlp_spatial_valid,hlp_spatial_axis;
void HLP_SpatialInvalidate(void){hlp_spatial_valid=hlp_spatial_flag_valid=0;}
int HLP_SpatialReclaim(void){int had=hlp_spatial_storage!=NULL;hlp_spatial_valid=0;hlp_spatial_blocked=1;hlp_zone_free(hlp_spatial_storage);hlp_spatial_storage=NULL;return had;}
void HLP_SpatialResetMemory(void){HLP_SpatialReclaim();HLP_SpatialInvalidate();hlp_spatial_blocked=0;}
void HLP_BlockersBoundsChanged(const void *); /* pocket_blockers.inc */
void HLP_SpatialFieldChanged(const void *address)
{
    HLP_BlockersBoundsChanged(address);
    if(!hlp_spatial_valid)return;
    if(hlp_spatial_pool!=svgame.edicts||hlp_spatial_count!=(unsigned)svgame.numEntities){hlp_spatial_valid=0;return;}
    uintptr_t delta=(uintptr_t)address-(uintptr_t)hlp_spatial_pool;
    if(delta>=(uintptr_t)hlp_spatial_count*sizeof(edict_t))return;
    unsigned id=delta/sizeof(edict_t);
    hlp_spatial_dirty[id>>5]|=1u<<(id&31);
}
static void hlp_spatial_bounds(hlp_spatial_node *n,unsigned id)
{
    const edict_t *e=svgame.edicts+id;
    for(unsigned k=0;k<3;k++){
        float a=e->v.absmin[k],b=e->v.absmax[k];
        /* Inverted/nonfinite bounds must never create a false rejection. */
        n->lo[k]=(isfinite(a)&&isfinite(b)&&a<=b)?a:-INFINITY;
        n->hi[k]=(isfinite(a)&&isfinite(b)&&a<=b)?b:INFINITY;
    }
}
static void hlp_spatial_union(hlp_spatial_node *n)
{
    const hlp_spatial_node *a=hlp_spatial_nodes+n->left,*b=hlp_spatial_nodes+n->right;
    for(unsigned k=0;k<3;k++){
        n->lo[k]=a->lo[k]<b->lo[k]?a->lo[k]:b->lo[k];
        n->hi[k]=a->hi[k]>b->hi[k]?a->hi[k]:b->hi[k];
    }
}
static int hlp_spatial_compare(const void *aa,const void *bb)
{
    unsigned a=*(const unsigned short *)aa,b=*(const unsigned short *)bb,k=hlp_spatial_axis;
    float x=svgame.edicts[a].v.absmin[k],y=svgame.edicts[b].v.absmin[k];
    if(isnan(x))return isnan(y)?(a>b)-(a<b):1;
    if(isnan(y))return -1;
    return x<y?-1:x>y?1:(a>b)-(a<b);
}
static unsigned hlp_spatial_build(unsigned first,unsigned count,unsigned parent)
{
    unsigned index=++hlp_spatial_used;
    hlp_spatial_node *n=hlp_spatial_nodes+index;n->parent=parent;n->id=0;
    if(count==1){n->id=hlp_spatial_ids[first];hlp_spatial_leaf[n->id]=index;hlp_spatial_bounds(n,n->id);return index;}
    float lo[3]={INFINITY,INFINITY,INFINITY},hi[3]={-INFINITY,-INFINITY,-INFINITY};
    for(unsigned i=first;i<first+count;i++)for(unsigned k=0;k<3;k++){
        float a=svgame.edicts[hlp_spatial_ids[i]].v.absmin[k];
        if(a<lo[k])lo[k]=a;if(a>hi[k])hi[k]=a;
    }
    hlp_spatial_axis=0;
    for(unsigned k=1;k<3;k++)if(hi[k]-lo[k]>hi[hlp_spatial_axis]-lo[hlp_spatial_axis])hlp_spatial_axis=k;
    qsort(hlp_spatial_ids+first,count,sizeof(*hlp_spatial_ids),hlp_spatial_compare);
    n->left=hlp_spatial_build(first,count/2,index);
    n->right=hlp_spatial_build(first+count/2,count-count/2,index);
    hlp_spatial_union(n);return index;
}
int HLP_EntityBoxQuery(const float *lo,const float *hi,int flags,unsigned short *ids,unsigned capacity)
{
    static convar_t *cv;
    if(!cv)cv=Cvar_FindVar("sv_pocket_spatial");
    if(!cv)cv=Cvar_Get("sv_pocket_spatial","1",0,"indexed entity box queries");
    if(!cv->value){HLP_SpatialInvalidate();return -1;}
    unsigned count=svgame.numEntities;
    if(HLP_EntityIndexSuspended())return -1;
    /* Stock box queries select a small actor/grounded subset. For that
     * workload an ordered sparse set beats maintaining a whole-world BVH.
     * Arbitrary queries (or forced mode 2) retain the measured BVH variant. */
    if(cv->value==1&&count<=HLP_SPATIAL_FLAG_LIMIT&&flags&&!(flags&~(FL_MONSTER|FL_CLIENT|FL_ONGROUND)))
        return hlp_spatial_flag_query(lo,hi,flags,ids,capacity);
    if(hlp_spatial_blocked)return -1;
    if(HLP_EntityIndexSuspended()||count>HLP_SPATIAL_LIMIT||count<2)return -1;
    if(!hlp_spatial_storage){hlp_spatial_storage=hlp_zone_algorithm_malloc(sizeof(*hlp_spatial_storage));if(!hlp_spatial_storage){hlp_spatial_blocked=1;return -1;}}
    if(!hlp_spatial_valid||hlp_spatial_pool!=svgame.edicts||hlp_spatial_count!=count){
        hlp_spatial_pool=svgame.edicts;hlp_spatial_count=count;hlp_spatial_used=0;
        for(unsigned i=1;i<count;i++)hlp_spatial_ids[i-1]=i;
        hlp_spatial_build(0,count-1,0);
        memset(hlp_spatial_dirty,0,sizeof hlp_spatial_dirty);hlp_spatial_valid=1;
    }else for(unsigned word=0;word<(count+31)/32;word++){
        uint32_t bits=hlp_spatial_dirty[word];hlp_spatial_dirty[word]=0;
        while(bits){
            unsigned id=word*32+__builtin_ctz(bits);bits&=bits-1;if(!id||id>=count)continue;
            unsigned index=hlp_spatial_leaf[id];hlp_spatial_bounds(hlp_spatial_nodes+index,id);
            while((index=hlp_spatial_nodes[index].parent))hlp_spatial_union(hlp_spatial_nodes+index);
        }
    }
    unsigned stack[32],top=0,found=0;uint32_t matches[HLP_SPATIAL_LIMIT/32]={0};stack[top++]=1;
    while(top){
        const hlp_spatial_node *n=hlp_spatial_nodes+stack[--top];
        if(lo[0]>n->hi[0]||lo[1]>n->hi[1]||lo[2]>n->hi[2]||hi[0]<n->lo[0]||hi[1]<n->lo[1]||hi[2]<n->lo[2])continue;
        if(!n->id){stack[top++]=n->right;stack[top++]=n->left;continue;}
        const edict_t *e=svgame.edicts+n->id;
        if(e->free||(flags&&!(e->v.flags&flags)))continue;
        /* Exact original comparisons, also for inverted/NaN inputs. */
        if(lo[0]>e->v.absmax[0]||lo[1]>e->v.absmax[1]||lo[2]>e->v.absmax[2]||hi[0]<e->v.absmin[0]||hi[1]<e->v.absmin[1]||hi[2]<e->v.absmin[2])continue;
        matches[n->id>>5]|=1u<<(n->id&31);
    }
    for(unsigned word=0;word<(count+31)/32;word++){
        uint32_t bits=matches[word];while(bits){
            if(found==capacity)return -1;
            ids[found++]=word*32+__builtin_ctz(bits);bits&=bits-1;
        }
    }
    return found;
}
