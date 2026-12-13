/* SPDX-License-Identifier: GPL-3.0-or-later
 * Compile the current PVS to a compact traversal program. Invisible branches
 * never enter the program; plane decisions, frustum tests, marks, efrags and
 * texture-chain order remain live. Unlike the exact-camera event cache this
 * survives camera movement within the same PVS. It also records exact-view
 * events so a stationary camera uses the cheaper ordered replay. The two
 * bounded caches together use the original event arena's storage budget.
 */
#define HLP_CLUSTER_NONE 65535u
static unsigned hlp_cluster_count,hlp_cluster_vis,hlp_cluster_root;
static model_t *hlp_cluster_world;
static cvar_t *hlp_cluster_cv;
static unsigned hlp_cluster_compile(mnode_t *node)
{
    if(node->contents==CONTENTS_SOLID||node->visframe!=tr.visframecount)return HLP_CLUSTER_NONE;
    if(hlp_cluster_count==HLP_WORLD_EVENTS/2){hlp_cluster_ready=-1;return HLP_CLUSTER_NONE;}
    unsigned index=hlp_cluster_count++;hlp_world_cluster *c=hlp_world_storage.clusters+index;
    c->node=node;
    if(node->contents>=0){
        c->children[0]=hlp_cluster_compile(node_child(node,0,WORLDMODEL));
        c->children[1]=hlp_cluster_compile(node_child(node,1,WORLDMODEL));
    }
    return index;
}
static void hlp_cluster_draw(unsigned index,uint clipflags)
{
    while(index!=HLP_CLUSTER_NONE){
        const hlp_world_cluster *c=hlp_world_storage.clusters+index;
        mnode_t *node=c->node;
        if(clipflags&&!r_nocull.value)for(int i=0;i<6;i++){
            if(!(clipflags&BIT(i)))continue;
            int clipped=BOX_ON_PLANE_SIDE(node->minmaxs,node->minmaxs+3,&RI.frustum.planes[i]);
            if(clipped==2)return;
            if(clipped==1)clipflags&=~BIT(i);
        }
        if(node->contents<0){
            mleaf_t *leaf=(mleaf_t *)node;
            HLP_WorldRecord(leaf,1);
            for(int i=0;i<leaf->nummarksurfaces;i++)leaf->firstmarksurface[i]->visframe=tr.framecount;
            if(leaf->efrags)gEngfuncs.R_StoreEfrags(&leaf->efrags,tr.realframecount);
            r_stats.c_world_leafs++;return;
        }
        int side=PlaneDiff(tr.modelorg,node->plane)>=0.0f?0:1;
        if(c->children[side]!=HLP_CLUSTER_NONE)hlp_cluster_draw(c->children[side],clipflags);
        int first=node_firstsurface(node,WORLDMODEL),count=node_numsurfaces(node,WORLDMODEL);
        for(int i=first;i<first+count;i++){
            msurface_t *surf=&WORLDMODEL->surfaces[i];
            if(R_CullSurface(surf,&RI.frustum,clipflags))continue;
            HLP_WorldRecord(surf,0);
            if(surf->flags&SURF_DRAWSKY){surf->texturechain=skychain;skychain=surf;}
            else {
                surf->texturechain=surf->texinfo->texture->texturechain;surf->texinfo->texture->texturechain=surf;
                if(surf->pdecals)HLP_DecalFacesAdd(surf);
            }
        }
        index=c->children[!side];
    }
}
static int HLP_WorldClusters(void)
{
    if(!hlp_cluster_cv)hlp_cluster_cv=gEngfuncs.pfnGetCvarPointer("gl_pocket_clusters");
    if(!hlp_cluster_cv)hlp_cluster_cv=gEngfuncs.Cvar_Get("gl_pocket_clusters","1",0,"compiled PVS surface clusters");
    if(!hlp_cluster_cv->value||R_HasEnabledVBO()||!R_StaticEntity(RI.currententity)||FBitSet(RI.rvp.flags,RF_DRAW_OVERVIEW))return 0;
    if(!hlp_cluster_ready||hlp_cluster_world!=WORLDMODEL||hlp_cluster_vis!=(unsigned)tr.visframecount){
        hlp_cluster_count=0;hlp_cluster_ready=1;hlp_cluster_world=WORLDMODEL;hlp_cluster_vis=tr.visframecount;
        hlp_cluster_root=hlp_cluster_compile(WORLDMODEL->nodes);
    }
    if(hlp_cluster_ready<0)return 0;
    hlp_cluster_draw(hlp_cluster_root,RI.frustum.clipFlags);HLP_DecalFacesDone();return 1;
}
