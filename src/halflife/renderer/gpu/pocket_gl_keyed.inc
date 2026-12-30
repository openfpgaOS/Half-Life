/* SPDX-License-Identifier: GPL-3.0-or-later
 * Masked textures with soft edges. The engine resamples a '{' texture whose
 * size is no power of two (rails, fences, grass), which leaves texels with an
 * alpha between 0 and 255. An alpha test alone still only asks whether a texel
 * passes. So such a texture gets a copy in the fast tier when an alpha test
 * first draws it: every texel that fails is 0x0000 there, the others keep their
 * colour (never 0x0000, see ofgl_TexSubImage2D). The texel key then draws the
 * same pixels as the alpha plane without fetching it, and leaves the second
 * texture port to the lightmap unit (hlp_lm_masked). Blending keeps the plane.
 * A copy belongs to one version of its texture, one least passing alpha and one
 * epoch of the fast tier; the first of them that changes makes it stale. */
#define HLP_KEYED_COPIES 64u
#define HLP_KEYED_WIDTH 1024u
typedef struct {uint32_t version,epoch;unsigned least;ofq2_texture_t tex;} hlp_keyed_copy;
static hlp_keyed_copy hlp_keyed[HLP_KEYED_COPIES]; /* [0] is never filled: ofgl_tex_t.keyed 0 means none */
static unsigned hlp_state_least; /* least texel alpha that passes the alpha test in a batch of full alpha; 0: the key cannot do the test (hlp_state_look) */
static inline const ofq2_texture_t *hlp_keyed_find(const ofgl_tex_t *t)
{
    const hlp_keyed_copy *k=hlp_keyed+t->keyed;
    return hlp_state_least&&k->version==t->version&&k->least==hlp_state_least&&k->epoch==OFQ2_FastEpoch()?&k->tex:NULL;
}
static __attribute__((noinline)) const ofq2_texture_t *hlp_keyed_make(ofgl_tex_t *t)
{
    static uint16_t row[HLP_KEYED_WIDTH] __attribute__((aligned(4)));
    static uint32_t epoch;static unsigned used;
    const unsigned w=t->w,h=t->h,least=hlp_state_least;
    if(!least||!t->texels||!t->alpha||t->dynamic||!t->gtex_valid||!OFQ2_TexIsFast(&t->gtex)||(w&1u)||w>HLP_KEYED_WIDTH)return NULL;
    if(epoch!=OFQ2_FastEpoch()){epoch=OFQ2_FastEpoch();used=0;}
    if(used+1u>=HLP_KEYED_COPIES)return NULL;
    const uint32_t off=OFQ2_FastAlloc((uint32_t)w*h*2u);
    if(off==~0u)return NULL;
    hlp_keyed_copy *k=hlp_keyed+ ++used;
    const int cmd=hlp_upload_cmd();
    if(!cmd)OFQ2_Finish(); /* the upload port needs an idle GPU */
    for(unsigned y=0;y<h;y++){
        const uint16_t *s=t->texels+(size_t)y*w;const uint8_t *a=t->alpha+(size_t)y*w;
        for(unsigned x=0;x<w;x++)row[x]=a[x]>=least?s[x]:0;
        if(cmd)HLP_GPU_FastUpload(off+2u*w*y,row,2u*w,0);
        else OFQ2_FastWrite(off+2u*w*y,row,2u*w);
    }
    if(cmd)ofgl_gpu_pending=1;
    OFQ2_TexSetFast(&k->tex,off,(uint16_t)w,(uint16_t)h);
    k->version=t->version;k->least=least;k->epoch=epoch;t->keyed=(uint8_t)used;
    return &k->tex;
}
