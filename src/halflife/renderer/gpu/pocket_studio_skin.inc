/* SPDX-License-Identifier: GPL-3.0-or-later
 * GoldSrc's ordinary vertices have one rigid bone. The geometry worker's
 * projected slots survive 0x50 matrix changes: load each bone's local
 * vertices, then join all slots with the original triangle indices. This
 * reuses the shipped worker/fetch unit, with no FPGA resource increase. */
#include "pocket_studio_stream.inc"
/* Bodies whose bone boxes are known, filled at level load with every part of
 * every character and its reduced versions. Without a place a body is posed by
 * the CPU for the whole level, so there must be room for what comes later. */
#define HLP_RIG_CACHE 512u
extern unsigned hlp_view_light_period; /* gl_pocket_viewlod (pocket_studio_lod.inc) */
/* Per-normal chrome UVs of the chrome mesh being drawn (NULL otherwise). */
static const float *hlp_studio_chrome;
static float hlp_studio_chrome_s,hlp_studio_chrome_t;
/* Per frame: a character takes a slot for its body and one for what it holds,
 * and a matrix per bone used (soldiers 30, zombies 49, alien grunts 52). */
#define HLP_POSE_SLOTS 64u
#define HLP_POSE_MATRICES 1024u
#define HLP_SKIN_SLOTS HLP_MODEL_SLOTS
#define HLP_SKIN_PACKET_KIND 8u
typedef struct {float center[3],extent[3];unsigned bone;} hlp_rig_bound;
static struct {
    const float *positions;const uint8_t *bones;
    uint16_t count,numbones,used,next;
    hlp_rig_bound *bounds;
} hlp_rig_cache[HLP_RIG_CACHE];
static uint16_t hlp_rig_hash[256]; /* 1 + first of a chain */
static unsigned hlp_rig_count,hlp_rig_refused;
/* Store only bones used by submitted geometry, not 128 bones for each of
 * each entity. A cohort remains immutable until all its GPU reads retire. */
static uint32_t hlp_pose_words[HLP_POSE_MATRICES][32] __attribute__((aligned(64)));
static unsigned hlp_pose_matrix_count,hlp_pose_epoch;
static struct {
    const void *owner,*skeleton;const float *bones;
    unsigned frame,view,epoch,used,ready[4];
    uint16_t matrix[128];
} hlp_pose_tags[HLP_POSE_SLOTS];
static unsigned hlp_pose_cursor,hlp_pose_hint=HLP_POSE_SLOTS;
/* Each tag's owner when used (NULL otherwise), apart from the 300-byte tags:
 * the search reads four cache lines instead of one per tag. */
static const void *hlp_pose_owner[HLP_POSE_SLOTS];
static struct {
    const float *positions,*matrices;const uint8_t *bones;
    float *output;unsigned count,pose;
    int active,posed,culled;
    /* The view model reaches behind the near plane and far off the screen.
     * Then each packet is decided on its own bones (hlp_rig_packet_class):
     * outside: view planes the whole bone is outside of; front: it lies in
     * front of the near plane; rect, z: its screen rectangle and distance then. */
    int partial;
    /* refine (gl_pocket_viewlod, the view model): a bone that is not in front
     * as a whole still gets its GPU matrix (posable), and a packet that the
     * bone test sends to the CPU is tested on the box of its own vertices. */
    int refine;
    struct {uint8_t outside,front,posable;float rect[4],z[2];} bone[128];
    float bounds[2];
} hlp_rig;
/* The distinct bones of a packet in first-use order, per UV serial (unique to
 * one packet's life) and vertex-bone table. Visiting a bone again cannot
 * change the AND/min/max below, so the list gives the per-vertex result. */
#define HLP_CLASS_CACHE 256u
#define HLP_CLASS_BONES 12u
static struct {unsigned serial;const uint8_t *map;uint8_t count,list[HLP_CLASS_BONES];} hlp_class_cache[HLP_CLASS_CACHE];
static unsigned hlp_skin_vertices,hlp_skin_fallback_vertices,hlp_skin_copies;
/* GPU skinning fell back because every packet/pose slot was still in use. */
static unsigned hlp_skin_pool_full;
#ifndef HLP_DETAIL
#define HLP_DETAIL 0
#endif
static unsigned hlp_skin_attempts,hlp_skin_reject[5];
/* Why a model did not fit the GPU rig as a whole (reason 1), counted always
 * (HLP_SKIN_FIT at shutdown): no world matrix, a bone matrix too large or
 * not finite, box out of the guard band (behind the eye or off screen), too
 * near (under 32) or far (over 4096), too near for the vertex grid. */
static unsigned hlp_skin_fit[6];
static cvar_t *hlp_rigpartial_cv; /* gl_pocket_rigpartial: world models split by bones */
/* gl_pocket_rigfit: how near to the eye a world model may come before the CPU
 * places it. The camera's 1/256-unit grid moves a vertex by up to 2.25 / z pixels
 * at 320x240 (the worst of 300 million). 1.6 allows z = 32, where that is 0.07 pixel,
 * about one step of the rasterizer's own grid of 1/16 pixel; 4 stands for z = 80,
 * 8 for z = 160, the old limit. */
static cvar_t *hlp_rigfit_cv;
#define HLP_SKIN_REJECT(reason) do { hlp_skin_reject[reason]++; return 0; } while(0)

void HLP_GL_StudioRigReset(void)
{
    for(unsigned i=0;i<hlp_rig_count;i++)free(hlp_rig_cache[i].bounds);
    memset(hlp_rig_cache,0,sizeof hlp_rig_cache);memset(hlp_rig_hash,0,sizeof hlp_rig_hash);hlp_rig_count=0;
    memset(hlp_pose_tags,0,sizeof hlp_pose_tags);memset(hlp_pose_owner,0,sizeof hlp_pose_owner);
    hlp_pose_matrix_count=hlp_pose_epoch=0;hlp_pose_hint=HLP_POSE_SLOTS;
    for(unsigned i=0;i<hlp_slot_listed;i++)
        if(hlp_model_tags[i].serial&&(hlp_model_tags[i].cull&HLP_SKIN_PACKET_KIND))hlp_slot_return(i);
    memset(&hlp_rig,0,sizeof hlp_rig);
    memset(hlp_class_cache,0,sizeof hlp_class_cache);
    hlp_light_reset();
}
static int hlp_rig_geometry(const float *positions,const uint8_t *bones,unsigned count,unsigned numbones)
{
    uint16_t *chain=hlp_rig_hash+((((uint32_t)(uintptr_t)positions>>2)*2654435761u)>>24);
    for(unsigned i=*chain;i;i=hlp_rig_cache[i-1].next){
        const typeof(hlp_rig_cache[0]) *c=hlp_rig_cache+i-1;
        if(c->positions==positions&&c->bones==bones&&c->count==count&&c->numbones==numbones)return i-1;
    }
    if(hlp_rig_count==HLP_RIG_CACHE){hlp_rig_refused++;return -1;}
    if(!count||count>16384||!numbones||numbones>128)return -1;
    float lo[128][3],hi[128][3];unsigned char used[128]={0};unsigned n=0;
    for(unsigned i=0;i<count;i++){
        unsigned b=bones[i];if(b>=numbones)return -1;
        for(unsigned k=0;k<3;k++){
            float p=positions[3*i+k];if(!ofgl_finite(p)||fabsf(p)>32760)return -1;
            if(!used[b])lo[b][k]=hi[b][k]=p;
            else {if(p<lo[b][k])lo[b][k]=p;if(p>hi[b][k])hi[b][k]=p;}
        }
        if(!used[b]){used[b]=1;n++;}
    }
    hlp_rig_bound *bounds=malloc(n*sizeof(*bounds));if(!bounds)return -1;
    for(unsigned b=0,j=0;b<numbones;b++)if(used[b]){
        bounds[j].bone=b;
        for(unsigned k=0;k<3;k++){
            bounds[j].center[k]=(lo[b][k]+hi[b][k])*0.5f;
            bounds[j].extent[k]=(hi[b][k]-lo[b][k])*0.5f+0.02f;
        }
        j++;
    }
    unsigned i=hlp_rig_count++;
    hlp_rig_cache[i].positions=positions;hlp_rig_cache[i].bones=bones;
    hlp_rig_cache[i].count=count;hlp_rig_cache[i].numbones=numbones;
    hlp_rig_cache[i].used=n;hlp_rig_cache[i].bounds=bounds;
    hlp_rig_cache[i].next=*chain;*chain=i+1;
    return i;
}
void HLP_GL_StudioRigPreload(const float *positions,const uint8_t *bones,unsigned count,unsigned numbones)
{(void)hlp_rig_geometry(positions,bones,count,numbones);}
void HLP_GL_StudioRigEnd(void){hlp_rig.active=0;hlp_view_rect_known=0;hlp_light.cur=NULL;}
void HLP_GL_StudioRigFallback(void)
{
    if(!hlp_rig.active||hlp_rig.posed)return;
    for(unsigned i=0;i<hlp_rig.count;i++){
        const float *v=hlp_rig.positions+3*i,*m=hlp_rig.matrices+hlp_rig.bones[i]*12;
        for(unsigned k=0;k<3;k++)hlp_rig.output[3*i+k]=v[0]*m[k*4]+v[1]*m[k*4+1]+v[2]*m[k*4+2]+m[k*4+3];
    }
    hlp_skin_fallback_vertices+=hlp_rig.count;hlp_rig.posed=1;
}
/* The vertices of one packet, for a rig whose other packets stay on the GPU. */
static void hlp_rig_pose_packet(const hlp_array_packet *p)
{
    if(!hlp_rig.active||!hlp_rig.partial){HLP_GL_StudioRigFallback();return;}
    if(hlp_rig.posed)return;
    for(unsigned i=0;i<p->count;i++){
        unsigned at=p->sources[i]&65535u;
        const float *v=hlp_rig.positions+3*at,*m=hlp_rig.matrices+hlp_rig.bones[at]*12;
        for(unsigned k=0;k<3;k++)hlp_rig.output[3*at+k]=v[0]*m[k*4]+v[1]*m[k*4+1]+v[2]*m[k*4+2]+m[k*4+3];
    }
    hlp_skin_fallback_vertices+=p->count;
}
/* 1: the GPU can draw the packet, -1: nothing of it is on screen, 0: it needs
 * the CPU (near clipping, or larger than the rasterizer takes). The first edge
 * walker holds 512 pixels of edge height and vertices are Q12.4, so what
 * counts is the packet's own size and place, not a guard band. (Cores with the
 * wide vertex command would take 2,000 pixels; hardly a packet needs that.) */
static int hlp_rig_packet_class(const hlp_array_packet *p,float z[2])
{
    unsigned outside=31,front=1,last=256;
    float r[4]={1e30f,1e30f,-1e30f,-1e30f};
    z[0]=1e30f;z[1]=0;
    typeof(hlp_class_cache[0]) *c=hlp_class_cache+p->uv_serial%HLP_CLASS_CACHE;
    if(c->serial!=p->uv_serial||c->map!=hlp_rig.bones){
        unsigned n=0;
        for(unsigned i=0;i<p->count&&n<=HLP_CLASS_BONES;i++){
            unsigned b=hlp_rig.bones[p->sources[i]&65535u],k=0;
            while(k<n&&c->list[k]!=b)k++;
            if(k==n){if(n<HLP_CLASS_BONES)c->list[n]=b;n++;}
        }
        c->serial=p->uv_serial;c->map=hlp_rig.bones;c->count=n;
    }
    const unsigned listed=c->count<=HLP_CLASS_BONES?c->count:0,count=listed?listed:p->count;
    for(unsigned i=0;i<count;i++){
        unsigned b=listed?c->list[i]:hlp_rig.bones[p->sources[i]&65535u];
        if(b==last)continue;
        last=b;outside&=hlp_rig.bone[b].outside;front&=hlp_rig.bone[b].front;
        const float *q=hlp_rig.bone[b].rect;
        if(q[0]<r[0])r[0]=q[0];if(q[1]<r[1])r[1]=q[1];
        if(q[2]>r[2])r[2]=q[2];if(q[3]>r[3])r[3]=q[3];
        if(hlp_rig.bone[b].z[0]<z[0])z[0]=hlp_rig.bone[b].z[0];
        if(hlp_rig.bone[b].z[1]>z[1])z[1]=hlp_rig.bone[b].z[1];
    }
    if(outside)return -1;
    return front&&r[0]>-1000&&r[1]>-1000&&r[2]<1300&&r[3]<1300&&r[3]-r[1]<500;
}
/* gl_pocket_viewlod: the same test on the box of each bone's vertices in
 * this packet rather than the box of all the bone's vertices. The weapon's
 * arms reach behind the eye, but most of their packets lie in front. */
static int hlp_rig_packet_refine(const hlp_array_packet *p,float z[2])
{
    float lo[HLP_CLASS_BONES][3],hi[HLP_CLASS_BONES][3];uint8_t list[HLP_CLASS_BONES];unsigned n=0;
    for(unsigned i=0;i<p->count;i++){
        const unsigned at=p->sources[i]&65535u,b=hlp_rig.bones[at];
        const float *v=hlp_rig.positions+3*at;unsigned k=0;
        while(k<n&&list[k]!=b)k++;
        if(k==n){
            if(n==HLP_CLASS_BONES||!hlp_rig.bone[b].posable)return 0;
            list[n++]=b;for(unsigned c=0;c<3;c++)lo[k][c]=hi[k][c]=v[c];
        }else for(unsigned c=0;c<3;c++){if(v[c]<lo[k][c])lo[k][c]=v[c];if(v[c]>hi[k][c])hi[k][c]=v[c];}
    }
    float r[4]={1e30f,1e30f,-1e30f,-1e30f};z[0]=1e30f;z[1]=0;
    const float *mv=OFGL_MV;
    for(unsigned j=0;j<n;j++){
        const float *m=hlp_rig.matrices+list[j]*12;float c[3],e[3],at[3],ext[3];
        for(unsigned k=0;k<3;k++){
            const float *row=m+k*4,mid[3]={(lo[j][0]+hi[j][0])*0.5f,(lo[j][1]+hi[j][1])*0.5f,(lo[j][2]+hi[j][2])*0.5f};
            c[k]=row[0]*mid[0]+row[1]*mid[1]+row[2]*mid[2]+row[3];
            e[k]=fabsf(row[0])*((hi[j][0]-lo[j][0])*0.5f+0.02f)+fabsf(row[1])*((hi[j][1]-lo[j][1])*0.5f+0.02f)+
                fabsf(row[2])*((hi[j][2]-lo[j][2])*0.5f+0.02f)+0.02f;
        }
        for(unsigned k=0;k<3;k++){
            at[k]=mv[k]*c[0]+mv[4+k]*c[1]+mv[8+k]*c[2]+mv[12+k];
            ext[k]=fabsf(mv[k])*e[0]+fabsf(mv[4+k])*e[1]+fabsf(mv[8+k])*e[2];
        }
        const float z0=-at[2]-ext[2],z1=-at[2]+ext[2];
        if(!(z0>=ofgl_pc_near&&z1<=4096))return 0;
        const float i0=1.0f/z0,i1=1.0f/z1,x0=(at[0]-ext[0])*ofgl_pc_xs,x1=(at[0]+ext[0])*ofgl_pc_xs;
        const float y0=-(at[1]+ext[1])*ofgl_pc_ys,y1=-(at[1]-ext[1])*ofgl_pc_ys;
        r[0]=fminf(r[0],ofgl_pc_xc+fminf(x0*i0,x0*i1));r[2]=fmaxf(r[2],ofgl_pc_xc+fmaxf(x1*i0,x1*i1));
        r[1]=fminf(r[1],ofgl_pc_yc+fminf(y0*i0,y0*i1));r[3]=fmaxf(r[3],ofgl_pc_yc+fmaxf(y1*i0,y1*i1));
        if(z0<z[0])z[0]=z0;if(z1>z[1])z[1]=z1;
    }
    return n&&r[0]>-1000&&r[1]>-1000&&r[2]<1300&&r[3]<1300&&r[3]-r[1]<500;
}

/* Clears depth behind the view model's submodel. Its triangles lie in the
 * convex hull of its bones' boxes; in front of the near plane the corners of
 * that hull are box corners there and points on the plane within the boxes'
 * common extent, so a rectangle around both holds every pixel. */
static void hlp_rig_clear_depth(int cache,const float (*box)[2][3])
{
    float r[4]={1e30f,1e30f,-1e30f,-1e30f},lo[2]={1e30f,1e30f},hi[2]={-1e30f,-1e30f};
    const float *mv=OFGL_MV,near=ofgl_pc_near;int behind=0,front=0;
    for(unsigned j=0;j<=hlp_rig_cache[cache].used;j++){
        float x0,x1,y0,y1,i0,i1;
        if(j<hlp_rig_cache[cache].used){
            float at[3],ext[3];const float *c=box[j][0],*e=box[j][1];
            for(unsigned k=0;k<3;k++){
                at[k]=mv[k]*c[0]+mv[4+k]*c[1]+mv[8+k]*c[2]+mv[12+k];
                ext[k]=fabsf(mv[k])*e[0]+fabsf(mv[4+k])*e[1]+fabsf(mv[8+k])*e[2];
            }
            for(unsigned k=0;k<2;k++){
                if(at[k]-ext[k]<lo[k])lo[k]=at[k]-ext[k];
                if(at[k]+ext[k]>hi[k])hi[k]=at[k]+ext[k];
            }
            float z0=-at[2]-ext[2],z1=-at[2]+ext[2];
            if(z0<near){behind=1;z0=near;}
            if(z1<near)continue;
            front=1;i0=1.0f/z0;i1=1.0f/z1;
            x0=at[0]-ext[0];x1=at[0]+ext[0];y0=at[1]-ext[1];y1=at[1]+ext[1];
        }else{
            if(!behind||!front)break;
            i0=i1=1.0f/near;x0=lo[0];x1=hi[0];y0=lo[1];y1=hi[1];
        }
        x0*=ofgl_pc_xs;x1*=ofgl_pc_xs;float t=-y1*ofgl_pc_ys,b=-y0*ofgl_pc_ys;
        if(x0>x1){float w=x0;x0=x1;x1=w;}
        if(t>b){float w=t;t=b;b=w;}
        r[0]=fminf(r[0],ofgl_pc_xc+fminf(x0*i0,x0*i1));r[2]=fmaxf(r[2],ofgl_pc_xc+fmaxf(x1*i0,x1*i1));
        r[1]=fminf(r[1],ofgl_pc_yc+fminf(t*i0,t*i1));r[3]=fmaxf(r[3],ofgl_pc_yc+fmaxf(b*i0,b*i1));
    }
    if(front)hlp_view_clear(r);
    hlp_view_rect_known=1;
}
int HLP_GL_StudioRigBegin(const void *owner,const void *skeleton,unsigned frame,const float *positions,
    const uint8_t *bones,unsigned count,const float *matrices,unsigned numbones,float *output)
{
    hlp_rig.active=hlp_rig.partial=hlp_view_rect_known=0;
    hlp_rig.refine=ofgl_view_scale!=1.0f&&hlp_view_light_period;
    hlp_skin_attempts++;
    if(!hlp_skin_cv||!hlp_skin_cv->value||!hlp_gpu_cv->value||!ofgl_geometry_cv->value||
        !hlp_indexed_cv->value||!ofgl_supports(HLP_GPU_CAP_INDEXED_FETCH)||
        ofgl_depth_scale!=1||hlp_light_active||count<32)HLP_SKIN_REJECT(0);
    ofgl_prepare_projection();ofgl_world_prepare();
    if(!ofgl_world_raw_matrix){hlp_skin_fit[0]++;HLP_SKIN_REJECT(1);}
    int cache=hlp_rig_geometry(positions,bones,count,numbones);if(cache<0)HLP_SKIN_REJECT(2);
    float lo[3]={1e30f,1e30f,1e30f},hi[3]={-1e30f,-1e30f,-1e30f};
    float box[128][2][3]; /* per used bone: center, extent */
    for(unsigned j=0;j<hlp_rig_cache[cache].used;j++){
        const hlp_rig_bound *b=hlp_rig_cache[cache].bounds+j;const float *m=matrices+b->bone*12;
        /* All three rows first, then their checks: same values and outcome. */
        float c[3],e[3];int ok=1;
        for(unsigned k=0;k<3;k++){
            const float *r=m+k*4;
            c[k]=r[0]*b->center[0]+r[1]*b->center[1]+r[2]*b->center[2]+r[3];
            e[k]=fabsf(r[0])*b->extent[0]+fabsf(r[1])*b->extent[1]+fabsf(r[2])*b->extent[2]+0.02f;
            ok&=(ofgl_finite(c[k])!=0)&(ofgl_finite(e[k])!=0)&!(fabsf(r[0])+fabsf(r[1])+fabsf(r[2])>4.0f);
        }
        if(!ok){hlp_skin_fit[1]++;HLP_SKIN_REJECT(1);}
        for(unsigned k=0;k<3;k++){
            if(c[k]-e[k]<lo[k])lo[k]=c[k]-e[k];if(c[k]+e[k]>hi[k])hi[k]=c[k]+e[k];
            box[j][0][k]=c[k];box[j][1][k]=e[k];
        }
    }
    float center[3],extent[3],range[2]={0,0};
    for(unsigned k=0;k<3;k++){center[k]=(lo[k]+hi[k])*0.5f;extent[k]=(hi[k]-lo[k])*0.5f;}
    int bounds=ofgl_box_bounds(center,extent,range,range+1);
    if(bounds>=0&&(!(bounds&OFGL_BOUNDS_GUARD)||range[0]<32||range[1]>4096||
        hlp_rigfit_cv->value*fmaxf(fabsf(ofgl_pc_xs),fabsf(ofgl_pc_ys))/(256.0f*range[0])>1.0f/32)){
        /* gl_pocket_rigpartial (default 0): a world model that does not fit
         * as a whole (it reaches behind the eye, out of the guard band, or
         * too close for the 1/256-unit vertex grid) is split by bones as the
         * view model is: the bones that pass the whole-model tests on their
         * own are skinned by the GPU, packets touching any other bone are
         * posed on the CPU. 0 poses the whole model on the CPU. Off: in qsim
         * the split costs more CPU than posing the whole model (xen +3%,
         * grunts +1.6%, reception +13%), with only edge-pixel differences. */
        if(ofgl_view_scale==1.0f){
            hlp_skin_fit[!(bounds&OFGL_BOUNDS_GUARD)?2:range[0]<32||range[1]>4096?3:4]++;
            if(!(hlp_rigpartial_cv&&hlp_rigpartial_cv->value))HLP_SKIN_REJECT(1);
        }
        /* The view model. Its enlarged camera space keeps a bone in front of
         * the near plane accurate: the vertex grid is 1/256 unit at 4 units
         * from the eye or farther, less than 1/8 pixel. A world bone needs the
         * whole-model precision rule: the grid is under 1/32 pixel from
         * z = gl_pocket_rigfit * 32 * max(xs, ys) / 256 on. */
        const float zmin=ofgl_view_scale==1.0f?fmaxf(32.0f,hlp_rigfit_cv->value*0.125f*fmaxf(fabsf(ofgl_pc_xs),fabsf(ofgl_pc_ys))):0.0f;
        range[0]=1e30f;range[1]=0;unsigned gpu=0;
        const float *mv=OFGL_MV;
        for(unsigned j=0;j<hlp_rig_cache[cache].used;j++){
            const float *c=box[j][0],*e=box[j][1];float at[3],ext[3];
            typeof(hlp_rig.bone[0]) *bone=hlp_rig.bone+hlp_rig_cache[cache].bounds[j].bone;
            for(unsigned k=0;k<3;k++){
                at[k]=mv[k]*c[0]+mv[4+k]*c[1]+mv[8+k]*c[2]+mv[12+k];
                ext[k]=fabsf(mv[k])*e[0]+fabsf(mv[4+k])*e[1]+fabsf(mv[8+k])*e[2];
            }
            float z0=-at[2]-ext[2],z1=-at[2]+ext[2];
            bone->outside=z1<ofgl_pc_near;
            for(unsigned k=1;k<5;k++){
                /* Same planes as ofgl_world_planes, whose sides hold one
                 * pixel of slack around the viewport. */
                const ofgl_plane_t *w=ofgl_world_planes+k;
                if(w->a*c[0]+w->b*c[1]+w->c*c[2]+w->e+ofgl_world_abs[k][0]*e[0]+
                   ofgl_world_abs[k][1]*e[1]+ofgl_world_abs[k][2]*e[2]<0)bone->outside|=1u<<k;
            }
            bone->front=z0>=ofgl_pc_near&&z0>=zmin&&z1<=4096;bone->z[0]=z0;bone->z[1]=z1;
            bone->posable=bone->front||(hlp_rig.refine&&!(bone->outside&1u));
            if(!bone->front){for(unsigned k=0;k<4;k++)bone->rect[k]=0;gpu+=bone->posable;continue;}
            float i0=1.0f/z0,i1=1.0f/z1,x0=(at[0]-ext[0])*ofgl_pc_xs,x1=(at[0]+ext[0])*ofgl_pc_xs;
            float y0=-(at[1]+ext[1])*ofgl_pc_ys,y1=-(at[1]-ext[1])*ofgl_pc_ys;
            bone->rect[0]=ofgl_pc_xc+fminf(x0*i0,x0*i1);bone->rect[2]=ofgl_pc_xc+fmaxf(x1*i0,x1*i1);
            bone->rect[1]=ofgl_pc_yc+fminf(y0*i0,y0*i1);bone->rect[3]=ofgl_pc_yc+fmaxf(y1*i0,y1*i1);
            gpu++;if(z0<range[0])range[0]=z0;if(z1>range[1])range[1]=z1;
        }
        if(!gpu)HLP_SKIN_REJECT(1);
        hlp_rig.partial=1;bounds=0;
    }
    unsigned epoch=HLP_GPU_ReadEpoch(),pose=HLP_POSE_SLOTS;
    if(hlp_pose_epoch!=epoch){
        /* Every tag unused. A tag is used while it has an owner (an entity,
         * never NULL), so clearing the owners frees all of them; nothing reads
         * a free tag, and taking one sets or clears all it holds. */
        memset(hlp_pose_owner,0,sizeof hlp_pose_owner);
        hlp_pose_matrix_count=0;hlp_pose_epoch=epoch;hlp_pose_hint=HLP_POSE_SLOTS;
    }
    if(hlp_pose_hint<HLP_POSE_SLOTS){
        typeof(hlp_pose_tags[0]) *tag=hlp_pose_tags+hlp_pose_hint;
        if(hlp_pose_owner[hlp_pose_hint]==owner&&tag->owner==owner&&tag->skeleton==skeleton&&tag->frame==frame&&tag->view==ofgl_world_epoch&&tag->bones==matrices)pose=hlp_pose_hint;
    }
    for(unsigned i=0;pose==HLP_POSE_SLOTS&&i<HLP_POSE_SLOTS;i++){
        if(hlp_pose_owner[i]!=owner)continue;
        typeof(hlp_pose_tags[0]) *tag=hlp_pose_tags+i;
        if(tag->owner==owner&&tag->skeleton==skeleton&&tag->frame==frame&&tag->view==ofgl_world_epoch&&tag->bones==matrices){pose=i;break;}
    }
    if(pose==HLP_POSE_SLOTS){
        for(unsigned i=0;i<HLP_POSE_SLOTS;i++){
            unsigned p=(hlp_pose_cursor+i)%HLP_POSE_SLOTS;
            if(!hlp_pose_owner[p]||hlp_pose_tags[p].epoch!=epoch){pose=p;hlp_pose_cursor=p+1;break;}
        }
        if(pose==HLP_POSE_SLOTS){hlp_skin_pool_full++;HLP_SKIN_REJECT(3);}
        /* A matrix entry is read only for a bone marked ready. */
        memset(hlp_pose_tags[pose].ready,0,sizeof hlp_pose_tags[pose].ready);
        hlp_pose_tags[pose].owner=owner;hlp_pose_tags[pose].skeleton=skeleton;hlp_pose_tags[pose].frame=frame;
        hlp_pose_tags[pose].view=ofgl_world_epoch;hlp_pose_tags[pose].bones=matrices;
        hlp_pose_tags[pose].used=1;hlp_pose_tags[pose].epoch=epoch;hlp_pose_owner[pose]=owner;
    }
    unsigned needed=0;
    for(unsigned j=0;j<hlp_rig_cache[cache].used;j++){
        unsigned b=hlp_rig_cache[cache].bounds[j].bone;
        if(hlp_rig.partial&&!hlp_rig.bone[b].posable)continue;
        if(!(hlp_pose_tags[pose].ready[b/32]&(1u<<(b%32))))needed++;
    }
    if(needed>HLP_POSE_MATRICES-hlp_pose_matrix_count){hlp_skin_pool_full++;HLP_SKIN_REJECT(3);}
    hlp_pose_hint=pose;
    /* The same values as converting the world matrix for every element. All
     * twelve are computed before any is checked, so their chains overlap; the
     * words of a cohort are contiguous and are cleaned together, before any
     * return, exactly the lines the per-bone cleans covered. */
    float world[3][4];
    for(unsigned r=0;r<3;r++)for(unsigned c=0;c<4;c++)world[r][c]=(float)ofgl_world_object.matrix[r][c];
    const unsigned first_slot=hlp_pose_matrix_count;
    for(unsigned j=0;j<hlp_rig_cache[cache].used;j++){
        unsigned b=hlp_rig_cache[cache].bounds[j].bone;
        if(hlp_pose_tags[pose].ready[b/32]&(1u<<(b%32)))continue;
        if(hlp_rig.partial&&!hlp_rig.bone[b].posable)continue;
        unsigned slot=hlp_pose_matrix_count++;
        const float *m=matrices+b*12;uint32_t *w=hlp_pose_words[slot];
        float value[12];int ok=1;
        for(unsigned r=0;r<3;r++)for(unsigned c=0;c<4;c++){
            float v=world[r][0]*m[c]+world[r][1]*m[4+c]+world[r][2]*m[8+c];
            if(c==3)v=v*(1.0f/16384.0f)+world[r][3];
            value[r*4+c]=v;
        }
        /* An ordered comparison also rejects NaNs and infinities. Keep
         * the largest float below +2^31 as the limit for both signs. */
        for(unsigned i=0;i<12;i++)ok&=fabsf(value[i])<=2147483520.0f;
        if(!ok){
            if(slot>first_slot)OFQ2_CacheClean(hlp_pose_words[first_slot],(slot-first_slot)*128);
            HLP_SKIN_REJECT(4);
        }
        for(unsigned i=0;i<12;i++)w[1+i]=(int32_t)lrintf(value[i]);
        w[0]=0x5000001au;for(unsigned i=13;i<21;i++)w[i]=0;
        w[21]=ofgl_world_object.xcenter;w[22]=ofgl_world_object.ycenter;
        w[23]=ofgl_world_object.xscale;w[24]=ofgl_world_object.yscale;w[25]=ofgl_world_object.near_clip;w[26]=3;
        hlp_pose_tags[pose].matrix[b]=slot;
        hlp_pose_tags[pose].ready[b/32]|=1u<<(b%32);
    }
    if(hlp_pose_matrix_count>first_slot)
        OFQ2_CacheClean(hlp_pose_words[first_slot],(hlp_pose_matrix_count-first_slot)*128);
    hlp_rig.positions=positions;hlp_rig.matrices=matrices;hlp_rig.bones=bones;hlp_rig.count=count;
    hlp_rig.output=output;hlp_rig.pose=pose;hlp_rig.posed=0;hlp_rig.active=1;
    if(ofgl_view_scale!=1.0f)hlp_rig_clear_depth(cache,(const float (*)[2][3])box);
    hlp_rig.bounds[0]=range[0];hlp_rig.bounds[1]=range[1];hlp_rig.culled=bounds<0;
    return 1;
}

static int hlp_studio_skin_packet(const hlp_topology_entry *e,const hlp_array_packet *p,
    const float *lighting,float tw,float th,int replace)
{
    if(!hlp_rig.active||!p->uv_serial||hlp_light_active||ofgl_depth_scale!=1)return 0;
    const ofgl_cvert_t opaque={.rgb=65535,.a=255};
    if(hlp_cpu_required(&opaque,&opaque,&opaque)||!hlp_gpu_offset_supported())return 0;
    if(hlp_alpha_discard(&opaque,&opaque,&opaque)||hlp_rig.culled)return 1;
    float near_far[2]={hlp_rig.bounds[0],hlp_rig.bounds[1]};
    if(hlp_rig.partial){
        int kind=hlp_rig_packet_class(p,near_far);
        if(!kind&&hlp_rig.refine)kind=hlp_rig_packet_refine(p,near_far);
        if(kind<=0)return kind<0;
    }
    ofgl_tex_t *image=hlp_bound_image();
    unsigned wrap=image?((image->wrap_s==GL_CLAMP||image->wrap_s==GL_CLAMP_TO_EDGE)|
        ((image->wrap_t==GL_CLAMP||image->wrap_t==GL_CLAMP_TO_EDGE)<<1)):0;
    unsigned cull=ofgl_cull_on?((ofgl_cull_face==GL_FRONT)==(ofgl_front_face==GL_CCW)?1:2):0;
    /* Chrome packets share the bone-grouped words but rewrite their UVs from
     * this view's chrome coordinates (a separate tag kind) unless the slot
     * holds the UVs of the same coordinates and scales already. */
    const unsigned kind=HLP_SKIN_PACKET_KIND|(hlp_studio_chrome?16u:0u);
    hlp_light_stream *ls=hlp_light.cur&&!replace&&lighting==hlp_studio_lighting&&
        hlp_studio_normal_count==hlp_light.cur->count?hlp_light.cur:NULL;
    int ready;unsigned src,best=hlp_slot_take(p->uv_serial,wrap,tw,th,cull|kind,&ready,&src);
    if(best==HLP_SKIN_SLOTS){hlp_skin_pool_full++;return 0;}
    hlp_skin_tag *tag=hlp_skin_tag_at(best);
    /* The words this draw starts from: the slot's own or those copied below. */
    const hlp_skin_tag *known=ready?tag:src!=HLP_SKIN_SLOTS?hlp_skin_tag_at(src):NULL;
    int32_t chrome_uv[32][2];float chrome_max_st=1;int chrome_kept=0;
    uint32_t chrome_s_bits=0,chrome_t_bits=0;
    if(hlp_studio_chrome){
        memcpy(&chrome_s_bits,&hlp_studio_chrome_s,4);memcpy(&chrome_t_bits,&hlp_studio_chrome_t,4);
        if(ls){
            hlp_light_chrome(ls,hlp_studio_chrome);
            chrome_kept=known&&known->chrome_id==ls->id&&known->chrome_s==chrome_s_bits&&known->chrome_t==chrome_t_bits&&
                (known->chrome_version==ls->chrome_version||hlp_light_unchanged(ls->chrome_changed,p,known->chrome_version));
        }
        if(chrome_kept)chrome_max_st=known->chrome_max_st;
        else{
            float as[32],at[32],min_s=1e30f,min_t=1e30f;
            for(unsigned i=0;i<p->count;i++){
                const float *c=hlp_studio_chrome+2*(p->sources[i]>>16);
                as[i]=(c[0]*hlp_studio_chrome_s)*tw;at[i]=(c[1]*hlp_studio_chrome_t)*th;
                if(as[i]<min_s)min_s=as[i];if(at[i]<min_t)min_t=at[i];
            }
            float bs=(wrap&1)?0:ofgl_uv_floor(min_s/tw)*tw,bt=(wrap&2)?0:ofgl_uv_floor(min_t/th)*th;
            for(unsigned i=0;i<p->count;i++){
                float s=as[i]-bs,t=at[i]-bt;
                if(!(fabsf(s)<=32767)||!(fabsf(t)<=32767)){if(!ready)hlp_slot_return(best);return 0;}
                if(fabsf(s)>chrome_max_st)chrome_max_st=fabsf(s);if(fabsf(t)>chrome_max_st)chrome_max_st=fabsf(t);
                chrome_uv[i][0]=(int32_t)lrintf(s*65536);chrome_uv[i][1]=(int32_t)lrintf(t*65536);
            }
        }
    }
    typeof(hlp_model_tags[0]) *owner=hlp_model_tags+best;
    uint32_t *words=hlp_model_slot_words(best);
    const int dirty=!ready;
    /* Another instance of this packet (same model, drawn earlier while that
     * slot is still queued) holds words built from the same tag key, which
     * is exactly what lets a matching slot be reused without a rebuild.
     * Copy them, with what they hold, instead of rebuilding. */
    if(!ready&&src!=HLP_SKIN_SLOTS){
        *tag=*hlp_skin_tag_at(src);
        memcpy(words,hlp_model_slot_words(src),tag->words*sizeof(*words));
        owner->serial=p->uv_serial;owner->wrap=wrap;owner->tw=tw;owner->th=th;owner->cull=cull|kind;
        hlp_skin_copies++;ready=1;
    }
    if(!ready){
        float bs=(wrap&1)?0:ofgl_uv_floor(p->uv_min[0])*tw,bt=(wrap&2)?0:ofgl_uv_floor(p->uv_min[1])*th;
        float span[4]={p->uv_min[0]*tw-bs,p->uv_max[0]*tw-bs,p->uv_min[1]*th-bt,p->uv_max[1]*th-bt},max_st=1;
        for(unsigned i=0;!hlp_studio_chrome&&i<4;i++){
            if(!ofgl_finite(span[i])||fabsf(span[i])>32767){hlp_slot_return(best);return 0;}
            if(fabsf(span[i])>max_st)max_st=fabsf(span[i]);
        }
        /* Rigid and CPU-posed packets share one retirement-aware pool.
         * Pathological packets with many bones/triangles keep CPU posing. */
        uint32_t seen[4]={0};unsigned group_count=0;
        for(unsigned i=0;i<p->count;i++){
            unsigned b=hlp_rig.bones[p->sources[i]&65535u];
            if(!(seen[b/32]&(1u<<(b%32)))){seen[b/32]|=1u<<(b%32);group_count++;}
        }
        if(group_count+p->count*6+p->triangles*2>256){hlp_slot_return(best);return 0;}
        uint32_t remaining=p->count==32?UINT32_MAX:(1u<<p->count)-1;unsigned n=0,groups=0;
        while(remaining){
            unsigned slot=__builtin_ctz(remaining),bone=hlp_rig.bones[p->sources[slot]&65535u];
            tag->bones[groups]=bone;tag->begin[groups++]=n;
            unsigned header=n++;
            for(unsigned i=0;i<p->count;i++)if((remaining&(1u<<i))&&hlp_rig.bones[p->sources[i]&65535u]==bone){
                const hlp_studio_reference *v=e->studio+p->vertices[i];const float *xyz=hlp_rig.positions+3*v->vertex;
                tag->colors[i]=n;words[n++]=i;
                for(unsigned k=0;k<3;k++)words[n++]=(int32_t)lrintf(xyz[k]*256);
                words[n++]=(int32_t)lrintf((v->s*tw-bs)*65536);words[n++]=(int32_t)lrintf((v->t*th-bt)*65536);
                remaining&=~(1u<<i);
            }
            words[header]=0x5d000000u|(n-header-1);
        }
        tag->begin[groups]=tag->tri_at=n;
        for(unsigned i=0;i<p->triangles;i++){words[n++]=0x5b000001u;words[n++]=p->indices[i]|(cull<<15);}
        tag->groups=groups;tag->words=n;
        tag->max_st=max_st;
        tag->colour_id=tag->chrome_id=0;
        owner->serial=p->uv_serial;owner->wrap=wrap;owner->tw=tw;owner->th=th;owner->cull=cull|kind;
    }
    const float max_st=hlp_studio_chrome?chrome_max_st:tag->max_st;
    if(near_far[0]<max_st/32||!ofgl_world_precision(max_st,near_far[0],near_far[1])){
        /* The slot keeps the words built or copied above: clean them now,
         * since its next use cleans only the colour words it stores. */
        if(dirty)OFQ2_CacheClean(words,tag->words*4);
        return 0;
    }
    int written=dirty;
    if(hlp_studio_chrome){
        /* A rebuilt slot had no `known` words: nothing is kept there. */
        if(!chrome_kept){
            for(unsigned i=0;i<p->count;i++){
                words[tag->colors[i]+4]=chrome_uv[i][0];words[tag->colors[i]+5]=chrome_uv[i][1];
            }
            written=1;
        }
        if(ls){
            tag->chrome_id=ls->id;tag->chrome_version=ls->chrome_version;
            tag->chrome_s=chrome_s_bits;tag->chrome_t=chrome_t_bits;tag->chrome_max_st=chrome_max_st;
        }else tag->chrome_id=0;
    }
    /* Same words as the per-vertex selection; the count, source list and
     * colour mode are loop-invariant but were reloaded after every store. */
    {
        const unsigned count=p->count;const uint32_t *sources=p->sources;const uint16_t *slots=tag->colors;
        if(ls){
            const uint16_t *rgb=hlp_light_rgb(ls,lighting);
            if(tag->colour_id!=ls->id||(tag->colour_version!=ls->version&&
               !hlp_light_colours_kept(ls,p,tag->colour_version))){
                for(unsigned i=0;i<count;i++)words[slots[i]]=i|((unsigned)rgb[sources[i]>>16]<<16);
                written=1;
            }
            tag->colour_id=ls->id;tag->colour_version=ls->version;
        }else{
            if(!replace&&!hlp_studio_dense_colors&&hlp_studio_normal_count<=HLP_STUDIO_DENSE_LIMIT){
                HLP_StudioDenseColors(&hlp_studio_dense,lighting,hlp_studio_normal_count);hlp_studio_dense_colors=1;
            }
            if(replace)for(unsigned i=0;i<count;i++)words[slots[i]]=i|(65535u<<16);
            else if(hlp_studio_dense_colors){
                const uint16_t *rgb=hlp_studio_dense.rgb;
                for(unsigned i=0;i<count;i++)words[slots[i]]=i|((unsigned)rgb[sources[i]>>16]<<16);
            }else for(unsigned i=0;i<count;i++)
                words[slots[i]]=i|((unsigned)HLP_StudioColor(&hlp_studio_colors,lighting,sources[i]>>16)<<16);
            tag->colour_id=0;written=1;
        }
    }
    /* Unwritten words of a slot that nothing rebuilt or copied are clean
     * since their last submission: such a slot had only colour (and chrome
     * UV) words stored, all in the vertex groups before the triangle list. */
    if(written)OFQ2_CacheClean(words,(dirty?tag->words:tag->tri_at)*4);
    hlp_model_flush();
    if(ofgl_batch_alpha!=255){ofgl_setup_tri_state(ofgl_batch_tex,255);ofgl_batch_alpha=255;}
    hlp_gpu_offset_setup();
    if(!HLP_GPU_DrawSkinLists(hlp_pose_words,hlp_pose_tags[hlp_rig.pose].matrix,
        tag->bones,tag->begin,tag->groups,words,tag->words))__builtin_trap();
    const unsigned epoch=HLP_GPU_ReadEpoch();owner->epoch=epoch;owner->age=++hlp_model_age;owner->frame=HLP_MODEL_FRAME;hlp_pose_tags[hlp_rig.pose].epoch=epoch;
    /* A ring reservation may finish older work before publishing these
     * lists. The cohort must protect the newly queued reads in that epoch. */
    hlp_pose_epoch=epoch;
    OFQ2_ObjectStateReset();ofgl_geometry_state_ready=0;ofgl_gpu_pending=1;ofgl_gpu_slots_valid=0;
    hlp_skin_vertices+=p->count;hlp_raw_batches++;hlp_array_batches++;hlp_raw_vertices+=p->count;hlp_geometry_triangles+=p->triangles;
    return 1;
}
