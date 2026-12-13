/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "pocket_fog.h"
int main(void)
{
    float worst=0,previous=1;
    for(unsigned i=0;i<=2000000;i++){
        float x=i*0.00001f,actual=hlp_fog_exp(x),expected=expf(-x);
        float error=fabsf(actual-expected);if(error>worst)worst=error;
        assert(error<=2e-7f&&actual>=0&&actual<=1);
        assert(actual<=previous+2e-7f);previous=actual;
        /* Check the final 6-bit channel rounding with different surface
         * and fog colours, including endpoints and reversed gradients. */
        for(int source=0;source<=63;source+=7)for(int fog=0;fog<=63;fog+=7){
            int a=(int)(source*actual+fog*(1-actual)+0.5f);
            int b=(int)(source*expected+fog*(1-expected)+0.5f);
            assert(abs(a-b)<=1);
        }
    }
    assert(hlp_fog_exp(-1)==1&&hlp_fog_exp(-INFINITY)==1);
    assert(hlp_fog_exp(INFINITY)==0&&isnan(hlp_fog_exp(NAN)));
    printf("Fog factor: two million samples, maximum error %.9g, <=1 RGB565 quantum\n",worst);
}
