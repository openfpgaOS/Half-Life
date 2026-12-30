/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Xash's GL 1.1 immediate calls feed the same ordered triangle stream as
 * client arrays. Attribute values are captured at each vertex, not at End. */
typedef struct {
    float xyz[3], uv[2][2];
    uint8_t color[4];
} hlp_gl_vertex;
static hlp_gl_vertex hlp_immediate_store[4096];
/* Emission reads the primitive through this pointer; hlp_quad_flush points
 * it at the deferred quads for the duration of their batch. */
static hlp_gl_vertex *hlp_immediate=hlp_immediate_store;
static unsigned hlp_immediate_count;
static GLenum hlp_immediate_mode, hlp_error;
static float hlp_texcoord[2][2];
static int hlp_in_begin, hlp_immediate_2d;
static int hlp_pack_alignment=4;
static void hlp_gl_PolygonOffset(float factor,float units){hlp_world_flush();hlp_offset_factor=factor;hlp_offset_units=units;}
static void hlp_gl_ColorMask(GLboolean r,GLboolean g,GLboolean b,GLboolean a)
{hlp_world_flush();hlp_state_changed();(void)a;hlp_color_mask=(r?0xf800:0)|(g?0x07e0:0)|(b?0x001f:0);}
static void hlp_gl_TexImage1D(GLenum target,GLint level,GLint internal,GLsizei width,GLint border,GLenum format,GLenum type,const void *data)
{(void)target;ofgl_TexImage2D(GL_TEXTURE_2D,level,internal,width,1,border,format,type,data);}
static void hlp_gl_TexSubImage1D(GLenum target,GLint level,GLint x,GLsizei width,GLenum format,GLenum type,const void *data)
{(void)target;ofgl_TexSubImage2D(GL_TEXTURE_2D,level,x,0,width,1,format,type,data);}
static void hlp_gl_DrawRangeElements(GLenum mode,GLuint start,GLuint end,GLsizei count,GLenum type,const void *indices)
{(void)start;(void)end;ofgl_DrawElements(mode,count,type,indices);}

static void hlp_gl_BlendFunc(GLenum src,GLenum dst)
{hlp_state_flush(src!=hlp_blend_src||dst!=hlp_blend_dst);if(src!=hlp_blend_src||dst!=hlp_blend_dst){hlp_light_finish();hlp_state_changed();}hlp_blend_src=src;hlp_blend_dst=dst;}
static void hlp_gl_AlphaFunc(GLenum fn,float ref)
{const int changed=fn!=hlp_alpha_func||(ref<0?0:ref>1?1:ref)!=hlp_alpha_ref;hlp_state_flush(changed);if(changed)hlp_state_changed();hlp_alpha_func=fn;hlp_alpha_ref=ref<0?0:ref>1?1:ref;}
static void hlp_gl_DepthFunc(GLenum fn){hlp_world_flush();if(fn!=hlp_depth_func){hlp_light_finish();hlp_state_changed();}hlp_depth_func=fn;}
static void hlp_gl_Scissor(int x,int y,int w,int h)
{hlp_world_flush();hlp_state_changed();w=hlp_column(x+w);x=hlp_column(x);w-=x;hlp_scissor[0]=x;hlp_scissor[1]=y;hlp_scissor[2]=w;hlp_scissor[3]=h;}
static void hlp_gl_Fogf(GLenum p,float v)
{hlp_world_flush();hlp_state_changed();
    switch(p){case GL_FOG_MODE:hlp_fog_mode=v;break;case GL_FOG_DENSITY:hlp_fog_density=v;break;
    case GL_FOG_START:hlp_fog_start=v;break;case GL_FOG_END:hlp_fog_end=v;break;}
}
static void hlp_gl_Fogi(GLenum p,int v){hlp_gl_Fogf(p,v);}
static void hlp_gl_Fogfv(GLenum p,const float *v)
{hlp_world_flush();hlp_state_changed();if(p==GL_FOG_COLOR)memcpy(hlp_fog_color,v,sizeof(hlp_fog_color));else hlp_gl_Fogf(p,*v);}
static void hlp_gl_TexParameteri(GLenum target,GLenum p,int value)
{hlp_world_flush();
    int id=ofgl_tex_bound[ofgl_active_tmu];
    if((target!=GL_TEXTURE_2D&&target!=GL_TEXTURE_1D)||id<=0||id>=OFGL_MAX_TEX)return;
    if(p==GL_TEXTURE_WRAP_S)ofgl_tex[id].wrap_s=value;
    if(p==GL_TEXTURE_WRAP_T)ofgl_tex[id].wrap_t=value;
}
static void hlp_gl_TexParameterf(GLenum t,GLenum p,float v){hlp_gl_TexParameteri(t,p,v);}
static void hlp_gl_TexParameterfv(GLenum t,GLenum p,const float *v){hlp_gl_TexParameterf(t,p,*v);}
static void hlp_gl_TexEnvf(GLenum t,GLenum p,float v){ofgl_TexEnvi(t,p,v);}
static void hlp_gl_PixelStorei(GLenum p,int v)
{
    if(v!=1&&v!=2&&v!=4&&v!=8){hlp_error=GL_INVALID_VALUE;return;}
    if(p==GL_UNPACK_ALIGNMENT)ofgl_unpack_alignment=v;
    if(p==GL_PACK_ALIGNMENT)hlp_pack_alignment=v;
}
static GLboolean hlp_gl_IsTexture(GLuint t){return t>0&&t<OFGL_MAX_TEX&&ofgl_tex[t].texels!=NULL;}
static GLboolean hlp_gl_IsEnabled(GLenum c)
{
    switch(c){case GL_BLEND:return ofgl_blend_on;case GL_DEPTH_TEST:return ofgl_depth_test;
    case GL_ALPHA_TEST:return hlp_alpha_test;case GL_FOG:return hlp_fog_on;case GL_CULL_FACE:return ofgl_cull_on;
    case GL_SCISSOR_TEST:return hlp_scissor_on;case GL_TEXTURE_2D:return ofgl_tex2d_enabled;default:return 0;}
}

static void hlp_gl_Begin(GLenum mode)
{hlp_state_flush(0);	/* End decides whether deferred quads go first */
    if (hlp_in_begin) { hlp_error = GL_INVALID_OPERATION; return; }
    hlp_in_begin = 1;
    hlp_immediate_count = 0;
    hlp_immediate_mode = mode;
    hlp_immediate_2d = 0;
}
static void hlp_gl_Vertex3f(float x, float y, float z)
{
    if (!hlp_in_begin) { hlp_error = GL_INVALID_OPERATION; return; }
    if (hlp_immediate_count == sizeof(hlp_immediate_store)/sizeof(*hlp_immediate_store))
        gEngfuncs.Host_Error("Pocket GL: immediate primitive exceeds 4096 vertices");
    hlp_gl_vertex *v = &hlp_immediate[hlp_immediate_count++];
    v->xyz[0]=x; v->xyz[1]=y; v->xyz[2]=z;
    memcpy(__builtin_assume_aligned(v->uv,4),__builtin_assume_aligned(hlp_texcoord,4),sizeof(v->uv));
    /* Both are words: an unaligned copy was a library call per vertex. */
    memcpy(__builtin_assume_aligned(v->color,4),__builtin_assume_aligned(hlp_cur_color_bytes,4),4);
}
static void hlp_gl_Vertex3fv(const float *v) { hlp_gl_Vertex3f(v[0],v[1],v[2]); }
static void hlp_gl_Vertex2f(float x,float y)
{ hlp_immediate_2d=1; hlp_gl_Vertex3f(x,y,0); }
static void hlp_gl_TexCoord2f(float s,float t)
{ hlp_texcoord[0][0]=s; hlp_texcoord[0][1]=t; }
static void hlp_gl_TexCoord2fv(const float *v) { hlp_gl_TexCoord2f(v[0],v[1]); }
static void hlp_gl_MultiTexCoord2f(GLenum unit,float s,float t)
{
    unsigned u=unit-GL_TEXTURE0;
    if(u<2) { hlp_texcoord[u][0]=s; hlp_texcoord[u][1]=t; }
}
static void hlp_gl_MultiTexCoord2fv(GLenum u,const float *v)
{ hlp_gl_MultiTexCoord2f(u,v[0],v[1]); }
static void hlp_gl_Color3f(float r,float g,float b) { ofgl_Color4f(r,g,b,1); }
static void hlp_gl_Color3fv(const float *v) { ofgl_Color4f(v[0],v[1],v[2],1); }
static void hlp_gl_Color4fv(const float *v) { ofgl_Color4f(v[0],v[1],v[2],v[3]); }
static void hlp_gl_Color3ub(uint8_t r,uint8_t g,uint8_t b) { ofgl_Color4ub(r,g,b,255); }
static void hlp_gl_Color4ubv(const uint8_t *v) { ofgl_Color4ub(v[0],v[1],v[2],v[3]); }

static void hlp_gl_2d_triangle(int a,int b,int c,float tw,float th)
{
    int index[3]={a,b,c};
    ofgl_cvert_t out[3];
    for(int i=0;i<3;i++) {
        const float *v=hlp_immediate[index[i]].xyz;
        float eye[4],clip[4];
        for(int k=0;k<4;k++)
            eye[k]=OFGL_MV[k]*v[0]+OFGL_MV[4+k]*v[1]+OFGL_MV[8+k]*v[2]+OFGL_MV[12+k];
        for(int k=0;k<4;k++)
            clip[k]=ofgl_proj[k]*eye[0]+ofgl_proj[4+k]*eye[1]+ofgl_proj[8+k]*eye[2]+ofgl_proj[12+k]*eye[3];
        if(!ofgl_finite(clip[3]) || clip[3]<=0) return;
        float iw=1.0f/clip[3];
        float x=ofgl_vp_x+(clip[0]*iw+1.0f)*0.5f*ofgl_vp_w;
        float y=ofgl_fb_height-ofgl_vp_y-(clip[1]*iw+1.0f)*0.5f*ofgl_vp_h;
        /* Reject unrepresentable coordinates instead of wrapping Q12.4. */
        if(!ofgl_finite(x)||!ofgl_finite(y)||fabsf(x)>2047||fabsf(y)>2047) return;
        memset(&out[i],0,sizeof(out[i]));
        out[i].px=(int)lrintf(x*16.0f); out[i].py=(int)lrintf(y*16.0f);
        out[i].iw=1; out[i].depth=0x40000000;
        ofgl_fetch_attrs(index[i],tw,th,&out[i]);
    }
    if(ofgl_emit_ctri(out,out+1,out+2,tw,th)) ofgl_gpu_pending=1;
}
#include "pocket_effect_bounds.inc"
#include "pocket_gl_geometry.inc"
/* Water surfaces: one begin3d per surface, packets merged by the raw batch. */
static int hlp_water_mode,hlp_water_open;
static const ofq2_texture_t *hlp_water_tex;
static float hlp_water_tw,hlp_water_th;
static void hlp_water_close(void)
{
    if(!hlp_water_open)return;
    hlp_raw_flush();hlp_raw_defer=0;
    ofgl_end3d();hlp_water_open=0;
}
void HLP_GL_WaterBegin(int quads){hlp_water_close();hlp_water_mode=!quads;}
void HLP_GL_WaterEnd(void){hlp_water_close();hlp_water_mode=0;}
static int hlp_quad_defer(unsigned n);
static void hlp_gl_emit(unsigned n);
static void hlp_gl_End(void)
{
    if(!hlp_in_begin) { hlp_error=GL_INVALID_OPERATION; return; }
    hlp_in_begin=0;
    unsigned n=hlp_immediate_count;
    if(n<3) {hlp_effect_ready=0;return;}
    if(hlp_quad_defer(n))return;
    if(hlp_quad_n)hlp_quad_flush();
    hlp_gl_emit(n);
}
/* Deferred 2D quads. A single textured 2D GL_QUADS pic (console, menu and
 * HUD characters) is held while the next ones share its texture, vertex
 * alpha and texture-coordinate wrap period, up to the 32 vertices of one raw
 * batch. Every GL state change that matters, every other draw and the frame
 * end emit the held quads first (hlp_world_flush/hlp_state_flush), so they
 * reach the GPU in their original order under their original state. Each
 * quad keeps its own vertices and triangle pair; per-quad results of the
 * batch checks (alpha, wrap base) are the same for every member. */
static hlp_gl_vertex hlp_quad_buf[32];
static int hlp_quad_tex,hlp_quad_alpha;
static float hlp_quad_floor[2];
static unsigned hlp_quad_batches,hlp_quad_merged;
static cvar_t *hlp_quad_cv;
static int hlp_quad_defer(unsigned n)
{
    if(n!=4||hlp_immediate_mode!=GL_QUADS||!hlp_immediate_2d||hlp_water_mode||hlp_effect_ready)return 0;
    if(!hlp_quad_cv)hlp_quad_cv=Cvar_Get("gl_pocket_quadbatch","1",0);
    if(!hlp_quad_cv->value)return 0;
    const hlp_gl_vertex *v=hlp_immediate;
    int alpha=v[0].color[3];
    float lo[2]={v[0].uv[0][0],v[0].uv[0][1]};
    for(int i=1;i<4;i++){
        if(v[i].color[3]!=alpha)return 0;
        for(int k=0;k<2;k++)if(v[i].uv[0][k]<lo[k])lo[k]=v[i].uv[0][k];
    }
    float f[2]={floorf(lo[0]),floorf(lo[1])};
    if(!ofgl_finite(f[0])||!ofgl_finite(f[1]))return 0;
    if(hlp_quad_n&&(hlp_quad_tex!=ofgl_cur_tex||hlp_quad_alpha!=alpha||
       hlp_quad_floor[0]!=f[0]||hlp_quad_floor[1]!=f[1]))hlp_quad_flush();
    if(!hlp_quad_n){hlp_quad_tex=ofgl_cur_tex;hlp_quad_alpha=alpha;hlp_quad_floor[0]=f[0];hlp_quad_floor[1]=f[1];}
    else hlp_quad_merged++;
    memcpy(hlp_quad_buf+hlp_quad_n,v,4*sizeof *v);
    hlp_quad_n+=4;
    if(hlp_quad_n==sizeof hlp_quad_buf/sizeof *hlp_quad_buf)hlp_quad_flush();
    return 1;
}
static void hlp_quad_flush(void)
{
    unsigned n=hlp_quad_n;
    if(!n)return;
    hlp_quad_n=0;hlp_quad_batches++;
    hlp_gl_vertex *saved=hlp_immediate;
    unsigned saved_count=hlp_immediate_count;
    GLenum saved_mode=hlp_immediate_mode;
    int saved_2d=hlp_immediate_2d,saved_begin=hlp_in_begin,saved_effect=hlp_effect_ready;
    hlp_immediate=hlp_quad_buf;hlp_immediate_count=n;hlp_immediate_mode=GL_QUADS;
    hlp_immediate_2d=1;hlp_in_begin=0;hlp_effect_ready=0;
    hlp_gl_emit(n);
    hlp_immediate=saved;hlp_immediate_count=saved_count;hlp_immediate_mode=saved_mode;
    hlp_immediate_2d=saved_2d;hlp_in_begin=saved_begin;hlp_effect_ready=saved_effect;
}
static void hlp_gl_emit(unsigned n)
{
    if(hlp_water_mode&&hlp_effect_ready&&!hlp_immediate_2d&&hlp_immediate_mode==GL_POLYGON&&n<=32){
        ofgl_array_t oldv=ofgl_va_vertex,oldc=ofgl_va_color,olduv[2];
        memcpy(olduv,ofgl_va_texcoord_tmu,sizeof(olduv));
        ofgl_va_vertex=(ofgl_array_t){(const uint8_t *)hlp_immediate[0].xyz,3,sizeof(hlp_gl_vertex),1};
        ofgl_va_color=(ofgl_array_t){hlp_immediate[0].color,4,sizeof(hlp_gl_vertex),1};
        for(int u=0;u<2;u++)
            ofgl_va_texcoord_tmu[u]=(ofgl_array_t){(const uint8_t *)hlp_immediate[0].uv[u],2,sizeof(hlp_gl_vertex),1};
        int ok=1;
        if(!hlp_water_open){
            ok=ofgl_begin3d(&hlp_water_tex,&hlp_water_tw,&hlp_water_th, 1);
            if(ok){hlp_water_open=1;hlp_raw_defer=1;}
        }
        if(ok){
            float tw=hlp_water_tw,th=hlp_water_th;
            if(!hlp_gl_raw_batch(tw,th,NULL,NULL,0,hlp_effect_range)){
                hlp_raw_flush();ofgl_vmemo_new_batch(); /* the same indexes name other vertices now */
                for(unsigned i=1;i+1<n;i++) ofgl_tri3d(0,i,i+1,tw,th);
            }
        }
        ofgl_va_vertex=oldv; ofgl_va_color=oldc;
        memcpy(ofgl_va_texcoord_tmu,olduv,sizeof(olduv));
        hlp_effect_ready=0;
        return;
    }
    hlp_water_close();
    ofgl_array_t oldv=ofgl_va_vertex,oldc=ofgl_va_color,olduv[2];
    memcpy(olduv,ofgl_va_texcoord_tmu,sizeof(olduv));
    ofgl_va_vertex=(ofgl_array_t){(const uint8_t *)hlp_immediate[0].xyz,3,sizeof(hlp_gl_vertex),1};
    ofgl_va_color=(ofgl_array_t){hlp_immediate[0].color,4,sizeof(hlp_gl_vertex),1};
    for(int u=0;u<2;u++)
        ofgl_va_texcoord_tmu[u]=(ofgl_array_t){(const uint8_t *)hlp_immediate[0].uv[u],2,sizeof(hlp_gl_vertex),1};
    const ofq2_texture_t *tex;
    float tw,th;
    if(ofgl_begin3d(&tex,&tw,&th, 1)) {
        if(!(n>32?hlp_gl_effect_batches(tw,th):hlp_gl_raw_batch(tw,th,NULL,NULL,0,hlp_effect_ready?hlp_effect_range:NULL))) {
        #define HLP_TRI(a,b,c) do { if(hlp_immediate_2d) hlp_gl_2d_triangle(a,b,c,tw,th); else ofgl_tri3d(a,b,c,tw,th); } while(0)
        switch(hlp_immediate_mode) {
        case GL_TRIANGLES:
            for(unsigned i=0;i+2<n;i+=3) HLP_TRI(i,i+1,i+2);
            break;
        case GL_POLYGON: case GL_TRIANGLE_FAN:
            for(unsigned i=1;i+1<n;i++) HLP_TRI(0,i,i+1);
            break;
        case GL_QUADS:
            for(unsigned i=0;i+3<n;i+=4) { HLP_TRI(i,i+1,i+2); HLP_TRI(i,i+2,i+3); }
            break;
        case GL_TRIANGLE_STRIP:
            for(unsigned i=0;i+2<n;i++) { if(i&1) HLP_TRI(i+1,i,i+2); else HLP_TRI(i,i+1,i+2); }
            break;
        default: hlp_error=GL_INVALID_ENUM; break;
        }
        #undef HLP_TRI
        }
        ofgl_end3d();
    }
    ofgl_va_vertex=oldv; ofgl_va_color=oldc;
    memcpy(ofgl_va_texcoord_tmu,olduv,sizeof(olduv));
    hlp_effect_ready=0;
}
/* Dedicated water packer. EmitWaterPolys passes one subdivided polygon's
 * warped vertices (x, y, z, s, t) instead of glBegin/glTexCoord2f/glVertex3f/
 * glEnd. The immediate state, begin3d, attribute values, raw-batch checks,
 * fixed-point words and the deferred 0x5d packet are exactly those of the GL
 * path; only the per-call emulation and the generic attribute/packet code
 * are bypassed. Any state the specialised batch does not cover takes the
 * generic raw batch, then the CPU triangles, as before. */
static unsigned hlp_water_fast_polys;
static int hlp_water_fast_batch(float tw,float th)
{
    unsigned n=hlp_immediate_count;
    if(!hlp_raw_defer||hlp_light_active||ofgl_depth_scale!=1||!hlp_gpu_offset_supported()||
       !ofgl_supports(OFQ2_CAP_GEOMETRY)||!ofgl_geometry_cv->value||!hlp_gpu_cv->value)return 0;
    const ofgl_cvert_t opaque={.rgb=65535,.a=255};
    if(hlp_cpu_required(&opaque,&opaque,&opaque))return 0;
    /* One attribute fetch resolves a pending constant colour; every vertex
     * then has the same colour (no glColor inside the polygon). */
    if(ofgl_attrs.mode==OFGL_ATTR_LIGHTMAP||
       (ofgl_attrs.uv_ptr&&(ofgl_attrs.uv_ptr!=(const uint8_t *)hlp_immediate[0].uv[0]||
        ofgl_attrs.uv_stride!=(int)sizeof(hlp_gl_vertex)))||
       ((ofgl_attrs.mode==OFGL_ATTR_RGB||ofgl_attrs.mode==OFGL_ATTR_RGBA)&&
        (ofgl_attrs.color_ptr!=hlp_immediate[0].color||ofgl_attrs.color_stride!=(int)sizeof(hlp_gl_vertex))))return 0;
    ofgl_cvert_t a0;ofgl_fetch_attrs(0,tw,th,&a0);
    const ofgl_cvert_t *attrs3[3]={&a0,&a0,&a0};
    if(hlp_alpha_discard(attrs3[0],attrs3[1],attrs3[2]))return 1;
    if(hlp_cpu_required(attrs3[0],attrs3[1],attrs3[2]))return 0;
    if(ofgl_blend_on&&a0.a==0&&!hlp_alpha_enabled()){
        if(ofgl_depth_test&&ofgl_depth_mask)return 0;
        return 1;
    }
    float as[32],at[32],min_s=1e30f,min_t=1e30f;
    const int uv=ofgl_attrs.uv_ptr!=NULL;
    for(unsigned i=0;i<n;i++){
        as[i]=uv?hlp_immediate[i].uv[0][0]*tw:0.0f;at[i]=uv?hlp_immediate[i].uv[0][1]*th:0.0f;
        if(as[i]<min_s)min_s=as[i];if(at[i]<min_t)min_t=at[i];
    }
    float min_z=hlp_effect_range[0],max_z=hlp_effect_range[1],max_st=1;
    ofgl_tex_t *image=hlp_bound_image();
    float bs=image&&(image->wrap_s==GL_CLAMP||image->wrap_s==GL_CLAMP_TO_EDGE)?0:ofgl_uv_floor(min_s/tw)*tw;
    float bt=image&&(image->wrap_t==GL_CLAMP||image->wrap_t==GL_CLAMP_TO_EDGE)?0:ofgl_uv_floor(min_t/th)*th;
    int32_t q[32][5];
    for(unsigned i=0;i<n;i++){
        for(int j=0;j<3;j++)q[i][j]=(int32_t)lrintf((hlp_immediate[i].xyz[j]-0)*256.0f);
        float s=as[i]-bs,t=at[i]-bt;
        if(!ofgl_finite(s)||!ofgl_finite(t)||fabsf(s)>32767||fabsf(t)>32767)return 0;
        if(fabsf(s)>max_st)max_st=fabsf(s);if(fabsf(t)>max_st)max_st=fabsf(t);
        q[i][3]=(int32_t)lrintf(s*65536);q[i][4]=(int32_t)lrintf(t*65536);
    }
    if(min_z<max_st/32||!ofgl_world_precision(max_st,min_z,max_z))return 0;
    unsigned cull=ofgl_cull_on?((ofgl_cull_face==GL_FRONT)==(ofgl_front_face==GL_CCW)?1:2):0;
    int alpha=(ofgl_blend_on||hlp_alpha_test)?a0.a:255;
    if(alpha!=ofgl_batch_alpha){
        hlp_raw_flush();
        ofgl_setup_tri_state(ofgl_batch_tex,alpha);
        ofgl_batch_alpha=alpha;
    }
    if(!(hlp_raw_pending_n&&ofgl_geometry_state_ready))hlp_raw_flush(),hlp_gpu_offset_setup();
    if(!ofgl_geometry_state_ready){hlp_raw_flush();if(!OFQ2_SetObjectState(&ofgl_world_object))return 0;}
    ofgl_geometry_state_ready=1;
    /* hlp_raw_append, writing the packet words in place. */
    unsigned nt=n-2;
    if(hlp_raw_pending_n+n>32||hlp_raw_pending_nt+nt>30)hlp_raw_flush();
    else if(hlp_raw_pending_n)hlp_raw_packets_saved++;
    unsigned base=hlp_raw_pending_n;
    uint32_t rgb=(uint32_t)a0.rgb<<16,*d=hlp_raw_pending_v+6*base;
    for(unsigned i=0;i<n;i++,d+=6){
        d[0]=rgb|(base+i);d[1]=q[i][0];d[2]=q[i][1];d[3]=q[i][2];d[4]=q[i][3];d[5]=q[i][4];
    }
    uint32_t *tri=hlp_raw_pending_t+hlp_raw_pending_nt;
    for(unsigned i=1;i+1<n;i++)*tri++=base|((base+i)<<5)|((base+i+1)<<10)|(cull<<15);
    hlp_raw_pending_n+=n;hlp_raw_pending_nt+=nt;
    ofgl_gpu_pending=1;hlp_raw_batches++;hlp_raw_vertices+=n;hlp_geometry_triangles+=nt;
    hlp_water_fast_polys++;
    return 1;
}
int HLP_GL_WaterReady(void){return hlp_water_mode&&hlp_effect_ready&&!hlp_in_begin;}
int HLP_GL_WaterPoly(const float *v,unsigned n)
{
    if(!hlp_water_mode||!hlp_effect_ready||hlp_in_begin||n<3||n>32)return 0;
    /* glBegin(GL_POLYGON); glTexCoord2f + glVertex3f per vertex; glEnd. */
    hlp_world_flush();
    hlp_immediate_count=n;hlp_immediate_mode=GL_POLYGON;hlp_immediate_2d=0;
    for(unsigned i=0;i<n;i++,v+=5){
        hlp_gl_vertex *o=&hlp_immediate[i];
        o->xyz[0]=v[0];o->xyz[1]=v[1];o->xyz[2]=v[2];
        o->uv[0][0]=v[3];o->uv[0][1]=v[4];o->uv[1][0]=hlp_texcoord[1][0];o->uv[1][1]=hlp_texcoord[1][1];
        memcpy(o->color,hlp_cur_color_bytes,4);
    }
    hlp_texcoord[0][0]=v[-2];hlp_texcoord[0][1]=v[-1];
    ofgl_array_t oldv=ofgl_va_vertex,oldc=ofgl_va_color,olduv[2];
    memcpy(olduv,ofgl_va_texcoord_tmu,sizeof(olduv));
    ofgl_va_vertex=(ofgl_array_t){(const uint8_t *)hlp_immediate[0].xyz,3,sizeof(hlp_gl_vertex),1};
    ofgl_va_color=(ofgl_array_t){hlp_immediate[0].color,4,sizeof(hlp_gl_vertex),1};
    for(int u=0;u<2;u++)
        ofgl_va_texcoord_tmu[u]=(ofgl_array_t){(const uint8_t *)hlp_immediate[0].uv[u],2,sizeof(hlp_gl_vertex),1};
    int ok=1;
    if(!hlp_water_open){
        ok=ofgl_begin3d(&hlp_water_tex,&hlp_water_tw,&hlp_water_th, 1);
        if(ok){hlp_water_open=1;hlp_raw_defer=1;}
    }
    if(ok){
        float tw=hlp_water_tw,th=hlp_water_th;
        if(!hlp_water_fast_batch(tw,th)&&!hlp_gl_raw_batch(tw,th,NULL,NULL,0,hlp_effect_range)){
            hlp_raw_flush();ofgl_vmemo_new_batch();
            for(unsigned i=1;i+1<n;i++) ofgl_tri3d(0,i,i+1,tw,th);
        }
    }
    ofgl_va_vertex=oldv; ofgl_va_color=oldc;
    memcpy(ofgl_va_texcoord_tmu,olduv,sizeof(olduv));
    hlp_effect_ready=0;
    return 1;
}
#include "pocket_water_mesh.inc"
static unsigned hlp_sprite_quads;
#include "pocket_gl_sprite.inc"
#include "pocket_gl_decal_words.inc"
static void hlp_gl_DepthRange(double a,double b) { ofgl_DepthRangef((float)a,(float)b); }
static void hlp_gl_Flush(void) {hlp_world_flush(); if(hlp_deferred_clear)(void)ofgl_fb(); OFQ2_KickNow(); }
static void hlp_gl_Finish(void) {hlp_world_flush(); if(hlp_deferred_clear)(void)ofgl_fb(); OFQ2_Finish(); ofgl_gpu_pending=0; }
static GLenum hlp_gl_GetError(void) { GLenum e=hlp_error; hlp_error=0; return e; }
static void hlp_gl_GetDoublev(GLenum name,double *v)
{
    float f[16]={0}; ofgl_GetFloatv(name,f);
    int n=(name==GL_MODELVIEW_MATRIX||name==GL_PROJECTION_MATRIX||name==GL_TEXTURE_MATRIX)?16:1;
    for(int i=0;i<n;i++) v[i]=f[i];
}
static void hlp_gl_GetBooleanv(GLenum name,GLboolean *v)
{ int n=0; ofgl_GetIntegerv(name,&n); *v=!!n; }
static void hlp_gl_ReadPixels(int x,int y,int w,int h,GLenum format,GLenum type,void *dest)
{hlp_world_flush();
    if(!dest||w<0||h<0||type!=GL_UNSIGNED_BYTE||(format!=GL_RGB&&format!=GL_RGBA)) {hlp_error=GL_INVALID_ENUM;return;}
    (void)ofgl_fb(); /* acquisition may queue a deferred clear */
    hlp_light_finish();OFQ2_Finish();ofgl_gpu_pending=0;
    size_t channels=format==GL_RGBA?4:3;
    size_t stride=((size_t)w*channels+hlp_pack_alignment-1)&~(size_t)(hlp_pack_alignment-1);
    for(int j=0;j<h;j++) for(int i=0;i<w;i++) {
        uint8_t *p=(uint8_t *)dest+j*stride+i*channels;
        int xx=x+i,yy=y+j;
        if(hlp_read_half){xx*=2;yy*=2;}
        if(ofgl_fb_wide)xx=xx*4/5;
        yy=ofgl_fb_height-1-yy;
        uint16_t c=0;
        if(xx>=0&&xx<ofgl_fb_width&&yy>=0&&yy<ofgl_fb_height)
            c=ofgl_fb16()[yy*ofgl_fb_stride_px()+xx];
        *p++=((c>>11)<<3)|((c>>11)>>2);
        *p++=(((c>>5)&63)<<2)|(((c>>5)&63)>>4);
        *p++=((c&31)<<3)|((c&31)>>2);
        if(format==GL_RGBA) *p++=255;
    }
}
static void *hlp_gl_extra_proc(const char *name)
{
    #define HLP_PROC(n) if(!strcmp(name,"gl" #n)) return (void *)hlp_gl_##n
    HLP_PROC(Begin); HLP_PROC(End); HLP_PROC(Vertex2f); HLP_PROC(Vertex3f); HLP_PROC(Vertex3fv);
    HLP_PROC(TexCoord2f); HLP_PROC(TexCoord2fv);
    HLP_PROC(MultiTexCoord2f); HLP_PROC(MultiTexCoord2fv);
    HLP_PROC(Color3f); HLP_PROC(Color3fv); HLP_PROC(Color4fv); HLP_PROC(Color3ub); HLP_PROC(Color4ubv);
    HLP_PROC(DepthRange); HLP_PROC(Flush); HLP_PROC(Finish); HLP_PROC(GetError);
    HLP_PROC(GetDoublev); HLP_PROC(GetBooleanv); HLP_PROC(ReadPixels);
    HLP_PROC(BlendFunc); HLP_PROC(AlphaFunc); HLP_PROC(DepthFunc); HLP_PROC(Scissor);
    HLP_PROC(Fogf); HLP_PROC(Fogi); HLP_PROC(Fogfv); HLP_PROC(TexEnvf);
    HLP_PROC(TexParameteri); HLP_PROC(TexParameterf); HLP_PROC(TexParameterfv);
    HLP_PROC(PixelStorei); HLP_PROC(IsTexture); HLP_PROC(IsEnabled);
    HLP_PROC(DrawRangeElements);
    HLP_PROC(TexImage1D);HLP_PROC(TexSubImage1D);
    HLP_PROC(PolygonOffset);HLP_PROC(ColorMask);
    #undef HLP_PROC
    if(!strcmp(name,"glMultiTexCoord2fARB")) return (void *)hlp_gl_MultiTexCoord2f;
    if(!strcmp(name,"glMultiTexCoord2fvARB")) return (void *)hlp_gl_MultiTexCoord2fv;
    if(!strcmp(name,"glDrawRangeElementsEXT"))return (void *)hlp_gl_DrawRangeElements;
    return NULL;
}
