/* SPDX-License-Identifier: GPL-3.0-or-later
 * Ordered fallback for fragment operations absent from the Pocket GPU.
 * GPU depth encoding and triangle coverage are retained across both paths.
 */
#include "pocket_triangle.h"
#include "pocket_fog.h"
static GLenum hlp_blend_src=GL_ONE,hlp_blend_dst=GL_ZERO,hlp_depth_func=GL_LESS;
static GLenum hlp_alpha_func=GL_ALWAYS,hlp_fog_mode=GL_EXP;
static float hlp_alpha_ref,hlp_fog_density=1,hlp_fog_start,hlp_fog_end=1;
static float hlp_fog_color[4];
static int hlp_alpha_test,hlp_fog_on,hlp_scissor_on,hlp_scissor[4];
static int hlp_offset_on;
static float hlp_offset_factor,hlp_offset_units;
static uint16_t hlp_color_mask=65535;
static unsigned hlp_gpu_triangles,hlp_cpu_triangles,hlp_cpu_pixels;
static unsigned hlp_cpu_reasons[11],hlp_fast_pixels;
static cvar_t *hlp_gpu_cv;
#include "pocket_gl_fragment.inc"
#include "pocket_gl_lightmap.inc"

static int hlp_compare(GLenum fn,float a,float b)
{
    switch(fn){
    case GL_NEVER:return 0;case GL_LESS:return a<b;case GL_EQUAL:return a==b;
    case GL_LEQUAL:return a<=b;case GL_GREATER:return a>b;case GL_NOTEQUAL:return a!=b;
    case GL_GEQUAL:return a>=b;default:return 1;
    }
}
static ofgl_tex_t *hlp_bound_image(void)
{return ofgl_tex2d_enabled&&ofgl_cur_tex>0&&ofgl_cur_tex<OFGL_MAX_TEX?&ofgl_tex[ofgl_cur_tex]:NULL;}
static int hlp_alpha_discard(const ofgl_cvert_t *a,const ofgl_cvert_t *b,const ofgl_cvert_t *c)
{
    return hlp_alpha_test&&hlp_alpha_func==GL_GREATER&&a->a==b->a&&a->a==c->a&&
        a->a<=hlp_alpha_ref*255.0f;
}
static int hlp_batch_cpu_reason;
/* GL state is fixed throughout a buffered draw. Only interpolated alpha
 * varies between its triangles; validate the remaining state once. */
static __attribute__((noinline)) int hlp_cpu_state_required(const ofgl_tex_t *t)
{
    if(!ofgl_supports(OFQ2_CAP_VERT_TRI_RGB)||(hlp_gpu_cv&&!hlp_gpu_cv->value))return 1;
    if(hlp_color_mask!=65535)return 10;
    if(hlp_fog_on&&!hlp_fragment_fog_supported())return 2;
    if(ofgl_depth_test&&hlp_depth_func!=GL_LEQUAL&&!hlp_light_active&&!hlp_fragment_enabled())return 3;
    if(ofgl_blend_on&&(hlp_blend_src!=GL_SRC_ALPHA||hlp_blend_dst!=GL_ONE_MINUS_SRC_ALPHA)&&!hlp_light_active&&
       !(hlp_fragment_enabled()&&hlp_fragment_blend_mode()))return 4;
    if(hlp_alpha_test&&(hlp_alpha_func!=GL_GREATER||hlp_alpha_ref>=1.0f)&&!hlp_alpha_enabled())return 6;
    if(t&&t->texels){
        if((t->w&(t->w-1))||(t->h&(t->h-1)))return 7;
        if(t->partial_alpha&&((ofgl_blend_on&&!hlp_light_active)||hlp_alpha_test)&&!hlp_alpha_enabled())return 8;
    }
    /* The SDK's legacy alpha bit is not advertised by the Pocket RTL.
     * Our fragment extension independently proves blending with pixel
     * probes at startup. Do not send its supported lightmap/HUD blends
     * through the CPU rasterizer just because that legacy bit is clear. */
    if(ofgl_blend_on&&!ofgl_supports(OFQ2_CAP_ALPHA)&&!hlp_fragment_enabled())return 9;
    return 0;
}
#include "pocket_gl_state_key.inc"
static inline int hlp_cpu_required(const ofgl_cvert_t *a,const ofgl_cvert_t *b,const ofgl_cvert_t *c)
{
    if(hlp_batch_cpu_reason)return hlp_batch_cpu_reason;
    if((ofgl_blend_on||hlp_alpha_test)&&(a->a!=b->a||a->a!=c->a))return ofgl_blend_on?5:6;
    return 0;
}
static float hlp_blend_factor(GLenum f,float src,float dst,float alpha)
{
    switch(f){
    case GL_ZERO:return 0;case GL_ONE:return 1;
    case GL_SRC_COLOR:return src;case GL_ONE_MINUS_SRC_COLOR:return 1-src;
    case GL_DST_COLOR:return dst;case GL_ONE_MINUS_DST_COLOR:return 1-dst;
    case GL_SRC_ALPHA:return alpha;case GL_ONE_MINUS_SRC_ALPHA:return 1-alpha;
    case GL_DST_ALPHA:return 1;case GL_ONE_MINUS_DST_ALPHA:return 0;
    case GL_SRC_ALPHA_SATURATE:return 0;
    default:return 1;
    }
}
typedef struct {
    const ofgl_cvert_t *v[3];
    ofgl_tex_t *texture;
    int32_t depth[3];
    float x[3],y[3],invarea;
    int fast_mode;
} hlp_cpu_triangle_t;
static int hlp_polygon_offset(void)
{return hlp_offset_on&&(hlp_offset_factor!=0||hlp_offset_units!=0);}
/* The GPU reuses the depth-plane derivatives for the stock GL factors.
 * Other factors retain the CPU path. Cache the projection's units conversion;
 * matrix/model changes do not change the window-depth quantum. */
static int __attribute__((noinline)) hlp_gpu_offset_supported_slow(void);
/* Polygon offset is off for nearly every draw: test that inline. */
static inline __attribute__((always_inline)) int hlp_gpu_offset_supported(void)
{return !hlp_offset_on||hlp_gpu_offset_supported_slow();}
static int __attribute__((noinline)) hlp_gpu_offset_supported_slow(void)
{
    if(!hlp_polygon_offset())return 1;
    float f=hlp_offset_factor;
    return ofgl_supports(HLP_GPU_CAP_OFFSET)&&hlp_fragment_enabled()&&
        (f==0||f==0.5f||f==-0.5f||f==1||f==-1||f==2||f==-2)&&
        ofgl_finite(hlp_offset_units)&&fabsf(hlp_offset_units)<=65535;
}
static void __attribute__((noinline)) hlp_gpu_offset_setup_slow(void);
static inline __attribute__((always_inline)) void hlp_gpu_offset_setup(void)
{
    if(!hlp_offset_on){HLP_GPU_SetDepthBias(0);return;}
    hlp_gpu_offset_setup_slow();
}
static void __attribute__((noinline)) hlp_gpu_offset_setup_slow(void)
{
    if(!hlp_polygon_offset()){HLP_GPU_SetDepthBias(0);return;}
    static float projection10,projection14,near_z,depth_scale,units;
    static int32_t bias;static int valid;
    if(!valid||projection10!=ofgl_proj[10]||projection14!=ofgl_proj[14]||
       near_z!=ofgl_pc_near||depth_scale!=ofgl_depth_scale||units!=hlp_offset_units){
        projection10=ofgl_proj[10];projection14=ofgl_proj[14];
        near_z=ofgl_pc_near;depth_scale=ofgl_depth_scale;units=hlp_offset_units;
        float far_z=projection14/(projection10+1.0f);
        float unit=1073741824.0f*depth_scale*(1.0f/near_z-(far_z>0?1.0f/far_z:0))/65535.0f;
        bias=(int32_t)lrintf(fmaxf(-2147483648.0f,fminf(-units*unit,2147483520.0f)));
        valid=1;
    }
    HLP_GPU_SetPolygonOffset((int)(-2*hlp_offset_factor),bias);
}
static void hlp_offset_depth(const ofgl_cvert_t *a,const ofgl_cvert_t *b,const ofgl_cvert_t *c,int32_t z[3])
{
    z[0]=a->depth;z[1]=b->depth;z[2]=c->depth;
    if(!hlp_polygon_offset())return;
    float dx1=(b->px-a->px)*(1.0f/16),dx2=(c->px-a->px)*(1.0f/16);
    float dy1=(b->py-a->py)*(1.0f/16),dy2=(c->py-a->py)*(1.0f/16);
    float det=dx1*dy2-dx2*dy1;if(det==0)return;
    float dz1=(float)b->depth-a->depth,dz2=(float)c->depth-a->depth;
    float slope=fmaxf(fabsf((dz1*dy2-dz2*dy1)/det),fabsf((dx1*dz2-dx2*dz1)/det));
    /* Offset is defined in window depth. Convert its sign and one 16-bit
     * depth quantum to the renderer's fixed inverse-depth representation. */
    float far_z=ofgl_proj[14]/(ofgl_proj[10]+1.0f);
    float unit=1073741824.0f*ofgl_depth_scale*(1.0f/ofgl_pc_near-(far_z>0?1.0f/far_z:0))/65535.0f;
    float bias=-hlp_offset_factor*slope-hlp_offset_units*unit;
    for(int i=0;i<3;i++)z[i]=(int32_t)lrintf(fmaxf(1,fminf((float)z[i]+bias,2147483520.0f)));
}
static int hlp_wrap_coord(int x,int size,GLenum wrap)
{
    if(wrap==GL_CLAMP||wrap==GL_CLAMP_TO_EDGE)return x<0?0:x>=size?size-1:x;
    x%=size;return x<0?x+size:x;
}
/* Constant-colour orthographic UI uses affine UVs. Keep exact integer blend
 * factors for unsupported per-texel alpha/additive operations instead of the
 * generic floating-point shader's channel loop. Coverage stays unchanged. */
static void hlp_cpu_fast_span(hlp_cpu_triangle_t *tr,int y,int x0,int x1)
{
    const ofgl_cvert_t *a=tr->v[0],*b=tr->v[1],*c=tr->v[2];
    ofgl_tex_t *t=tr->texture;
    float dw1=(tr->y[2]-tr->y[0])*tr->invarea,dw2=(tr->y[0]-tr->y[1])*tr->invarea;
    float dy=y+0.5f-tr->y[0];
    float ds=dw1*(b->s-a->s)+dw2*(c->s-a->s),dt=dw1*(b->t-a->t)+dw2*(c->t-a->t);
    float w1=(-dy*(tr->x[2]-tr->x[0]))*tr->invarea,w2=(dy*(tr->x[1]-tr->x[0]))*tr->invarea;
    float s=a->s+w1*(b->s-a->s)+w2*(c->s-a->s),v=a->t+w1*(b->t-a->t)+w2*(c->t-a->t);
    uint16_t *row=ofgl_fb16()+y*ofgl_fb_stride_px();
    unsigned shade=a->rgb,count=0;
    for(int x=x0;x<x1;x++){
        unsigned tex=65535,alpha=255*a->a;
        if(t&&t->texels){
            float dx=x+0.5f-tr->x[0];
            int u=hlp_wrap_coord((int)floorf(s+ds*dx),t->w,t->wrap_s);
            int q=hlp_wrap_coord((int)floorf(v+dt*dx),t->h,t->wrap_t);
            unsigned at=q*t->w+u;tex=t->texels[at];if(t->alpha)alpha=t->alpha[at]*a->a;
        }
        if(hlp_alpha_test&&!(alpha>hlp_alpha_ref*65025.0f))continue;
        if((tr->fast_mode==1||tr->fast_mode==2)&&alpha==0)continue;
        unsigned dst=tr->fast_mode==4?0:row[x];
        unsigned r=hlp_fast_channel(tex>>11,shade>>11,dst>>11,alpha,5,tr->fast_mode);
        unsigned g=hlp_fast_channel((tex>>5)&63,(shade>>5)&63,(dst>>5)&63,alpha,6,tr->fast_mode);
        unsigned bq=hlp_fast_channel(tex&31,shade&31,dst&31,alpha,5,tr->fast_mode);
        row[x]=(r<<11)|(g<<5)|bq;count++;
    }
    hlp_cpu_pixels+=count;hlp_fast_pixels+=count;
}
static void hlp_cpu_span(void *data,int y,int x0,int x1)
{
    hlp_cpu_triangle_t *tr=data;
    if(tr->fast_mode){hlp_cpu_fast_span(tr,y,x0,x1);return;}
    const ofgl_cvert_t *a=tr->v[0],*b=tr->v[1],*c=tr->v[2];
    uint16_t *fb=ofgl_fb16()+y*ofgl_fb_stride_px();
    uint16_t *zb=(uint16_t *)(ofgl_zbuf+y*ofgl_z_major);
    if(ofgl_depth_test)hlp_depth_cpu=1;
    float dy=y+0.5f-tr->y[0];
    for(int x=x0;x<x1;x++){
        int32_t iz=(uint32_t)tr->depth[0]+(uint32_t)tr->depth[1]*x+(uint32_t)tr->depth[2]*y;
        uint16_t z=hlp_depth_pack(iz>0?iz:0);
        /* GL depth grows away from the eye; hardware stores inverse depth. */
        if(ofgl_depth_test&&!hlp_compare(hlp_depth_func,65535-z,65535-zb[x]))continue;
        float dx=x+0.5f-tr->x[0];
        float w1=(dx*(tr->y[2]-tr->y[0])-dy*(tr->x[2]-tr->x[0]))*tr->invarea;
        float w2=((tr->x[1]-tr->x[0])*dy-(tr->y[1]-tr->y[0])*dx)*tr->invarea;
        float w0=1-w1-w2;
        float iw=w0*a->iw+w1*b->iw+w2*c->iw;
        if(!(iw>0))continue;
        uint16_t tex=65535;int alpha=255;
        if(tr->texture&&tr->texture->texels){
            ofgl_tex_t *t=tr->texture;
            int sx=(int)floorf((w0*a->s*a->iw+w1*b->s*b->iw+w2*c->s*c->iw)/iw);
            int sy=(int)floorf((w0*a->t*a->iw+w1*b->t*b->iw+w2*c->t*c->iw)/iw);
            sx=hlp_wrap_coord(sx,t->w,t->wrap_s);sy=hlp_wrap_coord(sy,t->h,t->wrap_t);
            size_t at=(size_t)sy*t->w+sx;tex=t->texels[at];
            if(t->alpha)alpha=t->alpha[at];
        }
        float al=(w0*a->a+w1*b->a+w2*c->a)*(alpha/(255.0f*255.0f));
        if(hlp_alpha_test&&!hlp_compare(hlp_alpha_func,al,hlp_alpha_ref))continue;
        int shifts[3]={11,5,0},maxima[3]={31,63,31};
        float color[3];
        for(int k=0;k<3;k++){
            float shade=w0*((a->rgb>>shifts[k])&maxima[k])+w1*((b->rgb>>shifts[k])&maxima[k])+w2*((c->rgb>>shifts[k])&maxima[k]);
            color[k]=((tex>>shifts[k])&maxima[k])*(shade+1)/((maxima[k]+1)*maxima[k]);
        }
        if(hlp_fog_on){
            float distance=1/iw,f;
            if(hlp_fog_mode==GL_LINEAR)f=hlp_fog_end==hlp_fog_start?0:(hlp_fog_end-distance)/(hlp_fog_end-hlp_fog_start);
            else {float d=hlp_fog_density*distance;f=hlp_fog_exp(hlp_fog_mode==GL_EXP2?d*d:d);}
            if(f<0)f=0;if(f>1)f=1;
            for(int k=0;k<3;k++)color[k]=color[k]*f+hlp_fog_color[k]*(1-f);
        }
        uint16_t dst=fb[x],out=0;
        for(int k=0;k<3;k++){
            float value=color[k],d=((dst>>shifts[k])&maxima[k])/(float)maxima[k];
            if(ofgl_blend_on)value=color[k]*hlp_blend_factor(hlp_blend_src,color[k],d,al)+d*hlp_blend_factor(hlp_blend_dst,color[k],d,al);
            int q=(int)(value*maxima[k]+0.5f);if(q<0)q=0;if(q>maxima[k])q=maxima[k];out|=q<<shifts[k];
        }
        fb[x]=(out&hlp_color_mask)|(dst&~hlp_color_mask);if(ofgl_depth_test&&ofgl_depth_mask)zb[x]=z;hlp_cpu_pixels++;
    }
}
static int hlp_cpu_triangle(const ofgl_cvert_t *a,const ofgl_cvert_t *b,const ofgl_cvert_t *c)
{
    hlp_cpu_reasons[hlp_cpu_required(a,b,c)]++;
    if(hlp_light_active){
        hlp_light_finish();hlp_light_blocked=1;
        /* The scratch pass changes the effective depth/blend state. */
        hlp_batch_cpu_reason=hlp_cpu_state_of(hlp_bound_image());
    }
    (void)ofgl_fb(); /* acquire and submit deferred clears before the CPU fence */
    if(ofgl_gpu_pending){OFQ2_Finish();ofgl_gpu_pending=0;}
    hlp_cpu_triangle_t tr={.v={a,b,c},.texture=hlp_bound_image()};
    int16_t xy[3][2];int32_t z[3];
    hlp_offset_depth(a,b,c,z);
    for(int i=0;i<3;i++){
        xy[i][0]=tr.v[i]->px;xy[i][1]=tr.v[i]->py;
        tr.x[i]=xy[i][0]*(1.0f/16);tr.y[i]=xy[i][1]*(1.0f/16);
    }
    float area=(tr.x[1]-tr.x[0])*(tr.y[2]-tr.y[0])-(tr.x[2]-tr.x[0])*(tr.y[1]-tr.y[0]);
    if(area==0)return 0;
    tr.invarea=1/area;
    if(hlp_color_mask==65535&&!ofgl_depth_test&&!hlp_fog_on&&a->rgb==b->rgb&&a->rgb==c->rgb&&a->a==b->a&&a->a==c->a&&
       a->iw==b->iw&&a->iw==c->iw&&(!hlp_alpha_test||hlp_alpha_func==GL_GREATER)){
        if(!ofgl_blend_on)tr.fast_mode=4;
        else if(hlp_blend_src==GL_SRC_ALPHA&&hlp_blend_dst==GL_ONE_MINUS_SRC_ALPHA)tr.fast_mode=1;
        else if(hlp_blend_src==GL_SRC_ALPHA&&hlp_blend_dst==GL_ONE)tr.fast_mode=2;
        else if(hlp_blend_src==GL_ONE&&hlp_blend_dst==GL_ONE)tr.fast_mode=3;
    }
    hlp_depth_plane(xy,z,tr.depth);
    int x0=ofgl_vp_x,x1=x0+ofgl_vp_w,y0=ofgl_fb_height-ofgl_vp_y-ofgl_vp_h,y1=y0+ofgl_vp_h;
    if(x0<0)x0=0;if(y0<0)y0=0;if(x1>ofgl_fb_width)x1=ofgl_fb_width;if(y1>ofgl_fb_height)y1=ofgl_fb_height;
    if(hlp_scissor_on){
        int sy=ofgl_fb_height-hlp_scissor[1]-hlp_scissor[3];
        if(x0<hlp_scissor[0])x0=hlp_scissor[0];if(y0<sy)y0=sy;
        if(x1>hlp_scissor[0]+hlp_scissor[2])x1=hlp_scissor[0]+hlp_scissor[2];
        if(y1>sy+hlp_scissor[3])y1=sy+hlp_scissor[3];
    }
    hlp_triangle_spans(xy,x0,y0,x1,y1,hlp_cpu_span,&tr);
    hlp_cpu_triangles++;
    return 0; /* caller must not mark a CPU write as queued GPU work */
}
