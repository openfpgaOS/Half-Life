/* SPDX-License-Identifier: MIT-0
 * Exercise the actual GPU packet producer with delayed readers. The consumer
 * independently interprets matrix/load/index commands, including triangles
 * joining vertices uploaded under different bones. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pocket_studio_dense.h"
typedef unsigned short GLushort;
void *hlp_zone_cache_malloc(size_t n,size_t capacity){assert(n<=capacity);return malloc(n);}
void *hlp_zone_algorithm_malloc(size_t n){return malloc(n);}
void *hlp_zone_pool_malloc(size_t n,const char *pool){(void)pool;return malloc(n);}
void hlp_zone_free(void *p){free(p);}
#include "pocket_gl_topology.inc"
typedef struct {float value;} cvar_t;
static cvar_t enabled={1},*hlp_skin_cv=&enabled,*hlp_gpu_cv=&enabled,
    *ofgl_geometry_cv=&enabled,*hlp_indexed_cv=&enabled;
/* gl_pocket_lightlod (pocket_studio_stream.inc) reads a cvar and the LOD
 * level; the host test runs with the default 0, every model lit every frame. */
static cvar_t lightlod_off={0};
static cvar_t *Cvar_Get(const char *name,const char *value,int flags)
{(void)name;(void)value;(void)flags;return &lightlod_off;}
unsigned hlp_lod_level_now;
/* gl_pocket_viewlod (pocket_studio_lod.inc): 0, the exact default. */
unsigned hlp_view_light_period;
#define HLP_GPU_CAP_INDEXED_FETCH 1
#define GL_CLAMP 1
#define GL_CLAMP_TO_EDGE 2
#define GL_FRONT 3
#define GL_CCW 4
#define OFGL_BOUNDS_GUARD 1
typedef struct {unsigned rgb,a;} ofgl_cvert_t;
typedef struct {unsigned wrap_s,wrap_t;} ofgl_tex_t;
typedef struct {int32_t matrix[5][4],xcenter,ycenter,xscale,yscale,near_clip;} object_t;
typedef struct {const uint32_t *words;unsigned count;} hlp_gpu_list_t;
static object_t ofgl_world_object;
static unsigned ofgl_world_epoch=1,epoch=1,ofgl_cull_on,ofgl_cull_face,ofgl_front_face;
static float ofgl_depth_scale=1,ofgl_pc_xs=160,ofgl_pc_ys=160,ofgl_pc_xc=160,ofgl_pc_yc=120;
static float ofgl_pc_near=4,ofgl_view_scale=1;
static float OFGL_MV[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
typedef struct {float a,b,c,e;} ofgl_plane_t;
static ofgl_plane_t ofgl_world_planes[5]; /* all zero: nothing is outside a side */
static float ofgl_world_abs[5][3];
static uint32_t ofgl_gpu_slots_valid;
static int hlp_view_rect_known;
static unsigned view_clears;
static float view_rect[4];
static void hlp_view_clear(const float *r){memcpy(view_rect,r,sizeof view_rect);view_clears++;}
static unsigned hlp_light_active,ofgl_world_raw_matrix=1;
static int ofgl_geometry_state_ready,ofgl_gpu_pending;
static unsigned hlp_studio_dense_colors,hlp_studio_normal_count,ofgl_batch_alpha=255,ofgl_batch_tex;
static const float *hlp_studio_lighting;
unsigned hlp_gamma_serial[4]; /* the engine's gamma rebuild count */
static unsigned hlp_raw_batches,hlp_array_batches,hlp_raw_vertices,hlp_geometry_triangles;
static hlp_studio_dense_t hlp_studio_dense;
static hlp_studio_colors_t hlp_studio_colors;
static int ofgl_finite(float f){return isfinite(f);}
static int ofgl_supports(unsigned mask){return enabled.value&&mask==1;}
static void ofgl_prepare_projection(void){}
static void ofgl_world_prepare(void){}
static float test_near=900,test_far=1100;
static int test_bounds=OFGL_BOUNDS_GUARD;
static cvar_t rigfit={1.6f};
static int ofgl_box_bounds(const float *c,const float *e,float *lo,float *hi)
{(void)c;(void)e;*lo=test_near;*hi=test_far;return test_bounds;}
static unsigned HLP_GPU_ReadEpoch(void){return epoch;}
static unsigned clean_calls;
/* What the GPU can see: each word as of the last clean that covered it. Every
 * word a submission reads must have been cleaned since the CPU last stored it. */
#define SEEN_SIZE (1u<<20)
static struct {uintptr_t addr;uint32_t value;} seen[SEEN_SIZE];
static unsigned seen_slot(uintptr_t a)
{
    unsigned h=(unsigned)((a>>2)*2654435761u)%SEEN_SIZE;
    while(seen[h].addr&&seen[h].addr!=a)h=(h+1)%SEEN_SIZE;
    return h;
}
static void OFQ2_CacheClean(const void *p,unsigned bytes)
{
    assert(p&&bytes);clean_calls++;
    /* Whole 64-byte lines, as the hardware cleans them. */
    uintptr_t a=(uintptr_t)p&~(uintptr_t)63,end=((uintptr_t)p+bytes+63)&~(uintptr_t)63;
    for(;a<end;a+=4){unsigned h=seen_slot(a);seen[h].addr=a;seen[h].value=*(const uint32_t *)a;}
}
static void check_visible(const uint32_t *w,unsigned n)
{
    for(unsigned i=0;i<n;i++){unsigned h=seen_slot((uintptr_t)(w+i));assert(seen[h].addr&&seen[h].value==w[i]);}
}
static int hlp_cpu_required(const void *a,const void *b,const void *c){(void)a;(void)b;(void)c;return 0;}
static int hlp_gpu_offset_supported(void){return 1;}
static int hlp_alpha_discard(const void *a,const void *b,const void *c){(void)a;(void)b;(void)c;return 0;}
static ofgl_tex_t texture;
static ofgl_tex_t *hlp_bound_image(void){return &texture;}
static float ofgl_uv_floor(float f){return floorf(f);}
static int ofgl_world_precision(float st,float z0,float z1){return st<32768&&z0>0&&z1>=z0;}
static void ofgl_setup_tri_state(unsigned t,unsigned a){(void)t;(void)a;}
static void hlp_gpu_offset_setup(void){}
static void OFQ2_ObjectStateReset(void){}
static struct {const uint32_t *p;unsigned n;uint32_t copy[512];} readers[8192];
static unsigned nreaders;
static unsigned finish_on_submit;
static void retire(void);
static int HLP_GPU_DrawLists(const hlp_gpu_list_t *lists,unsigned count)
{
    assert(count>0&&count<=8);
    if(finish_on_submit){finish_on_submit=0;retire();}
    for(unsigned i=0;i<count;i++){
        assert(nreaders<8192&&lists[i].count<=512);
        check_visible(lists[i].words,lists[i].count);
        readers[nreaders].p=lists[i].words;readers[nreaders].n=lists[i].count;
        memcpy(readers[nreaders++].copy,lists[i].words,lists[i].count*4);
    }
    return 1;
}
static int HLP_GPU_DrawSkinLists(const uint32_t poses[][32],const uint16_t *matrix,
    const uint8_t *bones,const uint16_t *begin,unsigned groups,const uint32_t *packet,unsigned total)
{
    assert(groups>0&&groups<=32&&begin[0]==0&&begin[groups]<total&&total<=256);
    for(unsigned i=0;i<groups;i++){
        const hlp_gpu_list_t pair[]={
            {poses[matrix[bones[i]]],27},
            {packet+begin[i],(i+1==groups?total:begin[i+1])-begin[i]}
        };
        assert(pair[0].words[0]==0x5000001au);
        assert(pair[1].count>0&&pair[1].words[0]==(0x5d000000u|(unsigned)(begin[i+1]-begin[i]-1)));
        HLP_GPU_DrawLists(pair,2);
    }
    return 1;
}
#include "pocket_model_packets.inc"
#include "pocket_studio_skin.inc"

static void retire(void)
{
    for(unsigned i=0;i<nreaders;i++)
        assert(!memcmp(readers[i].p,readers[i].copy,readers[i].n*4));
    nreaders=0;epoch++;
}
static float unit(void){return rand()/(float)RAND_MAX;}
static float xyz[64*3],matrices[128*12],posed[64*3],lights[64*3];
static uint8_t bones[64];
static int owner[64];
static void identity(float *m,float tx,float ty,float tz)
{memset(m,0,12*sizeof(float));m[0]=m[5]=m[10]=1;m[3]=tx;m[7]=ty;m[11]=tz;}
static void check_draw(const hlp_array_packet *p,const hlp_studio_reference *refs,unsigned first,int replace)
{
    int32_t matrix[12];int64_t camera[32][3];unsigned mask=0,triangles=0;
    for(unsigned r=first;r<nreaders;r++){
        const uint32_t *w=readers[r].p,*end=w+readers[r].n;
        while(w<end){
            unsigned op=*w>>24,n=*w++&0xffffffu;assert(w+n<=end);
            if(op==0x50){assert(n==26);memcpy(matrix,w,sizeof matrix);}
            else if(op==0x5d){
                assert(n&&n%6==0);
                for(unsigned j=0;j<n;j+=6){
                    unsigned slot=w[j]&31;mask|=1u<<slot;
                    const hlp_studio_reference *v=refs+p->vertices[slot];
                    for(unsigned k=0;k<3;k++)assert((int32_t)w[j+k+1]==(int32_t)lrintf(xyz[v->vertex*3+k]*256));
                    assert((w[j]>>16)==(replace?65535:HLP_StudioPackRGB(lights+v->normal*3)));
                    for(unsigned k=0;k<3;k++){
                        int64_t sum=0;
                        for(unsigned c=0;c<3;c++)sum+=(int64_t)matrix[k*4+c]*(int32_t)w[j+c+1];
                        camera[slot][k]=(sum>>22)+matrix[k*4+3];
                        const float *m=matrices+bones[v->vertex]*12,*pos=xyz+v->vertex*3;
                        float world=m[k*4]*pos[0]+m[k*4+1]*pos[1]+m[k*4+2]*pos[2]+m[k*4+3];
                        assert(fabs((double)camera[slot][k]/256-world)<0.015);
                    }
                }
            }else{
                assert(op==0x5b&&n==1);
                assert((w[0]&32767u)==p->indices[triangles++]);
                for(unsigned k=0;k<3;k++)assert(mask&(1u<<((w[0]>>(5*k))&31)));
            }
            w+=n;
        }
    }
    assert(triangles==p->triangles);
}
/* The depth clear behind the view model holds every pixel its triangles can
 * reach, also where they cross the near plane. */
static void check_view_rect(void)
{
    unsigned crossing=0,cleared=0;
    ofgl_view_scale=32;
    for(unsigned round=0;round<4000;round++){
        for(unsigned i=0;i<8;i++){
            float *m=matrices+i*12,a=unit()*6.2832f,b=unit()*6.2832f;
            float ca=cosf(a),sa=sinf(a),cb=cosf(b),sb=sinf(b);
            identity(m,unit()*40-20,unit()*40-20,12-unit()*80);
            m[0]=ca;m[1]=-sa*cb;m[2]=sa*sb;m[4]=sa;m[5]=ca*cb;m[6]=-ca*sb;m[8]=0;m[9]=sb;m[10]=cb;
        }
        for(unsigned i=0;i<64;i++)bones[i]=i%8;
        retire();HLP_GL_StudioRigReset();
        unsigned before=view_clears;hlp_view_rect_known=0;
        int begun=HLP_GL_StudioRigBegin(owner,xyz,round,xyz,bones,64,matrices,8,posed);
        assert(begun==hlp_view_rect_known); /* a refused model is cleared whole by its CPU draws */
        if(!begun)continue;
        cleared+=view_clears-before;
        for(unsigned i=0;i<64;i++)for(unsigned k=0;k<3;k++){
            const float *m=matrices+bones[i]*12+k*4,*v=xyz+i*3;
            posed[i*3+k]=m[0]*v[0]+m[1]*v[1]+m[2]*v[2]+m[3];
        }
        for(unsigned n=0;n<400;n++){
            /* An edge of some triangle, cut at the near plane. */
            const float *p=posed+rand()%64*3,*q=posed+rand()%64*3;float t=unit(),at[3];
            int pin=-p[2]>=ofgl_pc_near,qin=-q[2]>=ofgl_pc_near;
            if(pin!=qin&&(n&1)){t=(-ofgl_pc_near-p[2])/(q[2]-p[2]);crossing++;}
            for(unsigned k=0;k<3;k++)at[k]=p[k]+t*(q[k]-p[k]);
            if(-at[2]<ofgl_pc_near-0.0001f)continue;
            assert(view_clears==before+1);
            float x=ofgl_pc_xc+ofgl_pc_xs*at[0]/-at[2],y=ofgl_pc_yc-ofgl_pc_ys*at[1]/-at[2];
            assert(x>=view_rect[0]-0.1f&&x<=view_rect[2]+0.1f&&y>=view_rect[1]-0.1f&&y<=view_rect[3]+0.1f);
        }
    }
    assert(cleared>1000&&crossing>10000);
    ofgl_view_scale=1;
}
int main(void)
{
    hlp_rigfit_cv=&rigfit;
    ofgl_world_object.matrix[0][0]=ofgl_world_object.matrix[1][1]=ofgl_world_object.matrix[2][2]=1<<22;
    ofgl_world_object.xscale=160;ofgl_world_object.yscale=2560;ofgl_world_object.near_clip=1024;
    hlp_studio_normal_count=64;
    hlp_studio_reference refs[32];hlp_array_packet p={.count=32,.triangles=10,.uv_serial=1,.uv_max={1,1}};
    hlp_topology_entry e={.studio=refs};
    for(unsigned i=0;i<64;i++){
        xyz[i*3]=(int)(i%8)-4.123f;xyz[i*3+1]=(int)(i/8)-3.456f;xyz[i*3+2]=0.789f;
        lights[i*3]=(i%17)/17.0f;lights[i*3+1]=(i%23)/23.0f;lights[i*3+2]=(i%31)/31.0f;
    }
    for(unsigned i=0;i<32;i++){
        unsigned normal=(i*7)%64;
        refs[i]=(hlp_studio_reference){.vertex=i,.normal=normal,.s=(i&1)?1:0,.t=(i&2)?1:0};
        p.vertices[i]=i;p.sources[i]=i|(normal<<16);
    }
    for(unsigned i=0;i<10;i++)p.indices[i]=3*i|((3*i+1)<<5)|((3*i+2)<<10);
    /* One, four, five and thirty-two bones cover all submission boundaries. */
    for(unsigned count=1;count<=32;count++){
        for(unsigned i=0;i<count;i++){
            float *m=matrices+i*12,angle=i*0.173f;
            identity(m,i*0.1f,-(float)i*0.3f,1000+i*0.07f);
            m[0]=m[5]=cosf(angle);m[1]=-sinf(angle);m[4]=sinf(angle);
        }
        for(unsigned i=0;i<64;i++)bones[i]=i%count;
        HLP_GL_StudioRigReset();hlp_studio_dense_colors=0;
        assert(HLP_GL_StudioRigBegin(owner,xyz,count,xyz,bones,64,matrices,count,posed));
        assert(hlp_studio_skin_packet(&e,&p,lights,64,64,0));check_draw(&p,refs,0,0);
        /* Every in-flight instance must own distinct lighting/geometry. The
         * pool is fully associative, so a fifth instance takes another idle
         * slot instead of falling back; retire() proves no reader's packet
         * was overwritten. Exhaustion is covered below. */
        for(unsigned i=1;i<5;i++){
            unsigned first=nreaders;
            assert(HLP_GL_StudioRigBegin(owner+i,xyz,count,xyz,bones,64,matrices,count,posed));
            assert(hlp_studio_skin_packet(&e,&p,lights,64,64,i&1));check_draw(&p,refs,first,i&1);
        }
        HLP_GL_StudioRigFallback();assert(hlp_rig.posed);
        float snapshot[64*3];memcpy(snapshot,posed,sizeof snapshot);HLP_GL_StudioRigFallback();assert(!memcmp(snapshot,posed,sizeof snapshot));
        retire();
    }
    /* With every slot holding an in-flight packet, the next one falls back
     * to CPU posing rather than overwriting a reader. */
    for(unsigned i=0;i<64;i++)bones[i]=0;
    HLP_GL_StudioRigReset();
    for(unsigned i=0;i<HLP_SKIN_SLOTS;i++){
        assert(HLP_GL_StudioRigBegin(owner,xyz,1000,xyz,bones,64,matrices,1,posed));
        assert(hlp_studio_skin_packet(&e,&p,lights,64,64,0));
    }
    assert(HLP_GL_StudioRigBegin(owner,xyz,1000,xyz,bones,64,matrices,1,posed));
    assert(!hlp_studio_skin_packet(&e,&p,lights,64,64,0));
    retire();
    for(unsigned i=0;i<64;i++)bones[i]=i%32;
    /* A CPU-posed packet must rebuild a slot previously holding a bone
     * packet. Its queued lifetime also excludes skinning allocations. */
    unsigned slot;int32_t uv[32][2]={{0}};int fresh=0;
    uint32_t *plain=hlp_model_packet(&p,0,64,64,0,uv,&slot,&fresh);assert(plain&&fresh);
    assert(plain[-1]==(0x5d000000u|32*6));
    hlp_model_submit(slot,32,10,fresh);
    /* Reusing the packet's slot rewrites its vertex records only; those are
     * what is cleaned (check_visible on submission). */
    for(unsigned round=0;round<3;round++){
        hlp_model_flush();retire();
        unsigned again;uint32_t *w=hlp_model_packet(&p,0,64,64,0,uv,&again,&fresh);
        assert(w==plain&&again==slot&&!fresh);
        for(unsigned i=0;i<32;i++)for(unsigned k=0;k<4;k++)w[6*i+k]=round*1000+i*4+k;
        hlp_model_submit(slot,32,10,fresh);
    }
    assert(hlp_model_tags[slot].queued);
    assert(HLP_GL_StudioRigBegin(owner+5,xyz,99,xyz,bones,64,matrices,32,posed));
    assert(hlp_studio_skin_packet(&e,&p,lights,64,64,0));
    assert(!hlp_model_tags[slot].queued&&!(hlp_model_tags[slot].cull&HLP_SKIN_PACKET_KIND));
    retire();
    p.uv_serial++;p.triangles=30;
    assert(!hlp_studio_skin_packet(&e,&p,lights,64,64,0));
    p.triangles=10;
    HLP_GL_StudioRigReset();
    for(unsigned i=0;i<HLP_POSE_MATRICES/32;i++)assert(HLP_GL_StudioRigBegin(owner+i,xyz,100,xyz,bones,64,matrices,32,posed));
    assert(!HLP_GL_StudioRigBegin(owner+32,xyz,100,xyz,bones,64,matrices,32,posed));
    retire();assert(HLP_GL_StudioRigBegin(owner+32,xyz,101,xyz,bones,64,matrices,32,posed));
    HLP_GL_StudioRigEnd();assert(!hlp_rig.active);
    /* A held model can share the entity, frame and scratch matrix address
     * with its character while using a different skeleton. */
    retire();HLP_GL_StudioRigReset();
    assert(HLP_GL_StudioRigBegin(owner,xyz,102,xyz,bones,64,matrices,32,posed));
    unsigned old_pose=hlp_rig.pose;
    matrices[3]+=17;
    assert(HLP_GL_StudioRigBegin(owner,posed,102,xyz,bones,64,matrices,32,posed));
    assert(hlp_rig.pose!=old_pose);
    assert((int32_t)hlp_pose_words[hlp_pose_tags[hlp_rig.pose].matrix[0]][4]-(int32_t)hlp_pose_words[hlp_pose_tags[old_pose].matrix[0]][4]==17*256);
    /* Reserving ring space can retire old commands before it publishes
     * this packet. The new epoch must keep the same matrix cohort alive. */
    retire();HLP_GL_StudioRigReset();
    assert(HLP_GL_StudioRigBegin(owner,xyz,200,xyz,bones,64,matrices,32,posed));
    finish_on_submit=1;
    assert(hlp_studio_skin_packet(&e,&p,lights,64,64,0));
    unsigned matrix_count=hlp_pose_matrix_count;
    assert(HLP_GL_StudioRigBegin(owner+1,xyz,200,xyz,bones,64,matrices,32,posed));
    assert(hlp_pose_matrix_count>matrix_count);
    assert(hlp_studio_skin_packet(&e,&p,lights,64,64,0));retire();
    test_near=16;assert(!HLP_GL_StudioRigBegin(owner,xyz,102,xyz,bones,64,matrices,32,posed));test_near=900;
    /* gl_pocket_rigfit: the 1/256-unit vertex grid is under 1/32 pixel from
     * rigfit * 32 * 160 / 256 units on, and nothing nearer than 32 goes. */
    for(unsigned i=0;i<4;i++){
        rigfit.value=(const float[]){1,1.6f,4,8}[i];const float from=(const float[]){32,32,80,160}[i];
        test_near=from-0.5f;assert(!HLP_GL_StudioRigBegin(owner,xyz,102,xyz,bones,64,matrices,32,posed));
        test_near=from+0.5f;assert(HLP_GL_StudioRigBegin(owner,xyz,102,xyz,bones,64,matrices,32,posed));
    }
    rigfit.value=1.6f;test_near=900;
    ofgl_depth_scale=0.3f;assert(!HLP_GL_StudioRigBegin(owner,xyz,102,xyz,bones,64,matrices,32,posed));ofgl_depth_scale=1;
    hlp_light_active=1;assert(!HLP_GL_StudioRigBegin(owner,xyz,102,xyz,bones,64,matrices,32,posed));hlp_light_active=0;
    test_bounds=-1;assert(HLP_GL_StudioRigBegin(owner,xyz,102,xyz,bones,64,matrices,32,posed));
    assert(hlp_studio_skin_packet(&e,&p,lights,64,64,0)&&!nreaders);
    test_bounds=OFGL_BOUNDS_GUARD;test_near=16;check_view_rect();test_near=900;
    /* Light reuse (pocket_studio_stream.inc): each draw's light is one of a
     * few variants that differ in normals 32..63 only; packet q uses normals
     * 0..31 alone. Two entities share the packets' slots, readers retire
     * between most draws so slots are reused with the colour words they hold,
     * and every draw's words are checked against its own light. */
    retire();HLP_GL_StudioRigReset();
    {
        uint8_t normbone[64]={0};uint32_t key[2];float vectors[3]={0,0,1};
        const uint16_t chrome_none[1][2]={{0,0}};
        hlp_studio_reference refs_q[32];hlp_array_packet q=p;q.uv_serial=77;
        hlp_topology_entry e_q={.studio=refs_q};
        for(unsigned i=0;i<32;i++){
            unsigned normal=(i*7)%32;
            refs_q[i]=refs[i];refs_q[i].normal=normal;q.sources[i]=i|(normal<<16);
        }
        unsigned hits=0,kept[2]={0},who=0,variant[2]={0};
        for(unsigned d=0;d<3000;d++){
            if(rand()%8==0)who^=1;
            if(rand()%3==0)variant[who]=rand()%5;
            for(unsigned i=0;i<64;i++)for(unsigned k=0;k<3;k++)
                lights[i*3+k]=i<32?((i%17)+k)/19.0f:(variant[who]*7+i+k)%32/31.0f;
            key[0]=variant[who];key[1]=who;
            int hit;
            float *light=HLP_GL_StudioLightCache(owner+10+who,xyz,matrices,normbone,key,2,vectors,1,NULL,
                chrome_none,0,64,&hit);
            assert(light);
            if(hit){hits++;assert(!memcmp(light,lights,sizeof lights));}
            else{memcpy(light,lights,sizeof lights);HLP_GL_StudioLightSave();}
            hlp_studio_lighting=light;hlp_studio_normal_count=64;hlp_studio_dense_colors=0;
            assert(HLP_GL_StudioRigBegin(owner+10+who,xyz,1000+d,xyz,bones,64,matrices,32,posed));
            for(unsigned k=0;k<2;k++){
                unsigned first=nreaders,cleaned=clean_calls;
                assert(hlp_studio_skin_packet(k?&e_q:&e,k?&q:&p,light,64,64,0));
                check_draw(k?&q:&p,k?refs_q:refs,first,0);
                kept[k]+=clean_calls==cleaned;
            }
            HLP_GL_StudioRigEnd();HLP_GL_StudioLightReturn();
            if(rand()%4)retire();
        }
        assert(hits>1500&&kept[0]>300&&kept[1]>kept[0]+1000);
        hlp_studio_lighting=NULL;
        /* A light is reused only after a save, and only for equal inputs. */
        float bonevec[9]={0,0,1,0,1,0,1,0,0};uint8_t three[64];int hit;
        for(unsigned i=0;i<64;i++)three[i]=i%3;
        float *light=HLP_GL_StudioLightCache(owner+20,xyz,matrices,three,key,2,bonevec,3,NULL,chrome_none,0,64,&hit);
        assert(light&&!hit);HLP_GL_StudioLightReturn();
        light=HLP_GL_StudioLightCache(owner+20,xyz,matrices,three,key,2,bonevec,3,NULL,chrome_none,0,64,&hit);
        assert(light&&!hit);HLP_GL_StudioLightSave();HLP_GL_StudioLightReturn();
        light=HLP_GL_StudioLightCache(owner+20,xyz,matrices,three,key,2,bonevec,3,NULL,chrome_none,0,64,&hit);
        assert(light&&hit==1);HLP_GL_StudioLightReturn();
        bonevec[4]=0.5f;
        light=HLP_GL_StudioLightCache(owner+20,xyz,matrices,three,key,2,bonevec,3,NULL,chrome_none,0,64,&hit);
        assert(light&&!hit);HLP_GL_StudioLightReturn();
        /* A normal lit by a bone beyond the key's is never reused. */
        three[5]=3;
        assert(!HLP_GL_StudioLightCache(owner+21,xyz,matrices,three,key,2,bonevec,3,NULL,chrome_none,0,64,&hit));
    }
    retire();HLP_GL_StudioRigReset();
    HLP_GL_StudioRigReset();hlp_topology_reset();
    puts("GPU skin packets: 1..32 bones, cross-bone triangles, fixed-point transforms, delayed readers, cache exhaustion, fallbacks, the view model's depth clear and colour reuse passed");
}
