/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pocket_fragment.h"
static cvar_t *hlp_fragment_cv,*hlp_alphakey_cv;
static unsigned hlp_fragment_uploads,hlp_fragment_blends;
/* gl_pocket_fragment and gl_pocket_gpu are looked at when a picture begins and
 * when the core's capabilities change, not at each of the 1,500 questions a
 * picture asks. */
static int hlp_fragment_on;
static void hlp_fragment_refresh(void)
{
    int on=0;
    if(ofgl_supports(HLP_GPU_CAP_FRAGMENT)){
        if(!hlp_fragment_cv)hlp_fragment_cv=Cvar_Get("gl_pocket_fragment","1",0);
        on=hlp_fragment_cv->value&&hlp_gpu_cv&&hlp_gpu_cv->value;
    }
    static float alphakey;
    const float key=hlp_alphakey_cv?hlp_alphakey_cv->value:0.0f;
    if(on!=hlp_fragment_on||key!=alphakey){hlp_fragment_on=on;alphakey=key;hlp_state_forget();}
}
static inline int hlp_fragment_enabled(void){return hlp_fragment_on;}
static int hlp_alpha_enabled(void)
{return hlp_fragment_enabled()&&ofgl_supports(HLP_GPU_CAP_ALPHA_PLANE);}
static void hlp_state_look(void);
#include "pocket_gl_keyed.inc"
/* Masked ('{') textures under a plain alpha test use the texel colour key
 * instead of the alpha plane. Where their alpha is only 0 or 255, transparent
 * texels are stored as 0x0000 (opaque black is stored as 1), so the key
 * skips exactly the texels the test would discard: the same pixels, without
 * the per-fragment alpha-plane fetch. On a Pocket, close railings drawn
 * through the plane showed as a dark slab with one see-through pixel column
 * per texel (c1a0e); qsim and the RTL replay of the same views draw them
 * correctly, so the key path avoids the fetch. Requires: no blending (the plane would
 * also be the blend alpha), a test that fails for alpha 0 and passes for a
 * full texel at this vertex alpha. gl_pocket_alphakey 0 restores the plane.
 * Returns 1 for the texture itself, 2 for its keyed copy (soft edges, full
 * vertex alpha; pocket_gl_keyed.inc), 0 for the plane. */
static int hlp_alpha_key(ofgl_tex_t *t,int alpha)
{
    if(!t||!t->has_alpha||ofgl_blend_on||!hlp_alpha_test)return 0;
    if(!hlp_alphakey_cv)hlp_alphakey_cv=Cvar_Get("gl_pocket_alphakey","1",0);
    if(!hlp_alphakey_cv->value)return 0;
    if(t->partial_alpha){
        if(alpha!=255||!hlp_short(64))return 0;
        if(hlp_state_new)hlp_state_look();
        return hlp_keyed_find(t)||hlp_keyed_make(t)?2:0;
    }
    float ref=hlp_alpha_ref*65025.0f;
    unsigned full=255u*(unsigned)(alpha<0?0:alpha>255?255:alpha);
    if(hlp_alpha_func==GL_GREATER){unsigned thr=(unsigned)floorf(ref);return full>thr;}
    if(hlp_alpha_func==GL_GEQUAL){unsigned thr=(unsigned)ceilf(ref);return thr>0&&full>=thr;}
    return 0;
}
static int hlp_fragment_fog_supported(void)
{
    if(!hlp_fragment_enabled()||!ofgl_finite(ofgl_depth_scale)||ofgl_depth_scale<=0)return 0;
    if(hlp_fog_mode==GL_LINEAR)
        return ofgl_finite(hlp_fog_start)&&ofgl_finite(hlp_fog_end)&&hlp_fog_start<=0&&hlp_fog_end>0;
    return (hlp_fog_mode==GL_EXP||hlp_fog_mode==GL_EXP2)&&ofgl_finite(hlp_fog_density)&&hlp_fog_density>=0;
}
static unsigned hlp_fragment_blend_mode(void)
{
    if(hlp_blend_src==GL_SRC_ALPHA&&hlp_blend_dst==GL_ONE)return 1;
    if(hlp_blend_src==GL_ONE&&hlp_blend_dst==GL_ONE)return 2;
    if(hlp_blend_src==GL_ZERO&&hlp_blend_dst==GL_SRC_COLOR)return 3;
    if(hlp_blend_src==GL_DST_COLOR&&hlp_blend_dst==GL_SRC_COLOR)return 4;
    return 0;
}
/* Material shader (HLP_GPU_CAP_SHADER, os30 OS30_SHADER; gl_pocket_shader 0
 * restores legacy shading). Every surface state sent by ofgl_setup_tri_state
 * also sends the program its draws need, legacy (NULL) unless asked for:
 *  - GL fog: FOG with the fog colour as target. The 0x61 curve is the one of
 *    hlp_fragment_fog_table (same format, indexed by the Z-test depth). The
 *    release core (GC_NO_FOG) draws fogged batches unfogged.
 *  - a lit run of the lightmap unit (hlp_lm_draw): LIGHTMAP, DOUBLE unless
 *    hlp_lm_x1 (overbright off), so the luxel survives a fog program;
 *  - hlp_mat_flags/hlp_mat_tint: a constant material of the batch (world
 *    glColor as TINT instead of vertex words, studio kRenderTransAdd).
 * Paths that set hlp_mat_* do so after ofgl_begin3d (whose deferred 2D quads
 * must not see them), force the next surface state (ofgl_batch_alpha = -1)
 * and clear them when the batch ends. */
static cvar_t *hlp_shader_cv;
static cvar_t *hlp_queue_cv;
static cvar_t *hlp_farclip_cv; /* gl_pocket_farclip (of_gl1.c HLP_GL_FarClip) */ /* gl_pocket_queue (of_gl1.c hlp_gl_acquire) */
static uint32_t hlp_mat_flags;
static uint16_t hlp_mat_tint;
static int hlp_lm_x1;
/* RI.fogColor while single-pass lit faces are drawn: upstream fogs each of
 * the two passes with a colour worked out for the pass count
 * (GL_SetupFogColorForSurfacesEx); a face drawn once takes the real colour. */
static const float *hlp_fog_single;
static uint32_t hlp_shader_stat[6]; /* setups with a program: fog, lit, material, legacy; GL fog on; drawn on the GPU */
/* Screen fade as post tint (HLP_GL_ScreenFadeBegin/End): every draw of the
 * frame up to where CL_DrawHUD draws the fade quad. */
static uint16_t hlp_post_target,hlp_post_weight;
static uint32_t hlp_post_key;
static uint32_t hlp_post_stat[4]; /* frames tinted, fades left to the quad, mismatches at the quad, multiply passes under a coloured tint */
/* A tint lerp(c, P, w) applied to each draw's source equals the quad over
 * the finished frame for replacing and source-over draws; additive draws take
 * only the scale (1 - w); multiplying passes (the lightmap pass, blend 3/4,
 * and the dynamic-light pass) take none and are exact only when P is black,
 * where the tint is a pure scale of what they multiply. hlp_post_multiply counts such draws per frame: a coloured fade
 * after a frame that had them keeps the quad. */
static uint32_t hlp_post_multiply,hlp_post_multiply_last;
static int hlp_light_active; /* pocket_gl_lightmap.inc */
static inline int hlp_shader_on(void)
{
    if(!hlp_shader_ready)return 0;
    if(!hlp_shader_cv)hlp_shader_cv=Cvar_Get("gl_pocket_shader","1",0);
    return hlp_shader_cv->value!=0.0f;
}
static inline uint16_t hlp_float_565(const float *c)
{
    unsigned v[3];
    for(int k=0;k<3;k++){
        float f=c[k];if(!(f>=0))f=0;if(f>1)f=1;
        v[k]=(unsigned)(f*(k==1?63.0f:31.0f)+0.5f);
    }
    return (uint16_t)((v[0]<<11)|(v[1]<<5)|v[2]);
}
static __attribute__((noinline)) void hlp_shader_setup(int frag,int fog)
{
    if(hlp_light_active||(ofgl_blend_on&&hlp_fragment_blend_mode()>=3))hlp_post_multiply++;
    if(!frag||!hlp_shader_on()){HLP_GPU_SetShader(NULL);hlp_shader_stat[3]++;return;}
    hlp_shader_t s={0};
    s.flags=hlp_mat_flags;s.tint=hlp_mat_tint;
    if(hlp_lm_draw&&hlp_lm_x1)s.flags=(s.flags&~(3u<<16))|HLP_SHADER_LIGHTMAP;
    if(fog){
        s.flags|=HLP_SHADER_FOG;
        s.target=hlp_float_565(hlp_lm_draw&&hlp_fog_single?hlp_fog_single:hlp_fog_color);
        hlp_shader_stat[0]++;
    }
    /* 2D (orthographic) draws: upstream's fog distance is the eye z, 0. */
    if(fog&&ofgl_proj[11]==0.0f){s.flags&=~HLP_SHADER_FOG;s.target=0;hlp_shader_stat[0]--;}
    if(!s.flags&&!hlp_post_weight){HLP_GPU_SetShader(NULL);hlp_shader_stat[3]++;return;}
    /* Any other source switches the unit off: keep the legacy doubled luxel. */
    if(hlp_lm_draw&&!(s.flags&(3u<<16)))s.flags|=HLP_SHADER_LIGHTMAP|HLP_SHADER_DOUBLE;
    s.post_target=hlp_post_target;s.post_weight=hlp_post_weight;
    if(hlp_post_weight){
        const unsigned bm=ofgl_blend_on?hlp_fragment_blend_mode():0;
        if(bm==1||bm==2)s.post_target=0; /* additive: scale only */
        else if(bm==3||bm==4||hlp_light_active){
            /* A multiplying pass scales the already tinted destination:
             * its own source stays untinted (exact for a black target). */
            s.post_target=s.post_weight=0;
            if(hlp_post_target)hlp_post_stat[3]++;
        }
    }
    if(hlp_lm_draw)hlp_shader_stat[1]++;
    if(hlp_mat_flags)hlp_shader_stat[2]++;
    HLP_GPU_SetShader(&s);
}
/* frag: hlp_fragment_enabled(); t: hlp_bound_image(); key: hlp_alpha_key(t,alpha)
 * when the caller evaluated it, else -1 (the caller found no alpha texture
 * under blend or test, for which the key is 0). */
static inline __attribute__((always_inline)) void hlp_fragment_setup(int alpha,int frag,ofgl_tex_t *t,int key)
{
    HLP_GPU_SetDepthBias(0);
    if(!frag){HLP_GPU_SetFragmentState(0,0,0);if(hlp_shader_ready)hlp_shader_setup(0,0);return;}
    unsigned mode=ofgl_blend_on?hlp_fragment_blend_mode():0;
    uint32_t control=HLP_FRAGMENT_ENABLE|((hlp_depth_func&7)<<3)|mode|((unsigned)alpha<<8);
    uint32_t fog[3]={0};
    if(hlp_fog_on)hlp_shader_stat[4]++;
    if(hlp_fog_on&&hlp_fragment_fog_supported()){
        hlp_shader_stat[5]++;
        /* Three repeated fog configurations cover the world's base/lightmap
         * passes. Cache CPU-built curves; upload only when hardware state
         * changes. No frame/depth reads or fence are needed for either. */
        typedef struct {float key[5];uint32_t table[512];int valid;} fog_entry;
        static fog_entry entries[3];static int current=-1,next;static unsigned serial;
        float key[5]={(float)hlp_fog_mode,hlp_fog_density,hlp_fog_start,hlp_fog_end,ofgl_depth_scale};
        int match=-1;
        for(int i=0;i<3;i++)if(entries[i].valid&&!memcmp(key,entries[i].key,sizeof key)){match=i;break;}
        if(match<0){
            match=next;next=(next+1)%3;
            memcpy(entries[match].key,key,sizeof key);entries[match].valid=1;
            unsigned fn=hlp_fog_mode==GL_LINEAR?0:hlp_fog_mode==GL_EXP2?2:1;
            hlp_fragment_fog_table(entries[match].table,fn,hlp_fog_density,hlp_fog_start,hlp_fog_end,ofgl_depth_scale);
            current=-1;
        }
        /* A shader core forgets the curve on a GPU reset. */
        if(match!=current||serial!=HLP_GPU_FogSerial()||(hlp_shader_ready&&!HLP_GPU_ShaderFogLoaded())){
            HLP_GPU_LoadFogTable(entries[match].table);current=match;serial=HLP_GPU_FogSerial();hlp_fragment_uploads++;
        }
        control|=HLP_FRAGMENT_FOG;
        for(int k=0;k<3;k++){
            float f=hlp_fog_color[k];if(!(f>=0))f=0;if(f>1)f=1;
            fog[k]=(unsigned)(f*(k==1?63*256:31*256)+0.5f);
        }
    }
    HLP_GPU_SetFragmentState(control,fog[0]|(fog[1]<<16),fog[2]);
    if(hlp_shader_ready)hlp_shader_setup(1,(control&HLP_FRAGMENT_FOG)!=0);
    if(ofgl_supports(HLP_GPU_CAP_ALPHA_PLANE)){
        uint32_t ctl=0,address=0;
        if(key<0)key=0;
        if(!key&&t&&t->has_alpha&&(ofgl_blend_on||hlp_alpha_test)){
            address=hlp_alpha_address(t->alpha);ctl|=1u<<20;
        }
        if(hlp_alpha_test&&!key){
            float ref=hlp_alpha_ref*65025.0f;
            unsigned fn=hlp_alpha_func&7;
            if((fn==2||fn==5)&&ref!=floorf(ref))fn=fn==2?0:7;
            unsigned threshold=(unsigned)((fn==1||fn==6)?ceilf(ref):floorf(ref));
            ctl|=(1u<<19)|(fn<<16)|threshold;
        }
        HLP_GPU_SetAlphaState(address,ctl);
    }
    if(mode)hlp_fragment_blends++;
}

/* Screen fade (engine dll_int/cl_game.c CL_DrawScreenFade). The quad is
 *   non-modulate: GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, colour (r,g,b,alpha):
 *       c -> lerp(c, rgb, alpha / 255)
 *   modulate:     GL_ZERO, GL_SRC_COLOR with m = (fade * alpha + (255 - alpha) * 255) >> 8:
 *       c -> c * m / 255, a lerp toward black when m is the same for r, g, b
 * drawn over everything before it in the frame (after fog: the quad is 2D).
 * Begin, right after R_BeginFrame, tints the frame's draws from then on with
 * the fade the frame will draw; End, where the quad would be drawn, stops it
 * and returns 1 when the quad is to be left out. A coloured modulate fade, no
 * shader, or gl_pocket_shader 0 keep the quad. */
static cvar_t *hlp_fade_cv;
static int hlp_post_program(int alpha,int r,int g,int b,int flags,uint16_t *target,uint16_t *weight)
{
    if(alpha<=0||!hlp_fragment_enabled()||!hlp_shader_on())return 0;
    /* gl_pocket_fadetint 0: the quad (comparison with the post tint) */
    if(!hlp_fade_cv)hlp_fade_cv=Cvar_Get("gl_pocket_fadetint","1",0);
    if(!hlp_fade_cv->value)return 0;
    if(alpha>255)alpha=255;
    if(!(flags&2)){ /* not FFADE_MODULATE (shake.h) */
        *target=ofgl_rgba_to_565((uint32_t)(r&255)|((uint32_t)(g&255)<<8)|((uint32_t)(b&255)<<16));
        *weight=(uint16_t)((alpha*256+127)/255);
        return 1;
    }
    unsigned m[3];const int c[3]={r&255,g&255,b&255};
    for(int k=0;k<3;k++)m[k]=((unsigned)(c[k]*alpha+(255-alpha)*255)&65535u)>>8;
    if(m[0]!=m[1]||m[0]!=m[2])return 0;
    *target=0;*weight=(uint16_t)(256u-(m[0]*256u+127u)/255u);
    return 1;
}
static uint32_t hlp_post_hash(int alpha,int r,int g,int b,int flags)
{
    return ((uint32_t)alpha&511u)|(((uint32_t)r&255u)<<9)|(((uint32_t)g&255u)<<17)|(((uint32_t)b&127u)<<25)^((uint32_t)flags*2654435761u);
}
int HLP_GL_ScreenFadeBegin(int alpha,int r,int g,int b,int flags)
{
    uint16_t target=0,weight=0;
    hlp_fragment_refresh(); /* the first call of every picture */
    hlp_post_multiply_last=hlp_post_multiply;hlp_post_multiply=0;
    int on=hlp_shader_ready&&hlp_post_program(alpha,r,g,b,flags,&target,&weight);
    /* a coloured tint cannot reach through multiplying passes: the quad */
    if(on&&target&&hlp_post_multiply_last)on=0;
#ifdef HLP_FADE_DEBUG
    if(alpha)Com_Printf("HLP_FADE a=%d rgb=%d,%d,%d flags=%d on=%d target=%04x weight=%u mult=%u\n",alpha,r,g,b,flags,on,target,weight,hlp_post_multiply_last);
#endif
    if(!on&&!hlp_post_weight){hlp_post_key=0;return 0;}
    hlp_world_flush(); /* nothing of the last frame takes the new tint */
    hlp_post_target=on?target:0;hlp_post_weight=on?weight:0;
    hlp_post_key=on?hlp_post_hash(alpha,r,g,b,flags):0;
    HLP_GPU_SetPostTint(hlp_post_target,hlp_post_weight);
    ofgl_batch_alpha=-1;
    if(on)hlp_post_stat[0]++;
    return on;
}
int HLP_GL_ScreenFadeEnd(int alpha,int r,int g,int b,int flags)
{
    if(!hlp_post_weight){
        if(alpha>0&&hlp_shader_ready)hlp_post_stat[1]++;
        return 0;
    }
    /* What was drawn so far (deferred 2D quads included) keeps the tint. */
    hlp_world_flush();
    const int same=hlp_post_key==hlp_post_hash(alpha,r,g,b,flags);
    hlp_post_target=hlp_post_weight=0;hlp_post_key=0;
    HLP_GPU_SetPostTint(0,0);
    HLP_GPU_SetShader(NULL); /* the next surface state sets its own program */
    ofgl_batch_alpha=-1;
    if(!same)hlp_post_stat[2]++;
    return same;
}
