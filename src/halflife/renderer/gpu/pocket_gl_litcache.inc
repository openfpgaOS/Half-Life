/* SPDX-License-Identifier: GPL-3.0-or-later
 * Cache the product of an immutable BSP texture and its static lightmap.
 * The GPU can then draw the complete surface in one pass, including depth,
 * instead of reading the framebuffer back for a destination-colour multiply.
 * Dynamic lights, decals, alpha, fog and nonstandard surfaces retain the
 * ordered two-pass renderer. Allocation failure is only a cache miss.
 */
#define HLP_LIT_SLOTS 512
#define HLP_LIT_BUDGET (4u*1024u*1024u)
typedef struct {
    const glpoly2_t *key;
    unsigned base_version,light_version,age,bytes,frame;
    int twice;
    float distance;
    ofgl_tex_t image;
    ofgl_world_poly_t *poly;
    float *vertices;
} hlp_lit_entry;
static hlp_lit_entry hlp_lit[HLP_LIT_SLOTS];
static unsigned hlp_lit_bytes,hlp_lit_age,hlp_lit_hits,hlp_lit_builds;
static unsigned hlp_lit_scan_frame;
static unsigned hlp_lit_defer_frame;
static float hlp_lit_worst_distance;
static unsigned hlp_lit_budget=HLP_LIT_BUDGET,hlp_lit_reclaims;
static cvar_t *hlp_lit_cv;

static void hlp_lit_free(hlp_lit_entry *e)
{
    hlp_lit_bytes-=e->bytes;
    ofgl_release_tex(&e->image);free(OFGL_WorldPolyStorage(e->poly));
    memset(e,0,sizeof(*e));
}
static void hlp_lit_reset(void)
{
    for(unsigned i=0;i<HLP_LIT_SLOTS;i++)if(hlp_lit[i].key)hlp_lit_free(&hlp_lit[i]);
    hlp_lit_defer_frame=0;
}
extern void hlp_zone_set_reclaimer(void (*callback)(void));
extern void *hlp_zone_cache_malloc(size_t,size_t);
static int hlp_lod_reclaim(void)
{
    extern int HLP_GL_StudioLODReclaimable(void);
    extern void HLP_GL_ReleaseStudioLOD(void);
    static int busy;
    if(busy||hlp_topology_pinned||!HLP_GL_StudioLODReclaimable())return 0;
    busy=1;
    hlp_model_flush();hlp_world_flush();OFQ2_Finish();ofgl_gpu_pending=0;
    /* Topology and per-bone bounds refer to the optional reduced models.
     * Drop those references only after every queued reader has retired. */
    hlp_topology_reset();HLP_GL_StudioRigReset();HLP_GL_ReleaseStudioLOD();
    busy=0;return 1;
}
extern int hlp_zone_reclaim_cache_helps(void);
static void hlp_lit_reclaim(void)
{
    /* Lit surfaces, topology and studio UV conversions live in the optional
     * cache arena. When that arena cannot return memory to the failing
     * request, keep them, and drain the GPU only when there is something to
     * free that can help: retired textures or the reduced studio models. */
    if(!hlp_zone_reclaim_cache_helps()){
        int released=hlp_lod_reclaim();
        /* The skin pool's added chunks are optional too (fewer slots only
         * means more packet rebuilds). Never inside a draw. */
        if(hlp_model_slots>HLP_MODEL_BASE_SLOTS&&!hlp_topology_pinned){
            hlp_model_flush();hlp_world_flush();OFQ2_Finish();ofgl_gpu_pending=0;
            released|=hlp_model_shrink();
        }
        if(hlp_retired_count){OFQ2_Finish();ofgl_gpu_pending=0;hlp_retire_collect();released=1;}
        if(released)hlp_lit_reclaims++;
        return;
    }
    hlp_studio_uv_reset();
    /* Required game/save allocations take priority over an optional cache.
     * Drain before freeing texture storage that a queued draw still reads. */
    int released=hlp_lod_reclaim();
    if(!released&&!hlp_lit_bytes&&!hlp_retired_count&&!hlp_topology_bytes)return;
    OFQ2_Finish();ofgl_gpu_pending=0;hlp_retire_collect();hlp_lit_reset();
    hlp_topology_reset();
    hlp_lit_budget=hlp_lit_budget>=2*1024*1024?hlp_lit_budget-2*1024*1024:0;
    hlp_lit_reclaims++;
}
static int hlp_lit_build(hlp_lit_entry *e,const glpoly2_t *p,const ofgl_tex_t *base,
                       const ofgl_tex_t *light,int twice,float distance)
{
    float min_s=1e30f,min_t=1e30f,max_s=-1e30f,max_t=-1e30f;
    for(int i=0;i<p->numverts;i++){
        float s=p->verts[i][3]*base->w,t=p->verts[i][4]*base->h;
        if(!ofgl_finite(s)||!ofgl_finite(t)||fabsf(s)>65536||fabsf(t)>65536)return 0;
        if(s<min_s)min_s=s;if(t<min_t)min_t=t;if(s>max_s)max_s=s;if(t>max_t)max_t=t;
    }
    /* The sampler clamps these face-local textures. An extra border would
     * turn common 256x256 faces into 512x512 allocations (four times larger)
     * without adding any samples used by the nearest-filtered interior. */
    int os=(int)floorf(min_s),ot=(int)floorf(min_t),w=1,h=1;
    while(w<ceilf(max_s)-os&&w<512)w*=2;
    while(h<ceilf(max_t)-ot&&h<512)h*=2;
    if(w<max_s-os||h<max_t-ot)return 0;
    /* Derive the affine base-texel -> lightmap-texel map from the face.
     * This also handles rotated/scaled texture axes without assuming 16:1. */
    float sx[3],tx[3],ls[3],lt[3],det=0;
    for(int j=1;j+1<p->numverts;j++){
        const float *v[3]={p->verts[0],p->verts[j],p->verts[j+1]};
        for(int i=0;i<3;i++){sx[i]=v[i][3]*base->w;tx[i]=v[i][4]*base->h;ls[i]=v[i][5]*light->w;lt[i]=v[i][6]*light->h;}
        det=(sx[1]-sx[0])*(tx[2]-tx[0])-(sx[2]-sx[0])*(tx[1]-tx[0]);
        if(fabsf(det)>0.01f)break;
    }
    if(fabsf(det)<=0.01f)return 0;
    float ds[2],dt[2],origin[2];
    for(int k=0;k<2;k++){
        float *l=k?lt:ls;
        ds[k]=((l[1]-l[0])*(tx[2]-tx[0])-(l[2]-l[0])*(tx[1]-tx[0]))/det;
        dt[k]=((sx[1]-sx[0])*(l[2]-l[0])-(sx[2]-sx[0])*(l[1]-l[0]))/det;
        origin[k]=l[0]+ds[k]*(os+0.5f-sx[0])+dt[k]*(ot+0.5f-tx[0]);
    }
    size_t poly_bytes=OFGL_WorldPolyBytes(p->numverts);
    unsigned bytes=w*h*2+poly_bytes+p->numverts*VERTEXSIZE*sizeof(float);
    if(bytes>HLP_LIT_BUDGET/4)return 0;
    while(hlp_lit_bytes+bytes>hlp_lit_budget){
        if(hlp_lit_scan_frame==hlp_async_flips+1&&distance>=hlp_lit_worst_distance*0.8f)return 0;
        hlp_lit_entry *old=NULL;
        float worst=0;
        for(unsigned i=0;i<HLP_LIT_SLOTS;i++)if(hlp_lit[i].key){
            if(hlp_lit[i].distance>worst)worst=hlp_lit[i].distance;
            if(!old||hlp_lit[i].distance>old->distance)old=&hlp_lit[i];
        }
        hlp_lit_worst_distance=worst;hlp_lit_scan_frame=hlp_async_flips+1;
        if(!old||distance>=worst*0.8f)return 0;
        hlp_lit_free(old);
    }
    void *storage=hlp_zone_cache_malloc(poly_bytes+p->numverts*VERTEXSIZE*sizeof(float),hlp_lit_budget);
    void *allocation=storage?hlp_zone_cache_malloc(w*h*2+127,hlp_lit_budget):NULL;
    uint16_t *pixels=allocation?(uint16_t *)(((uintptr_t)allocation+63)&~(uintptr_t)63):NULL;
    if(!storage||!pixels){
        free(storage);free(allocation);
        /* Evicted pixels can still be read by queued GPU work. Keep useful
         * cache entries and defer new baking until the ordinary next-frame
         * fence recovers those bytes; do not stall or discard the whole cache
         * because one asynchronous retirement has not completed yet. */
        if(hlp_lit_bytes||hlp_retired_count){
            hlp_lit_defer_frame=hlp_async_flips+1;
            return 0;
        }
        /* Do not search the whole page pool for every visible polygon after
         * an unsuccessful optional reservation. Retry at a smaller capacity,
         * then disable baking for this map if even that cannot fit. */
        hlp_lit_reset();
        hlp_lit_budget=hlp_lit_budget>=2*1024*1024?hlp_lit_budget-2*1024*1024:0;
        return 0;
    }
    hlp_mul_init();
    for(int y=0;y<h;y++)for(int x=0;x<w;x++){
        int u=(int)floorf(origin[0]+ds[0]*x+dt[0]*y);
        int v=(int)floorf(origin[1]+ds[1]*x+dt[1]*y);
        if(u<0)u=0;if(u>=light->w)u=light->w-1;if(v<0)v=0;if(v>=light->h)v=light->h-1;
        unsigned l=light->texels[v*light->w+u];
        if(twice){
            /* R_BlendLightmaps modulates by 128/192 before doubling. Match
             * the native GPU's RGB565 vertex-colour quantization exactly. */
            unsigned r=((l>>11)*22)>>5,g=(((l>>5)&63)*43)>>6,b=((l&31)*22)>>5;
            l=(r<<11)|(g<<5)|b;
        }
        unsigned s=(os+x)&(base->w-1),t=(ot+y)&(base->h-1);
        pixels[y*w+x]=hlp_multiply565(base->texels[t*base->w+s],l,twice);
    }
    e->vertices=(float *)((uint8_t *)storage+poly_bytes);
    memcpy(e->vertices,p->verts,p->numverts*VERTEXSIZE*sizeof(float));
    for(int i=0;i<p->numverts;i++){
        e->vertices[i*VERTEXSIZE+3]=(p->verts[i][3]*base->w-os)/w;
        e->vertices[i*VERTEXSIZE+4]=(p->verts[i][4]*base->h-ot)/h;
    }
    e->poly=OFGL_BuildWorldPoly(storage,e->vertices,p->numverts);
    e->image=(ofgl_tex_t){.texels=pixels,.allocation=allocation,.w=w,.h=h,.wrap_s=GL_CLAMP_TO_EDGE,.wrap_t=GL_CLAMP_TO_EDGE};
    OFQ2_CacheClean(pixels,w*h*2);OFQ2_TextureCacheFlush();
    OFQ2_TexCreate(&e->image.gtex,pixels,w,h,w*h*2);e->image.gtex_valid=1;
    e->key=p;e->base_version=base->version;e->light_version=light->version;
    e->twice=twice;e->distance=distance;e->bytes=bytes;hlp_lit_bytes+=bytes;hlp_lit_builds++;
    if(distance>hlp_lit_worst_distance)hlp_lit_worst_distance=distance;
    return 1;
}
/* The texture-chain fast path skips the static-light attempt only while the
 * cache is disabled, i.e. exactly when HLP_GL_DrawLitSurface returns 0. */
int HLP_GL_LitCacheActive(void)
{
    if(!hlp_lit_cv)hlp_lit_cv=Cvar_Get("gl_pocket_litcache",hlp_fragment_enabled()?"0":"1",0);
    return hlp_lit_cv->value!=0;
}
int HLP_GL_DrawLitSurface(const glpoly2_t *p,unsigned light_id,int twice)
{
    if(!hlp_lit_cv)hlp_lit_cv=Cvar_Get("gl_pocket_litcache",hlp_fragment_enabled()?"0":"1",0);
    ofgl_tex_t *base=hlp_bound_image();
    if(!hlp_lit_cv->value||!hlp_lit_budget||!p||p->numverts<3||p->numverts>32||!base||!base->texels||
       light_id>=OFGL_MAX_TEX||!ofgl_tex[light_id].texels||base->has_alpha||
       (base->w&(base->w-1))||(base->h&(base->h-1))||!OFGL_WorldPolysEnabled()||
       ofgl_blend_on||hlp_alpha_test||hlp_fog_on||!ofgl_depth_test||!ofgl_depth_mask||
       hlp_depth_func!=GL_LEQUAL||ofgl_cur_color[0]!=1||ofgl_cur_color[1]!=1||ofgl_cur_color[2]!=1)return 0;
    hlp_world_flush();
    /* PVS texture chains include surfaces outside the view. Do not spend the
     * bounded cache on those before the later world draw rejects them. */
    if(ofgl_obj_dirty){const ofq2_texture_t *t;float w,h;if(!ofgl_begin3d(&t,&w,&h, 1))return 0;}
    ofgl_world_prepare();
    float lo[3],hi[3],center[3],extent[3],minz,maxz;
    memcpy(lo,p->verts[0],sizeof lo);memcpy(hi,lo,sizeof hi);
    for(int i=1;i<p->numverts;i++)for(int k=0;k<3;k++){
        float v=p->verts[i][k];if(v<lo[k])lo[k]=v;if(v>hi[k])hi[k]=v;
    }
    for(int k=0;k<3;k++){center[k]=(lo[k]+hi[k])*0.5f;extent[k]=(hi[k]-lo[k])*0.5f+0.25f;}
    if(ofgl_box_bounds(center,extent,&minz,&maxz)<0)return 1;
    float distance=fmaxf(minz,1.0f);
    unsigned bucket=((((uintptr_t)p>>4)*2654435761u)>>25)*4;
    hlp_lit_entry *e=&hlp_lit[bucket];
    for(unsigned i=bucket;i<bucket+4;i++){
        if(hlp_lit[i].key==p){e=&hlp_lit[i];break;}
        if(!hlp_lit[i].key||hlp_lit[i].distance>e->distance)e=&hlp_lit[i];
    }
    ofgl_tex_t *light=&ofgl_tex[light_id];
    if(e->key!=p||e->base_version!=base->version||e->light_version!=light->version||e->twice!=twice){
        if(hlp_lit_defer_frame==hlp_async_flips+1)return 0;
        if(e->key&&e->key!=p&&e->frame+2>=hlp_async_flips&&distance>=e->distance*0.8f)return 0;
        if(e->key)hlp_lit_free(e);
        if(!hlp_lit_build(e,p,base,light,twice,distance))return 0;
    }else hlp_lit_hits++;
    e->age=++hlp_lit_age;e->frame=hlp_async_flips;e->distance=distance;
    if(distance>hlp_lit_worst_distance)hlp_lit_worst_distance=distance;
    ofgl_tex_t saved=*base;*base=e->image;
    ofgl_array_t old=ofgl_va_vertex;
    ofgl_va_vertex=(ofgl_array_t){(const uint8_t *)e->vertices,3,VERTEXSIZE*sizeof(float),1};
    OFGL_DrawWorldPolys(&e->poly,1);
    ofgl_va_vertex=old;*base=saved;
    return 1;
}
