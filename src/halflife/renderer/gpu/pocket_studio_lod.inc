/* SPDX-License-Identifier: GPL-3.0-or-later
 * Included by gl_studio.c. Build once from resident models during R_NewMap;
 * never simplify, allocate or access files in the frame's draw path. */
#include "pocket_studio_lod_data.h"
#include "pocket_lod_policy.h"
#define HLP_LOD_SLOTS 192u
#define HLP_LOD_BUDGET (1536u*1024u)
static struct {
    const studiohdr_t *header;
    const mstudiomodel_t *part;
    hlp_studio_lod_data *level[2];
} hlp_studio_lods[HLP_LOD_SLOTS];
static unsigned hlp_lod_count,hlp_lod_bytes;
static unsigned hlp_lod_busy;
static cvar_t *hlp_lod_cv;
static unsigned hlp_lod_draws[3];
static struct {const cl_entity_t *entity;const studiohdr_t *model;unsigned level;} hlp_lod_history[128];
extern void HLP_GL_StudioRigPreload(const float *,const unsigned char *,unsigned,unsigned);
static void HLP_StudioPreloadRig(const studiohdr_t *h,const mstudiomodel_t *m)
{
    if((h->flags&STUDIO_HAS_BONEWEIGHTS)||m->numverts<32||m->numverts>16384||
        m->vertindex<0||m->vertindex>h->length||m->vertinfoindex<0||m->vertinfoindex>h->length||
        (unsigned)(h->length-m->vertindex)/12u<(unsigned)m->numverts||h->length-m->vertinfoindex<m->numverts)return;
    HLP_GL_StudioRigPreload((const float *)((const byte *)h+m->vertindex),
        (const byte *)h+m->vertinfoindex,m->numverts,h->numbones);
}

void HLP_GL_StudioLODInit(void)
{ hlp_lod_cv=gEngfuncs.Cvar_Get("gl_pocket_lod","1",0,"distance-based character meshes"); }
int HLP_GL_StudioLODReclaimable(void){return hlp_lod_bytes&&!hlp_lod_busy;}
unsigned HLP_GL_StudioLODBytes(void){return hlp_lod_bytes;}
void HLP_GL_ReleaseStudioLOD(void)
{
    extern void HLP_GL_InvalidateStudioCommands(void);
    HLP_GL_InvalidateStudioCommands();
    for(unsigned i=0;i<hlp_lod_count;i++)for(unsigned j=0;j<2;j++)HLP_StudioLODDestroy(hlp_studio_lods[i].level[j]);
    memset(hlp_studio_lods,0,sizeof hlp_studio_lods);
    hlp_lod_count=hlp_lod_bytes=0;
    memset(hlp_lod_history,0,sizeof hlp_lod_history);
}
void HLP_GL_PrepareStudioLOD(void)
{
    if(!hlp_lod_cv)HLP_GL_StudioLODInit();
    /* Bounds preloading can request shared-arena space. A reclaimer must
     * not discard this table while a new entry is only partly constructed. */
    hlp_lod_busy++;
    /* Leave a contiguous MiB for world packets and gameplay allocations.
     * Otherwise successful optional LODs can strand the first frame on the
     * uncached world path. Small-memory levels simply retain full models. */
    void *reserve=hlp_lod_cv->value?hlp_zone_pool_malloc(1024u*1024u,"Pocket GPU cache"):NULL;
    unsigned source_triangles=0,level_triangles[2]={0,0};
    for(int i=1;i<gp_cl->nummodels&&hlp_lod_count<HLP_LOD_SLOTS;i++){
        model_t *model=gp_cl->models[i];
        if(!model||model->type!=mod_studio||!model->cache.data||
            !Q_strncmp(model->name,"models/v_",9)||!Q_strncmp(model->name,"models/p_",9)||
            !Q_strncmp(model->name,"models/w_",9))continue;
        studiohdr_t *h=model->cache.data;
        if(h->numbones<8||h->numbodyparts<1||h->numbodyparts>MAXSTUDIOBODYPARTS||
            h->bodypartindex<0||h->bodypartindex>h->length||
            (unsigned)(h->length-h->bodypartindex)/sizeof(mstudiobodyparts_t)<(unsigned)h->numbodyparts)continue;
        mstudiobodyparts_t *parts=(void *)((byte *)h+h->bodypartindex);
        for(int j=0;j<h->numbodyparts;j++){
            if(parts[j].nummodels<1||parts[j].nummodels>MAXSTUDIOMODELS||parts[j].modelindex<0||
                parts[j].modelindex>h->length||(unsigned)(h->length-parts[j].modelindex)/sizeof(mstudiomodel_t)<(unsigned)parts[j].nummodels)continue;
            mstudiomodel_t *sub=(void *)((byte *)h+parts[j].modelindex);
            for(int k=0;k<parts[j].nummodels&&hlp_lod_count<HLP_LOD_SLOTS;k++){
                HLP_StudioPreloadRig(h,sub+k);
                if(!reserve||sub[k].numverts<48)continue;
                typeof(hlp_studio_lods[0]) *entry=hlp_studio_lods+hlp_lod_count;
                entry->header=h;entry->part=sub+k;
                for(unsigned l=0;l<2;l++){
                    entry->level[l]=HLP_StudioLODCreate(h,sub+k,l?6.0f:3.0f,l?4:2,HLP_LOD_BUDGET-hlp_lod_bytes);
                    if(entry->level[l]){
                        hlp_studio_lod_data *data=entry->level[l];hlp_lod_bytes+=data->header.length;
                        HLP_StudioPreloadRig(&data->header,&data->model);
                        mstudiomesh_t *meshes=(void *)((byte *)data+data->model.meshindex);
                        for(int m=0;m<data->model.nummesh;m++)level_triangles[l]+=meshes[m].numtris;
                    }
                }
                if(entry->level[0]||entry->level[1]){
                    mstudiomesh_t *meshes=(void *)((byte *)h+sub[k].meshindex);
                    unsigned original=0;
                    for(int m=0;m<sub[k].nummesh;m++)original+=meshes[m].numtris;
                    source_triangles+=original;
                    for(unsigned l=0;l<2;l++)if(!entry->level[l])level_triangles[l]+=original;
                    hlp_lod_count++;
                }
            }
        }
    }
    hlp_zone_free(reserve);
    if(hlp_lod_cv->value>1)gEngfuncs.Con_Printf("HLP_STUDIO_LOD parts=%u bytes=%u triangles=%u/%u/%u\n",
        hlp_lod_count,hlp_lod_bytes,source_triangles,level_triangles[0],level_triangles[1]);
    hlp_lod_busy--;
}

static hlp_studio_lod_data *HLP_StudioLODSelect(void)
{
    if(!hlp_lod_cv||!hlp_lod_cv->value||!RI.currententity||!RI.currentmodel||
        r_shadows.value||RI.currententity->curstate.renderfx!=kRenderFxNone||
        g_nForceFaceFlags||RI.currententity->curstate.rendermode!=kRenderNormal||
        RI.currententity->curstate.scale>1.0f||RI.currententity->curstate.scale<0.0f)return NULL;
    vec3_t delta;VectorSubtract(RI.currententity->origin,RI.rvp.vieworigin,delta);
    float depth=DotProduct(delta,RI.vforward);
    /* The model-wide box includes every animation (including long scripted
     * moves). Use the complete current sequence box, as the studio renderer
     * does, so a stationary character is not treated as hundreds of units wide. */
    unsigned sequence=RI.currententity->curstate.sequence;
    if(!m_pStudioHeader||sequence>=(unsigned)m_pStudioHeader->numseq||
        m_pStudioHeader->seqindex<0||m_pStudioHeader->seqindex>m_pStudioHeader->length||
        (unsigned)(m_pStudioHeader->length-m_pStudioHeader->seqindex)/sizeof(mstudioseqdesc_t)<=sequence)return NULL;
    const mstudioseqdesc_t *seq=(const void *)((const byte *)m_pStudioHeader+m_pStudioHeader->seqindex);
    seq+=sequence;
    float radius=0.0f,span=0.0f;
    for(unsigned k=0;k<3;k++){
        float r=Q_max(fabsf(seq->bbmin[k]),fabsf(seq->bbmax[k]));
        radius+=r*r;span=Q_max(span,seq->bbmax[k]-seq->bbmin[k]);
    }
    depth-=sqrtf(radius);
    /* The same models at every resolution, as at 320x240. */
    float focal=fabsf(RI.projectionMatrix[0][0])*(float)RI.rvp.viewport[2]*0.5f*(320.0f/gpGlobals->width);
    /* Hysteresis is indexed by entity identity, not frame parity. Switching
     * to finer geometry is immediate; reducing detail needs a 12.5% margin. */
    unsigned index=(unsigned)RI.currententity->index&127u;
    if(hlp_lod_history[index].entity!=RI.currententity||hlp_lod_history[index].model!=m_pStudioHeader){
        hlp_lod_history[index].entity=RI.currententity;hlp_lod_history[index].model=m_pStudioHeader;hlp_lod_history[index].level=0;
    }
    unsigned level=HLP_LODLevel(depth,span,focal,hlp_lod_history[index].level);
    hlp_lod_history[index].level=level;
    if(!level)return NULL;
    level--;
    for(unsigned i=0;i<hlp_lod_count;i++)if(hlp_studio_lods[i].header==m_pStudioHeader&&hlp_studio_lods[i].part==m_pSubModel){
        hlp_studio_lod_data *data=hlp_studio_lods[i].level[level];
        if(!data&&level)data=hlp_studio_lods[i].level[0];
        if(data)hlp_lod_draws[level+1]++;
        return data;
    }
    return NULL;
}

void HLP_GL_StudioLODStats(void)
{gEngfuncs.Con_Printf("HLP_STUDIO_LOD_DRAWS full=%u medium=%u far=%u\n",hlp_lod_draws[0],hlp_lod_draws[1],hlp_lod_draws[2]);}
