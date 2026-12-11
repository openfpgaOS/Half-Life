/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Cache-line-isolated indexed packets. Every drawn instance of a packet needs
 * its own words while the GPU may read them; static UV/index words survive
 * until the slot is given away. Two lists find a slot without a search:
 *   all slots, least recently used first: if its head is still being read,
 *   every slot is;
 *   per packet (by serial), least recently used first: if the first slot with
 *   the packet's key is still being read, all of them are.
 * Before, a packet remembered four slots and each further instance searched
 * all 512 there were: five monsters of a kind rebuilt each other's packets every frame. */
/* Presented-frame counter used to prefer slots idle for two frames. of_gl1.c
 * maps it to its flip count; standalone users get a constant (pure LRU). */
#ifndef HLP_MODEL_FRAME
static const unsigned hlp_model_frame_none;
#define HLP_MODEL_FRAME hlp_model_frame_none
#endif
/* A frame needs a slot per packet drawn: a room about 200, a character 20 to
 * 45. 256 slots are static; more are added in chunks of 64 (75 KiB) when no
 * slot has been idle for two frames and memory allows (never with pressure
 * reclaim), and are released under page-pool pressure. With fewer slots,
 * packets are rebuilt more often; with none free, the CPU poses the rest. */
#define HLP_MODEL_SLOTS 1024u
#define HLP_MODEL_BASE_SLOTS 256u
#define HLP_MODEL_CHUNK_SLOTS 64u
#define HLP_MODEL_CHUNKS ((HLP_MODEL_SLOTS - HLP_MODEL_BASE_SLOTS) / HLP_MODEL_CHUNK_SLOTS)
static uint32_t hlp_model_base_words[HLP_MODEL_BASE_SLOTS][256] __attribute__((aligned(64)));
static uint32_t (*hlp_model_chunk_words[HLP_MODEL_CHUNKS])[256];
/* Layout of a skinned character's packet, kept with the words it describes. */
typedef struct {
    unsigned words,groups,tri_at;
    float max_st;
    /* What the colour and chrome words hold (pocket_studio_stream.inc): the
     * values of light stream colour_id at colour_version, and of chrome_id at
     * chrome_version with these chrome scales. 0: unknown. */
    unsigned colour_id,colour_version,chrome_id,chrome_version;
    uint32_t chrome_s,chrome_t;float chrome_max_st;
    uint16_t begin[33],colors[32];uint8_t bones[32];
} hlp_skin_tag;
static hlp_skin_tag hlp_skin_base_tags[HLP_MODEL_BASE_SLOTS];
static void *hlp_model_chunk_memory[HLP_MODEL_CHUNKS];
static unsigned hlp_model_slots=HLP_MODEL_BASE_SLOTS,hlp_model_grow_failed_frame=~0u;
static uint32_t *hlp_model_slot_words(unsigned slot)
{
    if(slot<HLP_MODEL_BASE_SLOTS)return hlp_model_base_words[slot];
    slot-=HLP_MODEL_BASE_SLOTS;
    return hlp_model_chunk_words[slot/HLP_MODEL_CHUNK_SLOTS][slot%HLP_MODEL_CHUNK_SLOTS];
}
static hlp_skin_tag *hlp_skin_tag_at(unsigned slot)
{
    if(slot<HLP_MODEL_BASE_SLOTS)return hlp_skin_base_tags+slot;
    slot-=HLP_MODEL_BASE_SLOTS;
    return (hlp_skin_tag *)(hlp_model_chunk_words[slot/HLP_MODEL_CHUNK_SLOTS]+HLP_MODEL_CHUNK_SLOTS)+slot%HLP_MODEL_CHUNK_SLOTS;
}
static struct {
    unsigned serial,wrap,cull,epoch,queued,age,frame;
    float tw,th;
} hlp_model_tags[HLP_MODEL_SLOTS];
#define HLP_SLOT_NONE 0xffffu
#define HLP_SLOT_BUCKETS 512u
typedef struct {uint16_t prev,next;} hlp_slot_link;
static hlp_slot_link hlp_slot_lru[HLP_MODEL_SLOTS],hlp_slot_same[HLP_MODEL_SLOTS];
static uint16_t hlp_slot_lru_head=HLP_SLOT_NONE,hlp_slot_lru_tail=HLP_SLOT_NONE;
static uint16_t hlp_slot_head[HLP_SLOT_BUCKETS],hlp_slot_tail[HLP_SLOT_BUCKETS];
static unsigned hlp_slot_listed; /* slots below this number are in the lists */
static void hlp_slot_unlink(hlp_slot_link *l,uint16_t *head,uint16_t *tail,unsigned i)
{
    if(l[i].prev==HLP_SLOT_NONE)*head=l[i].next;else l[l[i].prev].next=l[i].next;
    if(l[i].next==HLP_SLOT_NONE)*tail=l[i].prev;else l[l[i].next].prev=l[i].prev;
}
static void hlp_slot_append(hlp_slot_link *l,uint16_t *head,uint16_t *tail,unsigned i)
{
    l[i]=(hlp_slot_link){*tail,HLP_SLOT_NONE};
    if(*tail==HLP_SLOT_NONE)*head=i;else l[*tail].next=i;
    *tail=i;
}
/* New, empty slots go to the front: they are used before anything is evicted. */
static void hlp_slot_list_new(void)
{
    if(!hlp_slot_listed)for(unsigned b=0;b<HLP_SLOT_BUCKETS;b++)hlp_slot_head[b]=hlp_slot_tail[b]=HLP_SLOT_NONE;
    for(;hlp_slot_listed<hlp_model_slots;hlp_slot_listed++){
        unsigned i=hlp_slot_listed;
        hlp_slot_lru[i]=(hlp_slot_link){HLP_SLOT_NONE,hlp_slot_lru_head};
        if(hlp_slot_lru_head==HLP_SLOT_NONE)hlp_slot_lru_tail=i;else hlp_slot_lru[hlp_slot_lru_head].prev=i;
        hlp_slot_lru_head=i;
    }
}
static int hlp_slot_busy(unsigned i,unsigned epoch)
{return hlp_model_tags[i].queued||(hlp_model_tags[i].serial&&hlp_model_tags[i].epoch==epoch);}
static int hlp_model_grow(void);
/* A slot for this key that nothing reads: one that holds it (*ready), else the
 * least recently used one; adds slots, if memory allows, before one used in
 * the last two frames is given away. *copy: a slot with the key that is still
 * being read. HLP_MODEL_SLOTS: all are being read. The slot counts as used. */
static unsigned hlp_slot_take(unsigned serial,unsigned wrap,float tw,float th,unsigned cull,int *ready,unsigned *copy)
{
    if(hlp_slot_listed<hlp_model_slots)hlp_slot_list_new();
    const unsigned epoch=HLP_GPU_ReadEpoch(),b=serial%HLP_SLOT_BUCKETS;
    unsigned best=HLP_MODEL_SLOTS;
    *ready=0;*copy=HLP_MODEL_SLOTS;
    for(unsigned i=hlp_slot_head[b];i!=HLP_SLOT_NONE;i=hlp_slot_same[i].next){
        const typeof(hlp_model_tags[0]) *t=hlp_model_tags+i;
        if(t->serial!=serial||t->wrap!=wrap||t->tw!=tw||t->th!=th||t->cull!=cull)continue;
        if(hlp_slot_busy(i,epoch))*copy=i;else{best=i;*ready=1;}
        break;
    }
    if(best==HLP_MODEL_SLOTS){
        best=hlp_slot_lru_head;
        if(hlp_model_tags[best].serial&&HLP_MODEL_FRAME-hlp_model_tags[best].frame<2u&&hlp_model_grow()){
            hlp_slot_list_new();best=hlp_slot_lru_head;
        }
        if(hlp_slot_busy(best,epoch))return HLP_MODEL_SLOTS;
        if(hlp_model_tags[best].serial){
            unsigned o=hlp_model_tags[best].serial%HLP_SLOT_BUCKETS;
            hlp_slot_unlink(hlp_slot_same,hlp_slot_head+o,hlp_slot_tail+o,best);
        }
        /* The caller fills words and key; until then the slot holds nothing. */
        hlp_model_tags[best].serial=serial;hlp_model_tags[best].wrap=~0u;
    }else hlp_slot_unlink(hlp_slot_same,hlp_slot_head+b,hlp_slot_tail+b,best);
    hlp_slot_append(hlp_slot_same,hlp_slot_head+b,hlp_slot_tail+b,best);
    hlp_slot_unlink(hlp_slot_lru,&hlp_slot_lru_head,&hlp_slot_lru_tail,best);
    hlp_slot_append(hlp_slot_lru,&hlp_slot_lru_head,&hlp_slot_lru_tail,best);
    return best;
}
/* The slot was taken but holds nothing: the next one to be given away. */
static void hlp_slot_return(unsigned i)
{
    unsigned b=hlp_model_tags[i].serial%HLP_SLOT_BUCKETS;
    hlp_slot_unlink(hlp_slot_same,hlp_slot_head+b,hlp_slot_tail+b,i);
    hlp_slot_unlink(hlp_slot_lru,&hlp_slot_lru_head,&hlp_slot_lru_tail,i);
    memset(hlp_model_tags+i,0,sizeof hlp_model_tags[i]);
    hlp_slot_lru[i]=(hlp_slot_link){HLP_SLOT_NONE,hlp_slot_lru_head};
    if(hlp_slot_lru_head==HLP_SLOT_NONE)hlp_slot_lru_tail=i;else hlp_slot_lru[hlp_slot_lru_head].prev=i;
    hlp_slot_lru_head=i;
}
static unsigned hlp_model_age,hlp_model_pending_count,hlp_model_pending_slots[8];
static hlp_gpu_list_t hlp_model_pending[8];

static void hlp_model_flush(void)
{
    unsigned count=hlp_model_pending_count;
    if(!count)return;
    if(!HLP_GPU_DrawLists(hlp_model_pending,count))__builtin_trap();
    /* Reserving/submitting can retire older work. Tag after submission. */
    unsigned epoch=HLP_GPU_ReadEpoch();
    for(unsigned i=0;i<count;i++){
        unsigned slot=hlp_model_pending_slots[i];
        hlp_model_tags[slot].epoch=epoch;hlp_model_tags[slot].queued=0;
    }
    hlp_model_pending_count=0;
}

/* *fresh: the slot's words were (re)built here. A slot that already held the
 * packet gets its vertex records rewritten and nothing past them (UVs and
 * triangle indices stay as last cleaned): hlp_model_submit cleans only those. */
static uint32_t *hlp_model_packet(const hlp_array_packet *p,unsigned wrap,
    float tw,float th,unsigned cull,const int32_t uv[][2],unsigned *out_slot,int *fresh)
{
    if(!p->uv_serial||!hlp_indexed_cv->value||!ofgl_supports(HLP_GPU_CAP_INDEXED_FETCH))return NULL;
    int ready;unsigned copy,best=hlp_slot_take(p->uv_serial,wrap,tw,th,cull,&ready,&copy);
    if(best==HLP_MODEL_SLOTS)return NULL;
    typeof(hlp_model_tags[0]) *tag=&hlp_model_tags[best];
    uint32_t *words=hlp_model_slot_words(best);
    if(!ready){
        words[0]=0x5d000000u|p->count*6;
        for(unsigned i=0;i<p->count;i++){words[1+i*6+4]=uv[i][0];words[1+i*6+5]=uv[i][1];}
        uint32_t *indices=words+1+p->count*6;
        for(unsigned i=0;i<p->triangles;i++){*indices++=0x5b000001u;*indices++=p->indices[i]|(cull<<15);}
        tag->serial=p->uv_serial;tag->wrap=wrap;tag->tw=tw;tag->th=th;tag->cull=cull;
    }
    *fresh=!ready;
    tag->queued=1;tag->age=++hlp_model_age;tag->frame=HLP_MODEL_FRAME;*out_slot=best;
    return words+1;
}

static void hlp_model_submit(unsigned slot,unsigned vertices,unsigned triangles,int fresh)
{
    unsigned words=1+vertices*6+triangles*2;
    OFQ2_CacheClean(hlp_model_slot_words(slot),(fresh?words:1+vertices*6)*4);
    unsigned i=hlp_model_pending_count++;
    hlp_model_pending[i]=(hlp_gpu_list_t){hlp_model_slot_words(slot),words};
    hlp_model_pending_slots[i]=slot;
    if(hlp_model_pending_count==8)hlp_model_flush();
}

/* Add a 64-slot chunk without pressure reclamation; a failure is cheap and
 * is not retried until the next presented frame. */
static int hlp_model_grow(void)
{
    extern void *hlp_zone_pool_malloc(size_t,const char *);
    if(hlp_model_slots>=HLP_MODEL_SLOTS||hlp_model_grow_failed_frame==HLP_MODEL_FRAME)return 0;
    unsigned chunk=(hlp_model_slots-HLP_MODEL_BASE_SLOTS)/HLP_MODEL_CHUNK_SLOTS;
    void *memory=hlp_zone_pool_malloc(HLP_MODEL_CHUNK_SLOTS*(256*sizeof(uint32_t)+sizeof(hlp_skin_tag))+63,"Pocket GPU cache");
    if(!memory){hlp_model_grow_failed_frame=HLP_MODEL_FRAME;return 0;}
    hlp_model_chunk_memory[chunk]=memory;
    hlp_model_chunk_words[chunk]=(uint32_t (*)[256])(((uintptr_t)memory+63)&~(uintptr_t)63);
    unsigned first=hlp_model_slots;
    hlp_model_slots+=HLP_MODEL_CHUNK_SLOTS;
    for(unsigned i=first;i<hlp_model_slots;i++)memset(hlp_model_tags+i,0,sizeof hlp_model_tags[i]);
    return 1;
}
/* Release the added chunks. The caller has flushed pending packets and
 * drained the GPU, so no queued reader refers to them. */
static int hlp_model_shrink(void)
{
    extern void hlp_zone_free(void *);
    if(hlp_model_slots==HLP_MODEL_BASE_SLOTS)return 0;
    for(unsigned i=HLP_MODEL_BASE_SLOTS;i<hlp_model_slots;i++){
        if(i<hlp_slot_listed){
            if(hlp_model_tags[i].serial){
                unsigned b=hlp_model_tags[i].serial%HLP_SLOT_BUCKETS;
                hlp_slot_unlink(hlp_slot_same,hlp_slot_head+b,hlp_slot_tail+b,i);
            }
            hlp_slot_unlink(hlp_slot_lru,&hlp_slot_lru_head,&hlp_slot_lru_tail,i);
        }
        memset(hlp_model_tags+i,0,sizeof hlp_model_tags[i]);
    }
    if(hlp_slot_listed>HLP_MODEL_BASE_SLOTS)hlp_slot_listed=HLP_MODEL_BASE_SLOTS;
    for(unsigned c=0;c<HLP_MODEL_CHUNKS;c++)if(hlp_model_chunk_memory[c]){
        hlp_zone_free(hlp_model_chunk_memory[c]);hlp_model_chunk_memory[c]=NULL;hlp_model_chunk_words[c]=NULL;
    }
    hlp_model_slots=HLP_MODEL_BASE_SLOTS;hlp_model_grow_failed_frame=HLP_MODEL_FRAME;
    return 1;
}
