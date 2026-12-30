/* SPDX-License-Identifier: GPL-3.0-or-later
 * The short way for a late decal (pocket_world_chain.inc, "Late decals"). A
 * decal is a small polygon that stays as it is. When the ordinary way (glBegin
 * to glEnd, ofgl_begin3d, hlp_gl_raw_batch) has given one to the GPU, the words
 * of its corners are left here; in the next pictures only its box is held
 * against the view, with the tests of hlp_gl_raw_batch, and the words go out
 * again.
 *
 * The late decals of the world or of one brush model are drawn in one state.
 * hlp_decal_open looks at it before the first of them, and what it found holds
 * until HLP_GL_DecalsDone. A record holds
 *  - while the decal has its polygon (a new one: HLP_GL_DecalForget),
 *  - for the state it was made in (hlp_decal_serial),
 *  - for textures of the same size and wrapping (hlp_decal_size),
 *  - at distances that call for the same grid of coordinates.
 * Whatever does not fit goes the ordinary way, which makes the record again. */
#define HLP_DECAL_CORNERS 12u
struct hlp_decal_words {
    const void *poly;                      /* NULL: empty */
    uint32_t serial,size;
    float center[3],extent[3],largest,max_st;
    float scale;                           /* of the grid around the center; 0: the world's grid */
    uint16_t count,alpha;                  /* count 0: only the box is known, the decal was not on the screen */
    uint32_t words[6u*HLP_DECAL_CORNERS],triangles[HLP_DECAL_CORNERS-2u];
} __attribute__((aligned(64)));
static struct hlp_decal_words hlp_decal_word[HLP_DECAL_SLOTS]; /* by the engine's number of the decal */
static const void *hlp_decal_take_poly;
static uint32_t hlp_decal_serial=1;
static struct { uint32_t key,colour; int mode,textured,cull; } hlp_decal_state;
static int hlp_decal_opened,hlp_decal_ok,hlp_decal_fresh,hlp_decal_drawn;
static uint32_t hlp_decal_setting;         /* key of hlp_decal_prepared, the state words of the last decal */
static hlp_prepared *hlp_decal_prepared;
#ifdef HLP_CHECK_WORK
static unsigned hlp_decal_asked,hlp_decal_short,hlp_decal_out,hlp_decal_compared,hlp_decal_wrong;
#endif

static inline uint32_t hlp_decal_size(const ofgl_tex_t *t)
{
    return (uint32_t)t->gtex.width<<16|(uint32_t)t->gtex.height<<2|
        (t->wrap_s==GL_CLAMP||t->wrap_s==GL_CLAMP_TO_EDGE?2u:0u)|(t->wrap_t==GL_CLAMP||t->wrap_t==GL_CLAMP_TO_EDGE?1u:0u);
}
/* From hlp_gl_raw_batch: the decal hlp_decal_take is not on the screen ... */
static __attribute__((noinline)) void hlp_decal_keep_box(const float *center,const float *extent)
{
    struct hlp_decal_words *r=hlp_decal_take;
    const uint32_t size=hlp_decal_size(hlp_bound_image());
    hlp_decal_take=NULL;
    if(r->poly==hlp_decal_take_poly&&r->serial==hlp_decal_serial&&r->size==size)return;
    r->serial=hlp_decal_serial;r->size=size;r->count=0;
    for(int k=0;k<3;k++){r->center[k]=center[k];r->extent[k]=extent[k];}
    r->poly=hlp_decal_take_poly;
}
/* ... or has just been drawn. */
static __attribute__((noinline)) void hlp_decal_keep(const uint32_t *vertices,unsigned n,const uint32_t *triangles,unsigned nt,
    float scale,const float *center,const float *extent,float largest,float max_st,int alpha)
{
    struct hlp_decal_words *r=hlp_decal_take;
    const unsigned words=(scale?5u:6u)*n;
    const uint32_t size=hlp_decal_size(hlp_bound_image());
    hlp_decal_take=NULL;
#ifdef HLP_CHECK_WORK
    if(r->count&&r->poly==hlp_decal_take_poly&&r->serial==hlp_decal_serial&&r->size==size&&r->scale==scale){
        hlp_decal_compared++;
        if((r->count!=n||nt!=n-2u||r->alpha!=alpha||r->largest!=largest||r->max_st!=max_st||memcmp(r->center,center,12)||memcmp(r->extent,extent,12)||
            memcmp(r->words,vertices,words*4u)||memcmp(r->triangles,triangles,nt*4u))&&hlp_decal_wrong++<20u)
            Com_Printf("HLP_WORK the words of a decal differ\n");
    }
#endif
    r->poly=NULL;
    if(n>HLP_DECAL_CORNERS||nt!=n-2u)return;
    r->serial=hlp_decal_serial;r->size=size;r->scale=scale;r->largest=largest;r->max_st=max_st;
    r->count=(uint16_t)n;r->alpha=(uint16_t)alpha;
    for(int k=0;k<3;k++){r->center[k]=center[k];r->extent[k]=extent[k];}
    for(unsigned i=0;i<words;i++)r->words[i]=vertices[i];
    for(unsigned i=0;i<nt;i++)r->triangles[i]=triangles[i];
    r->poly=hlp_decal_take_poly;
}
/* The state the decals about to be drawn have in common. */
static __attribute__((noinline)) void hlp_decal_open(void)
{
    hlp_state_flush(0); /* as glBegin */
    if(hlp_state_new)hlp_state_look();
    const int cull=ofgl_cull_on?((ofgl_cull_face==GL_FRONT)==(ofgl_front_face==GL_CCW)?1:2):0;
    const int mode=(int)ofgl_texenv_mode(0),textured=ofgl_tex2d_enabled;
    const uint32_t colour=(uint32_t)hlp_cur_color_bytes[0]|(uint32_t)hlp_cur_color_bytes[1]<<8|(uint32_t)hlp_cur_color_bytes[2]<<16|(uint32_t)hlp_cur_color_bytes[3]<<24;
    if(hlp_decal_state.key!=hlp_state_key||hlp_decal_state.colour!=colour||hlp_decal_state.mode!=mode||
       hlp_decal_state.textured!=textured||hlp_decal_state.cull!=cull){
        hlp_decal_state.key=hlp_state_key;hlp_decal_state.colour=colour;hlp_decal_state.mode=mode;
        hlp_decal_state.textured=textured;hlp_decal_state.cull=cull;
        hlp_decal_serial++;
    }
    hlp_decal_opened=1;hlp_decal_fresh=1;hlp_decal_ok=0;
    if(!ofgl_gpu_ok||!hlp_state_key||hlp_in_begin||hlp_quad_n||hlp_effect_ready||hlp_water_mode||hlp_water_open||hlp_raw_defer||
       hlp_light_active||hlp_light_candidate()||hlp_mat_flags||ofgl_tex2d_on[1]||ofgl_view_scale!=1.0f||ofgl_depth_scale!=1.0f||
       !hlp_gpu_offset_supported()||!ofgl_supports(OFQ2_CAP_GEOMETRY)||!ofgl_geometry_cv->value||!hlp_gpu_cv->value)return;
    ofgl_prepare_projection();
    ofgl_world_prepare();
    hlp_decal_ok=ofgl_world_raw_matrix!=0;
}
/* The surface state after another decal of the same kind: only the texture is new. */
static inline int hlp_decal_texture(ofgl_tex_t *image,int alpha)
{
    const uint32_t key=hlp_prepared_key(alpha,image);
    hlp_prepared *const p=hlp_decal_prepared;
    if(!p||key!=hlp_decal_setting||p->key!=key||(key>>25&3u)==2u)return 0;
    const ofq2_texture_t *t=&image->gtex;
    hlp_texture_sample(image);
    p->words[3]=t->addr;p->words[4]=t->width;p->words[5]=(uint32_t)(uint16_t)(t->height-1)<<16|(uint16_t)(t->width-1);
    p->words[8]=image->wrap_s==GL_CLAMP||image->wrap_s==GL_CLAMP_TO_EDGE?(uint32_t)(image->w-1)<<16:0;
    p->words[10]=image->wrap_t==GL_CLAMP||image->wrap_t==GL_CLAMP_TO_EDGE?(uint32_t)(image->h-1)<<16:0;
    HLP_GPU_SetTriWords(p->words);
    if(p->plane)HLP_GPU_SetAlphaState(p->alpha_control&(1u<<20)?hlp_alpha_address(image->alpha):0,p->alpha_control);
    return 1;
}
/* 1: the decal is drawn or not on the screen. 0: the ordinary way, nothing done. */
int HLP_GL_DecalShort(unsigned at,const void *poly,int texnum)
{
    hlp_decal_take=NULL;
    if(!hlp_decal_opened)hlp_decal_open();
    if(!hlp_decal_ok||at>=HLP_DECAL_SLOTS||!poly||(unsigned)texnum-1u>=OFGL_MAX_TEX-1u)return 0;
    struct hlp_decal_words *const r=hlp_decal_word+at;
    ofgl_tex_t *const image=ofgl_tex+texnum;
    ofq2_object_state_t object;
    float near_z=0,far_z=0;
#ifdef HLP_CHECK_WORK
    if(!(++hlp_decal_asked&1023u)&&hlp_short(32))Com_Printf("HLP_CHECK_WORK decals %u asked: short %u, not on the screen %u; compared %u, wrong %u\n",
        hlp_decal_asked,hlp_decal_short,hlp_decal_out,hlp_decal_compared,hlp_decal_wrong);
#endif
    if(r->poly!=poly||r->serial!=hlp_decal_serial||!image->gtex_valid||r->size!=hlp_decal_size(image)||hlp_cpu_state_of(image)||!hlp_short(512))goto ordinary;
    const int inside=ofgl_box_bounds(r->center,r->extent,&near_z,&far_z);
    if(inside<0){
#ifdef HLP_CHECK_WORK
        hlp_decal_out++;
#endif
        return 1;
    }
    if(!r->count||!(inside&OFGL_BOUNDS_GUARD)||near_z<16.0f||far_z>4096.0f||near_z<r->max_st/32.0f||!ofgl_world_precision(r->max_st,near_z,far_z))goto ordinary;
    const int wide=ofgl_supports(HLP_GPU_CAP_WIDE)&&4*fmaxf(fabsf(ofgl_pc_xs),fabsf(ofgl_pc_ys))/(256.0f*near_z)<=1.0f/32;
    if(wide?r->scale!=0:r->scale==0||hlp_local_basis(&object,r->center,r->largest,near_z)!=r->scale)goto ordinary;
    const int bound=ofgl_tex_bound[0];
    ofgl_tex_bound[0]=texnum;
    OFQ2_TexBindDomain(&image->gtex);
    if(hlp_decal_fresh||!hlp_decal_texture(image,r->alpha)){
        (void)ofgl_fb();ofgl_fb_clear.fb=NULL; /* a clear that waits comes first */
        OFQ2_TexBindDomain(&image->gtex);
        ofgl_setup_tri_state(&image->gtex,r->alpha);
        hlp_gpu_offset_setup();
        hlp_decal_setting=hlp_prepared_key(r->alpha,image);
        hlp_decal_prepared=hlp_prepared_state+hlp_prepared_place(hlp_decal_setting);
        if(hlp_decal_prepared->key!=hlp_decal_setting)hlp_decal_prepared=hlp_prepared_state+(hlp_prepared_place(hlp_decal_setting)^1u);
        hlp_decal_fresh=0;
    }
    int sent;
    if(wide){
        sent=ofgl_geometry_state_ready||OFQ2_SetObjectState(&ofgl_world_object);
        if(sent)ofgl_geometry_state_ready=1;
        sent=sent&&HLP_GPU_DrawWideBatch(r->words,r->count,r->triangles,r->count-2u);
    }else{
        ofgl_geometry_state_ready=0;
        sent=OFQ2_SetObjectState(&object)&&HLP_GPU_DrawGeometryBatch(r->words,r->count,r->triangles,r->count-2u);
    }
    ofgl_tex_bound[0]=bound;
    if(sent){
        ofgl_gpu_slots_valid=0;ofgl_gpu_pending=1;hlp_decal_drawn=1;
        hlp_raw_batches++;hlp_raw_vertices+=r->count;hlp_geometry_triangles+=r->count-2u;
#ifdef HLP_CHECK_WORK
        hlp_decal_short++;
#endif
        return 1;
    }
ordinary:
    hlp_decal_fresh=1;
    hlp_decal_take=r;hlp_decal_take_poly=poly;
    return 0;
}
/* After the last decal of a pass. */
void HLP_GL_DecalsDone(void)
{
    hlp_decal_take=NULL;hlp_decal_opened=0;
    if(hlp_decal_drawn){hlp_decal_drawn=0;OFQ2_Kick();} /* as ofgl_end3d */
}
/* The decal of this number has got a new polygon. */
void HLP_GL_DecalForget(unsigned at)
{
    if(at<HLP_DECAL_SLOTS)hlp_decal_word[at].poly=NULL;
}
