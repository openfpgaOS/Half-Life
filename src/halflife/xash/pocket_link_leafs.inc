/* SPDX-License-Identifier: GPL-3.0-or-later
 * The world BSP is immutable between SV_ClearWorld calls. Entity bounds
 * still come from the live SetAbsBox callback on every link. Cache only the
 * deterministic BSP query, never an entity's mutable visibility state. */
static void SV_FindTouchedLeafs(edict_t *,model_t *,mnode_t *,int *);
static struct {
    uint32_t bounds[6];
    model_t *model;
    int flags,count,headnode;
    unsigned bytes;
    int leafs[MAX_ENT_LEAFS_32];
} hlp_link_leafs[64];

static void HLP_LinkLeafs(edict_t *ent,model_t *mod,mnode_t *node,int *headnode)
{
    /* Only the root query with fresh output state is memoized. */
    if(node!=mod->nodes||ent->num_leafs||*headnode!=-1){
        SV_FindTouchedLeafs(ent,mod,node,headnode);return;
    }
    uint32_t bounds[6];
    memcpy(bounds,ent->v.absmin,3*sizeof(float));
    memcpy(bounds+3,ent->v.absmax,3*sizeof(float));
    unsigned h=(bounds[0]*2654435761u)^(bounds[1]*2246822519u)^bounds[2];
    h^=(bounds[3]*3266489917u)^bounds[4]^bounds[5];h=(h^(h>>16))&63u;
    typeof(hlp_link_leafs[0]) *cached=hlp_link_leafs+h;
    if(cached->model==mod&&cached->flags==mod->flags&&
       !memcmp(cached->bounds,bounds,sizeof bounds)){
        ent->num_leafs=cached->count;*headnode=cached->headnode;
        memcpy(ent->leafnums32,cached->leafs,cached->bytes);
        return;
    }
    SV_FindTouchedLeafs(ent,mod,node,headnode);
    cached->model=mod;cached->flags=mod->flags;
    memcpy(cached->bounds,bounds,sizeof bounds);
    cached->count=ent->num_leafs;cached->headnode=*headnode;
    unsigned count=ent->num_leafs,large=FBitSet(mod->flags,MODEL_QBSP2);
    unsigned limit=MAX_ENT_LEAFS(large);
    if(count>limit)count=limit;
    cached->bytes=count*(large?sizeof(int):sizeof(short));
    /* Untouched tail bytes belong to the entity, not to this query. */
    memcpy(cached->leafs,ent->leafnums32,cached->bytes);
}
