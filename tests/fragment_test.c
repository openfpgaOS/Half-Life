/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include "pocket_fragment.h"

static unsigned hardware_divide(unsigned src,unsigned dst,unsigned bits,unsigned mode,unsigned alpha)
{
    unsigned maximum=(1u<<bits)-1,n,q;
    if(mode==1){n=src*alpha+dst*255+127;q=(n+(n>>8)+1)>>8;}
    else if(mode==2)q=src+dst;
    else if(mode==5){n=src*alpha+dst*(255-alpha)+127;q=(n+(n>>8)+1)>>8;}
    else {
        n=src*dst*(mode==4?2:1);
        if(n>=maximum*maximum)return maximum;
        n+=maximum/2;q=(n+(n>>bits)+1)>>bits;
    }
    return q>maximum?maximum:q;
}
int main(void)
{
    unsigned checked=0;
    for(unsigned a=0;a<256;a++)for(unsigned b=0;b<256;b++){
        unsigned n=a*b+127;
        assert(((n+(n>>8)+1)>>8)==(a*b+127)/255);
    }
    for(unsigned bits=5;bits<=6;bits++)for(unsigned src=0;src<(1u<<bits);src++)
    for(unsigned dst=0;dst<(1u<<bits);dst++)for(unsigned mode=1;mode<=5;mode++)
    for(unsigned alpha=0;alpha<256;alpha++){
        assert(hardware_divide(src,dst,bits,mode,alpha)==hlp_fragment_blend(src,dst,(1u<<bits)-1,mode,alpha));checked++;
    }
    uint32_t table[512];double worst=0;
    for(unsigned mode=0;mode<3;mode++)for(unsigned setting=0;setting<12;setting++){
        float scale=setting&1?0.3f:1,density=ldexpf(0.001f,(int)(setting/2)-2);
        float start=0,end=1000;
        hlp_fragment_fog_table(table,mode,density,start,end,scale);
        for(unsigned z=2048;z<65536;z++){
            unsigned e=z>>11,m=z&2047;
            double inv=ldexp(1.0+(double)m/2048,e);
            double distance=1073741824.0*scale/inv;
            double ref=mode==0?(end-distance)/(end-start):exp(mode==1?-density*distance:-pow(density*distance,2));
            if(ref<0)ref=0;
            if(ref>1)ref=1;
            double factor=hlp_fragment_fog_factor(table,z)/256.0;
            double error=fabs(ref-factor);if(error>worst)worst=error;
            /* Less than one RGB565 green unit before final rounding. */
            assert(error*63<1);
        }
    }
    printf("fragment: %u exhaustive blends; fog factor max error %.9g (%.6g RGB565 green units)\n",checked,worst,worst*63);
    return 0;
}
