/* SPDX-License-Identifier: GPL-3.0-or-later
 * The GPU has no destination-colour multiply. Rasterize an opaque lightmap
 * pass into a scratch surface using the world's depth buffer, then multiply
 * once in a cached CPU sweep. This avoids CPU UV interpolation, sampling,
 * coverage and per-triangle GPU waits. Masked surfaces retain exact GL_EQUAL
 * software fallback: their alpha holes cannot use hardware's >= depth test.
 */
static uint16_t *hlp_light_pixels;
static void *hlp_light_raw;
static int hlp_light_active,hlp_light_blocked,hlp_frame_has_alpha,hlp_light_masked;
static int hlp_light_rect[4];
static unsigned hlp_light_passes,hlp_light_pixels_blended;
static cvar_t *hlp_light_cv;
#include "pocket_blend.h"
static void hlp_light_damage(int x0,int y0,int x1,int y1)
{
    if(!hlp_light_active)return;
    if(x0<0)x0=0;if(y0<0)y0=0;if(x1>ofgl_fb_width)x1=ofgl_fb_width;if(y1>ofgl_fb_height)y1=ofgl_fb_height;
    if(x0>=x1||y0>=y1)return;
    if(x0<hlp_light_rect[0])hlp_light_rect[0]=x0;if(y0<hlp_light_rect[1])hlp_light_rect[1]=y0;
    if(x1>hlp_light_rect[2])hlp_light_rect[2]=x1;if(y1>hlp_light_rect[3])hlp_light_rect[3]=y1;
}
static void hlp_light_damage_bounds(const float center[3],const float extent[3],float minz,float maxz)
{
    if(!hlp_light_active)return;
    if(minz<=0){hlp_light_damage(0,0,ofgl_fb_width,ofgl_fb_height);return;}
    float iz[2]={1/minz,1/maxz},bounds[4];
    for(int a=0;a<2;a++){
        float c=OFGL_MV[12+a],r=0;
        for(int j=0;j<3;j++){c+=OFGL_MV[j*4+a]*center[j];r+=fabsf(OFGL_MV[j*4+a])*extent[j];}
        float scale=a?-ofgl_pc_ys:ofgl_pc_xs,origin=a?ofgl_pc_yc:ofgl_pc_xc;
        bounds[a*2]=1e30f;bounds[a*2+1]=-1e30f;
        for(int e=0;e<2;e++)for(int d=0;d<2;d++){
            float v=origin+scale*(c+(e?r:-r))*iz[d];
            if(v<bounds[a*2])bounds[a*2]=v;if(v>bounds[a*2+1])bounds[a*2+1]=v;
        }
    }
    hlp_light_damage((int)floorf(bounds[0])-2,(int)floorf(bounds[2])-2,
                     (int)ceilf(bounds[1])+2,(int)ceilf(bounds[3])+2);
}

static int hlp_light_candidate(void)
{
    if(hlp_fragment_enabled())return 0; /* destination multiplication stays in the GPU */
    return hlp_light_cv&&hlp_light_cv->value&&hlp_gpu_cv&&hlp_gpu_cv->value&&
        ofgl_supports(OFQ2_CAP_VERT_TRI_RGB)&&
        !hlp_light_blocked&&!hlp_light_masked&&!hlp_fog_on&&!hlp_alpha_test&&
        ofgl_depth_test&&!ofgl_depth_mask&&hlp_depth_func==GL_EQUAL&&ofgl_blend_on&&
        ((hlp_blend_src==GL_ZERO&&hlp_blend_dst==GL_SRC_COLOR)||
         (hlp_blend_src==GL_DST_COLOR&&hlp_blend_dst==GL_SRC_COLOR));
}
static void hlp_light_begin(void)
{
    if(hlp_light_active||!hlp_light_candidate())return;
    if(!hlp_light_pixels){
        hlp_light_raw=malloc((size_t)ofgl_fb_stride*ofgl_fb_height+64);
        if(!hlp_light_raw){hlp_light_blocked=1;return;}
        hlp_light_pixels=(uint16_t *)(((uintptr_t)hlp_light_raw+63)&~(uintptr_t)63);
        memset(hlp_light_pixels,255,(size_t)ofgl_fb_stride*ofgl_fb_height);
        /* Remove allocator/cache ownership before the first DMA write. */
        OFQ2_CacheClean(hlp_light_pixels,ofgl_fb_stride*ofgl_fb_height);
    }
    (void)ofgl_fb(); /* acquire this frame before queuing any scratch work */
    hlp_light_rect[0]=ofgl_fb_width;hlp_light_rect[1]=ofgl_fb_height;
    hlp_light_rect[2]=hlp_light_rect[3]=0;hlp_light_active=1;
}
static void hlp_light_finish(void)
{
    if(!hlp_light_active)return;
    OFQ2_Finish();ofgl_gpu_pending=0;hlp_light_active=0;
    if(hlp_light_rect[0]>=hlp_light_rect[2]||hlp_light_rect[1]>=hlp_light_rect[3])return;
    const struct of_capabilities *caps=of_get_caps();
    uint16_t *frame=(uint16_t *)((uintptr_t)ofgl_fb()-caps->sdram_uncached_base+caps->sdram_base);
    size_t first=(size_t)hlp_light_rect[1]*ofgl_fb_stride;
    size_t bytes=(size_t)ofgl_fb_stride*(hlp_light_rect[3]-hlp_light_rect[1]);
    of_cache_inval_range((uint8_t *)frame+first,bytes);of_cache_inval_range((uint8_t *)hlp_light_pixels+first,bytes);
    int twice=hlp_blend_src==GL_DST_COLOR;
    hlp_mul_init();unsigned blended=0;
    for(int y=hlp_light_rect[1];y<hlp_light_rect[3];y++){
        uint16_t *d=frame+y*(ofgl_fb_stride/2);
        uint16_t *s=hlp_light_pixels+y*(ofgl_fb_stride/2);
        for(int x=hlp_light_rect[0];x<hlp_light_rect[2];x++){
            unsigned l=s[x];
            /* White is neutral in the 1x pass; 2x lightmaps are modulated
             * by 128/192 before rasterization and cannot reach this sentinel. */
            if(l==65535)continue;
            s[x]=65535;
            d[x]=hlp_multiply565(d[x],l,twice);blended++;
        }
    }
    /* Later translucent GPU draws must see these CPU-written colours. */
    of_cache_flush_range((uint8_t *)frame+first,bytes);
    of_cache_flush_range((uint8_t *)hlp_light_pixels+first,bytes);hlp_light_passes++;
    hlp_light_pixels_blended+=blended;
}
void HLP_GL_MaskedLightmap(int masked)
{
    if(masked!=hlp_light_masked)hlp_world_flush();
    /* Only the masked face needs exact EQUAL. An unrelated fence or grate
     * earlier in the frame must not disable GPU lightmap rasterization for
     * every opaque face. Finish before switching to the masked CPU pass. */
    if(masked)hlp_light_finish();
    hlp_light_masked=masked;
}
