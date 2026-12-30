/* SPDX-License-Identifier: GPL-3.0-or-later */
static unsigned hlp_raw_batches,hlp_raw_vertices,hlp_array_batches;
/* Water batching (EmitWaterPolys): while hlp_raw_defer is set, a bounded wide
 * packet is appended to one pending packet instead of being emitted, with its
 * vertex slots and triangle indices offset. The GPU receives the same vertex
 * words and triangles in the same order, in fewer 0x5d packets. Anything else
 * that emits must call hlp_raw_flush() first. */
static int hlp_raw_defer;
static uint32_t hlp_raw_pending_v[32*6],hlp_raw_pending_t[30];
static unsigned hlp_raw_pending_n,hlp_raw_pending_nt,hlp_raw_packets_saved;
static void hlp_raw_flush(void)
{
    if(!hlp_raw_pending_n)return;
    if(!HLP_GPU_DrawWideBatch(hlp_raw_pending_v,hlp_raw_pending_n,hlp_raw_pending_t,hlp_raw_pending_nt))__builtin_trap();
    hlp_raw_pending_n=hlp_raw_pending_nt=0;
}
static void hlp_raw_append(const uint32_t *vertices,unsigned n,const uint32_t *triangles,unsigned nt)
{
    if(hlp_raw_pending_n+n>32||hlp_raw_pending_nt+nt>30)hlp_raw_flush();
    else if(hlp_raw_pending_n)hlp_raw_packets_saved++;
    unsigned base=hlp_raw_pending_n;
    for(unsigned i=0;i<n;i++){
        const uint32_t *v=vertices+6*i;uint32_t *d=hlp_raw_pending_v+6*(base+i);
        d[0]=(v[0]&0xffff0000u)|(base+i);for(int k=1;k<6;k++)d[k]=v[k];
    }
    for(unsigned i=0;i<nt;i++){
        uint32_t t=triangles[i];
        hlp_raw_pending_t[hlp_raw_pending_nt+i]=(t&~0x7fffu)|((t&31)+base)|((((t>>5)&31)+base)<<5)|((((t>>10)&31)+base)<<10);
    }
    hlp_raw_pending_n+=n;hlp_raw_pending_nt+=nt;
}

/* GPU transform, projection, vertex reuse, winding, edge and attribute setup
 * for bounded immediate batches (models, sprites and HUD). Floating model
 * coordinates use a local fixed-point basis only when its conservative screen
 * error is <= 1/32 pixel. Near/large batches keep the CPU clipper. */
/* Copy *src to *dst if it is +0 or -0, keeping its sign. Tested on the
 * bit pattern so -ffast-math cannot substitute the constant +0. */
static inline int hlp_zero_copy(const float *src,float *dst)
{
    uint32_t b;memcpy(&b,src,sizeof b);
    if(b<<1)return 0;
    memcpy(dst,&b,sizeof b);return 1;
}
/* The world's object state for positions relative to `center` in units of 1/scale,
 * the finest that 16 bits hold for `largest`, the greatest distance from it along
 * an axis (at least 1). Returns the scale, or 0 if it would show at `min_z`. */
static __attribute__((noinline)) float hlp_local_basis(ofq2_object_state_t *object,const float *center,float largest,float min_z)
{
    /* the greatest power of two, at least 1, with scale*largest<32760 */
    union {float f;uint32_t u;} size={largest},scale;
    scale.u=(14u+2u*127u-(size.u>>23))<<23;
    if(scale.f*largest>=32760)scale.f*=0.5f;
    if(scale.f<1)scale.f=1;
    if(4*fmaxf(fabsf(ofgl_pc_xs),fabsf(ofgl_pc_ys))/(scale.f*min_z)>1.0f/32)return 0;
    *object=ofgl_world_object;
    const float c0=center[0]/16384.0f,c1=center[1]/16384.0f,c2=center[2]/16384.0f,unit=4.0f/scale.f;
    unsigned bad=0;
    for(int r=0;r<3;r++){
        const int32_t *const from=ofgl_world_object.matrix[r];
        const float m0=(float)from[0],m1=(float)from[1],m2=(float)from[2],m3=(float)from[3];
        float sum=__builtin_fmaf(m0,c0,m3);
        const union {float f;uint32_t u;} p0={m0*unit},p1={m1*unit},p2={m2*unit};
        sum=__builtin_fmaf(m1,c1,sum);
        /* 0x4effffff is 2147483520, the last float below 2^31 */
        bad|=((p0.u&0x7fffffffu)>0x4effffffu)|((p1.u&0x7fffffffu)>0x4effffffu)|((p2.u&0x7fffffffu)>0x4effffffu);
        sum=__builtin_fmaf(m2,c2,sum);
        const union {float f;uint32_t u;} p3={sum};
        bad|=(p3.u&0x7fffffffu)>0x4effffffu;
        object->matrix[r][0]=(int32_t)lrintf(p0.f);object->matrix[r][1]=(int32_t)lrintf(p1.f);
        object->matrix[r][2]=(int32_t)lrintf(p2.f);object->matrix[r][3]=(int32_t)lrintf(p3.f);
    }
    return bad?0:scale.f;
}
/* A late decal on the ordinary way: its words are kept (pocket_gl_decal_words.inc). */
static struct hlp_decal_words *hlp_decal_take;
static void hlp_decal_keep(const uint32_t *vertices,unsigned n,const uint32_t *triangles,unsigned nt,
    float scale,const float *center,const float *extent,float largest,float max_st,int alpha);
static void hlp_decal_keep_box(const float *center,const float *extent);
static int hlp_gl_raw_batch(float tw,float th,const ofgl_cvert_t *ready,
                            const uint32_t *elements,unsigned elements_count,const float *wide_bounds)
{
    unsigned n=hlp_immediate_count;
    if(n<3||n>32||!hlp_gpu_offset_supported()||!ofgl_supports(OFQ2_CAP_GEOMETRY)||!ofgl_geometry_cv->value||!hlp_gpu_cv->value)return 0;
    if(!hlp_immediate_2d&&ofgl_depth_scale!=1)return 0;
    if(hlp_immediate_2d&&ofgl_depth_test)return 0;
    /* Reject unsupported raster state before packing or transforming any
     * vertices. Actual per-vertex alpha is checked again below. */
    const ofgl_cvert_t opaque={.rgb=65535,.a=255};
    if(hlp_cpu_required(&opaque,&opaque,&opaque))return 0;
    ofgl_cvert_t local_attrs[32];
    const ofgl_cvert_t *attrs=ready?ready:local_attrs;
    float lo[3]={0},hi[3]={0};
    if(!wide_bounds){memcpy(lo,hlp_immediate[0].xyz,sizeof lo);memcpy(hi,lo,sizeof hi);}
    float min_s=1e30f,min_t=1e30f,max_st=1;
    /* Same results as one loop of "if(v<lo)lo=v" with an early return on a
     * non-finite position or mixed alpha (every failure returns 0), but
     * without a data-dependent branch per component: fmin/fmax differ from
     * that loop only when +0 and -0 tie, so a zero result then takes the
     * sign the first-wins comparison keeps. Attribute fetches have no
     * effect beyond local_attrs except the idempotent constant-colour
     * resolve, which the first vertex performs either way. */
    if(!ready)ofgl_fetch_attrs_n(n,tw,th,local_attrs);
    {
        int bad=0;const int a0=attrs[0].a;
        for(unsigned i=1;i<n;i++)bad|=attrs[i].a!=a0;
        if(bad)return 0;
        if(!wide_bounds){
            float l0=lo[0],l1=lo[1],l2=lo[2],h0=hi[0],h1=hi[1],h2=hi[2];
            for(unsigned i=0;i<n;i++){
                const float *p=hlp_immediate[i].xyz;float x=p[0],y=p[1],z=p[2];
                bad|=!ofgl_finite(x)|!ofgl_finite(y)|!ofgl_finite(z);
                l0=__builtin_fminf(l0,x);h0=__builtin_fmaxf(h0,x);
                l1=__builtin_fminf(l1,y);h1=__builtin_fmaxf(h1,y);
                l2=__builtin_fminf(l2,z);h2=__builtin_fmaxf(h2,z);
            }
            if(bad)return 0;
            lo[0]=l0;lo[1]=l1;lo[2]=l2;hi[0]=h0;hi[1]=h1;hi[2]=h2;
            /* The first-wins loop ends on the first vertex equal to the
             * extreme, so a zero extreme takes that vertex's own sign. */
            for(int k=0;k<3;k++){
                if(lo[k]==0)for(unsigned i=0;i<n;i++)if(hlp_zero_copy(&hlp_immediate[i].xyz[k],&lo[k]))break;
                if(hi[k]==0)for(unsigned i=0;i<n;i++)if(hlp_zero_copy(&hlp_immediate[i].xyz[k],&hi[k]))break;
            }
        }
        float ms=min_s,mt=min_t;
        for(unsigned i=0;i<n;i++){ms=__builtin_fminf(ms,attrs[i].s);mt=__builtin_fminf(mt,attrs[i].t);}
        if(ms==0)for(unsigned i=0;i<n;i++)if(hlp_zero_copy(&attrs[i].s,&ms))break;
        if(mt==0)for(unsigned i=0;i<n;i++)if(hlp_zero_copy(&attrs[i].t,&mt))break;
        min_s=ms;min_t=mt;
    }
    if(hlp_alpha_discard(attrs,attrs+1,attrs+2))return 1;
    if(hlp_cpu_required(attrs,attrs+1,attrs+2))return 0;
    /* A transparent blend still writes depth when enabled. The generic
     * rasterizer handles that case; HUD alpha-zero draws can be discarded. */
    if(ofgl_blend_on&&attrs[0].a==0&&!hlp_alpha_enabled()){
        if(ofgl_depth_test&&ofgl_depth_mask)return 0;
        return 1;
    }
    float center[3]={0,0,0},extent[3]={0,0,0},largest=1,scale=16,min_z=0,max_z=0;
    int wide=0;
    ofq2_object_state_t object;
    if(hlp_immediate_2d){
        if(ofgl_proj[3]!=0||ofgl_proj[7]!=0||ofgl_proj[11]!=0||ofgl_proj[15]!=1)return 0;
        if(ofgl_cull_on)return 0;
        for(int k=0;k<3;k++)if(lo[k]*scale<-32760||hi[k]*scale>32760)return 0;
        static unsigned object_epoch;
        static ofq2_object_state_t object_2d;
        if(object_epoch!=ofgl_world_epoch){
          memset(&object,0,sizeof object);object.rows=3;
          object.xscale=4096;object.yscale=65536;object.near_clip=1;object.matrix[2][3]=65536;
          for(int j=0;j<4;j++){
            float cx=0,cy=0;
            for(int k=0;k<4;k++){cx+=ofgl_proj[k*4]*OFGL_MV[j*4+k];cy+=ofgl_proj[k*4+1]*OFGL_MV[j*4+k];}
            float x=cx*ofgl_vp_w*0.5f,y=-cy*ofgl_vp_h*0.5f;
            if(j==3){x+=ofgl_vp_x+ofgl_vp_w*0.5f;y+=ofgl_fb_height-ofgl_vp_y-ofgl_vp_h*0.5f;}
            float units=j==3?16.0f:65536.0f;
            object.matrix[0][j]=(int32_t)lrintf(x*units);
            object.matrix[1][j]=(int32_t)lrintf(-y*units);
          }
          object_2d=object;object_epoch=ofgl_world_epoch;
        }
        object=object_2d;
    } else if(wide_bounds){
        /* The complete studio mesh has already passed these same checks.
         * Packet coordinates still use the identical wide fixed-point grid. */
        wide=1;scale=256;min_z=wide_bounds[0];max_z=wide_bounds[1];object=ofgl_world_object;
    } else {
        ofgl_world_prepare();
        for(int k=0;k<3;k++){
            center[k]=(lo[k]+hi[k])*0.5f;extent[k]=(hi[k]-lo[k])*0.5f+0.01f;
            if(extent[k]>largest)largest=extent[k];
        }
        int bounds=ofgl_box_bounds(center,extent,&min_z,&max_z);
        if(bounds<0){ /* reject the whole mesh batch before CPU fallback */
            if(hlp_decal_take)hlp_decal_keep_box(center,extent);
            return 1;
        }
        if(!(bounds&OFGL_BOUNDS_GUARD)||min_z<16||max_z>4096||!ofgl_world_raw_matrix)return 0;
        /* Distant meshes fit the wide worker's shared 1/256-unit grid.
         * Their matrix then stays constant across batches and entities, as
         * for BSP surfaces. Keep the original local basis for close meshes. */
        wide=ofgl_supports(HLP_GPU_CAP_WIDE)&&
            4*fmaxf(fabsf(ofgl_pc_xs),fabsf(ofgl_pc_ys))/(256.0f*min_z)<=1.0f/32;
        for(int k=0;wide&&k<3;k++)
            if(fabsf(lo[k])>8388600.0f||fabsf(hi[k])>8388600.0f)wide=0;
        if(wide){
            scale=256;
            object=ofgl_world_object;
        }else{
            scale=hlp_local_basis(&object,center,largest,min_z);
            if(!scale)return 0;
        }
    }
    ofgl_tex_t *image=hlp_bound_image();
    float bs=image&&(image->wrap_s==GL_CLAMP||image->wrap_s==GL_CLAMP_TO_EDGE)?0:ofgl_uv_floor(min_s/tw)*tw;
    float bt=image&&(image->wrap_t==GL_CLAMP||image->wrap_t==GL_CLAMP_TO_EDGE)?0:ofgl_uv_floor(min_t/th)*th;
    uint32_t vertices[192],triangles[30];unsigned nt=0;
    /* Range failures return 0 after the loop instead of at the vertex; the
     * partly packed local array is then discarded. max_st starts at 1, so
     * fmaxf equals the original comparison for every accepted vertex. */
    int bad_uv=0;
    for(unsigned i=0;i<n;i++){
        int32_t xyz[3];for(int j=0;j<3;j++)xyz[j]=(int32_t)lrintf((hlp_immediate[i].xyz[j]-(wide?0:center[j]))*scale);
        float s=attrs[i].s-bs,t=attrs[i].t-bt;
        bad_uv|=!ofgl_finite(s)|!ofgl_finite(t)|(fabsf(s)>32767)|(fabsf(t)>32767);
        max_st=__builtin_fmaxf(max_st,__builtin_fmaxf(fabsf(s),fabsf(t)));
        uint32_t *v=vertices+(wide?6:5)*i;
        if(wide){v[0]=i|((uint32_t)attrs[i].rgb<<16);v[1]=xyz[0];v[2]=xyz[1];v[3]=xyz[2];}
        else {v[0]=i;v[1]=(uint16_t)xyz[0]|((uint32_t)(uint16_t)xyz[1]<<16);
            v[2]=(uint16_t)xyz[2]|((uint32_t)attrs[i].rgb<<16);}
        v[wide?4:3]=(int32_t)lrintf(s*65536);v[wide?5:4]=(int32_t)lrintf(t*65536);
    }
    if(bad_uv)return 0;
    if(!hlp_immediate_2d&&(min_z<max_st/32||!ofgl_world_precision(max_st,min_z,max_z))){
        /* A whole mesh's depth range can be more conservative than this
         * packet. Retry its original bounds before choosing CPU projection. */
        return wide_bounds?hlp_gl_raw_batch(tw,th,ready,elements,elements_count,NULL):0;
    }
    unsigned cull=ofgl_cull_on?((ofgl_cull_face==GL_FRONT)==(ofgl_front_face==GL_CCW)?1:2):0;
    #define HLP_RAW_TRI(a,b,c) triangles[nt++]=(a)|((b)<<5)|((c)<<10)|(cull<<15)
    if(elements){
        nt=elements_count;for(unsigned i=0;i<nt;i++)triangles[i]=elements[i]|(cull<<15);
    }else switch(hlp_immediate_mode){
    case GL_TRIANGLES:for(unsigned i=0;i+2<n;i+=3){HLP_RAW_TRI(i,i+1,i+2);}break;
    case GL_POLYGON:case GL_TRIANGLE_FAN:for(unsigned i=1;i+1<n;i++){HLP_RAW_TRI(0,i,i+1);}break;
    case GL_TRIANGLE_STRIP:for(unsigned i=0;i+2<n;i++){if(i&1){HLP_RAW_TRI(i+1,i,i+2);}else{HLP_RAW_TRI(i,i+1,i+2);}}break;
    case GL_QUADS:for(unsigned i=0;i+3<n;i+=4){HLP_RAW_TRI(i,i+1,i+2);HLP_RAW_TRI(i,i+2,i+3);}break;
    default:return 0;
    }
    #undef HLP_RAW_TRI
    int alpha=(ofgl_blend_on||hlp_alpha_test)?attrs[0].a:255;
    if(alpha!=ofgl_batch_alpha){
        hlp_raw_flush();
        ofgl_setup_tri_state(ofgl_batch_tex,alpha);
        ofgl_batch_alpha=alpha;
    }
    /* Local bases replace the sticky world matrix; the wide path shares it.
     * A deferred water packet set the offset state when the batch began and
     * nothing has been emitted since, so it does not change within the batch. */
    if(!(hlp_raw_defer&&wide&&hlp_raw_pending_n&&ofgl_geometry_state_ready))hlp_raw_flush(),hlp_gpu_offset_setup();
    if(wide&&hlp_raw_defer&&!hlp_light_active){
        if(!ofgl_geometry_state_ready){hlp_raw_flush();if(!OFQ2_SetObjectState(&object))return 0;}
        ofgl_geometry_state_ready=1;
        hlp_raw_append(vertices,n,triangles,nt);
    }else if(wide){
        if((!ofgl_geometry_state_ready&&!OFQ2_SetObjectState(&object))||
            !HLP_GPU_DrawWideBatch(vertices,n,triangles,nt))return 0;
        ofgl_geometry_state_ready=1;
    }else{
        ofgl_geometry_state_ready=0;
        if(!OFQ2_SetObjectState(&object)||!HLP_GPU_DrawGeometryBatch(vertices,n,triangles,nt))return 0;
    }
    if(hlp_light_active){
        if(hlp_immediate_2d)hlp_light_damage(0,0,ofgl_fb_width,ofgl_fb_height);
        else {
            for(int k=0;k<3;k++)extent[k]=(hi[k]-lo[k])*0.5f+0.01f;
            hlp_light_damage_bounds(center,extent,min_z,max_z);
        }
    }
    if(hlp_decal_take)hlp_decal_keep(vertices,n,triangles,nt,wide?0:scale,center,extent,largest,max_st,alpha);
    /* The packet replaced the GPU's vertex slots: a triangle of the same draw
     * that goes out on its own afterwards (ofgl_geometry_tri) must load its
     * vertices again. */
    ofgl_gpu_slots_valid=0;
    ofgl_gpu_pending=1;hlp_raw_batches++;hlp_raw_vertices+=n;hlp_geometry_triangles+=nt;
    return 1;
}

/* Beams, particles and large water primitives used to exceed the worker's
 * vertex limit and send the entire primitive through CPU transformation.
 * Feed bounded packets while retaining order and the original clip fallback. */
#include "pocket_effect_batch.h"
static int hlp_gl_effect_batches(float tw,float th)
{
    unsigned count=hlp_immediate_count,mode=hlp_immediate_mode;
    hlp_effect_batch_t batch;
    if(!HLP_EffectBatch(mode,count,0,&batch))return 0;
    hlp_gl_vertex prefix[32],local[32];
    memcpy(prefix,hlp_immediate,sizeof prefix);
    for(unsigned first=0;HLP_EffectBatch(mode,count,first,&batch);first=batch.next){
        for(unsigned i=0;i<batch.vertices;i++){
            unsigned index=batch.source[i];
            local[i]=index<32?prefix[index]:hlp_immediate[index];
        }
        memcpy(hlp_immediate,local,batch.vertices*sizeof(*local));
        hlp_immediate_count=batch.vertices;
        if(!hlp_gl_raw_batch(tw,th,NULL,batch.index,batch.triangles,NULL)){
            ofgl_vmemo_new_batch(); /* the same indexes name other vertices now */
            for(unsigned i=0;i<batch.triangles;i++){
                unsigned tri=batch.index[i],a=tri&31,b=(tri>>5)&31,c=(tri>>10)&31;
                if(hlp_immediate_2d)hlp_gl_2d_triangle(a,b,c,tw,th);
                else ofgl_tri3d(a,b,c,tw,th);
            }
        }
    }
    memcpy(hlp_immediate,prefix,sizeof prefix);hlp_immediate_count=count;
    return 1;
}

/* Studio meshes already provide indexed client arrays. Pack each shared
 * vertex once into the worker's 32 slots, with up to 30 triangles per upload.
 * CPU fallback consumes exactly the original triangles if bounds, state or
 * precision cannot be represented; no mesh or clipped part is discarded. */
#include "pocket_gl_topology.inc"
#include "pocket_studio_color.h"
#include "pocket_studio_pack.h"
#include "pocket_studio_dense.h"
static hlp_studio_dense_t hlp_studio_dense;
static int hlp_studio_dense_positions,hlp_studio_dense_colors;
static const float *hlp_studio_lighting;
static unsigned hlp_studio_normal_count;
static hlp_studio_positions_t hlp_studio_positions;
typedef struct {
    unsigned serial,wrap,valid,age; float tw,th,max_st;
    int32_t uv[32][2];
} hlp_studio_uv_entry;
static hlp_studio_uv_entry *hlp_studio_uv;
static hlp_studio_uv_entry hlp_studio_uv_fallback[4];
static int hlp_studio_uv_exhausted;
static unsigned hlp_studio_uv_age;
static void hlp_studio_uv_reset(void)
{
    if(hlp_topology_pinned)return;
    free(hlp_studio_uv);hlp_studio_uv=NULL;hlp_studio_uv_exhausted=0;
    memset(hlp_studio_uv_fallback,0,sizeof hlp_studio_uv_fallback);
}
static hlp_studio_colors_t hlp_studio_colors;
static int hlp_gl_array_geometry(const GLushort *idx,int count,float tw,float th)
{
    if(!ofgl_supports(OFQ2_CAP_GEOMETRY)||!ofgl_geometry_cv->value||!hlp_gpu_cv->value||
       ofgl_depth_scale!=1||(!idx&&count>65536))return 0;
    const ofgl_cvert_t opaque={.rgb=65535,.a=255};
    if(hlp_cpu_required(&opaque,&opaque,&opaque))return 0;
    /* The studio path keeps an entry under the same mesh key whose packets
     * number its own welded corners, not the engine's arrays. A mesh changes
     * between the two (a muzzle flash lights it through the arrays): an entry
     * of its own, or every such draw uses the wrong vertices. */
    const void *mesh=hlp_topology_key;
    if(mesh)hlp_topology_key=(const char *)mesh+1;
    hlp_topology_entry *cached=hlp_topology_get(idx,count);
    hlp_topology_key=mesh;
    hlp_topology_pinned=cached!=NULL;
    unsigned packet=0;
    int stride=ofgl_va_vertex.stride?ofgl_va_vertex.stride:3*sizeof(float);
    for(int first=0;first+2<count;){
        hlp_array_packet local;
        const hlp_array_packet *p;
        if(cached)p=&cached->packets[packet++];
        else {hlp_array_partition(idx,count,first,&local);p=&local;}
        ofgl_cvert_t attrs[32];
        for(unsigned slot=0;slot<p->count;slot++){
            unsigned index=p->vertices[slot];
            memcpy(hlp_immediate[slot].xyz,ofgl_va_vertex.ptr+index*stride,3*sizeof(float));
            ofgl_fetch_attrs(index,tw,th,attrs+slot);
        }
        hlp_immediate_count=p->count;hlp_immediate_2d=0;
        if(hlp_gl_raw_batch(tw,th,attrs,p->indices,p->triangles,NULL))hlp_array_batches++;
        else for(int i=first;i<(int)p->end;i+=3)
            ofgl_tri3d(idx?idx[i]:i,idx?idx[i+1]:i+1,idx?idx[i+2]:i+2,tw,th);
        first=p->end;
    }
    hlp_topology_pinned=0;
    return 1;
}

/* Normal studio meshes supply animated source positions and per-normal
 * lighting directly. Chrome, local lights and extended UV formats retain the
 * upstream path. CPU clipping still consumes the original triangles when a
 * packet cannot use the GPU transform worker. */
static const float *hlp_studio_source;
static unsigned hlp_studio_source_count,hlp_studio_bounds_epoch;
static int hlp_studio_bounds_checked,hlp_studio_bounds_shared,hlp_studio_bounds_culled;
static float hlp_studio_bounds[2];
void HLP_GL_StudioSource(const float *positions,unsigned count)
{
    hlp_studio_source=positions;hlp_studio_source_count=count;
    hlp_studio_bounds_checked=0;
    hlp_studio_dense_positions=hlp_studio_dense_colors=0;
    hlp_studio_lighting=NULL;
    HLP_StudioPositionsBegin(&hlp_studio_positions);
}
void HLP_GL_StudioLighting(const float *lighting,unsigned count)
{
    hlp_studio_lighting=lighting;hlp_studio_normal_count=count;
    hlp_studio_dense_colors=0;
}
static int hlp_studio_wide_bounds(const float *positions,unsigned count,float bounds[2])
{
    hlp_studio_bounds_culled=0;
    if(!count||!ofgl_supports(HLP_GPU_CAP_WIDE)||ofgl_depth_scale!=1||hlp_light_active)return 0;
    ofgl_world_prepare();
    if(!ofgl_world_raw_matrix)return 0;
    float lo[3],hi[3];
    hlp_studio_dense_positions=HLP_StudioDensePositions(&hlp_studio_dense,positions,count,lo,hi);
    if(!hlp_studio_dense_positions){
      memcpy(lo,positions,sizeof lo);memcpy(hi,lo,sizeof hi);
      for(unsigned i=0;i<count;i++)for(unsigned k=0;k<3;k++){
        float v=positions[i*3+k];
        if(!ofgl_finite(v)||fabsf(v)>8388600.0f)return 0;
        if(v<lo[k])lo[k]=v;if(v>hi[k])hi[k]=v;
      }
    }
    float center[3],extent[3];
    for(unsigned k=0;k<3;k++){center[k]=(lo[k]+hi[k])*0.5f;extent[k]=(hi[k]-lo[k])*0.5f+0.01f;}
    int inside=ofgl_box_bounds(center,extent,&bounds[0],&bounds[1]);
    hlp_studio_bounds_culled=inside<0;
    /* The generic packet path already permits viewport crossings inside the
     * same guard band. Sharing those bounds avoids a CPU preparation cliff
     * when a character reaches the screen edge; the raster scissor still
     * clips its pixels. Near/overflow/precision failures retain that path. */
    return inside>=0&&(inside&OFGL_BOUNDS_GUARD)&&bounds[0]>=16&&bounds[1]<=4096&&
        4*fmaxf(fabsf(ofgl_pc_xs),fabsf(ofgl_pc_ys))/(256.0f*bounds[0])<=1.0f/32;
}

/* Fully bounded opaque studio packets can go straight into the reserved GPU
 * stream. All checks happen before the reservation; clipped/large UV packets
 * retain the generic path and its original precision/CPU clipping decisions. */
#include "pocket_model_packets.inc"
#include "pocket_studio_skin.inc"
static int hlp_studio_wide_packet(const hlp_topology_entry *e,const hlp_array_packet *p,
    const float *positions,const float *lighting,float tw,float th,int replace)
{
    const ofgl_cvert_t opaque={.rgb=65535,.a=255};
    /* Depth range can change without invalidating the cached model bounds. */
    if(ofgl_depth_scale!=1||!hlp_gpu_offset_supported()||hlp_cpu_required(&opaque,&opaque,&opaque))return 0;
    if(hlp_alpha_discard(&opaque,&opaque,&opaque))return 1;
    ofgl_tex_t *image=hlp_bound_image();
    unsigned wrap=image?((image->wrap_s==GL_CLAMP||image->wrap_s==GL_CLAMP_TO_EDGE)|
        ((image->wrap_t==GL_CLAMP||image->wrap_t==GL_CLAMP_TO_EDGE)<<1)):0;
    /* Optional storage lives in the reclaimable cache arena. Reserving a
     * larger static array can cost a whole allocator page in large maps and
     * disable the much more valuable world geometry cache. */
    if(!hlp_studio_uv&&!hlp_studio_uv_exhausted){
        hlp_studio_uv=hlp_zone_cache_malloc(128*sizeof(*hlp_studio_uv),HLP_TOPOLOGY_BUDGET);
        if(hlp_studio_uv)memset(hlp_studio_uv,0,128*sizeof(*hlp_studio_uv));
        else hlp_studio_uv_exhausted=1;
    }
    hlp_studio_uv_entry *entries=hlp_studio_uv?hlp_studio_uv:hlp_studio_uv_fallback;
    unsigned first=hlp_studio_uv?((p->uv_serial*2654435761u)>>27)*4:0;
    hlp_studio_uv_entry *cached=&entries[first+(p->uv_way&3)];
    if(cached->serial!=p->uv_serial||cached->wrap!=wrap||cached->tw!=tw||cached->th!=th){
    cached=&entries[first];
    for(unsigned i=first;i<first+4;i++){
        hlp_studio_uv_entry *entry=&entries[i];
        if(entry->serial==p->uv_serial&&entry->wrap==wrap&&entry->tw==tw&&entry->th==th){cached=entry;break;}
        if(!entry->serial||entry->age<cached->age)cached=entry;
    }
    ((hlp_array_packet *)p)->uv_way=(unsigned)(cached-entries)-first;
    }
    cached->age=++hlp_studio_uv_age;
    if(!p->uv_serial||cached->serial!=p->uv_serial||cached->wrap!=wrap||cached->tw!=tw||cached->th!=th){
        cached->serial=p->uv_serial;cached->wrap=wrap;cached->tw=tw;cached->th=th;
        cached->valid=0;
        float min_s=p->uv_min[0]*tw,min_t=p->uv_min[1]*th;
        float max_s=p->uv_max[0]*tw,max_t=p->uv_max[1]*th;
        float bs=(wrap&1)?0:ofgl_uv_floor(min_s/tw)*tw;
        float bt=(wrap&2)?0:ofgl_uv_floor(min_t/th)*th;
        float span[4]={min_s-bs,max_s-bs,min_t-bt,max_t-bt},max_st=1;
        for(unsigned i=0;i<4;i++){
            if(!ofgl_finite(span[i])||fabsf(span[i])>32767)return 0;
            if(fabsf(span[i])>max_st)max_st=fabsf(span[i]);
        }
        cached->max_st=max_st;
        for(unsigned i=0;i<p->count;i++){
            const hlp_studio_reference *v=&e->studio[p->vertices[i]];
            cached->uv[i][0]=(int32_t)lrintf((v->s*tw-bs)*65536);
            cached->uv[i][1]=(int32_t)lrintf((v->t*th-bt)*65536);
        }
        cached->valid=1;
    }
    if(!cached->valid)return 0;
    float max_st=cached->max_st;
    if(hlp_studio_bounds[0]<max_st/32||!ofgl_world_precision(max_st,hlp_studio_bounds[0],hlp_studio_bounds[1]))return 0;
    if(ofgl_batch_alpha!=255){ofgl_setup_tri_state(ofgl_batch_tex,255);ofgl_batch_alpha=255;}
    hlp_gpu_offset_setup();
    if(!ofgl_geometry_state_ready&&!OFQ2_SetObjectState(&ofgl_world_object))return 0;
    unsigned cull=ofgl_cull_on?((ofgl_cull_face==GL_FRONT)==(ofgl_front_face==GL_CCW)?1:2):0;
    unsigned model_slot;int fresh=1;
    uint32_t *w=hlp_model_packet(p,wrap,tw,th,cull,cached->uv,&model_slot,&fresh);
    int fetched=w!=NULL;
    if(!fetched){
        hlp_model_flush();
        w=HLP_GPU_BeginWideBatch(p->count,p->indices,p->triangles,cull);
    }
    if(!w)return 0;
    unsigned count=p->count;
    if(hlp_studio_dense_positions&&lighting==hlp_studio_lighting&&
       hlp_studio_normal_count<=HLP_STUDIO_DENSE_LIMIT){
        if(!replace&&!hlp_studio_dense_colors){
            HLP_StudioDenseColors(&hlp_studio_dense,lighting,hlp_studio_normal_count);
            hlp_studio_dense_colors=1;
        }
        HLP_StudioDensePacket(w,p->sources,count,&hlp_studio_dense,replace);
        if(!fetched)for(unsigned i=0;i<count;i++){
            w[6*i+4]=cached->uv[i][0];w[6*i+5]=cached->uv[i][1];
        }
    }else for(unsigned i=0;i<count;i++){
        const hlp_studio_reference *v=&e->studio[p->vertices[i]];
        const int32_t *xyz=HLP_StudioPosition(&hlp_studio_positions,positions,v->vertex);
        unsigned rgb=replace?65535:HLP_StudioColor(&hlp_studio_colors,lighting,v->normal);
        w[0]=i|(rgb<<16);
        w[1]=xyz[0];w[2]=xyz[1];w[3]=xyz[2];
        if(!fetched){w[4]=cached->uv[i][0];w[5]=cached->uv[i][1];}
        w+=6;
    }
    if(fetched)hlp_model_submit(model_slot,p->count,p->triangles,fresh);
    else HLP_GPU_CommitWideBatch();
    ofgl_geometry_state_ready=1;ofgl_gpu_pending=1;ofgl_gpu_slots_valid=0;
    hlp_raw_batches++;hlp_raw_vertices+=p->count;hlp_geometry_triangles+=p->triangles;
    return 1;
}
/* Chrome meshes take their UVs from the per-normal environment coordinates
 * that R_StudioDrawPoints computes for this view (g_studio.chrome). The
 * generic array path rebuilt every corner, its colour and an index list, then
 * re-derived bounds and fixed point per 32-slot packet. Here the welded
 * topology, shared submodel bounds and dense positions/colours are reused;
 * only the UVs are converted per frame, with the generic path's exact
 * (chrome*scale)*size product, packet base and range checks. */
static unsigned hlp_chrome_packets;
static int hlp_studio_chrome_packet(const hlp_array_packet *p,const float *lighting,float tw,float th,int replace)
{
    const ofgl_cvert_t opaque={.rgb=65535,.a=255};
    if(ofgl_depth_scale!=1||!hlp_gpu_offset_supported()||hlp_cpu_required(&opaque,&opaque,&opaque))return 0;
    if(hlp_alpha_discard(&opaque,&opaque,&opaque))return 1;
    if(!hlp_studio_dense_positions||lighting!=hlp_studio_lighting||hlp_studio_normal_count>HLP_STUDIO_DENSE_LIMIT)return 0;
    ofgl_tex_t *image=hlp_bound_image();
    int clamp_s=image&&(image->wrap_s==GL_CLAMP||image->wrap_s==GL_CLAMP_TO_EDGE);
    int clamp_t=image&&(image->wrap_t==GL_CLAMP||image->wrap_t==GL_CLAMP_TO_EDGE);
    float as[32],at[32],min_s=1e30f,min_t=1e30f;
    unsigned count=p->count;
    for(unsigned i=0;i<count;i++){
        const float *c=hlp_studio_chrome+2*(p->sources[i]>>16);
        as[i]=(c[0]*hlp_studio_chrome_s)*tw;at[i]=(c[1]*hlp_studio_chrome_t)*th;
        if(as[i]<min_s)min_s=as[i];if(at[i]<min_t)min_t=at[i];
    }
    float bs=clamp_s?0:ofgl_uv_floor(min_s/tw)*tw;
    float bt=clamp_t?0:ofgl_uv_floor(min_t/th)*th;
    float max_st=1;int32_t uv[32][2];
    for(unsigned i=0;i<count;i++){
        float s=as[i]-bs,t=at[i]-bt;
        if(!ofgl_finite(s)||!ofgl_finite(t)||fabsf(s)>32767||fabsf(t)>32767)return 0;
        if(fabsf(s)>max_st)max_st=fabsf(s);if(fabsf(t)>max_st)max_st=fabsf(t);
        uv[i][0]=(int32_t)lrintf(s*65536);uv[i][1]=(int32_t)lrintf(t*65536);
    }
    if(hlp_studio_bounds[0]<max_st/32||!ofgl_world_precision(max_st,hlp_studio_bounds[0],hlp_studio_bounds[1]))return 0;
    if(ofgl_batch_alpha!=255){ofgl_setup_tri_state(ofgl_batch_tex,255);ofgl_batch_alpha=255;}
    hlp_gpu_offset_setup();
    if(!ofgl_geometry_state_ready&&!OFQ2_SetObjectState(&ofgl_world_object))return 0;
    unsigned cull=ofgl_cull_on?((ofgl_cull_face==GL_FRONT)==(ofgl_front_face==GL_CCW)?1:2):0;
    hlp_model_flush();
    uint32_t *w=HLP_GPU_BeginWideBatch(count,p->indices,p->triangles,cull);
    if(!w)return 0;
    if(!replace&&!hlp_studio_dense_colors){
        HLP_StudioDenseColors(&hlp_studio_dense,lighting,hlp_studio_normal_count);
        hlp_studio_dense_colors=1;
    }
    HLP_StudioDensePacket(w,p->sources,count,&hlp_studio_dense,replace);
    for(unsigned i=0;i<count;i++){w[6*i+4]=uv[i][0];w[6*i+5]=uv[i][1];}
    HLP_GPU_CommitWideBatch();
    ofgl_geometry_state_ready=1;ofgl_gpu_pending=1;ofgl_gpu_slots_valid=0;hlp_chrome_packets++;
    hlp_raw_batches++;hlp_raw_vertices+=count;hlp_geometry_triangles+=p->triangles;
    return 1;
}
/* Studio kRenderTransAdd (GL_ONE, GL_ONE with every light value tr.blend):
 * with the material shader the batch is TINT | RAW, the constant colour with
 * the vertex colours ignored. Alpha means nothing to that blend, so the batch
 * takes the opaque-vertex paths (GPU skinning, wide packets) as kRenderNormal
 * models do. 0: not such a batch. */
static __attribute__((noinline)) int hlp_studio_shader_add(const float *lighting,unsigned normals,int replace)
{
    if(replace||!ofgl_blend_on||hlp_alpha_test||hlp_blend_src!=GL_ONE||hlp_blend_dst!=GL_ONE||
       hlp_batch_cpu_reason||hlp_light_active||!lighting||!normals||!hlp_fragment_enabled()||!hlp_shader_on())return 0;
    for(unsigned i=1;i<normals;i++)
        if(lighting[3*i]!=lighting[0]||lighting[3*i+1]!=lighting[1]||lighting[3*i+2]!=lighting[2])return 0;
    hlp_mat_flags=HLP_SHADER_TINT|HLP_SHADER_RAW;hlp_mat_tint=HLP_StudioPackRGB(lighting);
    ofgl_batch_alpha=-1; /* the next surface state carries the program */
    return 1;
}
/* Engine side (gl_studio.c): may a kRenderTransAdd model be skinned by the
 * GPU? Only where the shader drops the vertex colours it would light. */
int HLP_GL_StudioShaderAdd(int rendermode)
{
    return rendermode==5/*kRenderTransAdd*/&&hlp_fragment_enabled()&&hlp_shader_on();
}
/* The batch's material ends with it (ofgl_end3d clears hlp_mat_flags). */
int HLP_GL_DrawStudio(const short *commands,unsigned vertices,unsigned elements,
    GLushort *scratch,const float *positions,unsigned source_vertices,
    const float *lighting,unsigned normals,float s,float t,float blend)
{
    if(!ofgl_supports(OFQ2_CAP_GEOMETRY)||!ofgl_geometry_cv->value||!hlp_gpu_cv->value)return 0;
    hlp_topology_entry *e=hlp_studio_topology(commands,vertices,elements,scratch,s,t,source_vertices,normals);
    if(!e)return 0;
    hlp_topology_pinned=1;
    const ofq2_texture_t *tex;float tw,th;
    ofgl_array_t saved=ofgl_va_vertex;
    ofgl_va_vertex=(ofgl_array_t){(const uint8_t *)hlp_immediate[0].xyz,3,sizeof(hlp_gl_vertex),1};
    /* This path supplies its own vertices before the engine binds expanded
     * arrays. A previous UI/world draw may have left a NULL array pointer;
     * testing that stale pointer dropped the entire mesh depending on draw
     * order. Restore the caller's state on every exit. */
    if(!ofgl_begin3d(&tex,&tw,&th, 0)){
        ofgl_va_vertex=saved;hlp_topology_pinned=0;return 0;
    }
    int replace=ofgl_tex2d_enabled&&ofgl_texenv_mode(0)==GL_REPLACE;
    /* The view model comes with renderamt 0: without blending or alpha test
     * the value means nothing, and the fast paths take opaque vertices. */
    uint8_t alpha=ofgl_blend_on||hlp_alpha_test?(uint8_t)(blend*255):255;
    if(alpha!=255&&hlp_shader_ready&&hlp_studio_shader_add(lighting,normals,replace))alpha=255;
    HLP_StudioColorsBegin(&hlp_studio_colors);
    /* Avoid rescanning animated bounds and rebuilding the shared world matrix
     * for every 32-slot packet. Small/near meshes retain packet checks; a
     * guard-bounded part uses the exact same wide grid across its meshes. */
    int shared=0,rest_culled=0;
    int near=-1; /* hlp_near_plain, asked at the first packet that needs it */
    /* CPU positions exist unless the GPU rig is active and nothing has
     * posed the submodel yet. A chrome draw poses only if a packet cannot be
     * GPU-skinned; from then on it shares the posed submodel bounds. */
    int posed=!hlp_rig.active||(hlp_studio_chrome&&hlp_rig.posed);
    if(posed&&!hlp_light_active&&positions==hlp_studio_source&&source_vertices==hlp_studio_source_count&&source_vertices>=32){
        if(!hlp_studio_bounds_checked||hlp_studio_bounds_epoch!=ofgl_world_epoch){
            hlp_studio_bounds_shared=hlp_studio_wide_bounds(positions,source_vertices,hlp_studio_bounds);
            hlp_studio_bounds_epoch=ofgl_world_epoch;hlp_studio_bounds_checked=1;
        }
        shared=hlp_studio_bounds_shared;
        if(hlp_studio_bounds_culled){
            ofgl_va_vertex=saved;ofgl_end3d();hlp_topology_pinned=0;return 1;
        }
    }
    for(unsigned packet=0;packet<e->count;packet++){
        const hlp_array_packet *p=&e->packets[packet];
        if(rest_culled)continue;
        if(hlp_studio_chrome){
            if(hlp_rig.active&&!hlp_rig.posed){
                if((replace||alpha==255)&&hlp_studio_skin_packet(e,p,lighting,tw,th,replace))continue;
                hlp_rig_pose_packet(p);
                if(!hlp_rig.partial&&!hlp_light_active&&positions==hlp_studio_source&&source_vertices==hlp_studio_source_count&&source_vertices>=32){
                    if(!hlp_studio_bounds_checked||hlp_studio_bounds_epoch!=ofgl_world_epoch){
                        hlp_studio_bounds_shared=hlp_studio_wide_bounds(positions,source_vertices,hlp_studio_bounds);
                        hlp_studio_bounds_epoch=ofgl_world_epoch;hlp_studio_bounds_checked=1;
                    }
                    shared=hlp_studio_bounds_shared;
                    if(hlp_studio_bounds_culled){rest_culled=1;continue;}
                }
            }
            if(shared&&(replace||alpha==255)&&hlp_studio_chrome_packet(p,lighting,tw,th,replace)){
                hlp_array_batches++;continue;
            }
        }else{
        if(hlp_rig.active&&(replace||alpha==255)&&hlp_studio_skin_packet(e,p,lighting,tw,th,replace))continue;
        hlp_rig_pose_packet(p);
        if(shared&&(replace||alpha==255)&&hlp_studio_wide_packet(e,p,positions,lighting,tw,th,replace)){
            hlp_array_batches++;continue;
        }
        }
        hlp_model_flush();
        ofgl_cvert_t attrs[32];
        /* Same per-vertex values; the arrays, flags and chrome scales are
         * invariant here but were reloaded after every store. */
        {
            const unsigned count=p->count;
            const hlp_studio_reference *studio=e->studio;
            const unsigned short *refs=p->vertices;
            hlp_gl_vertex *imm=hlp_immediate;
            const float *chrome=hlp_studio_chrome;
            const float cs=hlp_studio_chrome_s,ct=hlp_studio_chrome_t;
            const uint8_t a=replace?255:alpha;
            for(unsigned i=0;i<count;i++){
                const hlp_studio_reference *v=&studio[refs[i]];
                memcpy(imm[i].xyz,positions+v->vertex*3,3*sizeof(float));
                if(chrome){
                    const float *c=chrome+2*v->normal;
                    attrs[i].s=(c[0]*cs)*tw;attrs[i].t=(c[1]*ct)*th;
                }else{attrs[i].s=v->s*tw;attrs[i].t=v->t*th;}
                attrs[i].a=a;
                if(replace)attrs[i].rgb=65535;
                else attrs[i].rgb=HLP_StudioColor(&hlp_studio_colors,lighting,v->normal);
                attrs[i].attrs_valid=1;
            }
        }
        hlp_immediate_count=p->count;hlp_immediate_2d=0;
        if(hlp_gl_raw_batch(tw,th,attrs,p->indices,p->triangles,shared?hlp_studio_bounds:NULL)){hlp_array_batches++;continue;}
        if(near<0)near=hlp_near_plain(tw,th,replace?255:alpha);
#ifndef HLP_CHECK_WORK
        if(near){hlp_near_packet((const uint8_t *)hlp_immediate[0].xyz,sizeof hlp_immediate[0],attrs,p->count,p->indices,p->triangles);continue;}
#else
        if(near){hlp_near_noted[0]=hlp_near_noted[1]=0;hlp_near_noting=1;}
#endif
        for(unsigned i=0;i<p->count;i++){
            ofgl_fetch_position(i,&attrs[i]);ofgl_classify_cvert(&attrs[i]);attrs[i].attrs_valid=1;
        }
        for(unsigned i=0;i<p->triangles;i++){
            uint32_t tri=p->indices[i];unsigned a=tri&31,b=(tri>>5)&31,c=(tri>>10)&31;
            ofgl_cached_tri(a,b,c,&attrs[a],&attrs[b],&attrs[c],tw,th);
        }
#ifdef HLP_CHECK_WORK
        if(near){
            hlp_near_noting=0;hlp_near_packet((const uint8_t *)hlp_immediate[0].xyz,sizeof hlp_immediate[0],attrs,p->count,p->indices,p->triangles);
            hlp_near_compare("packet",p->count);
        }
#endif
    }
    hlp_model_flush();
    ofgl_va_vertex=saved;ofgl_end3d();hlp_topology_pinned=0;
    return 1;
}
int HLP_GL_DrawStudioChrome(const short *commands,unsigned vertices,unsigned elements,
    GLushort *scratch,const float *positions,unsigned source_vertices,
    const float *lighting,unsigned normals,const float *chrome,float s,float t,float blend)
{
    if(!chrome||!ofgl_supports(OFQ2_CAP_GEOMETRY)||!ofgl_geometry_cv->value||!hlp_gpu_cv->value)return 0;
    /* CPU posing (the upstream chrome path's precondition) is deferred to the
     * first packet that the GPU rig cannot take. */
    hlp_studio_chrome=chrome;hlp_studio_chrome_s=s;hlp_studio_chrome_t=t;
    int drawn=HLP_GL_DrawStudio(commands,vertices,elements,scratch,positions,source_vertices,lighting,normals,s,t,blend);
    hlp_studio_chrome=NULL;
    return drawn;
}
