/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "pocket_blend.h"

int main(void)
{
    hlp_mul_init();
    for(unsigned k=0;k<2;k++)for(unsigned a=0;a<65536;a++){
        assert(hlp_multiply565(a,0,k)==0);
        if(!k)assert(hlp_multiply565(a,65535,k)==a);
    }
    /* Independent normalized-channel arithmetic, including saturation. */
    unsigned seed=197;
    for(unsigned i=0;i<1000000;i++){
        seed=seed*1664525u+1013904223u;unsigned a=seed>>16;
        seed=seed*1664525u+1013904223u;unsigned b=seed>>16;
        for(unsigned k=0;k<2;k++){
            unsigned out=hlp_multiply565(a,b,k),shifts[3]={11,5,0},mask[3]={31,63,31};
            for(unsigned c=0;c<3;c++){
                unsigned av=(a>>shifts[c])&mask[c],bv=(b>>shifts[c])&mask[c];
                unsigned ref=(unsigned)floor((k+1)*(double)av*bv/mask[c]+0.5);
                if(ref>mask[c])ref=mask[c];
                assert(((out>>shifts[c])&mask[c])==ref);
            }
        }
        for(unsigned bits=5;bits<=6;bits++){
            unsigned mask=(1u<<bits)-1,src=a&mask,shade=(a>>bits)&mask,dst=b&mask;
            unsigned alpha=((a>>8)&255)*((b>>8)&255);
            for(int mode=1;mode<=4;mode++){
                long double source=(long double)src*(shade+1)/(mask+1),al=(long double)alpha/65025;
                long double value=mode==1?source*al+dst*(1-al):mode==2?source*al+dst:mode==3?source+dst:source;
                unsigned ref=(unsigned)floorl(value+0.5L);if(ref>mask)ref=mask;
                unsigned actual=hlp_fast_channel(src,shade,dst,alpha,bits,mode);
                /* Floating references may round an exact half from below. */
                assert(actual==ref||(actual==ref+1&&fabsl(value-(ref+0.5L))<1e-12L));
            }
        }
    }
    puts("GPU colour fallbacks: RGB565 multiplication and 8 million blend cases passed");
    return 0;
}
