/* SPDX-License-Identifier: MIT-0 */
#include <assert.h>
#include <stdio.h>
enum {GL_TRIANGLES=4,GL_TRIANGLE_STRIP=5,GL_TRIANGLE_FAN=6,GL_QUADS=7,GL_POLYGON=9};
#include "pocket_effect_batch.h"
int main(void)
{
    unsigned modes[]={4,5,6,7,9};
    for(unsigned m=0;m<5;m++)for(unsigned count=0;count<=4096;count++){
        unsigned mode=modes[m],triangles=mode==4?count/3:mode==7?count/4*2:count>2?count-2:0;
        unsigned done=0;hlp_effect_batch_t p;
        while(HLP_EffectBatch(mode,count,done,&p)){
            assert(p.vertices<=32&&p.triangles<=30&&p.next>done);
            for(unsigned i=0;i<p.triangles;i++){
                unsigned at=done+i,a,b,c;
                if(mode==4){a=at*3;b=a+1;c=a+2;}
                else if(mode==7){a=at/2*4;b=a+1+(at&1);c=a+2+(at&1);}
                else {a=mode==5?at:0;b=at+1;c=at+2;if(mode==5&&(at&1)){unsigned t=a;a=b;b=t;}}
                unsigned indices[3]={a,b,c};
                for(unsigned k=0;k<3;k++){
                    unsigned slot=(p.index[i]>>(k*5))&31;
                    assert(slot<p.vertices&&p.source[slot]<count&&p.source[slot]==indices[k]);
                }
            }
            done=p.next;
        }
        assert(done==triangles);
    }
    puts("Effect batches: every primitive length through 4096 preserves triangle order and winding");
}
