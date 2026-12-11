/* SPDX-License-Identifier: MIT-0 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "pocket_water.h"
static uint32_t seed=197;
static uint32_t next(void){seed=seed*1664525u+1013904223u;return seed;}
static void check(double time,float x,float y,float uv)
{
    hlp_water_phase_t p=HLP_WaterPhase(time);
    unsigned a=(unsigned)(int)(time*160.0f+y+x)&255u;
    unsigned b=(unsigned)(int)(x*5.0f+time*171.0f-y)&255u;
    unsigned u=(unsigned)(int)((uv*0.125f+time)*HLP_WATER_SCALE)&255u;
    if(HLP_WaterWaveA(&p,x,y)!=a||HLP_WaterWaveB(&p,x,y)!=b||HLP_WaterWarp(&p,uv)!=u){
        fprintf(stderr,"water mismatch t=%.17g x=%a y=%a uv=%a: %u/%u %u/%u %u/%u\n",time,x,y,uv,
            HLP_WaterWaveA(&p,x,y),a,HLP_WaterWaveB(&p,x,y),b,HLP_WaterWarp(&p,uv),u);
        assert(0);
    }
}
int main(void)
{
    for(unsigned i=0;i<1000000;i++){
        double time=(next()%1048576000u)*0.001+(next()&65535)*0x1p-22;
        float x=((int)(next()%524288)-262144)*0.125f;
        float y=((int)(next()%524288)-262144)*0.125f;
        float uv=((int)(next()%1048576)-524288)*0.125f;
        if(i%7==0)time=(next()%50000)*0.0001;
        check(time,x,y,uv);
        /* Values close to zero and table-index boundaries, including a
         * cancellation against a negative spatial term and phase wrap. */
        double boundary=(double)(int)(uv*0.125f+time);
        check(nextafter(boundary/HLP_WATER_SCALE-uv*0.125f,INFINITY),x,y,uv);
        check(nextafter(boundary/HLP_WATER_SCALE-uv*0.125f,-INFINITY),x,y,uv);
    }
    const double times[]={0,-0.0,-10,0x1p-30,0.025,0.1,1,16,256,3600,86400,1048576,1048576.5,4000000};
    for(unsigned t=0;t<sizeof(times)/sizeof(*times);t++)for(int i=-8192;i<=8192;i++){
        float x=i*0.125f,y=-x*5.0f;
        check(times[t],x,y,i*8.0f);
        check(nextafter(times[t],INFINITY),nextafterf(x,INFINITY),nextafterf(y,-INFINITY),i*8.0f);
    }
    puts("Water: original table indexes match across random inputs, truncation/phase boundaries and long-time fallback");
}
