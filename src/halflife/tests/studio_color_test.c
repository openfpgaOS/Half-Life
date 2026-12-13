/* SPDX-License-Identifier: MIT-0 */
#include <assert.h>
#include <stdio.h>
#include "pocket_studio_color.h"
static uint32_t seed=197;
static unsigned next(void){seed=seed*1664525u+1013904223u;return seed;}
int main(void)
{
    hlp_studio_colors_t cache={0};
    static float lighting[1024*3];
    for(unsigned draw=0;draw<65540;draw++){
        HLP_StudioColorsBegin(&cache);
        for(unsigned i=0;i<16;i++){
            unsigned n=(i&3)*256+(draw&255);
            float *v=lighting+n*3;
            for(unsigned k=0;k<3;k++)v[k]=(next()&65535)/65535.0f;
            uint8_t r=v[0]*255,g=v[1]*255,b=v[2]*255;
            uint16_t expected=((r&248)<<8)|((g&252)<<3)|(b>>3);
            assert(HLP_StudioColor(&cache,lighting,n)==expected);
            assert(HLP_StudioColor(&cache,lighting,n)==expected);
        }
    }
    puts("Studio colors: RGB565 parity, shared normals, collisions, relighting and epoch wrap passed");
}
