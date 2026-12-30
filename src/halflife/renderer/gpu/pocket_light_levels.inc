/* SPDX-License-Identifier: GPL-3.0-or-later
 * Light levels seen before. Included by pocket_gl_lmunit.inc.
 *
 * A flickering lamp goes through the same few levels again and again, and
 * each change makes new luxels for every face it lights (HLP_GL_StyleLuxels)
 * and new cells for their blocks (hlp_lm_block_fill). Both are kept here
 * under the face and its level, the cells from the first change on. When the
 * words run out, everything is dropped and collected again.
 */
#define HLP_LEVEL_SLOT_BITS 11u
#define HLP_LEVEL_SLOTS (1u<<HLP_LEVEL_SLOT_BITS)
#define HLP_LEVEL_PROBES 8u
#ifndef HLP_LEVEL_WORDS
#define HLP_LEVEL_WORDS 49152u         /* 192 KB */
#endif
/* id: what the words depend on. The first is a pointer, so never 0; the second
 * names the last whole upload of the lightmap page, a number that a new level
 * or a new gamma table does not see again. */
#define HLP_LEVEL_ID 7u
static struct {uint32_t id[HLP_LEVEL_ID],at;} hlp_level_slots[HLP_LEVEL_SLOTS] __attribute__((aligned(64)));
static uint32_t hlp_level_words[HLP_LEVEL_WORDS] __attribute__((aligned(64)));
static uint32_t hlp_level_used;
/* The words kept under this id (*known 1), or room for them, which the caller
 * fills at once (*known 0). NULL: too many to keep. */
static uint32_t *hlp_level_find(const uint32_t id[HLP_LEVEL_ID],unsigned words,int *known)
{
    uint32_t hash=0;
    for(unsigned i=0;i<HLP_LEVEL_ID;i++)hash=(hash^id[i])*2654435761u;
    unsigned slot=hash>>(32u-HLP_LEVEL_SLOT_BITS),at=slot;
    *known=0;
    for(unsigned n=0;n<HLP_LEVEL_PROBES;n++){
        const unsigned s=(slot+n)&(HLP_LEVEL_SLOTS-1u);
        uint32_t differ=0;
        if(!hlp_level_slots[s].id[0]){at=s;break;}
        for(unsigned i=0;i<HLP_LEVEL_ID;i++)differ|=hlp_level_slots[s].id[i]^id[i];
        if(!differ){*known=1;return hlp_level_words+hlp_level_slots[s].at;}
    }
    if(words>HLP_LEVEL_WORDS/16u)return NULL;
    if(hlp_level_used+words>HLP_LEVEL_WORDS){
#ifdef HLP_CHECK_WORK
        gEngfuncs.Con_Printf("HLP_CHECK_WORK light levels start over\n");
#endif
        memset(hlp_level_slots,0,sizeof hlp_level_slots);hlp_level_used=0;at=slot;
    }
#ifdef HLP_CHECK_WORK
    static uint32_t most;
    if((hlp_level_used+words)>>11>most>>11)gEngfuncs.Con_Printf("HLP_CHECK_WORK light levels use %u words\n",(unsigned)(hlp_level_used+words));
    if(hlp_level_used+words>most)most=hlp_level_used+words;
#endif
    for(unsigned i=0;i<HLP_LEVEL_ID;i++)hlp_level_slots[at].id[i]=id[i];
    hlp_level_slots[at].at=hlp_level_used;
    uint32_t *room=hlp_level_words+hlp_level_used;
    hlp_level_used+=words;
    return room;
}
