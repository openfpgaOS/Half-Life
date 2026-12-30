/* SPDX-License-Identifier: GPL-3.0-or-later
 * A lit submodel is drawn again with the same light more often than not:
 * corpses, idle poses, props. Per entity and submodel, keep what the last
 * draw computed and what it was computed from:
 *   light: the per-normal light values for the exact light inputs (colour,
 *   ambient, shade, face flags, every bone's light vector, gamma table), so
 *   the same inputs copy them instead of lighting every normal again;
 *   rgb/changed: the packed colour of each normal and the light version that
 *   last changed it, so a GPU skin slot whose colour words were written at
 *   version v needs no rewrite while none of its normals changed since v;
 *   chrome/chrome_changed: the same for the chrome coordinates of a draw,
 *   compared over the chrome meshes' normals only; any other normal counts
 *   as changed in every version, so a packet using one is always rewritten;
 *   chrome_key: what those coordinates were computed from (chrome origin,
 *   view right vector, the light transform of each bone a chrome normal
 *   uses), so the same inputs copy them instead of computing them again,
 *   together with the per-bone chrome vectors and ages that computing them
 *   leaves behind for later draws of the same model counter.
 * Only equal bits are reused: a slot keeps words that a rewrite would store
 * unchanged, nothing else. */
#define HLP_LIGHT_STREAMS 32u
#define HLP_LIGHT_KEY_WORDS 32u
#define HLP_LIGHT_BONES 128u
#define HLP_LIGHT_CHROME_RANGES 32u
typedef struct {
    const void *entity,*header,*submodel;
    unsigned id,count,capacity,key_words,numbones,gamma,age,valid,unusable;
    unsigned version,rgb_version,chrome_version,chrome_draw,chrome_ranges,chrome_init;
    /* changed[] holds for slots written at version floor or later. Tracking
     * pays only while unchanged packets are found: after a version without
     * one, skip tracking for backoff versions (raising floor). */
    unsigned floor,kept,failed,skip,backoff;
    /* frame: tr.framecount of the last lighting; local: that light included
     * local lights or was lent stale, so it does not match its key. */
    unsigned frame,local;
    /* This draw lent stale light: its chrome coordinates are the stored ones too. */
    unsigned chrome_stale;
    uint16_t chrome_range[HLP_LIGHT_CHROME_RANGES][2]; /* first normal, count */
    unsigned chrome_bones,chrome_key_valid,chrome_key_pending,chrome_key_capacity;
    uint8_t chrome_bone[HLP_LIGHT_BONES];uint32_t *chrome_key;
    uint32_t *key,*changed,*chrome,*chrome_changed;
    float *light;uint16_t *rgb;
    void *memory;
} hlp_light_stream;
static hlp_light_stream hlp_light_streams[HLP_LIGHT_STREAMS];
/* The lookup keys apart: one search touches a few cache lines, not 32. */
static struct {const void *entity,*submodel;} hlp_light_index[HLP_LIGHT_STREAMS];
/* One object, not small data: the renderer's gp-relative variables keep
 * their places. lent: the light buffer gl_studio.c draws with (until
 * HLP_GL_StudioLightReturn); orphan: one that a reset released meanwhile. */
static struct {
    hlp_light_stream *cur;
    unsigned ids,age,draw,hits,misses;
    void *lent,*orphan;
} hlp_light;

/* Light refresh rate by size (gl_pocket_lightlod, default 2: up to 0.9% of a
 * frame in the qsim fight scenes; part of the default speed set). A far model
 * (LOD level 2: under about 56 pixels at 320x240, the studio LOD policy) is
 * lit on every other frame, alternating by entity; in between it keeps the
 * light of the previous frame, local lights (muzzle flashes) included, and
 * its GPU skin packets keep their colour words. Bones, positions and
 * everything else are this frame's. 0 lights every model every frame. */
extern unsigned hlp_lod_level_now;
static cvar_t *hlp_lightlod_cv;
static struct {unsigned eligible,stale,local,frame,stale_hits,view;} hlp_light_lod;
/* gl_pocket_viewlod (pocket_studio_lod.inc): the view model keeps its light,
 * local lights and chrome coordinates for this many frames. */
extern unsigned hlp_view_light_period;
int HLP_GL_StudioLightLOD(int entity,int frame,int local)
{
    if(!hlp_lightlod_cv)hlp_lightlod_cv=Cvar_Get("gl_pocket_lightlod","2",0);
    hlp_light_lod.frame=(unsigned)frame;hlp_light_lod.local=local!=0;
    /* 1: LOD level 2 (default), 2: from LOD level 1 (under about 96 pixels) */
    const float v=hlp_lightlod_cv->value;
    /* 3 (experiment): every model */
    hlp_light_lod.eligible=v>0.0f&&(v>=3.0f||hlp_lod_level_now>=(v>=2.0f?1u:2u));
    hlp_light_lod.stale=hlp_light_lod.eligible&&(((unsigned)entity+(unsigned)frame)&1u);
    hlp_light_lod.view=hlp_view_light_period;
    if(hlp_light_lod.view){
        hlp_light_lod.eligible=1;hlp_light_lod.stale=(unsigned)frame%hlp_light_lod.view!=0;
    }
    return hlp_light_lod.eligible;
}
static void hlp_light_reset(void)
{
    for(unsigned i=0;i<HLP_LIGHT_STREAMS;i++){
        void *memory=hlp_light_streams[i].memory;
        if(memory&&memory==hlp_light.lent)hlp_light.orphan=memory;else free(memory);
        free(hlp_light_streams[i].chrome_key);
    }
    memset(hlp_light_streams,0,sizeof hlp_light_streams);hlp_light.cur=NULL;
    memset(hlp_light_index,0,sizeof hlp_light_index);
}
static inline int hlp_words_differ(const uint32_t *a,const uint32_t *b,unsigned n)
{
    uint32_t d=0;unsigned i=0;
    for(;i+4<=n;i+=4){d|=(a[i]^b[i])|(a[i+1]^b[i+1])|(a[i+2]^b[i+2])|(a[i+3]^b[i+3]);if(d)return 1;}
    for(;i<n;i++)d|=a[i]^b[i];
    return d!=0;
}
/* Makes a[] equal to b[]; 1 when it was already. Only words from the first
 * group that differs on are stored. */
static inline int hlp_words_sync(uint32_t *restrict a,const uint32_t *restrict b,unsigned n)
{
    unsigned i=0;
    for(;i+4<=n;i+=4)if((a[i]^b[i])|(a[i+1]^b[i+1])|(a[i+2]^b[i+2])|(a[i+3]^b[i+3]))break;
    if(i+4>n){for(;i<n;i++)if(a[i]!=b[i])break;if(i==n)return 1;}
    for(;i<n;i++)a[i]=b[i];
    return 0;
}
/* key: the light inputs that gl_studio.c packs, then each bone's light
 * vector. Returns the buffer to light this submodel in, or NULL to light the
 * usual scratch. *hit: it holds what the previous draw computed from the same
 * inputs already; otherwise the caller lights it and calls
 * HLP_GL_StudioLightSave. */
float *HLP_GL_StudioLightCache(const void *entity,const void *header,const void *submodel,
    const uint8_t *normbone,const uint32_t *key,unsigned key_words,const float *bonevec,unsigned numbones,
    const uint16_t *gamma,const uint16_t (*chrome)[2],unsigned chromes,unsigned count,int *hit)
{
    hlp_light.cur=NULL;hlp_light.draw++;*hit=0;
    if(hlp_light.lent||!count||count>HLP_STUDIO_DENSE_LIMIT||key_words>HLP_LIGHT_KEY_WORDS||
       !numbones||numbones>HLP_LIGHT_BONES||chromes>HLP_LIGHT_CHROME_RANGES)return NULL;
    for(unsigned i=0;i<chromes;i++)if(chrome[i][0]+chrome[i][1]>count)return NULL;
    /* The table changes only where the engine rebuilds it, which counts. */
    extern unsigned hlp_gamma_serial[4];
    const unsigned g=gamma?hlp_gamma_serial[0]+1:0;
    hlp_light_stream *s=NULL;
    for(unsigned i=0;i<HLP_LIGHT_STREAMS;i++)if(hlp_light_index[i].entity==entity&&hlp_light_index[i].submodel==submodel){
        hlp_light_stream *t=hlp_light_streams+i;
        if(t->id&&t->header==header&&t->count==count){s=t;break;}
    }
    if(s&&s->unusable)return NULL;
    if(s)s->chrome_stale=0;
    if(s&&(s->chrome_ranges!=chromes||memcmp(s->chrome_range,chrome,chromes*4))){
        s->chrome_ranges=chromes;memcpy(s->chrome_range,chrome,chromes*4);s->chrome_init=1;
    }
    const uint32_t *vectors=(const uint32_t *)bonevec;
    /* With the same shape the stored key is brought up to date as it is compared. */
    int same_shape=s&&s->key_words==key_words&&s->numbones==numbones,synced=0;
    if(same_shape){
        int equal=hlp_words_sync(s->key,key,key_words);
        equal&=hlp_words_sync(s->key+HLP_LIGHT_KEY_WORDS,vectors,3*numbones);
        if(equal&&s->valid&&s->gamma==g&&!s->local&&!hlp_light_lod.local){
            s->age=++hlp_light.age;hlp_light.cur=s;hlp_light.hits++;hlp_light.lent=s->memory;*hit=1;
            return s->light;
        }
        /* Light LOD: the previous frame's light, once (the stored key is
         * this frame's now, so the light no longer matches it). */
        if(hlp_light_lod.stale&&s->valid&&s->gamma==g&&(!chromes||hlp_light_lod.view)&&
           (s->frame+1u==hlp_light_lod.frame||(hlp_light_lod.view&&hlp_light_lod.frame-s->frame<hlp_light_lod.view))){
            s->local=1;s->chrome_stale=chromes!=0;s->age=++hlp_light.age;hlp_light.cur=s;hlp_light_lod.stale_hits++;hlp_light.lent=s->memory;*hit=1;
            return s->light;
        }
        synced=1;
    }
    hlp_light.misses++;
    if(!s){
        s=hlp_light_streams;
        for(unsigned i=0;i<HLP_LIGHT_STREAMS;i++){
            hlp_light_stream *t=hlp_light_streams+i;
            if(!t->id){s=t;break;}
            if(t->age<s->age)s=t;
        }
        hlp_light_index[s-hlp_light_streams].entity=entity;hlp_light_index[s-hlp_light_streams].submodel=submodel;
        if(s->capacity<count){
            free(s->memory);
            unsigned capacity=(count+63u)&~63u;
            s->memory=malloc((HLP_LIGHT_KEY_WORDS+3*HLP_LIGHT_BONES)*4+capacity*(4+8+4+12+2));
            if(!s->memory){memset(s,0,sizeof *s);memset(hlp_light_index+(s-hlp_light_streams),0,sizeof hlp_light_index[0]);return NULL;}
            s->capacity=capacity;
            s->key=s->memory;s->changed=s->key+HLP_LIGHT_KEY_WORDS+3*HLP_LIGHT_BONES;s->chrome=s->changed+capacity;
            s->chrome_changed=s->chrome+2*capacity;s->light=(float *)(s->chrome_changed+capacity);
            s->rgb=(uint16_t *)(s->light+3*capacity);
        }
        s->entity=entity;s->header=header;s->submodel=submodel;s->count=count;
        s->id=++hlp_light.ids;s->version=s->rgb_version=s->chrome_version=s->chrome_draw=0;s->valid=0;
        s->floor=s->kept=s->failed=s->skip=s->backoff=0;
        s->chrome_ranges=chromes;memcpy(s->chrome_range,chrome,chromes*4);s->chrome_init=1;
        s->chrome_key_valid=s->chrome_key_pending=0;
        /* Model data: a normal lit by a bone the key does not hold is never reused. */
        s->unusable=0;
        for(unsigned i=0;i<count;i++)if(normbone[i]>=numbones){s->unusable=1;return NULL;}
    }
    s->valid=0;s->version++;s->gamma=g;s->key_words=key_words;s->numbones=numbones;
    s->frame=hlp_light_lod.frame;s->local=hlp_light_lod.local;
    if(!synced){memcpy(s->key,key,key_words*4);memcpy(s->key+HLP_LIGHT_KEY_WORDS,vectors,12*numbones);}
    s->age=++hlp_light.age;hlp_light.cur=s;hlp_light.lent=s->memory;
    return s->light;
}
/* The buffer from HLP_GL_StudioLightCache holds this draw's light. */
void HLP_GL_StudioLightSave(void)
{
    if(hlp_light.cur&&hlp_light.cur->memory==hlp_light.lent)hlp_light.cur->valid=1;
}
void HLP_GL_StudioLightReturn(void)
{
    hlp_light.lent=NULL;free(hlp_light.orphan);hlp_light.orphan=NULL;
}
/* The packed colours of the current light version (HLP_StudioPackRGB). */
static const uint16_t *hlp_light_rgb(hlp_light_stream *s,const float *lighting)
{
    if(s->rgb_version!=s->version){
        const unsigned v=s->version,n=s->count;
        uint16_t *restrict rgb=s->rgb;uint32_t *restrict changed=s->changed;
        int track=1;
        if(s->rgb_version){
            if(s->skip){s->skip--;track=0;}
            else if(s->failed&&!s->kept){
                s->backoff=s->backoff?(s->backoff<16?2*s->backoff:16):1;
                s->skip=s->backoff-1;track=0;
            }else if(s->kept)s->backoff=0;
        }
        s->kept=s->failed=0;
        if(!s->rgb_version)memset(changed,0,n*sizeof(*changed));
        if(!s->rgb_version||!track){
            for(unsigned i=0;i<n;i++)rgb[i]=HLP_StudioPackRGB(lighting+3*i);
            s->floor=v; /* changed[] says nothing about older slots now */
        }else{
            /* Two normals a step, without branches, so their conversions overlap. */
            unsigned i=0;
            for(;i+1<n;i+=2){
                const unsigned c0=HLP_StudioPackRGB(lighting+3*i),c1=HLP_StudioPackRGB(lighting+3*i+3);
                const unsigned o0=rgb[i],o1=rgb[i+1],k0=changed[i],k1=changed[i+1];
                rgb[i]=c0;rgb[i+1]=c1;changed[i]=c0!=o0?v:k0;changed[i+1]=c1!=o1?v:k1;
            }
            if(i<n){unsigned c=HLP_StudioPackRGB(lighting+3*i);if(c!=rgb[i]){rgb[i]=c;changed[i]=v;}}
        }
        s->rgb_version=v;
    }
    return s->rgb;
}
/* Compares this draw's chrome coordinates with the last ones, once a draw. */
static void hlp_light_chrome(hlp_light_stream *s,const float *chrome)
{
    if(s->chrome_draw==hlp_light.draw)return;
    s->chrome_draw=hlp_light.draw;
    const uint32_t *c=(const uint32_t *)chrome;
    uint32_t *restrict old=s->chrome,*restrict changed=s->chrome_changed;
    const unsigned v=s->chrome_version+1;int any=0;
    if(s->chrome_init){
        for(unsigned i=0;i<s->count;i++)changed[i]=UINT32_MAX;
        s->chrome_init=0;any=1;
    }
    for(unsigned r=0;r<s->chrome_ranges;r++){
        const unsigned end=s->chrome_range[r][0]+s->chrome_range[r][1];
        for(unsigned i=s->chrome_range[r][0];i<end;i++)if(changed[i]==UINT32_MAX||c[2*i]!=old[2*i]||c[2*i+1]!=old[2*i+1]){
            old[2*i]=c[2*i];old[2*i+1]=c[2*i+1];changed[i]=v;any=1;
        }
    }
    if(any)s->chrome_version=v;
}
/* None of the packet's normals changed after version `since`. */
static int hlp_light_unchanged(const uint32_t *changed,const hlp_array_packet *p,unsigned since);
/* The colour words a slot holds from version `since` are this version's. */
static int hlp_light_colours_kept(hlp_light_stream *s,const hlp_array_packet *p,unsigned since)
{
    if(since<s->floor)return 0;
    if(hlp_light_unchanged(s->changed,p,since)){s->kept++;return 1;}
    s->failed++;return 0;
}
static int hlp_light_unchanged(const uint32_t *changed,const hlp_array_packet *p,unsigned since)
{
    const uint32_t *sources=p->sources;const unsigned count=p->count;
    for(unsigned i=0;i<count;i++)if(changed[sources[i]>>16]>since)return 0;
    return 1;
}
/* Before the chrome meshes' coordinates are computed: 1 when the inputs
 * equal those of the coordinates the stream holds, which are then copied
 * into chrome[] (the same normals that the loop writes, nothing else), and
 * the per-bone vectors and ages the loop would leave are restored. Only a
 * draw that computes every chrome bone's vectors afresh (none was computed
 * yet for this model counter) is reused or kept. */
int HLP_GL_StudioChromeCache(const uint8_t *normbone,const float *origin,const float *right,
    const float *transforms,float *chrome,int *ages,int counter,float *up_vectors,float *right_vectors)
{
    hlp_light_stream *s=hlp_light.cur;
    if(!s||!s->chrome_ranges)return 0;
    if(s->chrome_init||!s->chrome_key_capacity){
        /* The bones of the chrome normals, in first-use order. */
        uint8_t seen[HLP_LIGHT_BONES/8]={0};unsigned n=0;
        for(unsigned r=0;r<s->chrome_ranges;r++){
            const unsigned end=s->chrome_range[r][0]+s->chrome_range[r][1];
            for(unsigned i=s->chrome_range[r][0];i<end;i++){
                unsigned b=normbone[i];
                if(!(seen[b/8]&(1u<<(b%8)))){seen[b/8]|=1u<<(b%8);s->chrome_bone[n++]=b;}
            }
        }
        unsigned words=6+18*n;
        if(s->chrome_key_capacity<words){
            free(s->chrome_key);s->chrome_key=malloc(words*4);
            s->chrome_key_capacity=s->chrome_key?words:0;
        }
        s->chrome_bones=n;s->chrome_key_valid=0;
        if(!s->chrome_key)return 0;
    }
    s->chrome_key_pending=0;
    for(unsigned j=0;j<s->chrome_bones;j++)if(ages[s->chrome_bone[j]]==counter){s->chrome_key_valid=0;return 0;}
    uint32_t *key=s->chrome_key;const uint32_t *o=(const uint32_t *)origin,*v=(const uint32_t *)right;
    const uint32_t *m=(const uint32_t *)transforms;
    /* gl_pocket_viewlod: with stale light, the stored coordinates whatever the inputs. */
    const int stale=s->chrome_stale&&s->chrome_key_valid&&!s->chrome_init;
    s->chrome_stale=0;
    int same=stale||(s->chrome_key_valid&&!s->chrome_init&&
        !((key[0]^o[0])|(key[1]^o[1])|(key[2]^o[2])|(key[3]^v[0])|(key[4]^v[1])|(key[5]^v[2])));
    for(unsigned j=0;same&&!stale&&j<s->chrome_bones;j++)same=!hlp_words_differ(key+6+12*j,m+12*s->chrome_bone[j],12);
    if(same){
        const uint32_t *old=s->chrome;uint32_t *out=(uint32_t *)chrome;
        for(unsigned r=0;r<s->chrome_ranges;r++)
            memcpy(out+2*s->chrome_range[r][0],old+2*s->chrome_range[r][0],8*s->chrome_range[r][1]);
        const float *vectors=(const float *)(key+6+12*s->chrome_bones);
        for(unsigned j=0;j<s->chrome_bones;j++){
            const unsigned b=s->chrome_bone[j];
            for(unsigned k=0;k<3;k++){up_vectors[3*b+k]=vectors[6*j+k];right_vectors[3*b+k]=vectors[6*j+3+k];}
            ages[b]=counter;
        }
        s->chrome_draw=hlp_light.draw; /* nothing to compare in this draw */
        return 1;
    }
    s->chrome_key_valid=0;s->chrome_key_pending=1;
    key[0]=o[0];key[1]=o[1];key[2]=o[2];key[3]=v[0];key[4]=v[1];key[5]=v[2];
    for(unsigned j=0;j<s->chrome_bones;j++){
        uint32_t *k=key+6+12*j;const uint32_t *t=m+12*s->chrome_bone[j];
        for(unsigned w=0;w<12;w++)k[w]=t[w];
    }
    return 0;
}
/* After the chrome meshes' coordinates (and so every chrome bone's vectors)
 * were computed from the pending inputs. */
void HLP_GL_StudioChromeSave(const float *chrome,const float *up_vectors,const float *right_vectors)
{
    hlp_light_stream *s=hlp_light.cur;
    if(!s||!s->chrome_key_pending)return;
    hlp_light_chrome(s,chrome);
    float *vectors=(float *)(s->chrome_key+6+12*s->chrome_bones);
    for(unsigned j=0;j<s->chrome_bones;j++){
        const unsigned b=s->chrome_bone[j];
        for(unsigned k=0;k<3;k++){vectors[6*j+k]=up_vectors[3*b+k];vectors[6*j+3+k]=right_vectors[3*b+k];}
    }
    s->chrome_key_pending=0;s->chrome_key_valid=1;
}
