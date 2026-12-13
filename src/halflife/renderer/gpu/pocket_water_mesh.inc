/* SPDX-License-Identifier: GPL-3.0-or-later
 * Draws the water patches of pocket_water_mesh.h. Each is culled by its own
 * box and goes into the GPU's command stream in one packet. Patches the fixed
 * point cannot hold (closer than about 80 units) go polygon by polygon
 * through the path all water used before. */
#include "pocket_water_mesh.h"
static unsigned hlp_water_patches;
/* Returns 1 once the GPU takes packets of this surface, 0: CPU state. */
static int hlp_water_patch_state(uint32_t *rgb)
{
    if(hlp_light_active||ofgl_depth_scale!=1||!hlp_gpu_offset_supported()||!ofgl_supports(HLP_GPU_CAP_WIDE)||
       !ofgl_supports(OFQ2_CAP_GEOMETRY)||!ofgl_geometry_cv->value||!hlp_gpu_cv->value)return 0;
    const ofgl_cvert_t opaque={.rgb=65535,.a=255};
    if(hlp_cpu_required(&opaque,&opaque,&opaque))return 0;
    if(ofgl_attrs.mode==OFGL_ATTR_LIGHTMAP||!ofgl_attrs.uv_ptr||ofgl_attrs.uv_ptr!=(const uint8_t *)hlp_immediate[0].uv[0]||
       ((ofgl_attrs.mode==OFGL_ATTR_RGB||ofgl_attrs.mode==OFGL_ATTR_RGBA)&&ofgl_attrs.color_ptr!=hlp_immediate[0].color))return 0;
    ofgl_tex_t *image=hlp_bound_image();
    if(!image||image->wrap_s==GL_CLAMP||image->wrap_s==GL_CLAMP_TO_EDGE||
       image->wrap_t==GL_CLAMP||image->wrap_t==GL_CLAMP_TO_EDGE)return 0;
    ofgl_cvert_t a0;ofgl_fetch_attrs(0,hlp_water_tw,hlp_water_th,&a0);
    if(hlp_alpha_discard(&a0,&a0,&a0)||hlp_cpu_required(&a0,&a0,&a0)||
       (ofgl_blend_on&&a0.a==0&&!hlp_alpha_enabled()))return 0;
    int alpha=(ofgl_blend_on||hlp_alpha_test)?a0.a:255;
    hlp_raw_flush();
    if(alpha!=ofgl_batch_alpha){ofgl_setup_tri_state(ofgl_batch_tex,alpha);ofgl_batch_alpha=alpha;}
    hlp_gpu_offset_setup();
    if(!ofgl_geometry_state_ready&&!OFQ2_SetObjectState(&ofgl_world_object))return 0;
    ofgl_geometry_state_ready=1;
    *rgb=(uint32_t)a0.rgb<<16;
    return 1;
}
void HLP_GL_WaterMesh(const glpoly2_t *chain,float scale,float eye,int reverse,int ripples,double time,const float *turbsin)
{
    static int16_t sine[256];
    static double last_time=-1;
    static hlp_water_now_t now;
    if(!sine[64])for(unsigned i=0;i<256;i++)sine[i]=(int16_t)lrintf(turbsin[i]*256);
    if(time!=last_time){
        last_time=time;
        now.a=(uint32_t)(fmod(time*160.0,256.0)*256.0);
        now.b=(uint32_t)(fmod(time*171.0,256.0)*256.0);
        now.warp=(uint32_t)(fmod(time*(256.0/(2*3.14159265358979323846)),256.0)*256.0);
    }
    const hlp_water_mesh_t *first=(const void *)((const hlp_water_vert_t *)chain->verts+chain->numverts);
    float wave=((const hlp_water_vert_t *)chain->verts)[first->index[1]].z*(1.0f/256)>=eye?-scale:scale;
    if(!(fabsf(wave)<=16))wave=wave<0?-16:16;
    now.height=(int32_t)lrintf(wave*(16384.0f/5));
    ofgl_prepare_projection();ofgl_world_prepare();
    const float reach=ofgl_world_raw_matrix?4*fmaxf(fabsf(ofgl_pc_xs),fabsf(ofgl_pc_ys))*(32.0f/256):1e30f;
    HLP_GL_WaterBegin(0);
    int state=0; /* 1: packets may follow, -1: this surface needs the CPU */
    uint32_t rgb=0,cull=ofgl_cull_on?((ofgl_cull_face==GL_FRONT)==(ofgl_front_face==GL_CCW)?1:2):0;
    for(const glpoly2_t *p=chain;p;p=p->next){
        const hlp_water_vert_t *v=(const hlp_water_vert_t *)p->verts;
        const hlp_water_mesh_t *m=(const void *)(v+p->numverts);
        unsigned n=p->numverts,nt=m->ntris;
        float extent[3]={m->extent[0],m->extent[1],m->extent[2]+32.0f*fabsf(wave)},z[2];
        if(ofgl_world_raw_matrix&&state>=0&&!hlp_light_active){
            int inside=ofgl_box_bounds(m->center,extent,z,z+1);
            if(inside<0)continue;
            if((inside&OFGL_BOUNDS_GUARD)&&z[0]>=16&&z[0]>=reach&&z[1]<=4096){
                if(!state){
                    hlp_world_flush();
                    if(!hlp_water_open){
                        hlp_immediate_count=1;hlp_immediate_mode=GL_POLYGON;hlp_immediate_2d=0;
                        memset(hlp_immediate,0,sizeof *hlp_immediate);memcpy(hlp_immediate[0].color,hlp_cur_color_bytes,4);
                        ofgl_array_t oldv=ofgl_va_vertex,oldc=ofgl_va_color,olduv[2];
                        memcpy(olduv,ofgl_va_texcoord_tmu,sizeof(olduv));
                        ofgl_va_vertex=(ofgl_array_t){(const uint8_t *)hlp_immediate[0].xyz,3,sizeof(hlp_gl_vertex),1};
                        ofgl_va_color=(ofgl_array_t){hlp_immediate[0].color,4,sizeof(hlp_gl_vertex),1};
                        for(int u=0;u<2;u++)
                            ofgl_va_texcoord_tmu[u]=(ofgl_array_t){(const uint8_t *)hlp_immediate[0].uv[u],2,sizeof(hlp_gl_vertex),1};
                        if(ofgl_begin3d(&hlp_water_tex,&hlp_water_tw,&hlp_water_th, 1)){hlp_water_open=1;hlp_raw_defer=1;}
                        ofgl_va_vertex=oldv;ofgl_va_color=oldc;
                        memcpy(ofgl_va_texcoord_tmu,olduv,sizeof(olduv));
                    }
                    if(!hlp_water_open)break; /* begin3d refuses: nothing is drawn, as before */
                    state=hlp_water_patch_state(&rgb)?1:-1;
                }
                float st=m->max_st*(1.0f/64)*fmaxf(hlp_water_tw,hlp_water_th);
                if(state>0&&st<32767&&z[0]>=st/32&&ofgl_world_precision(st,z[0],z[1])){
                    uint32_t tri[HLP_WATER_TRIS],*t=tri;const uint8_t *d=m->index;
                    for(unsigned i=0;i<m->npolys;i++){
                        unsigned c=*d++;
                        if(reverse)for(unsigned k=c-1;k>1;k--)*t++=d[c-1]|(d[k-1]<<5)|(d[k-2]<<10);
                        else for(unsigned k=1;k+1<c;k++)*t++=d[0]|(d[k]<<5)|(d[k+1]<<10);
                        d+=c;
                    }
                    uint32_t *w=HLP_GPU_BeginWideBatch(n,tri,nt,cull);
                    if(w){
                        const int32_t tw=(int32_t)hlp_water_tw,th=(int32_t)hlp_water_th;
                        for(unsigned i=0;i<n;i++,v++,w+=6){
                            int32_t vz,s,tt;HLP_WaterMove(v,&now,sine,ripples,&vz,&s,&tt);
                            w[0]=rgb|i;w[1]=v->x;w[2]=v->y;w[3]=vz;w[4]=s*tw;w[5]=tt*th;
                        }
                        HLP_GPU_CommitWideBatch();
                        ofgl_gpu_pending=1;hlp_raw_batches++;hlp_raw_vertices+=n;hlp_geometry_triangles+=nt;hlp_water_patches++;
                        continue;
                    }
                }
            }
        }
        /* Polygon by polygon. */
        const uint8_t *d=m->index;
        for(unsigned i=0;i<m->npolys;i++){
            unsigned c=*d++;float rest[HLP_WATER_VERTS][3],o[HLP_WATER_VERTS][5];
            for(unsigned k=0;k<c;k++){
                const hlp_water_vert_t *q=v+d[k];
                rest[k][0]=q->x*(1.0f/256);rest[k][1]=q->y*(1.0f/256);rest[k][2]=q->z*(1.0f/256);
            }
            const uint8_t *e=d;d+=c;
            if(HLP_GL_EffectBegin((const uint8_t *)p+8*i,rest[0],c,3,wave)<0)continue;
            for(unsigned k=0;k<c;k++){
                unsigned j=reverse?c-1-k:k;
                int32_t vz,s,tt;HLP_WaterMove(v+e[j],&now,sine,ripples,&vz,&s,&tt);
                o[k][0]=rest[j][0];o[k][1]=rest[j][1];o[k][2]=vz*(1.0f/256);
                o[k][3]=s*(1.0f/65536);o[k][4]=tt*(1.0f/65536);
            }
            if(state>0)state=0;
            if(HLP_GL_WaterReady()&&HLP_GL_WaterPoly(o[0],c))continue;
            hlp_gl_Begin(GL_POLYGON);
            for(unsigned k=0;k<c;k++){hlp_gl_TexCoord2f(o[k][3],o[k][4]);hlp_gl_Vertex3fv(o[k]);}
            hlp_gl_End();
        }
    }
    HLP_GL_WaterEnd();
}
