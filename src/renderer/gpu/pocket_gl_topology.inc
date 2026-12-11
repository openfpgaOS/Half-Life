/* SPDX-License-Identifier: GPL-3.0-or-later
 * Studio triangle connectivity is immutable. Retain the exact 32-slot upload
 * partition so animation updates only positions and attributes, not the index
 * hash table and triangle packets. Keys are model-owned command streams and
 * are discarded before a level can reuse their addresses. */
#ifndef HLP_MODEL_FRAME /* presented frames; standalone users count none */
static const unsigned hlp_model_frame_none;
#define HLP_MODEL_FRAME hlp_model_frame_none
#endif
/* One pool, least recently used first; keys are found by chained hash. It was
 * 16 sets of 8: the parts of one character often fell into the same set and
 * rebuilt each other every frame with most of the pool unused. An entry of the
 * current or the last frame is never given away: if everything in view does
 * not fit, what is left over is drawn without an entry, the rest keeps its own. */
#define HLP_TOPOLOGY_SLOTS 256u
#define HLP_TOPOLOGY_HASH 256u
#define HLP_TOPOLOGY_RETRY 64u /* frames until memory is asked for again */
#define HLP_TOPOLOGY_BUDGET (512u*1024u)
typedef struct {
    unsigned first,end;
    unsigned short vertices[32];
    unsigned char count,triangles,uv_way;
    uint32_t indices[30];
    float uv_min[2],uv_max[2];
    unsigned uv_serial;
    uint32_t sources[32]; /* studio source vertex | normal << 16 */
} hlp_array_packet;
typedef struct {
    uint16_t vertex,normal;
    int16_t u,v;
    float s,t;
} hlp_studio_reference;
typedef struct {
    const void *key;
    int elements;
    unsigned bytes,count,frame;
    uint16_t chain,prev,next; /* 1 + index */
    hlp_array_packet *packets;
    hlp_studio_reference *studio;
    unsigned studio_count;
    float studio_s,studio_t;
} hlp_topology_entry;
static hlp_topology_entry hlp_topology[HLP_TOPOLOGY_SLOTS];
static const void *hlp_topology_key;
static uint16_t hlp_topology_hash[HLP_TOPOLOGY_HASH],hlp_topology_oldest,hlp_topology_newest,hlp_topology_free;
static unsigned hlp_topology_fresh; /* entries used at least once since a reset */
static unsigned hlp_topology_bytes,hlp_topology_hits,hlp_topology_builds,hlp_topology_refused,hlp_topology_exhausted_frame;
static int hlp_topology_pinned,hlp_topology_exhausted;
static uint16_t *hlp_topology_bucket(const void *key)
{return hlp_topology_hash+((((uint32_t)(uintptr_t)key>>1)*2654435761u)>>24);}
static void hlp_topology_unlink(hlp_topology_entry *e)
{
    *(e->prev?&hlp_topology[e->prev-1].next:&hlp_topology_oldest)=e->next;
    *(e->next?&hlp_topology[e->next-1].prev:&hlp_topology_newest)=e->prev;
}
static void hlp_topology_use(hlp_topology_entry *e)
{
    unsigned i=(unsigned)(e-hlp_topology)+1;
    e->frame=HLP_MODEL_FRAME;e->prev=hlp_topology_newest;e->next=0;
    *(hlp_topology_newest?&hlp_topology[hlp_topology_newest-1].next:&hlp_topology_oldest)=i;
    hlp_topology_newest=i;
}
static void hlp_topology_drop(hlp_topology_entry *e)
{
    unsigned i=(unsigned)(e-hlp_topology)+1;uint16_t *link=hlp_topology_bucket(e->key);
    while(*link!=i)link=&hlp_topology[*link-1].chain;
    *link=e->chain;hlp_topology_unlink(e);
    hlp_topology_bytes-=e->bytes;free(e->packets);free(e->studio);
    memset(e,0,sizeof *e);e->chain=hlp_topology_free;hlp_topology_free=i;
}
/* Room for that many bytes, and an entry, from entries out of view. */
static int hlp_topology_room(unsigned bytes,int entry)
{
    while(hlp_topology_bytes+bytes>HLP_TOPOLOGY_BUDGET||(entry&&!hlp_topology_free&&hlp_topology_fresh==HLP_TOPOLOGY_SLOTS)){
        if(!hlp_topology_oldest)return 0;
        hlp_topology_entry *e=hlp_topology+hlp_topology_oldest-1;
        if(HLP_MODEL_FRAME-e->frame<2u){hlp_topology_refused++;return 0;}
        hlp_topology_drop(e);
    }
    return 1;
}
static unsigned hlp_uv_serial;
extern void *hlp_zone_cache_malloc(size_t,size_t);
extern void *hlp_zone_algorithm_malloc(size_t);
extern void *hlp_zone_pool_malloc(size_t,const char *);
/* The weld table is transient scratch. It must never trigger pressure
 * reclamation: that drained the GPU and dropped every topology entry, so
 * each following model draw rebuilt its own and reclaimed again. Use holes
 * in persistent CPU arenas, then the renderer arena without reclamation; a
 * failure only skips the topology cache for this draw. */
static void *hlp_topology_scratch(size_t bytes)
{
    void *p=hlp_zone_algorithm_malloc(bytes);
    return p?p:hlp_zone_pool_malloc(bytes,"Pocket GPU cache");
}

void HLP_GL_ArrayTopology(const void *key) { hlp_topology_key=key; }
static void hlp_topology_reset(void)
{
    if(hlp_topology_pinned)return;
    for(unsigned i=0;i<HLP_TOPOLOGY_SLOTS;i++){
        free(hlp_topology[i].packets);free(hlp_topology[i].studio);
    }
    memset(hlp_topology,0,sizeof hlp_topology);memset(hlp_topology_hash,0,sizeof hlp_topology_hash);
    hlp_topology_oldest=hlp_topology_newest=hlp_topology_free=0;hlp_topology_fresh=0;
    hlp_topology_bytes=0;hlp_topology_key=NULL;hlp_topology_exhausted=0;
}

static void hlp_array_partition(const GLushort *idx,int count,unsigned first,hlp_array_packet *p)
{
    static uint32_t slots[256],epoch;
    static uint16_t slot_indices[256];
    if(++epoch==0x08000000u){memset(slots,0,sizeof slots);epoch=1;}
    unsigned n=0,nt=0,end=first;
    while(end+2<(unsigned)count&&nt<30&&n<=29){
        unsigned tri=0;
        for(unsigned k=0;k<3;k++){
            unsigned index=idx?idx[end+k]:end+k,slot,h=index&255;
            if((slots[h]>>5)==epoch&&slot_indices[h]==index)slot=slots[h]&31;
            else {
                slot=n++;slots[h]=(epoch<<5)|slot;slot_indices[h]=index;
                p->vertices[slot]=index;
            }
            tri|=slot<<(k*5);
        }
        p->indices[nt++]=tri;end+=3;
    }
    p->first=first;p->end=end;p->count=n;p->triangles=nt;p->uv_way=0;
}

static hlp_topology_entry *hlp_topology_get(const GLushort *idx,int count)
{
    if(!hlp_topology_key||count<3)return NULL;
    uint16_t *chain=hlp_topology_bucket(hlp_topology_key);
    for(unsigned i=*chain;i;i=hlp_topology[i-1].chain){
        hlp_topology_entry *e=hlp_topology+i-1;
        if(e->key!=hlp_topology_key||e->elements!=count)continue;
        if(hlp_topology_newest!=i){hlp_topology_unlink(e);hlp_topology_use(e);}else e->frame=HLP_MODEL_FRAME;
        hlp_topology_hits++;return e;
    }
    if(hlp_topology_exhausted&&HLP_MODEL_FRAME-hlp_topology_exhausted_frame>=HLP_TOPOLOGY_RETRY)hlp_topology_exhausted=0;
    if(!idx||hlp_topology_exhausted)return NULL;
    /* Every full packet contains at least ten triangles: a triangle adds at
     * most three slots, and the ordinary partition stops above 29 slots. */
    unsigned capacity=((unsigned)count/3+9)/10;
    unsigned bytes=capacity*sizeof(hlp_array_packet);
    if(bytes>HLP_TOPOLOGY_BUDGET/4)return NULL;
    if(!hlp_topology_room(bytes,1))return NULL;
    hlp_array_packet *packets=hlp_zone_cache_malloc(bytes,HLP_TOPOLOGY_BUDGET);
    if(!packets){hlp_topology_exhausted=1;hlp_topology_exhausted_frame=HLP_MODEL_FRAME;return NULL;}
    unsigned n=0;
    for(unsigned first=0;first+2<(unsigned)count;){
        hlp_array_partition(idx,count,first,&packets[n]);
        first=packets[n++].end;
    }
    /* The allocation may have reset the pool to find memory: take the entry
     * and its chain only now. */
    hlp_topology_entry *e;
    if(hlp_topology_free){e=hlp_topology+hlp_topology_free-1;hlp_topology_free=e->chain;}
    else e=hlp_topology+hlp_topology_fresh++;
    *e=(hlp_topology_entry){.key=hlp_topology_key,.elements=count,.bytes=bytes,.count=n,.packets=packets,.chain=*chain};
    *chain=(unsigned)(e-hlp_topology)+1;hlp_topology_use(e);
    hlp_topology_bytes+=bytes;hlp_topology_builds++;
    return e;
}

/* Input dimensions/stream bounds have been checked by the studio scratch
 * allocator. Keep the same expanded vertex numbering and triangle order as
 * R_StudioBuildIndices, including strip winding and texture/normal seams. */
static hlp_topology_entry *hlp_studio_topology(const short *commands,unsigned vertices,
    unsigned elements,GLushort *scratch,float s,float t,unsigned source_vertices,unsigned normals)
{
    int refresh=0;
    HLP_GL_ArrayTopology(commands);
    hlp_topology_entry *e=hlp_topology_get(NULL,elements);
    if(!e||!e->studio){
        /* Weld identical corners across strip boundaries before partitioning.
         * A normal/UV seam stays a distinct corner. Triangle order, winding,
         * positions and attributes are unchanged. Reduced meshes can therefore
         * use simple triangle streams without tripling GPU vertex work. */
        unsigned bytes=vertices*sizeof(hlp_studio_reference);
        if(hlp_topology_exhausted||bytes>HLP_TOPOLOGY_BUDGET/4){HLP_GL_ArrayTopology(NULL);return NULL;}
        if(e)hlp_topology_drop(e);
        /* Nothing is built for an entry that cannot stay. */
        if(!hlp_topology_room(bytes+(elements/3+9)/10*sizeof(hlp_array_packet),1)){HLP_GL_ArrayTopology(NULL);return NULL;}
        unsigned capacity=16;while(capacity<vertices*2u)capacity*=2;
        unsigned *hash=hlp_topology_scratch(capacity*sizeof(*hash));
        if(hash)memset(hash,0,capacity*sizeof(*hash));
        hlp_studio_reference *refs=hlp_zone_cache_malloc(bytes,HLP_TOPOLOGY_BUDGET);
        if(!hash||!refs){free(hash);free(refs);HLP_GL_ArrayTopology(NULL);return NULL;}
        unsigned expanded=0,unique=0,out=0;
        for(const short *p=commands;*p;){
            int n=*p++;int strip=n>0;if(n<0)n=-n;
            unsigned previous[2]={0,0},base=0;
            for(int i=0;i<n;i++,p+=4){
                if((unsigned)p[0]>=source_vertices||(unsigned)p[1]>=normals){
                    free(hash);free(refs);HLP_GL_ArrayTopology(NULL);return NULL;
                }
                unsigned h=((unsigned)p[0]*2654435761u)^((unsigned)p[1]*2246822519u)^
                    ((unsigned)(uint16_t)p[2]*3266489917u)^((unsigned)(uint16_t)p[3]*668265263u);
                h&=capacity-1;
                while(hash[h]){
                    const hlp_studio_reference *v=&refs[hash[h]-1];
                    if(v->vertex==(unsigned)p[0]&&v->normal==(unsigned)p[1]&&v->u==p[2]&&v->v==p[3])break;
                    h=(h+1)&(capacity-1);
                }
                unsigned index;
                if(hash[h])index=hash[h]-1;
                else{
                    index=unique++;hash[h]=index+1;
                    refs[index]=(hlp_studio_reference){.vertex=p[0],.normal=p[1],.u=p[2],.v=p[3]};
                }
                if(i==0)base=index;
                if(i>=2){
                    unsigned a=strip?previous[0]:base,b=previous[1];
                    if(strip&&(i&1)){unsigned swap=a;a=b;b=swap;}
                    scratch[out++]=a;scratch[out++]=b;scratch[out++]=index;
                }
                previous[0]=previous[1];previous[1]=index;expanded++;
            }
        }
        free(hash);
        if(expanded!=vertices||out!=elements){free(refs);HLP_GL_ArrayTopology(NULL);return NULL;}
        e=hlp_topology_get(scratch,elements);
        if(!e||!hlp_topology_room(bytes,0)){if(e)hlp_topology_drop(e);free(refs);HLP_GL_ArrayTopology(NULL);return NULL;}
        e->studio=refs;e->studio_count=unique;e->bytes+=bytes;hlp_topology_bytes+=bytes;
        e->studio_s=e->studio_t=0;
        for(unsigned i=0;i<e->count;i++){
            hlp_array_packet *p=&e->packets[i];
            for(unsigned j=0;j<p->count;j++){
                const hlp_studio_reference *v=&refs[p->vertices[j]];
                p->sources[j]=v->vertex|((uint32_t)v->normal<<16);
            }
        }
        refresh=1;
    }
    HLP_GL_ArrayTopology(NULL);
    if(refresh||e->studio_s!=s||e->studio_t!=t){
        for(unsigned i=0;i<e->studio_count;i++){
            e->studio[i].s=e->studio[i].u*s;
            e->studio[i].t=e->studio[i].v*t;
        }
        e->studio_s=s;e->studio_t=t;
        for(unsigned i=0;i<e->count;i++){
            hlp_array_packet *p=&e->packets[i];
            /* Exhaustion uses uncached UV conversion; never reuse a key
             * while a different immutable packet might still own it. */
            p->uv_serial=hlp_uv_serial==UINT32_MAX?0:++hlp_uv_serial;
            const hlp_studio_reference *v=&e->studio[p->vertices[0]];
            p->uv_min[0]=p->uv_max[0]=v->s;p->uv_min[1]=p->uv_max[1]=v->t;
            for(unsigned j=1;j<p->count;j++){
                v=&e->studio[p->vertices[j]];
                if(v->s<p->uv_min[0])p->uv_min[0]=v->s;
                if(v->s>p->uv_max[0])p->uv_max[0]=v->s;
                if(v->t<p->uv_min[1])p->uv_min[1]=v->t;
                if(v->t>p->uv_max[1])p->uv_max[1]=v->t;
            }
        }
    }
    return e;
}
