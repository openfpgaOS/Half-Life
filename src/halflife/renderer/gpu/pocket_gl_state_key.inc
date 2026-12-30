/* SPDX-License-Identifier: GPL-3.0-or-later
 * What a batch start needs to know of the GL state, worked out once after a
 * change (hlp_state_new) instead of at each of some 250 batches a picture. */
static uint32_t hlp_state_key;	/* the state in a word, for the table of prepared states; 0: none is kept for it */
static int hlp_state_alpha;	/* blending or an alpha test: a texture's alpha counts */
static int hlp_state_cpu;	/* hlp_cpu_state_required for no texture */
static int hlp_state_cpu_alpha;	/* a texture with partial alpha needs the CPU */
/* The references of the alpha test in use, by number (two bits of the key). */
static unsigned hlp_state_reference(void)
{
    static float seen[4]={-1,-1,-1,-1};static unsigned next;
    for(unsigned i=0;i<4;i++)if(seen[i]==hlp_alpha_ref)return i;
    const unsigned i=next;next=(next+1)&3u;
    seen[i]=hlp_alpha_ref;hlp_state_forget(); /* the number meant another one */
    return i;
}
static __attribute__((noinline)) void hlp_state_look(void)
{
    const int blend=ofgl_blend_on!=0,test=hlp_alpha_test!=0;
    const unsigned reference=test?hlp_state_reference():0;
    unsigned mode=0;
    hlp_state_new=0;
    if(blend){
        mode=hlp_fragment_blend_mode();
        if(!mode)mode=hlp_blend_src==GL_SRC_ALPHA&&hlp_blend_dst==GL_ONE_MINUS_SRC_ALPHA?5:6;
    }
    hlp_state_alpha=blend|test;
    hlp_state_least=0;
    if(test&&!blend&&(!hlp_alphakey_cv||hlp_alphakey_cv->value)){
        /* the arithmetic of hlp_alpha_key: texel alpha * 255 against ref * 65025 */
        const float ref=hlp_alpha_ref*65025.0f;
        if(ref>=0.0f&&ref<65025.0f){
            if(hlp_alpha_func==GL_GREATER)hlp_state_least=(unsigned)floorf(ref)/255u+1u;
            else if(hlp_alpha_func==GL_GEQUAL)hlp_state_least=((unsigned)ceilf(ref)+254u)/255u;
        }
    }
    hlp_state_cpu_alpha=hlp_state_alpha&&!hlp_alpha_enabled();
    /* The usual case of hlp_cpu_state_required, else itself. */
    if(hlp_fragment_enabled()&&ofgl_supports(OFQ2_CAP_VERT_TRI_RGB)&&hlp_color_mask==65535&&!hlp_fog_on)
        hlp_state_cpu=mode==6?4:test&&(hlp_alpha_func!=GL_GREATER||hlp_alpha_ref>=1.0f)&&!hlp_alpha_enabled()?6:0;
    else hlp_state_cpu=hlp_cpu_state_required(NULL);
    /* Fog, a scissor box and the material shader's programs are left to the
     * long way (ofgl_setup_tri_state_long). */
    hlp_state_key=hlp_fog_on||hlp_scissor_on||hlp_shader_ready?0:
        1u|(unsigned)blend<<1|(unsigned)test<<2|(ofgl_depth_test?8u:0)|(ofgl_depth_mask?16u:0)|
        ((hlp_paint?GL_ALWAYS:hlp_depth_func)&7u)<<5|(test?(hlp_alpha_func&7u)<<8:0)|mode<<11|reference<<14;
}
#ifdef HLP_CHECK_WORK
static unsigned hlp_state_cpu_wrong;
#endif
/* hlp_cpu_state_required */
static inline int hlp_cpu_state_of(const ofgl_tex_t *t)
{
    if(hlp_light_active)return hlp_cpu_state_required(t);
    if(hlp_state_new)hlp_state_look();
    int reason=hlp_state_cpu;
    if(t&&t->texels&&(!reason||reason==9)){
        if((t->w&(t->w-1))|(t->h&(t->h-1)))reason=7;
        else if(t->partial_alpha&&hlp_state_cpu_alpha)reason=8;
    }
#ifdef HLP_CHECK_WORK
    if(reason!=hlp_cpu_state_required(t)&&hlp_state_cpu_wrong++<20)
        Com_Printf("HLP_CHECK_WORK cpu reason differs: %d, should be %d\n",reason,hlp_cpu_state_required(t));
#endif
    return reason;
}
