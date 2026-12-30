/* SPDX-License-Identifier: GPL-3.0-or-later
 * New luxels for a face whose light style changed (pocket_world_chain.inc
 * HLP_StyleLight). Included by of_gl1.c behind ofgl_upload_pixels.
 *
 * What R_BuildLightMap, GL_Bind, glTexSubImage2D and GL_Bind leave behind,
 * bit for bit, but straight from the samples to the page's 565 texels, and
 * from pocket_light_levels.inc when the lamp has had this level before. The
 * bound texture stays, so the batch of faces that share it goes on: none of
 * them is drawn from these luxels.
 */
#define HLP_STYLE_LUXELS 1024u
static void hlp_style_build(uint16_t *d,const hlp_style_face *f,unsigned n)
{
    const uint16_t *restrict gamma=f->gamma;
    const uint8_t *a=f->samples,*b=a+3u*n,*c=b+3u*n,*e=c+3u*n;
    unsigned styles=0;
    while(styles<4u&&f->value[styles]>=0)styles++;
    const unsigned va=(unsigned)f->value[0],vb=styles>1?(unsigned)f->value[1]:0;
    const unsigned vc=styles>2?(unsigned)f->value[2]:0,ve=styles>3?(unsigned)f->value[3]:0;
    for(unsigned i=0;i<n;i++,a+=3){
        unsigned red=a[0]*va,green=a[1]*va,blue=a[2]*va;
        if(styles>1){red+=b[0]*vb;green+=b[1]*vb;blue+=b[2]*vb;b+=3;}
        if(styles>2){red+=c[0]*vc;green+=c[1]*vc;blue+=c[2]*vc;c+=3;}
        if(styles>3){red+=e[0]*ve;green+=e[1]*ve;blue+=e[2]*ve;e+=3;}
        /* the light scale of the overbright pass: 256 of 16384 */
        red>>=6;green>>=6;blue>>=6;
        if(red>1023u)red=1023u;
        if(green>1023u)green=1023u;
        if(blue>1023u)blue=1023u;
        /* ten bits of gamma to eight, and those to five or six */
        const unsigned colour=((gamma[red]&0x3e0u)<<6)|((gamma[green]&0x3f0u)<<1)|((gamma[blue]&0x3e0u)>>5);
        d[i]=(uint16_t)(colour?colour:1u); /* 0 is the colour key */
    }
}
/* 0: nothing changed, the caller goes the long way. */
int HLP_GL_StyleLuxels(const hlp_style_face *f)
{
    if(!hlp_short(4)||f->texnum<=0||f->texnum>=OFGL_MAX_TEX)return 0;
    ofgl_tex_t *t=&ofgl_tex[f->texnum];
    const unsigned x=(unsigned)f->x,y=(unsigned)f->y,w=(unsigned)f->w,h=(unsigned)f->h,n=w*h;
    if(!t->texels||t->degraded||x+w>t->w||y+h>t->h||!n||n>HLP_STYLE_LUXELS)return 0;
    /* A draw of this frame still reads the storage (ofgl_TexSubImage2D). */
    if(ofgl_gpu_pending&&t->gtex_valid&&t->used_frame==hlp_texture_frame&&
       !(t->fast_valid&&t->fast_epoch==OFQ2_FastEpoch()))return 0;
    const uint32_t id[HLP_LEVEL_ID]={(uint32_t)(uintptr_t)f->face,t->lm_gen,(uint32_t)f->value[0],(uint32_t)f->value[1],
        (uint32_t)f->value[2],(uint32_t)f->value[3],0u};
    uint16_t temp[HLP_STYLE_LUXELS];
    int known;
    uint16_t *lux=(uint16_t *)hlp_level_find(id,(n+1u)>>1,&known);
    if(!lux)lux=temp;
    if(known)hlp_gc_stat[30]++;
    else{
        hlp_style_build(lux,f,n);
        /* A page has an alpha plane for the sake of the luxels no face uses.
         * Those of a face are opaque since the page was built, or this stops. */
        if(t->alpha)for(unsigned j=0;j<h;j++)for(unsigned i=0;i<w;i++)
            if(t->alpha[(size_t)(y+j)*t->w+x+i]!=255)return 0;
    }
    for(unsigned j=0;j<h;j++,lux+=w){
        uint16_t *d=t->texels+(size_t)(y+j)*t->w+x;
        for(unsigned i=0;i<w;i++)d[i]=lux[i];
        OFQ2_CacheClean(d,w*2u);
    }
    ofgl_dirty_copy(t,(int)x,(int)y,(int)w,(int)h,0,0);
    if(t->lm_slot&&!hlp_lm_unread)hlp_lm_luxels(t,x,y,x+w,y+h);
    t->dynamic=1;t->flush_epoch=hlp_texture_flush_epoch;t->gtex_valid=0;
    t->version=++hlp_texture_version;
    return 1;
}
#ifdef HLP_CHECK_WORK
/* The page's texels against what an upload of R_BuildLightMap's bytes makes of them. */
void HLP_GL_CheckLuxels(const hlp_style_face *f,const void *rgba)
{
    static unsigned faces;
    const ofgl_tex_t *t=&ofgl_tex[f->texnum];
    uint16_t row[HLP_LM_PAGE];
    for(int j=0;j<f->h;j++){
        hlp_row_to_565(row,(const uint32_t *)rgba+j*f->w,f->w,0);
        if(memcmp(row,t->texels+(size_t)(f->y+j)*t->w+f->x,(size_t)f->w*2u))
            gEngfuncs.Con_Printf("HLP_WORK the luxels of a face differ\n");
    }
    if(!(++faces&255u))
        gEngfuncs.Con_Printf("HLP_WORK lights changed %u, known %u, blocks filled %u, known %u, words %u\n",
            faces,hlp_gc_stat[30],hlp_gc_stat[20],hlp_gc_stat[29],hlp_level_used);
}
#endif
