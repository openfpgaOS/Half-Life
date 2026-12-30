/* SPDX-License-Identifier: GPL-3.0-or-later
 * The walk through the world's BSP tree for a view that moved. It decides like
 * R_RecursiveWorldNode and keeps its order, but reads tables made for it:
 *  - A visited node of the present PVS has a record of 32 bytes: its box, its
 *    plane, its children inside the PVS and its faces. A record is made when the
 *    walk first comes to the node, so a new PVS costs only what is looked at.
 *  - The faces of a node lie in the node's plane: one comparison tells which of
 *    them turn their front to the eye. HLP_WalkLevel looks for exceptions.
 *  - Whether a visible leaf has a face is a byte per face (the number of the
 *    walk) instead of msurface_t.visframe, and the leaves' lists are 16-bit
 *    face numbers.
 *  - Boxes are compared with the frustum in integers. Where the result is too
 *    close to call, the float calculation of BoxOnPlaneSide or
 *    GL_FrustumCullBox decides, rounding for rounding.
 * Whatever it cannot do is left to R_RecursiveWorldNode. The faces it finds are
 * noted for a camera that stands still (pocket_world_list.inc). */
#ifndef HLP_WALK_NODES
#define HLP_WALK_NODES 2048u	/* records: the nodes one PVS shows, or at least one view (51 of 5 million views of the campaign need more) */
#endif
#ifndef HLP_WALK_SPLITS
#define HLP_WALK_SPLITS (HLP_WALK_NODES/2u)	/* planes of the records whose plane is not axial */
#endif
#define HLP_WALK_DEPTH 256u	/* nodes whose near side is being walked */
#define HLP_WALK_RANGE 8190.0f	/* coordinates the integer comparison can take */
/* Distances are in 1/65536 unit. Off by up to: 3*16380/2 (normals), 1.74*32768 (middle and size), 200 (the floats' own rounding). */
#define HLP_WALK_UNSURE 98304u
enum {HLP_WALK_NONE=65535,HLP_WALK_FULL=65534,HLP_WALK_NEW=65533,HLP_WALK_LAST=65532};
enum {HLP_WALK_LEAF=4};	/* hlp_walk_node.type; below: mplane_t.type, 3 for all that are not axial */
enum {HLP_FACE_BACK=1,HLP_FACE_SKY=2,HLP_FACE_ASK=4,HLP_FACE_DECAL=8}; /* shows its front behind the plane; sky; needs R_CullSurface; may have decals; above these: HLP_Variation */
typedef struct {short middle[3],size[3];} hlp_walk_box; /* in half units; size[0]<0: too large for this */
typedef struct {float normal[3],dist;} hlp_walk_split;
typedef struct {
    hlp_walk_box box;
    unsigned short child[2];	/* records, HLP_WALK_NEW: not looked at yet */
    unsigned short first,count;	/* faces of the node, or the leaf's part of hlp_walk.list */
    union {float dist;const hlp_walk_split *split;}; /* the plane: axial or not */
    unsigned type;
    mnode_t *node;	/* or the leaf */
} hlp_walk_node;
typedef struct {hlp_walk_box box;texture_t *texture;} hlp_walk_face; /* the texture whose chain it goes to */
static hlp_walk_node hlp_walk_nodes[HLP_WALK_NODES] __attribute__((aligned(64)));
static hlp_walk_split hlp_walk_splits[HLP_WALK_SPLITS]; /* each used by one node: neighbours in the walk are neighbours here */
static struct {
    const model_t *world;const msurface_t *surfaces;
    int state;	/* 0: tables not made, 1: made, -1: not for this level */
    void *memory;unsigned size;	/* of the five tables; kept from level to level, it only grows */
    hlp_walk_face *face;
    hlp_walk_split *plane;	/* per face of a brush model (from face number 'own' on): its plane, turned so that the front is where it is positive */
    unsigned char *mark,*kind;	/* per face: the last walk that saw a leaf with it; HLP_FACE_* */
    unsigned short *list;	/* the level's marksurfaces as face numbers */
    unsigned faces,own,nodes,splits,visframe,root;	/* own: faces of the world itself */
    unsigned char stamp;
} hlp_walk;
static cvar_t *hlp_cluster_cv;
static void HLP_WalkReset(void){hlp_walk.state=0;hlp_walk.world=NULL;hlp_face_kinds=NULL;}
static void HLP_WalkDecal(const msurface_t *s)
{
    const uintptr_t f=((uintptr_t)s-(uintptr_t)hlp_walk.surfaces)/sizeof *s;
    if(hlp_walk.state>0&&(uintptr_t)s>=(uintptr_t)hlp_walk.surfaces&&f<hlp_walk.faces)hlp_walk.kind[f]|=HLP_FACE_DECAL;
}
static inline int hlp_walk_round(float v){return (int)(v<0.0f?v-0.5f:v+0.5f);}
/* box: mins and maxs */
static hlp_walk_box hlp_walk_boxed(const float *box)
{
    hlp_walk_box b;
    for(int k=0;k<3;k++){
        const float low=box[k],high=box[k+3];
        if(!(low>=-HLP_WALK_RANGE&&high<=HLP_WALK_RANGE&&low<=high)){b=(hlp_walk_box){{0},{-1}};break;}
        b.middle[k]=(short)hlp_walk_round(low+high);b.size[k]=(short)hlp_walk_round(high-low);
    }
    return b;
}
/* Once per level. */
static __attribute__((noinline)) void HLP_WalkLevel(void)
{
    model_t *w=WORLDMODEL;
    const unsigned faces=(unsigned)w->numsurfaces,marks=(unsigned)w->nummarksurfaces;
    hlp_walk.world=w;hlp_walk.surfaces=w->surfaces;hlp_walk.faces=faces;hlp_walk.nodes=0;hlp_walk.stamp=0;
    hlp_walk.state=-1;hlp_face_kinds=NULL;
    if(!faces||faces>65535u||marks>65535u)return;
    const unsigned own=w->firstmodelsurface==0&&(unsigned)w->nummodelsurfaces<=faces?(unsigned)w->nummodelsurfaces:faces;
    const unsigned size=(unsigned)sizeof(hlp_walk_face)*faces+(unsigned)sizeof(hlp_walk_split)*(faces-own)+2u*marks+2u*faces;
    if(size>hlp_walk.size){
        hlp_walk.memory=Mem_Realloc(r_temppool,hlp_walk.memory,size);hlp_walk.size=hlp_walk.memory?size:0;
        if(!hlp_walk.memory)return;
    }
    hlp_walk.own=own;
    hlp_walk.face=hlp_walk.memory;hlp_walk.plane=(hlp_walk_split *)(hlp_walk.face+faces);
    hlp_walk.list=(unsigned short *)(hlp_walk.plane+(faces-own));
    hlp_walk.mark=(unsigned char *)(hlp_walk.list+marks);hlp_walk.kind=hlp_walk.mark+faces;
    memset(hlp_walk.mark,0,faces);
    for(unsigned i=0;i<marks;i++){
        const unsigned f=(unsigned)(w->marksurfaces[i]-w->surfaces);
        if(f>=faces)return;
        hlp_walk.list[i]=(unsigned short)f;
    }
    for(unsigned f=0;f<faces;f++){
        const msurface_t *s=w->surfaces+f;
        unsigned k=(s->flags&SURF_PLANEBACK?HLP_FACE_BACK:0u)|(s->flags&SURF_DRAWSKY?HLP_FACE_SKY:0u)|(s->pdecals?HLP_FACE_DECAL:0u);
        hlp_walk_face *q=hlp_walk.face+f;
        q->texture=s->texinfo?s->texinfo->texture:NULL;
        if(q->texture&&HLP_Varies(q->texture))k|=HLP_VariationNumber(w->surfaces+f)<<HLP_FACE_VARIATION;
        if(s->info)q->box=hlp_walk_boxed(s->info->mins);
        if(!s->plane||VectorIsNull(s->plane->normal)||!q->texture||!s->info||q->box.size[0]<0)k|=HLP_FACE_ASK;
        if(f>=own){
            /* PlaneDiff for an axial plane is the general sum if the normal is exactly the axis */
            const mplane_t *p=s->plane;
            if(s->flags&(SURF_DRAWTURB|SURF_DRAWSKY)||!p||(p->type<3&&(p->normal[p->type]!=1.0f||p->normal[(p->type+1)%3]!=0.0f||p->normal[(p->type+2)%3]!=0.0f)))k|=HLP_FACE_ASK;
            else{
                const float sign=s->flags&SURF_PLANEBACK?-1.0f:1.0f;
                hlp_walk_split *split=hlp_walk.plane+(f-own);
                VectorScale(p->normal,sign,split->normal);split->dist=sign*p->dist;
            }
        }
        hlp_walk.kind[f]=(unsigned char)k;
    }
    for(int n=0;n<w->numnodes;n++){
        const mnode_t *node=w->nodes+n;
        unsigned f=(unsigned)node_firstsurface(node,w);
        for(int left=node_numsurfaces(node,w);left>0;left--,f++){
            if(f>=faces)return;
            if(w->surfaces[f].plane!=node->plane)hlp_walk.kind[f]|=HLP_FACE_ASK;
        }
    }
    hlp_walk.state=1;hlp_face_kinds=hlp_walk.kind;
}
static unsigned hlp_walk_add(mnode_t *node)
{
    if(node->contents==CONTENTS_SOLID||node->visframe!=tr.visframecount)return HLP_WALK_NONE;
    if(hlp_walk.nodes==HLP_WALK_NODES)return HLP_WALK_FULL;
    hlp_walk_node *c=hlp_walk_nodes+hlp_walk.nodes;
    c->box=hlp_walk_boxed(node->minmaxs);c->node=node;
    if(node->contents<0){
        const mleaf_t *leaf=(const mleaf_t *)node;
        c->type=HLP_WALK_LEAF;
        c->first=(unsigned short)(leaf->firstmarksurface-WORLDMODEL->marksurfaces);
        c->count=(unsigned short)leaf->nummarksurfaces;
    }else{
        const mplane_t *plane=node->plane;
        if(plane->type<3){c->type=plane->type;c->dist=plane->dist;}
        else{
            if(hlp_walk.splits==HLP_WALK_SPLITS)return HLP_WALK_FULL;
            hlp_walk_split *split=hlp_walk_splits+hlp_walk.splits++;
            VectorCopy(plane->normal,split->normal);split->dist=plane->dist;
            c->type=3;c->split=split;
        }
        c->child[0]=c->child[1]=HLP_WALK_NEW;
        c->first=(unsigned short)node_firstsurface(node,WORLDMODEL);
        c->count=(unsigned short)node_numsurfaces(node,WORLDMODEL);
    }
#ifdef HLP_CHECK_WORK
    static unsigned most,planes;
    if(hlp_walk.splits>planes)planes=hlp_walk.splits;
    if(hlp_walk.nodes>most){most=hlp_walk.nodes;if(!(most&63u))gEngfuncs.Con_Printf("HLP_CHECK_WORK walk uses %u records, %u planes\n",most,planes);}
#endif
    return hlp_walk.nodes++;
}
static __attribute__((noinline)) unsigned hlp_walk_child(hlp_walk_node *c,unsigned side)
{
    const unsigned at=hlp_walk_add(node_child(c->node,side,WORLDMODEL));
    if(at!=HLP_WALK_FULL)c->child[side]=(unsigned short)at;
    return at;
}
typedef struct {int normal[3],size[3],dist;const mplane_t *plane;} hlp_walk_plane; /* normal and its absolute values times 32768, distance times 65536 */
/* The box's corner farthest inside the plane (or outside it) as the engine calculates it:
 * p->normal[0]*x + p->normal[1]*y + p->normal[2]*z, fused by the compiler in this order. */
static float hlp_walk_corner(const mplane_t *p,const float *box,int out)
{
    const int at=p->signbits^(out?7:0);
    float t=p->normal[1]*box[at&2?1:4];
    t=__builtin_fmaf(p->normal[0],box[at&1?0:3],t);
    return __builtin_fmaf(p->normal[2],box[at&4?2:5],t);
}
/* 2: the box lies before the plane, 1: on it, 0: behind it. A plane along an axis (the
 * far one when the player looks exactly north or west) is compared by its one coordinate. */
static __attribute__((noinline)) unsigned hlp_walk_side(const mplane_t *p,const float *box)
{
    if(p->type<3)return p->dist<=box[p->type]?2u:p->dist>=box[p->type+3]?0u:1u;
    const int in=hlp_walk_corner(p,box,0)>=p->dist,cut=hlp_walk_corner(p,box,1)<p->dist;
    return in?cut?1u:2u:cut?0u:1u;
}
/* A box in its record, compared with a plane: twice the distance of the middle, and of a corner from it. */
#define HLP_WALK_MIDDLE(p) ((unsigned)(p)->normal[0]*(unsigned)m0+(unsigned)(p)->normal[1]*(unsigned)m1+(unsigned)(p)->normal[2]*(unsigned)m2-(unsigned)(p)->dist)
#define HLP_WALK_REACH(p) ((unsigned)(p)->size[0]*(unsigned)s0+(unsigned)(p)->size[1]*(unsigned)s1+(unsigned)(p)->size[2]*(unsigned)s2)
/* 1: done, 0: not for this view, -1: more nodes than records. */
static __attribute__((noinline)) int hlp_walk_view(void)
{
    const gl_frustum_t *frustum=&RI.frustum;
    hlp_walk_plane plane[FRUSTUM_PLANES],*q=plane;
    const unsigned flags=(unsigned)frustum->clipFlags;
    if(flags>>FRUSTUM_PLANES)return 0;
    for(unsigned i=0;i<FRUSTUM_PLANES;i++){
        if(!(flags>>i&1u))continue;
        const mplane_t *p=frustum->planes+i;
        if(!(p->dist>-16000.0f&&p->dist<16000.0f)){
            /* The far plane of a map with a large MaxRange. The old walk drops it at
             * the root, whose box holds the world, and so does this one. */
            if(hlp_walk_side(p,WORLDMODEL->nodes->minmaxs)!=2u)return 0;
            continue;
        }
        for(int k=0;k<3;k++){
            const int n=hlp_walk_round(p->normal[k]*32768.0f);
            q->normal[k]=n;q->size[k]=n<0?-n:n;
        }
        q->dist=(int)(p->dist*65536.0f);q->plane=p;q++;
    }
    unsigned clip=(1u<<(q-plane))-1u;	/* the planes that still cut, a bit for each in 'plane' */
    if(!++hlp_walk.stamp){memset(hlp_walk.mark,0,hlp_walk.faces);hlp_walk.stamp=1;}
    const unsigned char stamp=hlp_walk.stamp,*const kind=hlp_walk.kind;
    unsigned char *const mark=hlp_walk.mark;
    const hlp_walk_face *const face=hlp_walk.face;
    msurface_t *const surfaces=WORLDMODEL->surfaces;
    const float eye[3]={tr.modelorg[0],tr.modelorg[1],tr.modelorg[2]};
    struct {hlp_walk_node *node;unsigned char clip,far,front;} stack[HLP_WALK_DEPTH],*top=stack;
    uintptr_t *event=hlp_world_events,*const end=hlp_world_events+(hlp_world_recording?HLP_WORLD_EVENTS:0u);
    hlp_walk_node *c;
    unsigned at=hlp_walk.root,far,front,leafs=0;
    for(;;){
        /* the node of record 'at' and all behind it */
        if(at<=HLP_WALK_LAST){
            c=hlp_walk_nodes+at;
            if(clip){
                const int m0=c->box.middle[0],m1=c->box.middle[1],m2=c->box.middle[2],s0=c->box.size[0],s1=c->box.size[1],s2=c->box.size[2];
                const hlp_walk_plane *p=plane;
                unsigned left=clip,bit=1;
                do{
                    if(left&1u){
                        const unsigned m=HLP_WALK_MIDDLE(p)+HLP_WALK_UNSURE,r=HLP_WALK_REACH(p),in=m+r,out=m-r;
                        if(__builtin_expect((s0<0)|(in<=2u*HLP_WALK_UNSURE)|(out<=2u*HLP_WALK_UNSURE),0)){
                            const unsigned side=hlp_walk_side(p->plane,c->node->minmaxs);
                            if(!side)goto back;
                            if(side==2u)clip&=~bit;
                        }
                        else if((int)in<0)goto back;
                        else if((int)out>=0)clip&=~bit;
                    }
                    left>>=1;bit<<=1;p++;
                }while(left);
            }
            const unsigned type=c->type;
            float d;
            if(type<3)d=eye[type]-c->dist;
            else if(type==HLP_WALK_LEAF){
                const unsigned short *f=hlp_walk.list+c->first;
                for(unsigned n=c->count;n;n--)mark[*f++]=stamp;
                leafs++;
                if(hlp_efrags_used){
                    mleaf_t *leaf=(mleaf_t *)c->node;
                    if(event<end)*event++=(uintptr_t)leaf|1u;
                    else hlp_world_overflow=1;
                    if(leaf->efrags)gEngfuncs.R_StoreEfrags(&leaf->efrags,tr.realframecount);
                }
                goto back;
            }else{
                const hlp_walk_split *const n=c->split;
                d=eye[1]*n->normal[1];
                d=__builtin_fmaf(eye[0],n->normal[0],d);d=__builtin_fmaf(eye[2],n->normal[2],d);
                d-=n->dist;
            }
            /* d>=0, |d|>BACKFACE_EPSILON; the difference of equal numbers is +0 */
            const union {float f;unsigned u;} bits={d},least={BACKFACE_EPSILON};
            far=bits.u>>31^1u;
            front=(bits.u<<1)>(least.u<<1)?far?0:HLP_FACE_BACK:~0u; /* the faces seen from here */
            at=c->child[far^1u];
            if(at==HLP_WALK_NEW)at=hlp_walk_child(c,far^1u);
            if(at==HLP_WALK_NONE)goto faces;
            if(at==HLP_WALK_FULL||top==stack+HLP_WALK_DEPTH)return -1;
            top->node=c;top->clip=(unsigned char)clip;top->far=(unsigned char)far;top->front=(unsigned char)front;top++;
            continue;
        }
        if(at==HLP_WALK_FULL)return -1;
back:
        if(top==stack)break;
        top--;c=top->node;clip=top->clip;far=top->far;front=top->front;
faces:
        for(unsigned n=c->count,f=c->first;n;n--,f++){
            if(mark[f]!=stamp)continue;
            const unsigned k=kind[f];
            const hlp_walk_face *const w=face+f;
            msurface_t *const surf=surfaces+f;
            if((k&(HLP_FACE_BACK|HLP_FACE_ASK))!=front){
                if(!(k&HLP_FACE_ASK))continue;
                unsigned cut=0;
                for(unsigned i=0;clip>>i;i++)if(clip>>i&1u)cut|=1u<<(plane[i].plane-frustum->planes);
                surf->visframe=tr.framecount;
                if(R_CullSurface(surf,frustum,cut))continue;
            }else if(clip){
                const int m0=w->box.middle[0],m1=w->box.middle[1],m2=w->box.middle[2],s0=w->box.size[0],s1=w->box.size[1],s2=w->box.size[2];
                const hlp_walk_plane *p=plane;
                unsigned left=clip;
                do{
                    if(left&1u){
                        const int in=(int)(HLP_WALK_MIDDLE(p)+HLP_WALK_REACH(p)+HLP_WALK_UNSURE);
                        if(in<=(int)(2u*HLP_WALK_UNSURE)&&(in<0||hlp_walk_corner(p->plane,surf->info->mins,0)<p->plane->dist))goto next;
                    }
                    left>>=1;p++;
                }while(left);
            }
            if(event<end)*event++=(uintptr_t)surf;
            else hlp_world_overflow=1;
            if(k&HLP_FACE_SKY){surf->texturechain=skychain;skychain=surf;}
            else{
                texture_t *const t=w->texture;
                surf->texturechain=t->texturechain;t->texturechain=surf;
                if((k&HLP_FACE_DECAL)&&surf->pdecals)HLP_DecalFacesAdd(surf);
            }
next:;
        }
        at=c->child[far];
        if(at==HLP_WALK_NEW)at=hlp_walk_child(c,far);
    }
    hlp_world_event_count=(unsigned)(event-hlp_world_events);
    hlp_world_leafs=leafs;r_stats.c_world_leafs+=leafs;
    return 1;
}
/* The faces of a brush model, in the order of the file. R_SortBrushModelSurfaces
 * asks each one with R_CullSurface and HLP_GL_CullBrushBounds before the first is
 * drawn; here the side the eye is on comes from a table, and the short way knows
 * by itself whether a face is on the screen (pocket_gl_quick.inc). */
static __attribute__((noinline)) void hlp_model_face(cl_entity_t *e,msurface_t *fa,const float *mins,hlp_model_run *run)
{
    /* R_SortBrushModelSurfaces */
    if(FBitSet(fa->flags,SURF_DRAWTURB)){
        if(fa->plane->type!=PLANE_Z&&!FBitSet(e->curstate.effects,EF_WATERSIDES))return;
        if(mins[2]+1.0f>=fa->plane->dist)return;
    }
    const int cull=R_CullSurface(fa,&RI.frustum,RI.frustum.clipFlags);
    if(cull>=CULL_FRUSTUM)return;
    if(cull==CULL_VISIBLE&&!FBitSet(fa->flags,SURF_DRAWTURB)&&HLP_GL_CullBrushBounds(fa->info->mins,fa->info->maxs))return;
    if(cull==CULL_BACKSIDE&&(!FBitSet(fa->flags,SURF_DRAWTURB)||Mod_HaveLightmappedWater()))return;
    HLP_RenderModelSurface(fa,cull,run);
}
static const unsigned char *HLP_ModelFaceKinds(const model_t *m)
{
    _Static_assert(HLP_FACE_DECAL==8,"named in pocket_world_chain.inc");
    return hlp_walk.state>0&&hlp_walk.world==WORLDMODEL&&m->surfaces==hlp_walk.surfaces&&(unsigned)m->firstmodelsurface>=hlp_walk.own&&
        (unsigned)(m->firstmodelsurface+m->nummodelsurfaces)<=hlp_walk.faces?hlp_walk.kind+m->firstmodelsurface:NULL;
}
static int HLP_ModelFacesReady(const cl_entity_t *e,const model_t *m)
{
    return HLP_ModelFaceKinds(m)&&e->curstate.rendermode!=kRenderTransTexture&&
        glState.faceCull==GL_FRONT&&!r_nocull.value&&!FBitSet(RI.rvp.flags,RF_DRAW_OVERVIEW)&&
        !FBitSet(gp_host->features,ENGINE_QUAKE_COMPATIBLE)&&!HLP_MovingLights();
}
static void HLP_DrawModelFaces(cl_entity_t *e,const model_t *m,const float *mins,hlp_model_run *run)
{
    const unsigned first=(unsigned)m->firstmodelsurface;
    const unsigned char *kind=hlp_walk.kind+first;
    const hlp_walk_split *p=hlp_walk.plane+(first-hlp_walk.own);
    msurface_t *fa=WORLDMODEL->surfaces+first;
    const float eye[3]={tr.modelorg[0],tr.modelorg[1],tr.modelorg[2]};
    const int still=R_StaticEntity(e),flags=RI.frustum.clipFlags;
    for(int n=m->nummodelsurfaces;n>0;n--,kind++,p++,fa++){
        if(*kind&HLP_FACE_ASK){hlp_model_face(e,fa,mins,run);continue;}
        float d=eye[1]*p->normal[1];
        d=__builtin_fmaf(eye[0],p->normal[0],d);d=__builtin_fmaf(eye[2],p->normal[2],d);
        if(d-p->dist<=BACKFACE_EPSILON)continue;
        /* Its test leaves a pixel around the screen, GL_FrustumCullBox none: now
         * and then it draws a face of which nothing is to be seen. */
        if(HLP_ModelQuick(fa,run))continue;
        if(still&&flags&&GL_FrustumCullBox(&RI.frustum,fa->info->mins,fa->info->maxs,flags))continue;
        if(HLP_GL_CullBrushBounds(fa->info->mins,fa->info->maxs))continue;
        HLP_RenderSurfaceIn(fa,CULL_VISIBLE,run->fast,run->detail,&run->bound);
        HLP_GL_QuickCompare(fa);
    }
}
/* A walk that ran out of records leaves nothing behind. */
static __attribute__((noinline)) void hlp_walk_undo(void)
{
    for(int i=0;i<WORLDMODEL->numtextures;i++)
        if(WORLDMODEL->textures[i])WORLDMODEL->textures[i]->texturechain=NULL;
    skychain=NULL;
    HLP_DecalFacesBegin();
    hlp_world_event_count=hlp_world_leafs=hlp_world_overflow=0;
}
#ifdef HLP_CHECK_WORK
/* R_RecursiveWorldNode right behind the walk must find the same leaves and faces in the same order. */
static void R_RecursiveWorldNode(mnode_t *node,uint clipflags);
static __attribute__((noinline)) void hlp_walk_check(void)
{
    static uintptr_t mine[HLP_WORLD_EVENTS];
    static unsigned walks,wrong,faces;
    const unsigned n=hlp_world_event_count,leafs=hlp_world_leafs,over=hlp_world_overflow,seen=r_stats.c_world_leafs;
    if(!hlp_world_recording)return;
    memcpy(mine,hlp_world_events,n*sizeof *mine);
    hlp_walk_undo();r_stats.c_world_leafs=seen-leafs;
    R_RecursiveWorldNode(WORLDMODEL->nodes,RI.frustum.clipFlags);
    walks++;faces+=n;
    const int same=n==hlp_world_event_count&&leafs==hlp_world_leafs&&over==hlp_world_overflow&&!memcmp(mine,hlp_world_events,n*sizeof *mine);
    if(!same&&wrong++<20)
        gEngfuncs.Con_Printf("HLP_CHECK_WORK world walk differs: faces %u, should be %u; leaves %u, should be %u\n",n,hlp_world_event_count,leafs,hlp_world_leafs);
    if(!(walks&31u))gEngfuncs.Con_Printf("HLP_CHECK_WORK world walks %u, faces %u, records %u; wrong %u\n",walks,faces,hlp_walk.nodes,wrong);
    /* the picture is to come from the walk */
    hlp_walk_undo();r_stats.c_world_leafs=seen-leafs;hlp_walk_view();
}
#endif
static int HLP_WorldClusters(void)
{
    if(!hlp_cluster_cv)hlp_cluster_cv=gEngfuncs.pfnGetCvarPointer("gl_pocket_clusters");
    if(!hlp_cluster_cv)hlp_cluster_cv=gEngfuncs.Cvar_Get("gl_pocket_clusters","1",0,"compiled PVS surface clusters");
    if(!hlp_cluster_cv->value||R_HasEnabledVBO()||!R_StaticEntity(RI.currententity)||FBitSet(RI.rvp.flags,RF_DRAW_OVERVIEW))return 0;
    if(r_nocull.value||glState.faceCull!=GL_FRONT||RI.currententity->curstate.frame)return 0;
    if(!hlp_walk.state||hlp_walk.world!=WORLDMODEL||hlp_walk.surfaces!=WORLDMODEL->surfaces)HLP_WalkLevel();
    if(hlp_walk.state<0)return 0;
    for(;;){
        const int fresh=!hlp_walk.nodes||hlp_walk.visframe!=(unsigned)tr.visframecount;
        if(fresh){
            hlp_walk.nodes=hlp_walk.splits=0;hlp_walk.visframe=(unsigned)tr.visframecount;
            hlp_walk.root=hlp_walk_add(WORLDMODEL->nodes);
        }
        const int done=hlp_walk_view();
        if(!done)return 0;
        if(done>0){
#ifdef HLP_CHECK_WORK
            hlp_walk_check();
#endif
            HLP_DecalFacesDone();return 1;
        }
        /* The records of other directions may have used them up: once more without. */
        hlp_walk_undo();
        hlp_walk.nodes=0;
        if(fresh)return 0;
    }
}
