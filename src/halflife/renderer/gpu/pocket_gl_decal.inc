/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copies of decal textures with the light of one face in them, so that a decal
 * can be drawn AFTER the lighting of the face it sits on. Then neither that
 * face nor its neighbours need a second pass for the decal's sake
 * (pocket_world_chain.inc, "Late decals", decides face by face).
 *
 * Decals of the game are one colour with an alpha plane. Three classes:
 *  - black (bullet holes, scorch marks, cracks, dents): the light multiplies
 *    nothing, the texture itself is right on a lit face;
 *  - one other colour (blood, rust, moss, signs): the colour times the luxel is
 *    constant within a luxel, and the decal's axes are those of the luxels. The
 *    copy is a grid of such cells; the alpha plane is that of the original;
 *  - anything else keeps the old order: drawn before the lightmap pass.
 * The product is that of the lightmap unit (hlp_fragment_blend mode 4 with the
 * premultiplied luxel), so decal and face get the same light.
 *
 * A copy lives in the fast tier only, sent with 0x67 before the draws that
 * sample it. The slot remembers the colour of every cell: when the light
 * changes (a flickering style, a moving light) only the cells whose colour
 * became another one are sent. The colours are dark and have five or six bits,
 * so that is a small part. The fast tier has no free: memory stays with its
 * slot and is used again for a decal that fits.
 */
#define HLP_DECAL_SLOTS 128u              /* as many as the engine has decals */
#define HLP_DECAL_CELLS 128u               /* of one copy */
#define HLP_DECAL_LINES 18u                /* cells along one axis */
#define HLP_DECAL_WIDTH 256u               /* texels in a row, at most */
#define HLP_DECAL_FAST_BYTES (1024u*1024u) /* at most this much fast memory ... */
#define HLP_DECAL_FAST_LEAVE (1024u*1024u) /* ... and only while more than this stays free */
#define HLP_DECAL_FRAME_TEXELS 8192u       /* of new copies per frame (the first one always fits) */
typedef struct {
    hlp_decal_key key;
    uint32_t off,cap,used,page_gen,light_sig;
    GLuint tex;                            /* 0: none yet */
    uint16_t pass,colour,width;
    uint8_t filled,cols,rows;
    uint8_t lx[HLP_DECAL_LINES],ly[HLP_DECAL_LINES];             /* luxel of each column and row of cells */
    uint16_t x[HLP_DECAL_LINES+1u],y[HLP_DECAL_LINES+1u];        /* first texel of each, and the end */
    uint16_t cell[HLP_DECAL_CELLS];
} hlp_decal_slot;
static hlp_decal_slot hlp_decal_slots[HLP_DECAL_SLOTS];
static const void *hlp_decal_owner[HLP_DECAL_SLOTS]; /* slots[].key.decal, for a short search */
static uint32_t hlp_decal_epoch,hlp_decal_fast_used,hlp_decal_frame,hlp_decal_frame_texels;
static uint32_t hlp_decal_row[HLP_DECAL_WIDTH/2u];
static int hlp_decal_sent;

/* Forget every copy. Their texture records share texels and alpha plane with
 * the originals: they are cleared here, before an original can be freed. */
static void hlp_decal_reset(void)
{
    for(unsigned i=0;i<HLP_DECAL_SLOTS;i++)
        if(hlp_decal_slots[i].tex)memset(&ofgl_tex[hlp_decal_slots[i].tex],0,sizeof ofgl_tex[0]);
    memset(hlp_decal_slots,0,sizeof hlp_decal_slots);
    memset(hlp_decal_owner,0,sizeof hlp_decal_owner);
    hlp_decal_fast_used=0;hlp_decal_epoch=OFQ2_FastEpoch();
}
/* The texture is about to be freed or written again. */
static void hlp_decal_drop(unsigned texnum)
{
    for(unsigned i=0;i<HLP_DECAL_SLOTS;i++){
        hlp_decal_slot *s=&hlp_decal_slots[i];
        if(!s->tex||!hlp_decal_owner[i]||(unsigned)s->key.texnum!=texnum)continue;
        memset(&ofgl_tex[s->tex],0,sizeof ofgl_tex[0]);
        s->tex=0;s->filled=0;s->key.decal=hlp_decal_owner[i]=NULL;
    }
}
static ofgl_tex_t *hlp_decal_image(int texnum)
{
    if(texnum<=0||texnum>=OFGL_MAX_TEX)return NULL;
    ofgl_tex_t *t=&ofgl_tex[texnum];
    return t->texels&&t->alpha&&t->has_alpha&&!t->dynamic&&!t->degraded?t:NULL;
}
/* 0 not to be drawn on a lit face, 1 black, 2 one other colour. Asked once per
 * decal; the answer for a texture is kept under its version, which no other
 * texture and no later content of this one has. */
int HLP_GL_DecalClass(int texnum)
{
    static struct {uint32_t version;int class;} known[32];
    const ofgl_tex_t *t=hlp_decal_image(texnum);
    if(!t)return 0;
    const unsigned at=t->version%32u;
    if(known[at].version==t->version&&t->version)return known[at].class;
    unsigned colour=0,several=0;
    for(uint32_t i=0,n=(uint32_t)t->w*t->h;i<n&&!several;i++){
        const unsigned c=t->texels[i];
        if(!c||c==colour)continue;     /* 0: alpha 0 */
        several=colour;colour=c;
    }
    known[at].version=t->version;
    return known[at].class=several?0:colour<=1u?1:2; /* 1 is the port's opaque black */
}
int HLP_GL_DecalLate(void)
{
    return hlp_lm_usable()&&!(((1u<<6)|(1u<<8))>>((unsigned)hlp_light_cv->value&31u)&1u); /* 6 and 8: decals before the lightmap pass */
}
/* The copy of this decal on this face: a handle, or 0 (HLP_GL_DecalMake).
 * last: the handle this decal had before, any value is allowed. */
int HLP_GL_DecalFind(const hlp_decal_key *k,int last)
{
    if(hlp_decal_epoch!=OFQ2_FastEpoch())hlp_decal_reset();
    const int known=(unsigned)last-1u<HLP_DECAL_SLOTS&&hlp_decal_owner[last-1]==k->decal;
    for(unsigned i=known?(unsigned)last-1u:0u;i<HLP_DECAL_SLOTS;i++){
        if(hlp_decal_owner[i]!=k->decal)continue;
        hlp_decal_slot *s=&hlp_decal_slots[i];
        if(s->key.surface==k->surface&&s->key.texnum==k->texnum&&s->key.dx==k->dx&&s->key.dy==k->dy&&
           s->key.scale==k->scale&&s->key.page==k->page){
            s->used=hlp_texture_frame;
            return (int)i+1;
        }
        hlp_decal_owner[i]=NULL;s->key.decal=NULL;s->filled=0; /* the decal was used again elsewhere */
        break;
    }
    return 0;
}
/* Fast memory for the slot. Its own, or that of a slot not used for a while. */
static int hlp_decal_memory(hlp_decal_slot *s,uint32_t bytes)
{
    if(s->cap>=bytes)return 1;
    if(!s->cap&&hlp_decal_fast_used+bytes<=HLP_DECAL_FAST_BYTES&&OFQ2_FastFree()>=bytes+HLP_DECAL_FAST_LEAVE){
        uint32_t off=OFQ2_FastAlloc(bytes);
        if(off!=~0u){s->off=off;s->cap=bytes;hlp_decal_fast_used+=bytes;return 1;}
    }
    hlp_decal_slot *v=NULL;
    for(unsigned i=0;i<HLP_DECAL_SLOTS;i++){
        hlp_decal_slot *o=&hlp_decal_slots[i];
        if(o==s||o->cap<bytes||(hlp_decal_owner[i]&&hlp_texture_frame-o->used<2u))continue;
        if(!v||o->used<v->used)v=o;
    }
    if(!v)return 0;
    const uint32_t off=s->off,cap=s->cap;
    s->off=v->off;s->cap=v->cap;v->off=off;v->cap=cap;v->filled=0;
    hlp_decal_owner[v-hlp_decal_slots]=NULL;v->key.decal=NULL;
    return 1;
}
/* Cells along one axis for the texels [from, to). 0: too many. */
static unsigned hlp_decal_lines(uint8_t *luxel,uint16_t *at,unsigned from,unsigned to,float start,float step,int lo,int hi)
{
    unsigned n=0;
    for(unsigned x=from;x<to;x++){
        int l=(int)floorf(start+((float)x+0.5f)*step);
        l=l<lo?lo:l>hi?hi:l;
        if(n&&luxel[n-1u]==(uint8_t)l)continue;
        if(n==HLP_DECAL_LINES)return 0;
        luxel[n]=(uint8_t)l;at[n++]=(uint16_t)x;
    }
    at[n]=(uint16_t)to;
    return n;
}
/* A place for a copy (HLP_GL_DecalFind answered 0). Nothing is sent yet.
 * Returns a handle, or 0: not in this frame, or not at all. */
int HLP_GL_DecalMake(const hlp_decal_key *k,const hlp_decal_map *m)
{
    if(hlp_decal_frame!=hlp_texture_frame){hlp_decal_frame=hlp_texture_frame;hlp_decal_frame_texels=0;}
    ofgl_tex_t *src=hlp_decal_image(k->texnum);
    if(!src||!hlp_lm_page_texture(k->page)||!hlp_upload_cmd()||hlp_lm_x1)return 0;
    const unsigned w=src->w,h=src->h;
    /* The texels its polygon can reach, and two more on every side. */
    int x0=(int)floorf(m->smin*(float)w)-2,x1=(int)ceilf(m->smax*(float)w)+2;
    int y0=(int)floorf(m->tmin*(float)h)-2,y1=(int)ceilf(m->tmax*(float)h)+2;
    if(x0<0)x0=0;if(y0<0)y0=0;if(x1>(int)w)x1=(int)w;if(y1>(int)h)y1=(int)h;
    x0&=~1;x1=(x1+1)&~1; /* whole words */
    if(w>HLP_DECAL_WIDTH||(w&1u)||x1<=x0||y1<=y0)return 0;
    const uint32_t texels=(uint32_t)(x1-x0)*(uint32_t)(y1-y0);
    if(hlp_decal_frame_texels&&hlp_decal_frame_texels+texels>HLP_DECAL_FRAME_TEXELS)return 0;
    /* The original's planes must be in the fast tier: the copy uses its alpha. */
    if(!src->gtex_valid){
        ((uintptr_t *)src->alpha)[-1]=HLP_GPU_TexCreateAlphaPair(&src->gtex,src->texels,src->alpha,src->w,src->h);
        src->gtex_valid=1;
    }
    if(!OFQ2_TexIsFast(&src->gtex))return 0;
    /* A free slot, or the one unused for longest. */
    unsigned at=0;
    for(unsigned i=1;i<HLP_DECAL_SLOTS&&hlp_decal_owner[at];i++)
        if(!hlp_decal_owner[i]||hlp_decal_slots[i].used<hlp_decal_slots[at].used)at=i;
    hlp_decal_slot *s=&hlp_decal_slots[at];
    if(hlp_decal_owner[at]&&hlp_texture_frame-s->used<2u)return 0;
    s->filled=0;hlp_decal_owner[at]=NULL;s->key.decal=NULL;
    const unsigned cols=hlp_decal_lines(s->lx,s->x,(unsigned)x0,(unsigned)x1,m->s0,m->ds/(float)w,m->x0,m->x1);
    const unsigned rows=hlp_decal_lines(s->ly,s->y,(unsigned)y0,(unsigned)y1,m->t0,m->dt/(float)h,m->y0,m->y1);
    if(!cols||!rows||cols*rows>HLP_DECAL_CELLS||!hlp_decal_memory(s,w*h*2u))return 0;
    if(!s->tex){
        GLuint id=0;ofgl_GenTextures(1,&id);
        if(!id)return 0;
        s->tex=id;
    }
    s->cols=(uint8_t)cols;s->rows=(uint8_t)rows;s->width=(uint16_t)w;s->colour=1;
    for(uint32_t i=0;i<w*h;i++)if(src->texels[i]){s->colour=src->texels[i];break;}
    s->key=*k;hlp_decal_owner[at]=k->decal;s->used=hlp_texture_frame;
    hlp_decal_frame_texels+=texels;
    /* A texture record of its own: the copy's colours, the original's alpha. */
    ofgl_tex_t *t=&ofgl_tex[s->tex];
    memset(t,0,sizeof *t);
    t->allocated=1;t->w=src->w;t->h=src->h;t->wrap_s=src->wrap_s;t->wrap_t=src->wrap_t;
    t->texels=src->texels;t->alpha=src->alpha;t->has_alpha=src->has_alpha;t->partial_alpha=src->partial_alpha;
    t->alpha_not_opaque=src->alpha_not_opaque;t->alpha_partial=src->alpha_partial;
    OFQ2_TexSetFast(&t->gtex,s->off,t->w,t->h);t->gtex_valid=1;t->version=++hlp_texture_version;
    hlp_gc_stat[27]++;
    return (int)at+1;
}
/* Bring the copy to the face's present luxels. light_sig: a value that changes
 * with them. Returns the copy's GL texture. HLP_GL_DecalFlush follows the last
 * update, before the first draw. */
int HLP_GL_DecalUpdate(int handle,unsigned light_sig)
{
    hlp_decal_slot *s=&hlp_decal_slots[handle-1];
    const ofgl_tex_t *page=hlp_lm_page_texture(s->key.page);
    const uint16_t pass=hlp_lm_pass_colour();
    if(!page||(s->filled&&s->light_sig==light_sig&&s->page_gen==page->lm_gen&&s->pass==pass))return (int)s->tex;
    const unsigned mr=(pass>>11)+1u,mg=((pass>>5)&63u)+1u;
    const unsigned cr=s->colour>>11,cg=(s->colour>>5)&63u,cb=s->colour&31u,cols=s->cols;
    uint16_t *cell=s->cell,*row=(uint16_t *)hlp_decal_row;
    for(unsigned j=0;j<s->rows;j++,cell+=cols){
        const uint16_t *lux=page->texels+(size_t)s->ly[j]*HLP_LM_PAGE;
        unsigned first=cols,last=0;
        for(unsigned i=0;i<cols;i++){
            const uint16_t v=hlp_lm_premultiply(lux[s->lx[i]],mr,mg);
            unsigned c=(hlp_fragment_blend(v>>11,cr,31u,4u,255u)<<11)|(hlp_fragment_blend((v>>5)&63u,cg,63u,4u,255u)<<5)|
                hlp_fragment_blend(v&31u,cb,31u,4u,255u);
            if(!c)c=1;
            if(s->filled&&cell[i]==c)continue;
            cell[i]=(uint16_t)c;
            if(first==cols)first=i;
            last=i;
        }
        if(first==cols)continue;
        const unsigned x0=s->x[first]&~1u,x1=(s->x[last+1u]+1u)&~1u;
        for(unsigned i=first?first-1u:0u;i<cols&&s->x[i]<x1;i++)
            for(unsigned x=s->x[i];x<s->x[i+1u];x++)row[x]=cell[i];
        for(unsigned y=s->y[j];y<s->y[j+1u];y++)
            HLP_GPU_FastUpload(s->off+2u*(y*s->width+x0),row+x0,2u*(x1-x0),0);
        hlp_gc_stat[28]+=(uint32_t)(s->y[j+1u]-s->y[j])*(x1-x0)/2u;
        hlp_decal_sent=1;
    }
    s->filled=1;s->light_sig=light_sig;s->page_gen=page->lm_gen;s->pass=pass;
    return (int)s->tex;
}
void HLP_GL_DecalFlush(void)
{
    if(!hlp_decal_sent)return;
    hlp_decal_sent=0;ofgl_gpu_pending=1;
    if(!hlp_upload_finish()){OFQ2_TextureCacheFlush();hlp_gc_stat[2]++;}
}
