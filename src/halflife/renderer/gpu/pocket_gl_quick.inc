/* SPDX-License-Identifier: GPL-3.0-or-later
 * The short way for a world face that is as it was. Most faces of a picture have
 * been drawn before: their words lie in memory, the lightmap unit's constants are
 * worked out, their light styles have the values they had. All that is left to
 * ask then stands in one cache line, the first of the face's polygon
 * (ofgl_world_poly_t): is it on the screen, and may the GPU take it as it is.
 *
 * HLP_GL_QuickMake writes the record when HLP_GL_WorldLit has taken a face whose
 * words the GPU has fetched before. It holds
 *  - while q_serial is the present hlp_quick_serial. That changes with what
 *    concerns many faces at once: another atlas or block generation, another
 *    gl_pocket_lightmaps, a stored texture or lightmap page that a record names
 *    being replaced (ofgl_tex_t.quick);
 *  - until the polygon's words change (hlp_world_write_barrier) or its place in
 *    the cache goes to another face (hlp_world_ref_valid);
 *  - while the light styles have the values noted in it.
 * Its answer for one view (hlp_quick_look) is kept for that view.
 * The caller answers for the rest: the entity's pass, the texture (the one bound
 * is stored at the size of the face's own), decals on the face or in reach of it, moving lights
 * (pocket_world_chain.inc). Whatever does not fit goes the ordinary way. */
#define HLP_QUICK_NO 0u  /* the ordinary way */
#define HLP_QUICK_DRAW 1u
#define HLP_QUICK_OUT 2u /* not on the screen */
static uint32_t hlp_quick_view,hlp_quick_batch,hlp_quick_atlas;
static const float *hlp_quick_eye;
static const int *hlp_quick_values;
static int hlp_quick_pages,hlp_quick_edge=1;
#ifdef HLP_CHECK_WORK
static unsigned hlp_quick_asked,hlp_quick_wrong,hlp_quick_count[3],hlp_quick_went_on;
static unsigned hlp_quick_note(unsigned state)
{
    hlp_quick_count[state]++;
    if(!(++hlp_quick_asked&4095u)&&hlp_short(32))Com_Printf("HLP_CHECK_WORK faces %u asked: ordinary way %u, short %u, not on the screen %u; wrong %u; batches %u, went on with a texture %u\n",
        hlp_quick_asked,hlp_quick_count[0],hlp_quick_count[1],hlp_quick_count[2],hlp_quick_wrong,hlp_world_batches,hlp_quick_went_on);
    return state;
}
#else
#define hlp_quick_note(state) (state)
#endif

/* The batch about to be filled: the bound texture and the state have passed the
 * tests of HLP_GL_WorldLit, and the view has its name. */
static __attribute__((noinline)) int hlp_quick_open(void)
{
    hlp_quick_batch=0;
    if(!hlp_world_batch||!hlp_short(8)||!OFGL_WorldPolysEnabled())return 0;
    const unsigned batch=hlp_world_batches+1u;
    if(!hlp_world_count||hlp_lm_checked!=batch)hlp_lm_batch_check(batch);
    /* below 7 a face that recedes steeply needs another test (HLP_LM_GRAZE). The
     * atlas (hlp_lm_reserve) is only asked for: the ordinary way makes it. */
    if(hlp_lm_check||hlp_lm_cvar<7||hlp_lm.warm!=HLP_LM_ROWS||hlp_lm.epoch!=OFQ2_FastEpoch()||
       (unsigned)hlp_quick_pages>hlp_lm.pages)return 0;
    const int edge=!(hlp_lmedge_cv&&hlp_lmedge_cv->value==0.0f);
    if(hlp_quick_atlas!=hlp_lm.serial||hlp_quick_edge!=edge){hlp_quick_atlas=hlp_lm.serial;hlp_quick_edge=edge;hlp_quick_serial++;}
    ofgl_prepare_projection();
    ofgl_world_prepare();
    if(!hlp_world_bounds_serial)return 0;
    ((ofgl_tex_t *)hlp_lm_base)->quick=1; /* records may have been made with another frame of an animation */
    hlp_quick_view=hlp_lm_view_tag(hlp_quick_eye)<<2;
    hlp_quick_batch=batch;
    return 1;
}
/* Before the faces of a texture, which is bound: the eye in the space of the
 * faces, the number of lightmap pages, the present values of the light styles.
 * 0: the ordinary way for all of them. */
int HLP_GL_QuickBegin(const float *eye,int pages,const int *values)
{
    hlp_quick_eye=eye;hlp_quick_pages=pages;hlp_quick_values=values;
    return hlp_quick_open();
}
/* What HLP_GL_WorldCullSurface, HLP_GL_WorldLit and OFGL_DrawWorldPolys ask of a
 * face in this view. */
static __attribute__((noinline)) unsigned hlp_quick_look(const ofgl_world_poly_t *q)
{
    float near_z=0,far_z=0,far2,h2;
    const int inside=ofgl_box_bounds(q->center,q->extent,&near_z,&far_z);
    if(inside<0)return HLP_QUICK_OUT;
    if(!(inside&OFGL_BOUNDS_GUARD)||near_z<16.0f||far_z>16384.0f||near_z<q->max_st/32.0f||
       !ofgl_world_precision(q->max_st,near_z,far_z))return HLP_QUICK_NO;
    return hlp_lm_edge_on(q,hlp_quick_eye,q->q_plane,&far2,&h2)&&hlp_quick_edge?HLP_QUICK_NO:HLP_QUICK_DRAW;
}
static inline unsigned hlp_quick_find(const msurface_t *fa,ofgl_world_poly_t **poly)
{
    if(!hlp_world_ref_valid(fa,fa->polys,(unsigned)fa->pocket_slot-1u,fa->pocket_gen))return HLP_QUICK_NO;
    ofgl_world_poly_t *q=fa->pocket_poly;
    /* a batch that ended meanwhile asks the state again, and may have begun
     * another block generation */
    if((hlp_quick_batch!=hlp_world_batches+1u||hlp_quick_atlas!=hlp_lm.serial)&&!hlp_quick_open())return HLP_QUICK_NO;
    if(!q->q_kind||q->q_serial!=hlp_quick_serial)return HLP_QUICK_NO;
    for(unsigned m=0;m<4u&&q->q_styles[m]!=255;m++)
        if(hlp_quick_values[q->q_styles[m]]!=q->q_light[m])return HLP_QUICK_NO;
    unsigned state=q->q_view^hlp_quick_view;
    if(state>3u){state=hlp_quick_look(q);q->q_view=hlp_quick_view|state;}
    *poly=q;
    return state;
}
/* The next faces show another texture, which nobody has bound yet. When all of
 * the pending batch came by the short way, only that texture is new to it: the
 * state stays, and so do the answers of HLP_GL_QuickBegin. 1: the batch goes on
 * with it, and it is bound. */
int HLP_GL_QuickTexture(unsigned texture)
{
    if(!hlp_world_count||hlp_world_quick!=hlp_world_count||hlp_quick_batch!=hlp_world_batches+1u||hlp_quick_atlas!=hlp_lm.serial||
       hlp_lm.want_reset||ofgl_active_tmu||texture-1u>=OFGL_MAX_TEX-1u||!hlp_short(128))return 0;
    ofgl_tex_t *const image=ofgl_tex+texture;
    if(!hlp_lm_base_ready(image)||hlp_cpu_state_of(image)||(hlp_alpha_test&&!hlp_lm_masked(image)))return 0;
    unsigned n=hlp_world_runs;
    if(!n)hlp_world_run_texture=ofgl_tex_bound[0];
    else if(hlp_world_run[n-1u].first==hlp_world_count)n--; /* none of its faces was on the screen */
    if(n==HLP_WORLD_RUNS)return 0;
    hlp_world_run[n].first=(uint16_t)hlp_world_count;hlp_world_run[n].texture=(uint16_t)texture;
    hlp_world_runs=n+1u;
    ofgl_tex_bound[0]=(int)texture;image->allocated=1;
    hlp_lm_base=image;image->quick=1;
#ifdef HLP_CHECK_WORK
    hlp_quick_went_on++;
#endif
    return 1;
}
/* Would the ordinary way (ofgl_begin3d, OFGL_DrawWorldPolys) let the GPU take the
 * faces of the pending batch just as they are? What HLP_GL_QuickBegin asked of
 * the state still holds: whoever changes it sends the batch first. */
static int hlp_quick_state(void)
{
    return !hlp_quad_n&&ofgl_gpu_ok&&ofgl_draw_enabled(OFGL_DRAW_INDEXED)&&ofgl_view_scale==1.0f&&!ofgl_tex2d_on[1]&&!hlp_mat_flags&&
        (ofgl_texenv_mode(0)==GL_REPLACE||
         (ofgl_cur_color[0]==1.0f&&ofgl_cur_color[1]==1.0f&&ofgl_cur_color[2]==1.0f&&ofgl_cur_color[3]==1.0f))&&
        ofgl_supports(HLP_GPU_CAP_FETCH)&&hlp_fetch_cv->value&&hlp_gpu_offset_supported()&&ofgl_world_projection_enabled()&&hlp_short(128);
}
/* Between two opaque textures of a batch nothing else changes in the surface state. */
static inline int hlp_quick_retexture(ofgl_tex_t *image,unsigned shift)
{
    const ofq2_texture_t *t=&image->gtex;
    hlp_texture_sample(image);
    HLP_GPU_LightmapUnit(hlp_lm.base,HLP_LM_PITCH_LOG2,shift,1);
    return HLP_GPU_SetTriTexture(t->addr,t->width,(uint32_t)(uint16_t)(t->height-1)<<16|(uint16_t)(t->width-1));
}
/* Sends 'n' faces from number 'first' on with the texture bound now: the commands
 * the ordinary way would send. fresh: others may have drawn since the last such
 * faces. 0: nothing drawn. */
static int hlp_quick_run(unsigned first,unsigned n,int fresh)
{
    ofgl_world_poly_t *const *const polys=hlp_world_polys+first;
    hlp_lm_rec *const lit=hlp_world_lit+first;
    ofgl_tex_t *const image=hlp_bound_image();
    unsigned kinds=0,was=0;
    if(!image)return 0;
    for(unsigned i=0;i<n;i++)kinds|=1u<<(lit[i].on&7u);
    if(kinds&~(1u<<4|1u<<3|1u<<2))return 0;
    if(hlp_paint&&(kinds&(kinds-1u))){ /* the order stays: one run for each change of kind */
        for(unsigned i=0,end;i<n;i=end){
            const unsigned kind=lit[i].on&7u;
            for(end=i+1u;end<n&&(lit[end].on&7u)==kind;)end++;
            if(!hlp_quick_run(first+i,end-i,fresh)){
                if(i)__builtin_trap(); /* only the first can be refused */
                return 0;
            }
            fresh=0;
        }
        return 1;
    }
    const unsigned cull=ofgl_cull_on?((ofgl_cull_face==GL_FRONT)==(ofgl_front_face==GL_CCW)?1u:2u):0u;
    if(hlp_alpha_test&&image->has_alpha)hlp_frame_has_alpha=1;
    if(fresh){
        (void)ofgl_fb();ofgl_fb_clear.fb=NULL; /* a clear that waits comes first */
        OFQ2_TexBindDomain(&image->gtex);
    }
    for(unsigned kind=4;kind>=2u;kind--){ /* the order of hlp_world_draw */
        if(!(kinds>>kind&1u))continue;
        if(was)HLP_GPU_LightmapUnit(hlp_lm.base,HLP_LM_PITCH_LOG2,kind,1);
        else if(fresh||hlp_alpha_test||!hlp_quick_retexture(image,kind)){
            hlp_lm_draw=1;HLP_GPU_LightmapIntent(hlp_lm.base,HLP_LM_PITCH_LOG2,kind);
            if(fresh&&hlp_alpha_test)hlp_lm_sync(); /* changed luxels, where OFGL_DrawWorldPolys sends them */
            ofgl_setup_tri_state(&image->gtex,255);
            if(fresh&&!hlp_alpha_test)hlp_lm_sync();
            hlp_gpu_offset_setup();
            hlp_lm_draw=0;HLP_GPU_LightmapIntent(0,0,0);
            if(!ofgl_geometry_state_ready){
                if(!OFQ2_SetObjectState(&ofgl_world_object))return 0;
                ofgl_geometry_state_ready=1;
            }
        }
        was=kind;hlp_gc_stat[17]++;
        hlp_wide_fan_t fans[8];uint32_t adds[8];unsigned fan=0;
        for(unsigned i=0;i<n;i++){
            if((lit[i].on&7u)!=kind)continue;
            const ofgl_world_poly_t *p=polys[i];
            fans[fan]=(hlp_wide_fan_t){p->words,p->count,2};adds[fan++]=(uint32_t)lit[i].cs;
            hlp_geometry_triangles+=p->count-2;
            if(fan==8u){if(!HLP_GPU_DrawWideFansLit(fans,adds,fan,cull))__builtin_trap();fan=0;}
        }
        if(fan&&!HLP_GPU_DrawWideFansLit(fans,adds,fan,cull))__builtin_trap();
    }
    for(unsigned i=0;i<n;i++)lit[i].on=0;
    ofgl_gpu_pending=1;ofgl_gpu_slots_valid=0;
    return 1;
}
/* The pending batch, all of whose 'count' faces came by the short way. */
static __attribute__((noinline)) void hlp_quick_draw(unsigned runs,unsigned count)
{
    const int bound=ofgl_tex_bound[0],state=hlp_quick_state();
    unsigned first=0,end=runs?hlp_world_run[0].first:count;
    int fresh=1,sent=0;
    if(runs)ofgl_tex_bound[0]=hlp_world_run_texture;
    for(unsigned i=0;;i++){
        if(first<end){ /* else the texture's faces are all off the screen */
            if(state&&hlp_quick_run(first,end-first,fresh)){fresh=0;sent=1;}
            else{hlp_world_lit_n=end-first;hlp_world_draw(first,end-first);fresh=1;}
        }
        if(i==runs)break;
        first=end;end=i+1u<runs?hlp_world_run[i+1u].first:count;
        ofgl_tex_bound[0]=hlp_world_run[i].texture;
    }
    hlp_world_lit_n=0;
    ofgl_tex_bound[0]=bound;
    if(sent)OFQ2_Kick(); /* as ofgl_end3d */
}
/* 0: the ordinary way, nothing done. 1: in the batch. 2: not on the screen. */
int HLP_GL_QuickFace(const msurface_t *fa)
{
    ofgl_world_poly_t *q;
    const unsigned state=hlp_quick_note(hlp_quick_find(fa,&q));
    if(state!=HLP_QUICK_DRAW)return (int)state;
    const unsigned n=hlp_world_count;
    q->q_epoch=hlp_epoch16();
    hlp_world_lit[n].cs=(int)q->q_adds;hlp_world_lit[n].on=(uint8_t)(q->q_kind|HLP_LM_QUICK);
    hlp_world_polys[n]=q;
    hlp_world_lit_n++;hlp_world_quick++;hlp_world_count=n+1u;
    if(n+1u==sizeof(hlp_world_polys)/sizeof(*hlp_world_polys))hlp_world_flush();
    return 1;
}
/* After HLP_GL_WorldLit took the face (no moving light on it, no decals). */
void HLP_GL_QuickMake(const msurface_t *fa)
{
    if(!hlp_world_ref_valid(fa,fa->polys,(unsigned)fa->pocket_slot-1u,fa->pocket_gen))return;
    ofgl_world_poly_t *q=fa->pocket_poly;
    if(q->q_kind&&q->q_serial==hlp_quick_serial)return; /* it holds, only this view is not for it */
    ofgl_tex_t *base=(ofgl_tex_t *)hlp_lm_base; /* the one HLP_GL_WorldLit took it with */
    unsigned ok=q->fetch==OFGL_WORLD_FETCH_PUBLISHED&&q->raw_ok&&q->xyz_ok&&q->word_stride==6&&q->lm_shift&&
        q->tex_w==(int16_t)base->gtex.width&&q->tex_h==(int16_t)base->gtex.height&&base->gtex_valid&&
        q->lm_block==-1&&q->light_version==0xffffu&&
        (int32_t)(q->lm_until-hlp_texture_frame)>0x20000000; /* a flickering face asks for its grid again */
    for(unsigned m=0;m<4u&&ok;m++){
        q->q_styles[m]=fa->styles[m];
        if(fa->styles[m]==255)break;
        q->q_light[m]=(uint16_t)fa->cached_light[m];
        ok=q->q_light[m]==fa->cached_light[m];
    }
    if(!ok){q->q_kind=0;return;}
    q->q_view=0;
    q->q_adds=hlp_lm_adds(q->lm_cs,q->lm_ct,q->base_s,q->base_t);
    q->q_plane=fa->plane;q->q_serial=hlp_quick_serial;q->q_kind=q->lm_shift;
    base->quick=1;ofgl_tex[q->lm_texnum].quick=1;
}
/* The luxels of the face are about to change. */
void HLP_GL_QuickDrop(const msurface_t *fa)
{
    if(hlp_world_ref_valid(fa,fa->polys,(unsigned)fa->pocket_slot-1u,fa->pocket_gen))
        ((ofgl_world_poly_t *)fa->pocket_poly)->q_kind=0;
}
#ifdef HLP_CHECK_WORK
/* gl_pocket_short without 16: the short way only says what it would do, the
 * ordinary way draws, and both are compared. */
static struct { const msurface_t *face; ofgl_world_poly_t *poly; unsigned state,made; } hlp_quick_probe;
int HLP_GL_QuickChecks(void){return hlp_short_cv&&!((int)hlp_short_cv->value&16);}
void HLP_GL_QuickProbe(const msurface_t *fa)
{
    hlp_quick_probe.face=fa;
    hlp_quick_probe.state=hlp_quick_note(hlp_quick_find(fa,&hlp_quick_probe.poly));
    hlp_quick_probe.made=hlp_lm_made;
    hlp_lm_took=NULL;
}
void HLP_GL_QuickCompare(const msurface_t *fa)
{
    const ofgl_world_poly_t *q=hlp_quick_probe.poly;
    const char *what=NULL;
    if(hlp_quick_probe.face!=fa)return;
    hlp_quick_probe.face=NULL;
    if(hlp_quick_probe.state==HLP_QUICK_NO)return;
    if(hlp_quick_probe.state==HLP_QUICK_OUT){if(hlp_lm_took)what="drawn though not on the screen";}
    else if(hlp_lm_took!=q)what="not taken by the unit";
    else{
        float lo,hi;const ofgl_tex_t *base=hlp_lm_base;
        const int inside=ofgl_world_bounds((ofgl_world_poly_t *)q,&lo,&hi);
        if(hlp_lm_took_rec.on!=q->q_kind||hlp_lm_adds(hlp_lm_took_rec.cs,hlp_lm_took_rec.ct,q->base_s,q->base_t)!=q->q_adds)what="other constants";
        else if(hlp_lm_made!=hlp_quick_probe.made)what="constants worked out again";
        else if(!(inside>=0&&(inside&OFGL_BOUNDS_GUARD))||!q->xyz_ok||!q->raw_ok||lo<16.0f||hi>16384.0f||lo<q->max_st/32.0f||
            !ofgl_world_precision(q->max_st,lo,hi)||q->word_stride!=6)what="not for the worker";
        else if(q->fetch!=OFGL_WORLD_FETCH_PUBLISHED||q->tex_w!=(int16_t)base->gtex.width||q->tex_h!=(int16_t)base->gtex.height||
            q->lm_block!=-1||q->light_version!=0xffffu)what="other words";
        for(unsigned m=0;!what&&m<4u&&fa->styles[m]!=255;m++)
            if(fa->cached_light[m]!=hlp_quick_values[fa->styles[m]])what="other light";
    }
    if(what&&hlp_quick_wrong++<20u)Com_Printf("HLP_WORK a face by the short way: %s\n",what);
}
#endif
