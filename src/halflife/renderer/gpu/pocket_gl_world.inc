/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Immutable BSP vertices are packed once, then sent as indexed fans. The
 * worker transforms/projects them while the rasterizer consumes earlier fans.
 * The fetch extension reads cache-owned words in place; eviction/mutation
 * retires outstanding reads first. Older cores retain inline command copies.
 * Reset before a new BSP can reuse polygon addresses.
 */
#define HLP_WORLD_SLOTS 2048u
#define HLP_WORLD_PROBES 32u
/* The polygon's own handle is the lookup, so placement is free: any slot can
 * hold any polygon. Replacement sweeps a clock hand and takes the first slot
 * not drawn in this or the previous presented frame, so a visible working set
 * below capacity is never evicted (an 8-way hashed set evicted ~19% of the
 * visible faces every frame in busy views, each a rebuild plus a batch split
 * and possibly a GPU drain). Only when every probed slot is recent does it
 * fall back to the least recently used of the probes. */
static struct {
    const glpoly2_t *key; ofgl_world_poly_t *poly; float *vertices;
    float so,to; unsigned light,age,frame;
} hlp_world_cache[HLP_WORLD_SLOTS] __attribute__((aligned(64))); /* an entry within one cache line */
static unsigned hlp_world_age,hlp_world_hand;
/* A slot's generation changes whenever the slot stops holding what it held
 * (eviction): a face's record of its polygon (msurface_t pocket_*,
 * HLP_GL_WorldCullSurface) is valid while the generation and the cache epoch
 * it saw are current. The epoch changes on a reset and whenever a generation
 * wraps, so a generation repeats only under a newer epoch. One byte per slot
 * keeps the table small enough to stay cached. */
static uint8_t hlp_world_slot_gen[HLP_WORLD_SLOTS];
static uint32_t hlp_world_epoch=1;
static inline void hlp_world_slot_retire(unsigned h)
{
    if(!++hlp_world_slot_gen[h])hlp_world_epoch++;
}
static unsigned hlp_world_victim(void)
{
    unsigned best=HLP_WORLD_SLOTS;
    for(unsigned n=0;n<HLP_WORLD_PROBES;n++){
        unsigned i=hlp_world_hand;hlp_world_hand=(hlp_world_hand+1)&(HLP_WORLD_SLOTS-1);
        if(!hlp_world_cache[i].key||(hlp_async_flips-hlp_world_cache[i].frame>=2u&&
           (uint16_t)(hlp_epoch16()-hlp_world_cache[i].poly->q_epoch)>=2u))return i; /* q_epoch: by the short way */
        if(best==HLP_WORLD_SLOTS||hlp_world_cache[i].age<hlp_world_cache[best].age)best=i;
    }
    return best;
}
static int hlp_world_cache_exhausted;
static int hlp_world_batch;
static ofgl_world_poly_t *hlp_world_polys[128];
static unsigned hlp_world_batches,hlp_world_surfaces;
static unsigned hlp_world_hits,hlp_world_misses,hlp_world_evictions,hlp_world_pressure;
/* A batch in which every face came by the short way may go on with another
 * texture (pocket_gl_quick.inc): from face 'first' on it shows that one. */
#define HLP_WORLD_RUNS 48u
static struct { uint16_t first,texture; } hlp_world_run[HLP_WORLD_RUNS];
unsigned hlp_world_runs; /* textures after the first one */
static int hlp_world_run_texture; /* the first one */
static unsigned hlp_world_quick; /* faces of the batch that came by the short way */
static void hlp_quick_draw(unsigned runs,unsigned count);
/* 'count' faces from number 'first' on; those of hlp_world_lit_n are lit */
static void hlp_world_draw(unsigned first,unsigned count)
{
    ofgl_world_poly_t *const *const pending=hlp_world_polys+first;
    hlp_lm_rec *const pending_lit=hlp_world_lit+first;
    /* Single-pass faces of this batch: hand their constants to the draw and
     * clear the slots for the next batch. */
    hlp_lm_rec lit[sizeof(hlp_world_polys)/sizeof(*hlp_world_polys)];
    ofgl_world_poly_t *order[sizeof(hlp_world_polys)/sizeof(*hlp_world_polys)];
    ofgl_world_poly_t *const *polys=pending;
    if(hlp_world_lit_n){
        /* The faces of a batch are opaque, depth-tested and share texture and
         * state: their order does not matter. Lit and ordinary faces, and the
         * unit's shifts, each need their own surface state, so draw the batch
         * as one run per kind (page and coarse-block faces, shift 3, fine
         * blocks, ordinary) instead of switching wherever the chain mixes
         * them; faces keep their order within a kind. Without the depth test
         * (hlp_paint) the order is what hides a face: it stays. */
        static const uint8_t kind[4]={4,3,2,0},rank[8]={3,4,2,1,0,4,4,4};
        /* Copy the already ordered prefix while checking for a change of
         * order. Keep the queue intact for the uncommon regrouping case. */
        unsigned i=0,last=0;
        for(;i<count;i++){
            const unsigned r=rank[pending_lit[i].on&7u];
            if(r<last&&!hlp_paint)break;
            last=r;lit[i]=pending_lit[i];
        }
        if(i<count){
            unsigned n=0;
            for(unsigned k=0;k<4;k++)for(unsigned j=0;j<count;j++)
                if((pending_lit[j].on&7u)==kind[k]){order[n]=pending[j];lit[n++]=pending_lit[j];}
            if(n==count)polys=order;
            else for(unsigned j=0;j<count;j++)lit[j]=pending_lit[j]; /* unknown shift: original order */
        }
        /* Ordinary faces read only on. WorldLit fills the other fields
         * before enabling the slot for a subsequent lit face. */
        for(unsigned j=0;j<count;j++)pending_lit[j].on=0;
        hlp_world_lit_n=0;hlp_world_lit_draw=lit;
    }
    ofgl_array_t old=ofgl_va_vertex;
    ofgl_va_vertex=(ofgl_array_t){(const uint8_t *)polys[0]->verts,3,VERTEXSIZE*sizeof(float),1};
    OFGL_DrawWorldPolys(polys,count);
    hlp_world_lit_draw=NULL;
    ofgl_va_vertex=old;
}
static void hlp_world_flush_pending(void)
{
    const unsigned count=hlp_world_count,runs=hlp_world_runs,quick=hlp_world_quick;
    hlp_world_count=hlp_world_runs=hlp_world_quick=0; /* draws and allocation callbacks can enter GL again */
    if(quick==count)hlp_quick_draw(runs,count);
    else hlp_world_draw(0,count);
    hlp_world_batches++;hlp_world_surfaces+=count;
}
/* An ordinary face is about to join the batch, or to change luxels in front of
 * it: the faces of all textures but the last go out now, as they would have when
 * that one was bound. */
static __attribute__((noinline)) void hlp_world_cut(void)
{
    const unsigned first=hlp_world_run[hlp_world_runs-1u].first,count=hlp_world_count;
    const int bound=ofgl_tex_bound[0];
    hlp_world_runs--;hlp_world_count=hlp_world_quick=hlp_world_lit_n=first;
    ofgl_tex_bound[0]=hlp_world_run_texture;
    hlp_world_flush_pending();
    ofgl_tex_bound[0]=bound;
    for(unsigned i=0;first+i<count;i++){
        hlp_world_polys[i]=hlp_world_polys[first+i];
        hlp_world_lit[i]=hlp_world_lit[first+i];hlp_world_lit[first+i].on=0;
    }
    hlp_world_count=hlp_world_quick=hlp_world_lit_n=count-first;
}
void HLP_GL_QuickCut(void){if(hlp_world_runs)hlp_world_cut();}
void HLP_GL_WorldBatch(int enabled)
{
    hlp_world_flush();
    hlp_world_batch=enabled;
}
/* The faces that follow are drawn from far to near (HLP_PaintWorld). */
void HLP_GL_WorldPaint(int on)
{
    hlp_world_flush();
    if(hlp_paint!=on){hlp_state_changed();hlp_paint=on;}
}
void HLP_GL_ResetWorld(void)
{
    hlp_effect_reset();
    HLP_GL_WorldBatch(0);
    if(ofgl_supports(HLP_GPU_CAP_FETCH))OFQ2_Finish();
    hlp_studio_uv_reset();
    hlp_topology_reset();
    HLP_GL_StudioRigReset();
    extern void HLP_GL_ReleaseStudioLOD(void);
    HLP_GL_ReleaseStudioLOD();
    extern void HLP_GL_ReleaseStudioScratch(void);
    HLP_GL_ReleaseStudioScratch();
    hlp_lit_reset();
    hlp_decal_reset();
    hlp_lit_budget=HLP_LIT_BUDGET;
    hlp_world_cache_exhausted=0;
    hlp_world_epoch++;
    for(unsigned i=0;i<HLP_WORLD_SLOTS;i++){
        free(hlp_world_cache[i].vertices);hlp_world_cache[i].vertices=NULL;
        free(OFGL_WorldPolyStorage(hlp_world_cache[i].poly));hlp_world_cache[i].poly=NULL;hlp_world_cache[i].key=NULL;
    }
}
void HLP_GL_ReleaseLevel(void)
{
    /* Called after unloading old models, before reading the next BSP. The
     * normal R_NewMap hook runs after that large file allocation, too late
     * to return old geometry and retired texture pages to the shared pool. */
    hlp_light_finish();
    OFQ2_Finish();ofgl_gpu_pending=0;
    extern void HLP_GL_ReleaseLightmaps(void);
    HLP_GL_ReleaseLightmaps();
    hlp_retire_collect();
    HLP_GL_ResetWorld();
    hlp_retire_collect();
    /* The SDK fast tier is a level-scoped bump allocator. Every surviving
     * menu/HUD/world handle must be recreated after its offsets are reused. */
    OFQ2_TexReset();
    for(unsigned i=0;i<OFGL_MAX_TEX;i++)ofgl_tex[i].gtex_valid=0;
    ofgl_flat_ready=0;
}
int HLP_GL_CullCachedSurface(const glpoly2_t *p)
{
    /* No allocation or state changes: a cache miss uses the original draw.
     * A complete, immutable face is rejected only by the same inflated box
     * used at submission. Subdivided water and chained faces stay live. */
    if(!p||p->next||!OFGL_WorldPolysEnabled())return 0;
    unsigned slot=(unsigned)p->pocket_cache[0]-1;
    if(slot>=HLP_WORLD_SLOTS||hlp_world_cache[slot].key!=p||hlp_world_cache[slot].light)return 0;
    ofgl_prepare_projection();ofgl_world_prepare();
    float lo,hi;
    return ofgl_world_bounds(hlp_world_cache[slot].poly,&lo,&hi)<0;
}
static int hlp_draw_world_poly(const glpoly2_t *p,int light,float so,float to)
{
    if(!p||p->numverts<3||p->numverts>OFGL_WORLD_VERTS||!OFGL_WorldPolysEnabled())return 0;
    /* A handle is only a hint: validate the owner after eviction/map reset.
     * Hits avoid scanning eight cache entries for every base/lightmap pass. */
    unsigned h=(unsigned)p->pocket_cache[light]-1;
    int hit=h<HLP_WORLD_SLOTS&&hlp_world_cache[h].key==p&&hlp_world_cache[h].light==(unsigned)light;
    ofgl_world_poly_t *cache=hit?hlp_world_cache[h].poly:NULL;
    if(!hit){
        if(HLP_DETAIL)hlp_world_misses++;
        /* Do not evict a visible face for a PVS face outside the camera.
         * Some intro leaves contain more base/lightmap polygons than the
         * cache can hold; inserting those rejects would thrash every frame. */
        if(!ofgl_obj_dirty){
            float lo[3],hi[3],center[3],extent[3],minz,maxz;
            memcpy(lo,p->verts[0],sizeof lo);memcpy(hi,lo,sizeof hi);
            for(int i=1;i<p->numverts;i++)for(int k=0;k<3;k++){
                float v=p->verts[i][k];if(v<lo[k])lo[k]=v;if(v>hi[k])hi[k]=v;
            }
            for(int k=0;k<3;k++){
                center[k]=(lo[k]+hi[k])*0.5f;
                extent[k]=(hi[k]-lo[k])*0.5f+0.125f+fabsf(center[k])*0.00001f;
            }
            ofgl_world_prepare();
            if(ofgl_box_bounds(center,extent,&minz,&maxz)<0)return 1;
        }
        /* Missing optional geometry must not search every heap page on every
         * surface/frame after memory pressure. Existing entries remain useful;
         * misses use the ordinary GPU/CPU draw path until the next map. */
        if(hlp_world_cache_exhausted){if(HLP_DETAIL)hlp_world_pressure++;return 0;}
        h=hlp_world_victim();cache=hlp_world_cache[h].poly;
        /* Submit CPU batches before evicting a face that the pending batch
         * may hold (one drawn this frame), then retire GPU fetches that can
         * still refer to this entry's immutable vertex storage. */
        int pending=cache&&hlp_async_flips-hlp_world_cache[h].frame<2u;
        for(unsigned i=0;cache&&!pending&&i<hlp_world_count;i++)pending=hlp_world_polys[i]==cache; /* by the short way */
        if(pending)hlp_world_flush();
        if(HLP_DETAIL&&cache)hlp_world_evictions++;
        if(cache)hlp_world_write_barrier(cache);
        free(OFGL_WorldPolyStorage(cache));free(hlp_world_cache[h].vertices);hlp_world_cache[h].vertices=NULL;
        void *storage=hlp_zone_pool_malloc(OFGL_WorldPolyBytes(p->numverts),"Pocket GPU cache");
        /* The world cache saves more work than optional distant meshes.
         * Recover their storage before permanently disabling this cache. */
        if(!storage&&hlp_lod_reclaim())storage=hlp_zone_pool_malloc(OFGL_WorldPolyBytes(p->numverts),"Pocket GPU cache");
        hlp_world_cache[h].key=NULL;hlp_world_cache[h].poly=NULL;hlp_world_slot_retire(h);
        if(!storage){hlp_world_cache_exhausted=1;if(HLP_DETAIL)hlp_world_pressure++;return 0;}
        const float *vertices=p->verts[0];
        if(light){
            float *copy=hlp_zone_pool_malloc(p->numverts*VERTEXSIZE*sizeof(float),"Pocket GPU cache");
            if(!copy&&hlp_lod_reclaim())copy=hlp_zone_pool_malloc(p->numverts*VERTEXSIZE*sizeof(float),"Pocket GPU cache");
            if(!copy){free(storage);hlp_world_cache_exhausted=1;if(HLP_DETAIL)hlp_world_pressure++;return 0;}
            memcpy(copy,vertices,p->numverts*VERTEXSIZE*sizeof(float));
            for(int i=0;i<p->numverts;i++){copy[i*VERTEXSIZE+3]=copy[i*VERTEXSIZE+5]-so;copy[i*VERTEXSIZE+4]=copy[i*VERTEXSIZE+6]-to;}
            hlp_world_cache[h].vertices=copy;vertices=copy;
        }
        cache=OFGL_BuildWorldPoly(storage,vertices,p->numverts);
        hlp_world_cache[h].key=p;hlp_world_cache[h].poly=cache;hlp_geometry_builds++;
        hlp_world_cache[h].light=light;hlp_world_cache[h].so=so;hlp_world_cache[h].to=to;
        ((glpoly2_t *)p)->pocket_cache[light]=h+1;
    }
    else if(hlp_world_cache[h].so!=so||hlp_world_cache[h].to!=to){
        if(HLP_DETAIL)hlp_world_hits++;
        hlp_world_flush();
        hlp_world_slot_retire(h); /* records that saw the old offsets (HLP_GL_WorldLightSurface) */
        /* The dynamic lightmap atlas moves a face between pages each frame.
         * Its positions, bounds, indices and allocation remain immutable;
         * only UVs need refreshing. Queued packets own their vertex words. */
        float *copy=hlp_world_cache[h].vertices;
        for(int i=0;i<p->numverts;i++){
            copy[i*VERTEXSIZE+3]=p->verts[i][5]-so;
            copy[i*VERTEXSIZE+4]=p->verts[i][6]-to;
        }
        cache->tex_w=cache->tex_h=0;
        hlp_world_cache[h].so=so;hlp_world_cache[h].to=to;
    } else if(HLP_DETAIL)hlp_world_hits++;
    hlp_world_cache[h].age=++hlp_world_age;hlp_world_cache[h].frame=hlp_async_flips;
    /* Base and lightmap polygons have identical positions. Reuse the base
     * pass's bounds only after validating its cache owner and full camera /
     * model epoch; eviction or another brush instance must invalidate it. */
    if(light){
        unsigned base=(unsigned)p->pocket_cache[0]-1;
        if(base<HLP_WORLD_SLOTS&&hlp_world_cache[base].key==p&&hlp_world_cache[base].light==0){
            const ofgl_world_poly_t *source=hlp_world_cache[base].poly;
            if(source&&hlp_world_bounds_serial&&source->bounds_epoch==hlp_world_bounds_serial){
                cache->bounds_epoch=source->bounds_epoch;cache->bounds_inside=source->bounds_inside;
                cache->bounds_min_z=source->bounds_min_z;cache->bounds_max_z=source->bounds_max_z;
            }
        }
    }
    if(hlp_world_batch){
        if(hlp_world_runs)hlp_world_cut();
        hlp_world_polys[hlp_world_count++]=cache;
        if(hlp_world_count==sizeof(hlp_world_polys)/sizeof(*hlp_world_polys))hlp_world_flush();
        return 1;
    }
    ofgl_array_t old=ofgl_va_vertex;
    ofgl_va_vertex=(ofgl_array_t){(const uint8_t *)p->verts,3,VERTEXSIZE*sizeof(float),1};
    OFGL_DrawWorldPolys(&cache,1);
    ofgl_va_vertex=old;
    return 1;
}
int HLP_GL_DrawWorldPoly(const glpoly2_t *p){return hlp_draw_world_poly(p,0,0,0);}
int HLP_GL_DrawWorldLightPoly(const glpoly2_t *p,float so,float to){return hlp_draw_world_poly(p,1,so,to);}

/* Texture-chain and lightmap-chain fast paths (gl_rsurf.c pocket_world_chain.inc).
 * They cover only a cached, single, unchained face inside an open world batch
 * and perform exactly the hit path of HLP_GL_CullCachedSurface followed by
 * hlp_draw_world_poly: same bounds, same cache bookkeeping, same batch slot.
 * Anything else returns "not handled" before any side effect, and the caller
 * runs the original R_RenderBrushPoly / DrawGLPolyChain. */
static ofgl_world_poly_t *hlp_world_pending_poly;
static unsigned hlp_world_pending_slot;
int HLP_GL_WorldCull(const glpoly2_t *p)
{
    hlp_world_pending_poly=NULL;
    if(!hlp_world_batch||!p||p->next||p->numverts<3||p->numverts>OFGL_WORLD_VERTS||!OFGL_WorldPolysEnabled())return -1;
    unsigned h=(unsigned)p->pocket_cache[0]-1;
    if(h>=HLP_WORLD_SLOTS||hlp_world_cache[h].key!=p||hlp_world_cache[h].light)return -1;
    ofgl_world_poly_t *poly=hlp_world_cache[h].poly;
    ofgl_prepare_projection();ofgl_world_prepare();
    float lo,hi;
    if(ofgl_world_bounds(poly,&lo,&hi)<0)return 0;
    hlp_world_pending_poly=poly;hlp_world_pending_slot=h;
    return 1;
}
/* A face's records of its polygon's two world-cache entries (msurface_t
 * pocket_*): the base entry (texture pass) and the lightmap-pass entry. Both
 * belong to polys and the cache epoch they were made in; making one in
 * another epoch or for another polygon drops the other. A record is only
 * written from a lookup that passed every test of the original path, and is
 * valid while its slot's generation is unchanged (eviction, a change of the
 * entry's lightmap offsets and every reset change it). */
static inline void hlp_world_ref_own(msurface_t *fa,const glpoly2_t *p)
{
    if(fa->pocket_key!=p||fa->pocket_epoch!=hlp_world_epoch){
        fa->pocket_key=p;fa->pocket_epoch=hlp_world_epoch;fa->pocket_slot=fa->pocket_lslot=0;
    }
}
static inline int hlp_world_ref_valid(const msurface_t *fa,const glpoly2_t *p,unsigned h,unsigned gen)
{
    return h<HLP_WORLD_SLOTS&&fa->pocket_key==p&&fa->pocket_epoch==hlp_world_epoch&&gen==hlp_world_slot_gen[h];
}
/* HLP_GL_WorldCull for a face's single polygon, which the face's base record
 * names: the polygon and the cache table are not read again. The caller has
 * tested the face's flags. */
int HLP_GL_WorldCullSurface(msurface_t *fa)
{
    const glpoly2_t *p=fa->polys;
    hlp_world_pending_poly=NULL;
    if(!hlp_world_batch||!p||!OFGL_WorldPolysEnabled())return -1;
    unsigned h=(unsigned)fa->pocket_slot-1u;
    ofgl_world_poly_t *poly;
    if(hlp_world_ref_valid(fa,p,h,fa->pocket_gen))poly=fa->pocket_poly;
    else{
        if((p->flags&(SURF_DRAWTILED|SURF_CONVEYOR))||p->next||p->numverts<3||p->numverts>OFGL_WORLD_VERTS)return -1;
        h=(unsigned)p->pocket_cache[0]-1;
        if(h>=HLP_WORLD_SLOTS||hlp_world_cache[h].key!=p||hlp_world_cache[h].light)return -1;
        poly=hlp_world_cache[h].poly;
        hlp_world_ref_own(fa,p);
        fa->pocket_poly=poly;fa->pocket_gen=hlp_world_slot_gen[h];fa->pocket_slot=(unsigned short)(h+1u);
    }
    ofgl_prepare_projection();
    if(ofgl_world_prepared!=ofgl_world_epoch)ofgl_world_prepare(); /* which returns at once otherwise */
    float lo,hi;
    if(ofgl_world_bounds(poly,&lo,&hi)<0)return 0;
    hlp_world_pending_poly=poly;hlp_world_pending_slot=h;
    return 1;
}
void HLP_GL_WorldAppend(void)
{
    ofgl_world_poly_t *poly=hlp_world_pending_poly;
    unsigned h=hlp_world_pending_slot;
    hlp_world_pending_poly=NULL;
    if(HLP_DETAIL)hlp_world_hits++;
    if(hlp_world_runs)hlp_world_cut();
    hlp_world_cache[h].age=++hlp_world_age;hlp_world_cache[h].frame=hlp_async_flips;
    hlp_world_polys[hlp_world_count++]=poly;
    if(hlp_world_count==sizeof(hlp_world_polys)/sizeof(*hlp_world_polys))hlp_world_flush();
}
int HLP_GL_WorldLightSurface(msurface_t *fa)
{
    const glpoly2_t *p=fa->polys;
    if(!hlp_world_batch||hlp_light_masked||!p||!OFGL_WorldPolysEnabled())return 0;
    unsigned h=(unsigned)fa->pocket_lslot-1u;
    ofgl_world_poly_t *cache;
    if(hlp_world_ref_valid(fa,p,h,fa->pocket_lgen))cache=fa->pocket_lpoly;
    else{
        if(p->chain||p->numverts<3||p->numverts>OFGL_WORLD_VERTS)return 0;
        h=(unsigned)p->pocket_cache[1]-1;
        if(h>=HLP_WORLD_SLOTS||hlp_world_cache[h].key!=p||hlp_world_cache[h].light!=1u||
           hlp_world_cache[h].so!=0||hlp_world_cache[h].to!=0)return 0;
        cache=hlp_world_cache[h].poly;
        hlp_world_ref_own(fa,p);
        fa->pocket_lpoly=cache;fa->pocket_lgen=hlp_world_slot_gen[h];fa->pocket_lslot=(unsigned short)(h+1u);
    }
    if(HLP_DETAIL)hlp_world_hits++;
    hlp_world_cache[h].age=++hlp_world_age;hlp_world_cache[h].frame=hlp_async_flips;
    /* Base and lightmap polygons have identical positions: take the base
     * pass's bounds when they are current. Bounds of the current view serial
     * are the same whoever worked them out, so a lightmap polygon whose own
     * bounds are current needs nothing from the base polygon. */
    if(!hlp_world_bounds_serial||cache->bounds_epoch!=hlp_world_bounds_serial){
        const ofgl_world_poly_t *source=NULL;
        unsigned base=(unsigned)fa->pocket_slot-1u;
        if(hlp_world_ref_valid(fa,p,base,fa->pocket_gen))source=fa->pocket_poly;
        else{
            base=(unsigned)p->pocket_cache[0]-1;
            if(base<HLP_WORLD_SLOTS&&hlp_world_cache[base].key==p&&hlp_world_cache[base].light==0)source=hlp_world_cache[base].poly;
        }
        if(source&&hlp_world_bounds_serial&&source->bounds_epoch==hlp_world_bounds_serial){
            cache->bounds_epoch=source->bounds_epoch;cache->bounds_inside=source->bounds_inside;
            cache->bounds_min_z=source->bounds_min_z;cache->bounds_max_z=source->bounds_max_z;
        }
    }
    if(hlp_world_runs)hlp_world_cut();
    hlp_world_polys[hlp_world_count++]=cache;
    if(hlp_world_count==sizeof(hlp_world_polys)/sizeof(*hlp_world_polys))hlp_world_flush();
    return 1;
}
/* A masked entity (kRenderTransAlpha: fences, grates, ladders) can be lit by the
 * unit as well: the texel key does the alpha test (hlp_alpha_key), in front of
 * the multiplication, and a texture without holes passes it everywhere. */
static int hlp_lm_masked(ofgl_tex_t *base)
{
    if(!base||(hlp_lm_cvar!=7&&hlp_lm_cvar!=8)||hlp_alpha_func!=GL_GREATER||hlp_alpha_ref>=1.0f||ofgl_cur_color[3]!=1.0f)return 0;
    return !base->has_alpha||hlp_alpha_key(base,255);
}
/* The unit fetches its luxels from the fetch domain of the draw: the base
 * texture has to be in the fast tier already, where the atlas is. (A texture's
 * GPU handle is made by its first draw, which is two-pass.) */
static int hlp_lm_base_ready(const ofgl_tex_t *base)
{
    return base->texels&&!base->degraded&&base->wrap_s==GL_REPEAT&&base->wrap_t==GL_REPEAT&&base->gtex_valid&&OFQ2_TexIsFast(&base->gtex);
}
/* First face of a world batch: is the state the opaque world pass, and can the
 * bound texture be lit by the unit? (Kept out of the per-face path.) */
static __attribute__((noinline)) void hlp_lm_batch_check(unsigned batch)
{
    hlp_lm_checked=batch;hlp_lm_check=0;
    if(hlp_lm.want_reset&&!hlp_world_count)hlp_lm_reset_blocks();
    if(hlp_shader_ready&&(hlp_lm.rescale||(hlp_lm.pages&&hlp_lm.x1!=(uint8_t)hlp_lm_x1))){
        /* luxels premultiplied for the other gl_overbright: resend between
         * batches, two passes until then */
        if(hlp_world_count){hlp_lm_check=5;return;}
        hlp_lm_rescale();
    }
    ofgl_tex_t *base=hlp_bound_image();
    hlp_lm_base=base;
    const int cvar=hlp_light_cv?(int)hlp_light_cv->value:0;
    if(cvar!=hlp_lm_cvar){hlp_lm_cvar=cvar;hlp_lm.serial=++hlp_lm_serial_next;} /* constants may be others */
    if(!hlp_lm_usable())hlp_lm_check=1;
    else if(ofgl_blend_on||(hlp_alpha_test&&!hlp_lm_masked(base))||!ofgl_depth_test||!ofgl_depth_mask||hlp_depth_func!=GL_LEQUAL||
       hlp_light_active||!ofgl_tex2d_enabled||hlp_cpu_state_of(base))hlp_lm_check=4;
    else if(!base||!hlp_lm_base_ready(base))hlp_lm_check=5;
}
/* What a face is asked in a view (pocket_gl_quick.inc) depends on the eye, the
 * focal scale and the clip planes. A tag names each such view: a new tag for
 * every new view, the old one again for a view still in the table of 32 (the
 * world and each brush model see their own eye). A tag is never reused. */
typedef struct { uint32_t key[5],tag,age; } hlp_lm_view;
static hlp_lm_view hlp_lm_views[32];
static uint32_t hlp_lm_view_next,hlp_lm_view_age;
static const hlp_lm_view *hlp_lm_view_last=hlp_lm_views;
static inline int hlp_lm_view_same(const hlp_lm_view *v,const uint32_t *key)
{
    return v->tag&&v->key[0]==key[0]&&v->key[1]==key[1]&&v->key[2]==key[2]&&v->key[3]==key[3]&&v->key[4]==key[4];
}
static __attribute__((noinline)) uint32_t hlp_lm_view_find(const uint32_t *key)
{
    /* eight sets of four: the eye's bits pick the set, the oldest entry goes */
    const uint32_t hash=((key[0]^key[1]*3u^key[2]*5u)*2654435761u)>>29;
    hlp_lm_view *set=hlp_lm_views+hash*4u,*oldest=set;
    for(unsigned i=0;i<4;i++){
        if(hlp_lm_view_same(set+i,key)){set[i].age=++hlp_lm_view_age;hlp_lm_view_last=set+i;return set[i].tag;}
        if(!set[i].tag||set[i].age<oldest->age)oldest=set+i;
    }
    if(!++hlp_lm_view_next)hlp_lm_view_next=1;
    memcpy(oldest->key,key,sizeof oldest->key);oldest->tag=hlp_lm_view_next;oldest->age=++hlp_lm_view_age;
    hlp_lm_view_last=oldest;return oldest->tag;
}
static inline uint32_t hlp_lm_view_tag(const float *eye)
{
    /* the bits of the floats (the build does not assume strict aliasing) */
    const uint32_t *e=(const uint32_t *)eye,*xs=(const uint32_t *)&ofgl_pc_xs;
    const uint32_t key[5]={e[0],e[1],e[2],*xs,hlp_world_bounds_serial};
    if(hlp_lm_view_same(hlp_lm_view_last,key))return hlp_lm_view_last->tag;
    return hlp_lm_view_find(key);
}
/* Is the face seen (nearly) edge-on (HLP_LM_EDGE_ON)? far2, h2: the squares of
 * the distance to its farthest point and of the eye's height over its plane. */
static inline int hlp_lm_edge_on(const ofgl_world_poly_t *poly,const float *eye,const mplane_t *plane,float *far_2,float *h_2)
{
    float d2=0.0f,far2=0.0f;
    for(int a=0;a<3;a++){
        const float p=eye[a],lo=poly->center[a]-poly->extent[a],hi=poly->center[a]+poly->extent[a];
        /* Without branches: o = p<lo ? lo-p : p>hi ? p-hi : 0 and q = the
         * larger of p-lo, hi-p (lo < hi: the extent is at least 1/8; a
         * zero difference is +0 either way). The arithmetic is the one the
         * branchy form compiled to: o*o rounded before it is added (the
         * barrier keeps it from being fused), q*q fused into far2. */
        const float o=fmaxf(fmaxf(lo-p,p-hi),0.0f),q=fmaxf(p-lo,hi-p);
        float oo=o*o;
        __asm__("":"+f"(oo));
        d2+=oo;far2=fmaf(q,q,far2);
    }
    /* PlaneDiff( eye, plane ) in the arithmetic it compiled to where the
     * face is drawn: the off-axis dot product fused as e1n1 + e0n0 + e2n2 */
    float plane_h;
    if(plane->type<3)plane_h=eye[plane->type]-plane->dist;
    else{
        float t=eye[1]*plane->normal[1];
        t=fmaf(eye[0],plane->normal[0],t);t=fmaf(eye[2],plane->normal[2],t);
        plane_h=t-plane->dist;
    }
    const float h2=plane_h*plane_h;
    *far_2=far2;*h_2=h2;
    return h2<HLP_LM_EDGE_ON*HLP_LM_EDGE_ON*d2;
}
#ifdef HLP_CHECK_WORK
static const ofgl_world_poly_t *hlp_lm_took; /* the last face HLP_GL_WorldLit took */
static hlp_lm_rec hlp_lm_took_rec;
static unsigned hlp_lm_made; /* constants worked out so far */
#endif
/* Single-pass variant of HLP_GL_WorldAppend for the face accepted by the last
 * HLP_GL_WorldCull (of_world.h hlp_lm_face): the face joins the batch with its
 * lightmap constants and needs no lightmap pass. Returns 0, with nothing
 * changed, when it has to stay two-pass; the caller then appends it the
 * ordinary way. */
int HLP_GL_WorldLit(const hlp_lm_face *f)
{
    ofgl_world_poly_t *poly=hlp_world_pending_poly;
    if(!poly)return 0;
    if(hlp_world_runs)hlp_world_cut();
    const unsigned batch=hlp_world_batches+1u;
    if(!hlp_world_count||hlp_lm_checked!=batch)hlp_lm_batch_check(batch);
    if(hlp_lm_check){
        hlp_gc_stat[hlp_lm_check==1?9:hlp_lm_check==4?13:14]++;hlp_lm_refused=hlp_lm_check;
        return 0;
    }
    const ofgl_tex_t *base=hlp_lm_base;
    const int own_size=!hlp_lm_smooth&&base->w==f->tex_w&&base->h==f->tex_h; /* smooth light: a block for every face */
    float graze=0.0f;
    {
        float far2,h2;
        if(hlp_lm_edge_on(poly,f->eye,f->plane,&far2,&h2)&&!(hlp_lmedge_cv&&hlp_lmedge_cv->value==0.0f)){hlp_gc_stat[12]++;hlp_lm_refused=3;return 0;}
#ifndef HLP_LM_CELLS
        if(hlp_lm_cvar<7)
#endif
        if(f->tex_w>0&&f->tex_h>0){
            /* A face that recedes too steeply (HLP_LM_GRAZE). k2: stored
             * texels per world unit along the face's denser axis, squared. */
            float ks=(float)base->w/(float)f->tex_w,kt=(float)base->h/(float)f->tex_h;
            if(f->vecs){
                const float *v=f->vecs;
                ks*=ks*(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);kt*=kt*(v[4]*v[4]+v[5]*v[5]+v[6]*v[6]);
            } else {ks*=ks;kt*=kt;}
            /* Q^2 = D^6 k^2 / (focal^2 h^4) against the limit squared */
            const float q=far2*far2*far2*(ks>kt?ks:kt),fh=ofgl_pc_xs*h2;
            if(hlp_lm_cvar<7){
                const float g=(own_size?HLP_LM_GRAZE_PAGE:hlp_lm_cvar==6?HLP_LM_GRAZE_WIDE:HLP_LM_GRAZE)*fh;
                if(q>g*g){hlp_gc_stat[own_size?26:24]++;hlp_lm_refused=11;return 0;}
            }
            graze=h2>0.0f?sqrtf(q)/fh:1e9f;
        }
        (void)graze;
    }
    const ofgl_tex_t *page=hlp_lm_page_texture(f->texnum);
    if(f->page<0||!page||f->tex_w<=0||f->tex_h<=0||!hlp_lm_reserve((unsigned)f->pages)||(unsigned)f->page>=hlp_lm.pages){
        hlp_gc_stat[15]++;hlp_lm_refused=6;return 0;
    }
    hlp_lm_rec *r=&hlp_world_lit[hlp_world_count];
    if(poly->lm_shift&&poly->lm_epoch==(uint16_t)hlp_lm.serial&&poly->lm_bw==base->w&&poly->lm_bh==base->h&&poly->lm_sig==f->light_sig&&poly->lm_gen==page->lm_gen&&
       poly->lm_texnum==(uint16_t)f->texnum&& /* of the texture only its size counts: the frames of an animation share them */
       (int32_t)(hlp_texture_frame-poly->lm_until)<0&&
       (!own_size||(page->lm_slot==(unsigned)f->page+1u&&hlp_lm.tex[f->page]==(uint16_t)f->texnum))){
        /* nothing the constants depend on has changed since they were worked out */
        r->cs=poly->lm_cs;r->ct=poly->lm_ct;r->on=poly->lm_shift;
        if(!own_size)hlp_gc_stat[23]++;
    } else {
        uint32_t until=hlp_texture_frame+0x40000000u;
        poly->lm_shift=0;
        if(own_size){
            /* Stored at its own size: the page is the lookup table. */
            if(!hlp_lm_home(f->texnum,(unsigned)f->page)){hlp_gc_stat[15]++;hlp_lm_refused=6;return 0;}
            r->cs=8+16*f->light_s-f->mins_s+(int)(((unsigned)f->page&3u)*16u*HLP_LM_PAGE);
            r->ct=8+16*f->light_t-f->mins_t+(int)(((unsigned)f->page>>2)*16u*HLP_LM_PAGE);
            r->on=4;
        } else {
            /* Resampled texture: the face's own block. */
            const hlp_lm_grid *b=hlp_lm_block_get(f,base,page,&until);
            if(!b){hlp_gc_stat[hlp_lm_refused==5?14:22]++;return 0;}
            r->cs=(int)((unsigned)b->ax<<b->shift)-b->u0;r->ct=(int)((unsigned)b->ay<<b->shift)-b->v0;
            r->on=b->shift;hlp_gc_stat[23]++;
        }
        poly->lm_cs=(uint16_t)r->cs;poly->lm_ct=(uint16_t)r->ct;poly->lm_shift=r->on;
#ifdef HLP_CHECK_WORK
        hlp_lm_made++;
#endif
        poly->lm_epoch=(uint16_t)hlp_lm.serial;poly->lm_bw=(uint16_t)base->w;poly->lm_bh=(uint16_t)base->h;poly->lm_sig=f->light_sig;poly->lm_gen=page->lm_gen;poly->lm_until=until;
        poly->lm_texnum=(uint16_t)f->texnum;
    }
#ifdef HLP_LM_CELLS
    hlp_lm_cell(r,f,own_size);
    r->tpp=graze>65535.0f?1048575u:(uint32_t)(graze*16.0f); /* the grazing measure, x16 (for the model's log) */
#endif
#ifdef HLP_CHECK_WORK
    hlp_lm_took=poly;hlp_lm_took_rec=*r;
#endif
    hlp_world_lit_n++;hlp_gc_stat[8]++;
    HLP_GL_WorldAppend();
    return 1;
}
/* May masked entities ask for the single pass (hlp_lm_masked)? */
int HLP_GL_LightmapMasked(void)
{
    if(!hlp_lm_usable())return 0;
    const int mode=(int)hlp_light_cv->value;
    return (mode==7||mode==8)&&(!hlp_alphakey_cv||hlp_alphakey_cv->value);
}
int HLP_GL_LightmapMode(void)
{
    if(!hlp_lm_usable())return 0;
    int mode=(int)hlp_light_cv->value;
    return mode>=3&&mode<=5?mode:1;
}
#ifdef HLP_LM_CELLS
/* Diagnostic builds (hlp_lm_cells.h): the luxel rectangle, in its page, of the two-pass face whose lightmap pass follows. */
void HLP_GL_LmRect(int x0,int y0,int w,int h)
{
    hlp_world_flush();
    HLP_GPU_LightmapTag(0xdd000000u|((unsigned)x0&511u)|(((unsigned)y0&4095u)<<9)|(3u<<21));
    HLP_GPU_LightmapTag(0xde000000u|0x800000u|(((unsigned)w-1u)&511u)|((((unsigned)h-1u)&4095u)<<9));
}
#endif
/* Diagnostic builds (hlp_lm_debug.h): label the second-pass draws that follow. */
void HLP_GL_LmTag(int reason)
{
    hlp_world_flush();
    HLP_GPU_LightmapTag(0xdb000000u|((unsigned)reason&255u));
}
