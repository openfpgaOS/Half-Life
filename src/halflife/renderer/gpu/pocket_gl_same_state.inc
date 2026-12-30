/* SPDX-License-Identifier: GPL-3.0-or-later
 * The GL state changes among a handful of settings all the time, and between two
 * batches of the same setting usually only the texture is new. So the surface and
 * fragment state worked out for a setting is kept as the words of the GPU
 * command, and the next batch only puts its texture and the draw buffer in. A
 * setting is hlp_state_key with the batch's alpha, whether the lightmap unit
 * lights it, and what the texture's alpha means for it. The CPU's lightmap pass
 * is left to the long way. */
typedef struct {
	uint32_t key;			/* 0: empty */
	uint32_t fragment[3],alpha_control;
	uint8_t plane,blend;
	uint32_t words[HLP_TRI_WORDS];
} __attribute__((aligned(64))) hlp_prepared;
/* A picture uses 10 to 20 settings. Each has two places. */
#define HLP_PREPARED 32u
static hlp_prepared hlp_prepared_state[HLP_PREPARED];
static void hlp_state_forget(void)
{
	for(unsigned i=0;i<HLP_PREPARED;i++)hlp_prepared_state[i].key=0;
	hlp_state_new=1;
}
static inline unsigned hlp_prepared_place(uint32_t key){return (key*2654435761u)>>27;}
/* Only an alpha test looks at the value of the batch's alpha. Elsewhere it is
 * enough to know whether it is below 255 (that blends): the value itself has its
 * place in the words, so fading sprites share one entry. */
static inline uint32_t hlp_prepared_key(int alpha,const ofgl_tex_t *image)
{
	if(alpha!=255&&!hlp_alpha_test)alpha=0;
	return hlp_state_key|(uint32_t)(alpha&255)<<16|(hlp_lm_draw?1u<<24:0)|
		(image&&image->has_alpha&&hlp_state_alpha?(!image->partial_alpha?1u<<25:
			alpha==255&&hlp_short(64)&&hlp_keyed_find(image)?2u<<25:3u<<25):0);
}
#ifdef HLP_CHECK_WORK
static unsigned hlp_same_asked,hlp_same_used,hlp_same_wrong,hlp_same_none;
static void hlp_same_check(const ofq2_texture_t *tex,int alpha);
#endif
static inline __attribute__((always_inline)) int hlp_same_state(const ofq2_texture_t *tex,int alpha)
{
	const uint32_t fb=(uint32_t)(uintptr_t)ofgl_fb();
	ofgl_tex_t *image=hlp_bound_image();
	uint32_t clamp_s=0,clamp_t=0;
	if(hlp_state_new)hlp_state_look();
#ifdef HLP_CHECK_WORK
	if(!(++hlp_same_asked&4095))Com_Printf("HLP_CHECK_WORK batch states %u asked: short %u, wrong %u; not kept %u\n",
		hlp_same_asked,hlp_same_used,hlp_same_wrong,hlp_same_none);
	hlp_same_none+=!hlp_state_key;
#endif
	if(!hlp_state_key||hlp_light_active||!hlp_short(1))return 0;
	const uint32_t key=hlp_prepared_key(alpha,image);
	const unsigned place=hlp_prepared_place(key);
	hlp_prepared *p=hlp_prepared_state+place;
	if(p->key!=key){
		p=hlp_prepared_state+(place^1u);
		if(p->key!=key)return 0;
	}
	if(image){
		if(tex==&image->gtex)hlp_texture_sample(image);
		if(image->wrap_s==GL_CLAMP||image->wrap_s==GL_CLAMP_TO_EDGE)clamp_s=(uint32_t)(image->w-1)<<16;
		if(image->wrap_t==GL_CLAMP||image->wrap_t==GL_CLAMP_TO_EDGE)clamp_t=(uint32_t)(image->h-1)<<16;
	}
	p->words[0]=fb;
	p->words[3]=(key>>25&3u)==2u?hlp_keyed_find(image)->addr:tex->addr;p->words[4]=tex->width;
	p->words[5]=(uint32_t)(uint16_t)(tex->height-1)<<16|(uint16_t)(tex->width-1);
	p->words[8]=clamp_s;p->words[10]=clamp_t;
	if(p->words[6]&OFQ2_EMIT_BLEND)p->words[16]=(uint32_t)alpha;
	if(p->fragment[0])p->fragment[0]=(p->fragment[0]&~0xff00u)|(uint32_t)alpha<<8;
	HLP_GPU_SetTriWords(p->words);
	HLP_GPU_SetDepthBias(0);
	HLP_GPU_SetFragmentState(p->fragment[0],p->fragment[1],p->fragment[2]);
	/* bit 20: the core reads the texture's alpha plane */
	if(p->plane)HLP_GPU_SetAlphaState(p->alpha_control&(1u<<20)?hlp_alpha_address(image->alpha):0,p->alpha_control);
	if(p->blend)hlp_fragment_blends++;
#ifdef HLP_CHECK_WORK
	hlp_same_check(tex,alpha);
#endif
	return 1;
}
/* After the long way. */
static inline __attribute__((always_inline)) void hlp_same_state_keep(int alpha,const ofgl_tex_t *image)
{
	if(!hlp_state_key||hlp_state_new||hlp_light_active)return;
	const int frag=hlp_fragment_enabled();
	const uint32_t key=hlp_prepared_key(alpha,image);
	const unsigned place=hlp_prepared_place(key);
	hlp_prepared *p=hlp_prepared_state+place,*other=hlp_prepared_state+(place^1u);
	if(p->key==key||other->key==key)return;
	if(p->key&&!other->key)p=other;
	p->key=0;
	if(!HLP_GPU_GetTriWords(p->words))return;
	for(int i=0;i<3;i++)p->fragment[i]=hlp_fragment_state[i];
	p->alpha_control=hlp_alpha_state[1];
	p->plane=(uint8_t)(frag&&ofgl_supports(HLP_GPU_CAP_ALPHA_PLANE));
	p->blend=(uint8_t)(frag&&ofgl_blend_on&&hlp_fragment_blend_mode());
	p->key=key;
}
#ifdef HLP_CHECK_WORK
/* The long way right behind the short one must find nothing left to send. */
static void ofgl_setup_tri_state_long(const ofq2_texture_t *tex,int alpha);
static __attribute__((noinline)) void hlp_same_check(const ofq2_texture_t *tex,int alpha)
{
	extern uint32_t ofq2_stat_tristate;
	const uint32_t sent=ofq2_stat_tristate;
	const uint32_t f[3]={hlp_fragment_state[0],hlp_fragment_state[1],hlp_fragment_state[2]};
	const uint32_t a[2]={hlp_alpha_state[0],hlp_alpha_state[1]};
	const int32_t bias=hlp_fragment_depth_bias;
	hlp_same_used++;
	ofgl_setup_tri_state_long(tex,alpha);
	if((sent!=ofq2_stat_tristate||f[0]!=hlp_fragment_state[0]||f[1]!=hlp_fragment_state[1]||
	    f[2]!=hlp_fragment_state[2]||a[0]!=hlp_alpha_state[0]||a[1]!=hlp_alpha_state[1]||
	    bias!=hlp_fragment_depth_bias)&&hlp_same_wrong++<20)
		Com_Printf("HLP_CHECK_WORK batch state differs: sent %u fragment %08x %08x alpha %08x %08x\n",
			ofq2_stat_tristate-sent,f[0],hlp_fragment_state[0],a[1],hlp_alpha_state[1]);
}
#endif
