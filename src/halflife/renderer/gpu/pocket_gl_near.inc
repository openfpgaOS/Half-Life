/* SPDX-License-Identifier: GPL-3.0-or-later
 * Faces and model parts close to the eye.
 *
 * The geometry worker takes a face only while it keeps clear of the near
 * plane, inside the guard band and within the precision of the worker's fixed
 * reciprocal. The faces that do not (the wall beside the player, the floor
 * underfoot, 3 to 40 a picture) go triangle by triangle through the CPU. On
 * the general way (ofgl_cached_tri, ofgl_clipped_tri, ofgl_emit_ctri) each
 * costs about 9,000 cycles: every triangle asks for the whole GL state again,
 * corners are projected that are cut away afterwards, and one float waits for
 * the other.
 *
 * Here the state is looked at once per face (hlp_near_plain), a corner is one
 * cache line which keeps its distances from the guard planes, planes that no
 * corner lies behind are left out, and the arithmetic runs in overlapping
 * chains. The commands stay the same word for word: each value is made by the
 * same operations in the same order as before, spelled out where the compiler
 * could choose another. A check build (HLP_CHECK_WORK) goes the general way as
 * well and compares all words.
 */
typedef struct {
    float x,y,z,s,t;   /* camera space as in ofgl_cvert_t, texels */
    float iw,sx,sy;    /* 1/z and the screen position */
    int32_t depth;
    uint32_t pxy;      /* the command's word: y<<16|x in 1/16 pixel */
    uint16_t rgb;
    uint16_t codes;    /* bit i: behind ofgl_cplane[i]; bits 8 to 11: beyond an edge
                        * of the viewport by a pixel; HLP_NEAR_BAD */
    uint32_t spare;
    float d[4];        /* distances from the guard planes, ofgl_cplane[1] to [4] */
} hlp_near_vertex;
#define HLP_NEAR_CLIP 31u
#define HLP_NEAR_BAD 0x8000u /* the projection is not finite */
_Static_assert(sizeof(hlp_near_vertex)==64,"one cache line for a corner");
#define HLP_NEAR_LIST 10  /* corners of a triangle cut by five planes: at most 8 */
#define HLP_NEAR_NEW 10   /* and at most two new ones for each plane */
static hlp_near_vertex hlp_near_v[OFGL_WORLD_VERTS+HLP_NEAR_NEW] __attribute__((aligned(64)));
static struct {
    float tw,th;
    int clamp;         /* bit 0: s, bit 1: t is not wrapped, so not rebased */
    unsigned cull;     /* 0: none, 1: a positive area is seen, 2: a negative one */
    int alpha;
    int armed;         /* 0: not yet, 1: state and offset are in force, -1: no triangles */
    int flat;          /* all corners have one colour */
    int lit,cs,ct;     /* the lightmap unit's constants of the face, before the rebase */
} hlp_near;

/* May the triangles of this draw (opacity `a` at every corner) go this way?
 * Everything that ofgl_emit_ctri asks for each triangle. */
static __attribute__((noinline)) int hlp_near_plain(float tw,float th,unsigned a)
{
    if(!hlp_short(256)||hlp_batch_cpu_reason||hlp_light_active||!hlp_fragment_enabled()||!hlp_gpu_offset_supported()||
       (hlp_alpha_test&&hlp_alpha_func==GL_GREATER&&a<=hlp_alpha_ref*255.0f)||
       (ofgl_blend_on&&!a&&!hlp_alpha_enabled())||
       (ofgl_bisect_cv&&ofgl_bisect_cv->value)||!ofgl_draw_enabled(OFGL_DRAW_CLIPPED))return 0;
    const ofgl_tex_t *const image=hlp_bound_image();
    hlp_near.tw=tw;hlp_near.th=th;
    hlp_near.clamp=!image?0:(image->wrap_s==GL_CLAMP||image->wrap_s==GL_CLAMP_TO_EDGE)|
        (image->wrap_t==GL_CLAMP||image->wrap_t==GL_CLAMP_TO_EDGE)<<1;
    hlp_near.alpha=ofgl_blend_on||hlp_alpha_test?(int)a:255;
    hlp_near.cull=!ofgl_cull_on?0:(ofgl_cull_face==GL_FRONT)==(ofgl_front_face==GL_CCW)?1:2;
    return 1;
}
static __attribute__((noinline)) int hlp_near_arm(void)
{
    if(hlp_near.alpha!=ofgl_batch_alpha){
        ofgl_setup_tri_state(ofgl_batch_tex,hlp_near.alpha);
        ofgl_batch_alpha=hlp_near.alpha;
    }
    hlp_gpu_offset_setup();
    ofgl_gpu_pending=1;
    return hlp_near.armed=HLP_GPU_BeginTriangles()?1:-1;
}
/* ofgl_uv_floor without its bit tests: both quotients of a triangle overlap. */
static inline __attribute__((always_inline)) float hlp_near_floor(float v)
{
#if defined(__riscv) && defined(__riscv_flen) && __riscv_flen >= 32
    int32_t whole;
    __asm__("fcvt.w.s %0, %1, rdn" : "=r"(whole) : "f"(v));
    const float f=(float)whole;
    return __builtin_expect(fabsf(v)<8388608.0f,1)?f:v;
#else
    return floorf(v);
#endif
}

/* ofgl_emit_ctri for a triangle of a plain draw. The words that are ready are
 * stored while the floats are under way. */
static __attribute__((noinline)) void
hlp_near_send(const hlp_near_vertex *a,const hlp_near_vertex *b,const hlp_near_vertex *c)
{
    if(__builtin_expect(hlp_near.armed<=0,0)&&(hlp_near.armed<0||hlp_near_arm()<0))return;
    const float s0=a->s,s1=b->s,s2=c->s,t0=a->t,t1=b->t,t2=c->t;
    float bs=hlp_near_floor(__builtin_fminf(__builtin_fminf(s0,s1),s2)*ofgl_inv_tw)*hlp_near.tw;
    float bt=hlp_near_floor(__builtin_fminf(__builtin_fminf(t0,t1),t2)*ofgl_inv_th)*hlp_near.th;
    if(__builtin_expect(hlp_near.clamp,0)){if(hlp_near.clamp&1)bs=0;if(hlp_near.clamp&2)bt=0;}
    if(hlp_near.lit){
        /* This triangle's own rebase joins the face constants. */
        HLP_GPU_LightmapFace(hlp_lm_adds(hlp_near.cs,hlp_near.ct,(int)bs,(int)bt));
        hlp_gc_stat[19]++;
    }
    uint32_t *const w=HLP_GPU_TriangleClaim();
    const float q0=a->iw,q1=b->iw,q2=c->iw;
    const float u0=s0-bs,u1=s1-bs,u2=s2-bs,v0=t0-bt,v1=t1-bt,v2=t2-bt;
    /* The largest of z', s*z' and t*z' decides the scale (1/z is positive). */
    const float ms=__builtin_fmaxf(__builtin_fmaxf(fabsf(u0*q0),fabsf(u1*q1)),fabsf(u2*q2));
    const float mt=__builtin_fmaxf(__builtin_fmaxf(fabsf(v0*q0),fabsf(v1*q1)),fabsf(v2*q2));
    const float mq=__builtin_fmaxf(__builtin_fmaxf(q0,q1),q2);
    const float mag=__builtin_fmaxf(__builtin_fmaxf(ms,mt),mq);
    const float scale=65536.0f*__builtin_fmaxf(1.0f,__builtin_fminf(OFGL_ZI_TARGET/mag,1.0e12f));
    w[0]=a->pxy;w[1]=b->pxy;w[2]=c->pxy;
    w[3]=(uint32_t)(int32_t)lrintf(u0*65536.0f);
    w[4]=(uint32_t)(int32_t)lrintf(u1*65536.0f);
    w[5]=(uint32_t)(int32_t)lrintf(u2*65536.0f);
    w[6]=(uint32_t)(int32_t)lrintf(v0*65536.0f);
    w[7]=(uint32_t)(int32_t)lrintf(v1*65536.0f);
    w[8]=(uint32_t)(int32_t)lrintf(v2*65536.0f);
    w[12]=(uint32_t)b->rgb<<16|a->rgb;w[13]=c->rgb;
    w[14]=(uint32_t)a->depth;w[15]=(uint32_t)b->depth;w[16]=(uint32_t)c->depth;
    w[9]=(uint32_t)(int32_t)lrintf(__builtin_fmaxf(q0*scale,1.0f));
    w[10]=(uint32_t)(int32_t)lrintf(__builtin_fmaxf(q1*scale,1.0f));
    w[11]=(uint32_t)(int32_t)lrintf(__builtin_fmaxf(q2*scale,1.0f));
    if(__builtin_expect(!ofgl_finite(mag),0))return; /* the place is not used */
#ifdef HLP_CHECK_WORK
    hlp_near_note(1,w,hlp_near.lit?hlp_lm_adds(hlp_near.cs,hlp_near.ct,(int)bs,(int)bt):0);
#endif
    HLP_GPU_TriangleCommit();
    hlp_gpu_triangles++;
}

/* ofgl_project_cvert, for a corner inside all planes: its screen position needs
 * no clamping then, and is out of the range only if it is not finite. `iw` is
 * 1/z. */
static inline __attribute__((always_inline)) void
hlp_near_project(hlp_near_vertex *v,float x,float y,float iw,unsigned codes)
{
    float px=ofgl_pc_xs*x,py=ofgl_pc_ys*y;
    OFGL_OPAQUE_F(px);OFGL_OPAQUE_F(py);
    const float sx=__builtin_fmaf(iw,px,ofgl_pc_xc),sy=__builtin_fmaf(iw,py,ofgl_pc_yc);
    const float depth=__builtin_fminf(iw*(1073741824.0f*ofgl_depth_scale),2147483520.0f);
    const unsigned good=(unsigned)(fabsf(sx)<=2047.0f)&(unsigned)(fabsf(sy)<=2047.0f);
    const int32_t xi=(int32_t)lrintf(sx*16.0f),yi=(int32_t)lrintf(sy*16.0f),zi=(int32_t)lrintf(depth);
    v->iw=iw;v->sx=sx;v->sy=sy;v->depth=zi;
    v->pxy=(uint32_t)yi<<16|(uint16_t)xi;v->codes=(uint16_t)(codes|(good^1u)<<15);
}
/* Two new corners (or twice the same one): only the divisions wait for each
 * other. */
static __attribute__((noinline)) void hlp_near_project2(hlp_near_vertex *a,hlp_near_vertex *b)
{
    const float az=a->z,bz=b->z,ax=a->x,ay=a->y,bx=b->x,by=b->y;
    const float ai=1.0f/az,bi=1.0f/bz;
    hlp_near_project(a,ax,ay,ai,0);
    hlp_near_project(b,bx,by,bi,0);
}

/* ofgl_world_project_original for the wide worker's grid, from the position
 * the face's words are made of (p in 1/256 unit): bits 22 to 53 of each row,
 * the exact quotient 2^38/cw, and the viewport of ofgl_world_prepare, whose
 * scales are shifts. The corner has its 1/z. */
static inline __attribute__((always_inline)) int32_t hlp_near_row(const int32_t *m,int32_t x,int32_t y,int32_t z)
{
    const uint64_t sum=(uint64_t)((int64_t)m[0]*x)+(uint64_t)((int64_t)m[1]*y)+(uint64_t)((int64_t)m[2]*z);
    return (int32_t)((uint32_t)(sum>>22)+(uint32_t)m[3]);
}
static inline __attribute__((always_inline)) int hlp_near_exact(hlp_near_vertex *v,const float *p)
{
    const float z=v->z;
    if(!(z>=16.0f&&z<=16384.0f))return 0;
    const int32_t x0=(int32_t)lrintf(p[0]*256.0f),x1=(int32_t)lrintf(p[1]*256.0f),x2=(int32_t)lrintf(p[2]*256.0f);
    const int32_t cw=hlp_near_row(ofgl_world_object.matrix[2],x0,x1,x2);
    if((uint32_t)cw-4096u>4194304u-4096u||cw<ofgl_world_object.near_clip)return 0;
    const float guess=0x1p38f/(float)cw;
    const int32_t cx=hlp_near_row(ofgl_world_object.matrix[0],x0,x1,x2);
    const int32_t cy=hlp_near_row(ofgl_world_object.matrix[1],x0,x1,x2);
    /* The float quotient is off by a few units at most, so what is left of
     * 2^38 fits in 32 bits, where 2^38 itself is 0. */
    uint32_t depth=(uint32_t)guess;
    int32_t left=(int32_t)(0u-depth*(uint32_t)cw);
    while(left<0){depth--;left+=cw;}
    while(left>=cw){depth++;left-=cw;}
    const int32_t rx=(int32_t)((uint64_t)((int64_t)cx*(int32_t)depth)>>22);
    const int32_t ry=(int32_t)((uint64_t)((int64_t)cy*(int32_t)depth)>>22);
    const int32_t px=ofgl_world_object.xcenter*16+(rx>>5),py=ofgl_world_object.ycenter-(ry>>5);
    if(__builtin_expect((uint32_t)(px+32752)>65504u||(uint32_t)(py+32752)>65504u,0))return 0;
    v->sx=(float)px*(1.0f/16.0f);v->sy=(float)py*(1.0f/16.0f);
    v->depth=(int32_t)depth;
    v->pxy=(uint32_t)py<<16|(uint16_t)px;
    return 1;
}

/* ofgl_front_visible. */
static inline __attribute__((always_inline)) int
hlp_near_front(const hlp_near_vertex *a,const hlp_near_vertex *b,const hlp_near_vertex *c)
{
    const float ax=a->sx,ay=a->sy;
    const float bx=b->sx-ax,by=b->sy-ay,cx=c->sx-ax,cy=c->sy-ay;
    float back=cx*by;
    OFGL_OPAQUE_F(back);
    const float area=__builtin_fmaf(bx,cy,-back);
    const unsigned cull=hlp_near.cull;
    return !cull?area!=0.0f:cull==1?area>0.0f:area<0.0f;
}

/* A corner's distances from the guard planes (ofgl_clip_dist: one of a and b
 * is zero in each of them). */
static inline __attribute__((always_inline)) void hlp_near_distances(hlp_near_vertex *v,float x,float y,float z)
{
    float px=ofgl_cplane[1].a*x,py=ofgl_cplane[3].b*y;
    OFGL_OPAQUE_F(px);OFGL_OPAQUE_F(py);
    const float d0=__builtin_fmaf(ofgl_cplane[1].c,z,px),d1=__builtin_fmaf(ofgl_cplane[2].c,z,-px);
    const float d2=__builtin_fmaf(ofgl_cplane[3].c,z,py),d3=__builtin_fmaf(ofgl_cplane[4].c,z,-py);
    v->d[0]=d0;v->d[1]=d1;v->d[2]=d2;v->d[3]=d3;
}

/* ofgl_clip_poly for one triangle: cuts lists[0][0..2] by the planes of
 * `codes`, those that one of its corners lies behind. Returns the number of
 * corners left (0: none), in *result. */
static __attribute__((noinline)) int
hlp_near_cut(const hlp_near_vertex *lists[2][HLP_NEAR_LIST],unsigned codes,const hlp_near_vertex *const **result)
{
    hlp_near_vertex *o=hlp_near_v+OFGL_WORLD_VERTS;
    int n=3,cur=0;
    for(unsigned plane=0;codes>>plane;plane++){
        if(!(codes>>plane&1))continue;
        const hlp_near_vertex *const *const in=lists[cur];
        float dist[HLP_NEAR_LIST];
        int outside=0;
        for(int k=0;k<n;k++){
            const float d=plane?in[k]->d[plane-1]:in[k]->z-ofgl_pc_near;
            dist[k]=d;outside+=d<0.0f;
        }
        if(!outside)continue;
        if(outside==n)return 0;
        const hlp_near_vertex **const out=lists[cur^1];
        const hlp_near_vertex *a=in[n-1];
        float da=dist[n-1];
        int m=0;
        for(int k=0;k<n;k++){
            const hlp_near_vertex *const b=in[k];
            const float db=dist[k];
            if(da>=0.0f)out[m++]=a;
            if((da>=0.0f)!=(db>=0.0f)){
                /* One end is behind the plane, so the difference is not 0. */
                const float f=da/(da-db);
                const float ax=a->x,ay=a->y,az=a->z,as=a->s,at=a->t;
                const float x=__builtin_fmaf(b->x-ax,f,ax),y=__builtin_fmaf(b->y-ay,f,ay);
                const float z=__builtin_fmaf(b->z-az,f,az);
                const float s=__builtin_fmaf(b->s-as,f,as),t=__builtin_fmaf(b->t-at,f,at);
                unsigned rgb=a->rgb;
                if(!hlp_near.flat){
                    const unsigned to=b->rgb;
                    const int ar=rgb>>11,ag=rgb>>5&63,ab=rgb&31;
                    const int br=to>>11,bg=to>>5&63,bb=to&31;
                    rgb=(unsigned)((int)(__builtin_fmaf((float)(br-ar),f,(float)ar)+0.5f)<<11|
                        (int)(__builtin_fmaf((float)(bg-ag),f,(float)ag)+0.5f)<<5|
                        (int)(__builtin_fmaf((float)(bb-ab),f,(float)ab)+0.5f));
                }
                o->x=x;o->y=y;o->z=z;o->s=s;o->t=t;
                o->rgb=(uint16_t)rgb;o->codes=0;
                if(codes>>(plane+1))hlp_near_distances(o,x,y,z);
                out[m++]=o++;
            }
            a=b;da=db;
        }
        n=m;cur^=1;
        if(n<3)return 0;
    }
    *result=lists[cur];
    return n;
}
static __attribute__((noinline)) void
hlp_near_cut_send(const hlp_near_vertex *a,const hlp_near_vertex *b,const hlp_near_vertex *c,unsigned codes)
{
    const hlp_near_vertex *lists[2][HLP_NEAR_LIST],*const *poly;
    lists[0][0]=a;lists[0][1]=b;lists[0][2]=c;
    const int n=hlp_near_cut(lists,codes,&poly);
    /* What is left of the triangle's own corners is projected already. */
    hlp_near_vertex *wait=NULL;
    for(int k=0;k<n;k++){
        hlp_near_vertex *const v=(hlp_near_vertex *)poly[k];
        if(v<hlp_near_v+OFGL_WORLD_VERTS)continue;
        if(!wait)wait=v;
        else{hlp_near_project2(wait,v);wait=NULL;}
    }
    if(wait)hlp_near_project2(wait,wait);
    for(int k=2;k<n;k++){
        const hlp_near_vertex *const p=poly[0],*const q=poly[k-1],*const r=poly[k];
        if(!((p->codes|q->codes|r->codes)&HLP_NEAR_BAD)&&hlp_near_front(p,q,r))hlp_near_send(p,q,r);
    }
}
/* ofgl_cached_tri. Corners inside all planes are projected already. */
static inline __attribute__((always_inline)) void
hlp_near_triangle(const hlp_near_vertex *a,const hlp_near_vertex *b,const hlp_near_vertex *c)
{
    const unsigned ca=a->codes,cb=b->codes,cc=c->codes,any=ca|cb|cc;
    /* Wholly offscreen triangles can spill colour into the viewport. */
    if(ca&cb&cc)return;
    if(any&HLP_NEAR_CLIP)hlp_near_cut_send(a,b,c,any&HLP_NEAR_CLIP);
    else if(!(any&HLP_NEAR_BAD)&&hlp_near_front(a,b,c))hlp_near_send(a,b,c);
}
/* ofgl_fetch_position and ofgl_classify_cvert; the bits come from the very
 * distances that the cut uses. Returns the codes, and 1/z in *inverse: the
 * division runs beside the rest. */
static inline __attribute__((always_inline)) unsigned
hlp_near_corner(hlp_near_vertex *o,const float *mv,const float *p,int in_view,float *inverse)
{
    const float wx=p[0],wy=p[1],wz=p[2];
    float x=mv[4]*wy,y=mv[5]*wy,z=mv[6]*wy;
    OFGL_OPAQUE_F(x);OFGL_OPAQUE_F(y);OFGL_OPAQUE_F(z);
    x=__builtin_fmaf(wx,mv[0],x);y=__builtin_fmaf(wx,mv[1],y);z=__builtin_fmaf(wx,mv[2],z);
    x=__builtin_fmaf(wz,mv[8],x);y=__builtin_fmaf(wz,mv[9],y);z=__builtin_fmaf(wz,mv[10],z);
    x=x+mv[12];y=-(y+mv[13]);z=-(z+mv[14]);
    const float iw=1.0f/z;
    unsigned codes=0;
    if(!in_view){
        float px=ofgl_cplane[1].a*x,py=ofgl_cplane[3].b*y;
        OFGL_OPAQUE_F(px);OFGL_OPAQUE_F(py);
        const float d0=__builtin_fmaf(ofgl_cplane[1].c,z,px),d1=__builtin_fmaf(ofgl_cplane[2].c,z,-px);
        const float d2=__builtin_fmaf(ofgl_cplane[3].c,z,py),d3=__builtin_fmaf(ofgl_cplane[4].c,z,-py);
        /* The guard planes moved in to a pixel outside the viewport. */
        const float gx=(OFGL_GUARD_X-1.0f)*z,gy=(OFGL_GUARD_Y-1.0f)*z;
        codes=(unsigned)(z<ofgl_pc_near)|(unsigned)(d0<0.0f)<<1|(unsigned)(d1<0.0f)<<2|
            (unsigned)(d2<0.0f)<<3|(unsigned)(d3<0.0f)<<4|
            (unsigned)(d0<gx)<<8|(unsigned)(d1<gx)<<9|(unsigned)(d2<gy)<<10|(unsigned)(d3<gy)<<11;
        o->d[0]=d0;o->d[1]=d1;o->d[2]=d2;o->d[3]=d3;
    }
    o->x=x;o->y=y;o->z=z;o->codes=(uint16_t)codes;
    *inverse=iw;
    return codes;
}

/* A face of the world or of a brush model, as a fan. */
static __attribute__((noinline)) void
hlp_near_face(const ofgl_world_poly_t *p,int in_view,int lit,int cs,int ct)
{
    hlp_near_vertex *const v=hlp_near_v;
    const int n=p->count;
    const float *src=p->verts,*const mv=OFGL_MV;
    const float tw=hlp_near.tw,th=hlp_near.th;
    /* The colour of all corners (ofgl_world_material_light), or of each. */
    const uint32_t *const words=p->lm_block>=0?p->words:NULL;
    unsigned rgb=(uint16_t)p->light_version,all=~0u;
    for(int i=0;i<n;i++,src+=7){
        const float s=src[3]*tw,t=src[4]*th;
        float iw;
        if(words)rgb=words[6*i]>>16;
        all&=hlp_near_corner(&v[i],mv,src,in_view,&iw);
        v[i].s=s;v[i].t=t;v[i].iw=iw;v[i].rgb=(uint16_t)rgb;
    }
    if(all)return; /* every triangle lies beyond that edge */
    hlp_near.armed=0;hlp_near.flat=!words;
    hlp_near.lit=lit;hlp_near.cs=cs;hlp_near.ct=ct;
    /* Vertices of a seam with a face that the worker takes need its very
     * screen position and depth (ofgl_world_project_original). */
    src=p->verts;
    for(int i=0;i<n;i++,src+=7)
        if(!(v[i].codes&HLP_NEAR_CLIP)&&!hlp_near_exact(&v[i],src))
            hlp_near_project(&v[i],v[i].x,v[i].y,v[i].iw,v[i].codes);
    for(int i=1;i+1<n;i++)hlp_near_triangle(&v[0],&v[i],&v[i+1]);
}
/* A packet of a model: `n` corners, the positions `stride` bytes apart, the rest
 * in attrs; the triangles are three 5-bit numbers. */
static __attribute__((noinline)) void
hlp_near_packet(const uint8_t *positions,size_t stride,const ofgl_cvert_t *attrs,unsigned n,
    const uint32_t *triangles,unsigned count)
{
    hlp_near_vertex *const v=hlp_near_v;
    const float *const mv=OFGL_MV;
    unsigned all=~0u;
    for(unsigned i=0;i<n;i++,positions+=stride){
        const float s=attrs[i].s,t=attrs[i].t;
        const unsigned rgb=attrs[i].rgb;
        float iw;
        const unsigned codes=hlp_near_corner(&v[i],mv,(const float *)positions,0,&iw);
        all&=codes;
        v[i].s=s;v[i].t=t;v[i].rgb=(uint16_t)rgb;
        if(!(codes&HLP_NEAR_CLIP))hlp_near_project(&v[i],v[i].x,v[i].y,iw,codes);
    }
    if(all)return;
    hlp_near.armed=0;hlp_near.flat=0;hlp_near.lit=0;
    for(unsigned i=0;i<count;i++){
        const uint32_t t=triangles[i];
        hlp_near_triangle(&v[t&31],&v[t>>5&31],&v[t>>10&31]);
    }
}

#ifdef HLP_CHECK_WORK
/* Both ways for one face or packet: the general one only notes its commands. */
static void hlp_near_compare(const char *what,unsigned size)
{
    static unsigned faces,triangles,wrong;
    const unsigned n=hlp_near_noted[0],m=hlp_near_noted[1];
    int bad=n!=m;
    for(unsigned i=0;!bad&&i<n&&i<HLP_NEAR_NOTES;i++)bad=memcmp(hlp_near_notes[0][i],hlp_near_notes[1][i],sizeof hlp_near_notes[0][i])!=0;
    faces++;triangles+=n;
    if(bad&&wrong++<20){
        Com_Printf("HLP_CHECK_WORK near %s with %u corners differ: %u and %u triangles\n",what,size,n,m);
        for(unsigned i=0;i<n&&i<m&&i<HLP_NEAR_NOTES;i++)for(int k=0;k<18;k++)if(hlp_near_notes[0][i][k]!=hlp_near_notes[1][i][k])
            Com_Printf("  triangle %u word %d: %08x %08x\n",i,k,hlp_near_notes[0][i][k],hlp_near_notes[1][i][k]);
    }
    if(!(faces&1023u)&&hlp_short(32))Com_Printf("HLP_CHECK_WORK near %u faces and packets, %u triangles; wrong %u\n",faces,triangles,wrong);
}
#endif
