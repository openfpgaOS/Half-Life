/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pocket_fragment.h"
static cvar_t *hlp_fragment_cv;
static unsigned hlp_fragment_uploads,hlp_fragment_blends;
static int hlp_fragment_enabled(void)
{
    if(!ofgl_supports(HLP_GPU_CAP_FRAGMENT))return 0;
    if(!hlp_fragment_cv)hlp_fragment_cv=Cvar_Get("gl_pocket_fragment","1",0);
    return hlp_fragment_cv->value&&hlp_gpu_cv&&hlp_gpu_cv->value;
}
static int hlp_alpha_enabled(void)
{return hlp_fragment_enabled()&&ofgl_supports(HLP_GPU_CAP_ALPHA_PLANE);}
/* Masked ('{') textures under a plain alpha test use the texel colour key
 * instead of the alpha plane. Their alpha is only 0 or 255 and transparent
 * texels are stored as 0x0000 (opaque black is stored as 1), so the key
 * skips exactly the texels the test would discard: the same pixels, without
 * the per-fragment alpha-plane fetch. On a Pocket, close railings drawn
 * through the plane showed as a dark slab with one see-through pixel column
 * per texel (c1a0e); qsim and the RTL replay of the same views draw them
 * correctly, so the key path avoids the fetch. Requires: no blending (the plane would
 * also be the blend alpha), a test that fails for alpha 0 and passes for a
 * full texel at this vertex alpha. gl_pocket_alphakey 0 restores the plane. */
static cvar_t *hlp_alphakey_cv;
static int hlp_alpha_key(const ofgl_tex_t *t,int alpha)
{
    if(!t||!t->has_alpha||t->partial_alpha||ofgl_blend_on||!hlp_alpha_test)return 0;
    if(!hlp_alphakey_cv)hlp_alphakey_cv=Cvar_Get("gl_pocket_alphakey","1",0);
    if(!hlp_alphakey_cv->value)return 0;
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
/* frag: hlp_fragment_enabled(); t: hlp_bound_image(); key: hlp_alpha_key(t,alpha)
 * when the caller evaluated it, else -1 (the caller found no alpha texture
 * under blend or test, for which the key is 0). */
static inline __attribute__((always_inline)) void hlp_fragment_setup(int alpha,int frag,ofgl_tex_t *t,int key)
{
    HLP_GPU_SetDepthBias(0);
    if(!frag){HLP_GPU_SetFragmentState(0,0,0);return;}
    unsigned mode=ofgl_blend_on?hlp_fragment_blend_mode():0;
    uint32_t control=HLP_FRAGMENT_ENABLE|((hlp_depth_func&7)<<3)|mode|((unsigned)alpha<<8);
    uint32_t fog[3]={0};
    if(hlp_fog_on&&hlp_fragment_fog_supported()){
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
        if(match!=current||serial!=HLP_GPU_FogSerial()){
            HLP_GPU_LoadFogTable(entries[match].table);current=match;serial=HLP_GPU_FogSerial();hlp_fragment_uploads++;
        }
        control|=HLP_FRAGMENT_FOG;
        for(int k=0;k<3;k++){
            float f=hlp_fog_color[k];if(!(f>=0))f=0;if(f>1)f=1;
            fog[k]=(unsigned)(f*(k==1?63*256:31*256)+0.5f);
        }
    }
    HLP_GPU_SetFragmentState(control,fog[0]|(fog[1]<<16),fog[2]);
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
