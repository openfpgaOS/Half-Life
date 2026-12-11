/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_POCKET_BLEND_H
#define HLP_POCKET_BLEND_H
#include <stdint.h>
/* Exact RGB565 multiplication, shared with immutable surface baking. The
 * tables avoid three divisions and per-channel saturation at every pixel. */
static uint8_t hlp_mul5[2][1024],hlp_mul6[2][4096];
static int hlp_mul_ready;
static void hlp_mul_init(void)
{
    if(hlp_mul_ready)return;
    for(unsigned k=0;k<2;k++)for(unsigned a=0;a<64;a++)for(unsigned b=0;b<64;b++){
        unsigned q=(a*b*(k+1)+31)/63;
        hlp_mul6[k][(a<<6)|b]=q>63?63:q;
        if(a<32&&b<32){q=(a*b*(k+1)+15)/31;hlp_mul5[k][(a<<5)|b]=q>31?31:q;}
    }
    hlp_mul_ready=1;
}
static inline uint16_t hlp_multiply565(unsigned p,unsigned l,int twice)
{
    unsigned r=hlp_mul5[twice][((p>>6)&992)|(l>>11)];
    unsigned g=hlp_mul6[twice][((p<<1)&4032)|((l>>5)&63)];
    unsigned b=hlp_mul5[twice][((p&31)<<5)|(l&31)];
    return (r<<11)|(g<<5)|b;
}
static inline unsigned hlp_fast_channel(unsigned src,unsigned shade,unsigned dst,
                                        unsigned alpha,unsigned bits,int mode)
{
    unsigned unit=1u<<bits,scaled=src*(shade+1),out;
    if(mode==1)out=(scaled*alpha+dst*unit*(65025-alpha)+unit*65025/2)/(unit*65025);
    else if(mode==2)out=(scaled*alpha+dst*unit*65025+unit*65025/2)/(unit*65025);
    else if(mode==3)out=(scaled+dst*unit+unit/2)>>bits;
    else out=(scaled+unit/2)>>bits;
    return out>=unit?unit-1:out;
}
#endif
