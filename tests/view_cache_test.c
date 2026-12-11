/* SPDX-License-Identifier: MIT-0 */
#include <assert.h>
#include <stdio.h>
#include "pocket_view_cache.h"
int main(void)
{
    hlp_view_cache cache={0};float planes[20];
    for(unsigned i=0;i<20;i++)planes[i]=i*0.1234f;
    unsigned first=HLP_ViewSerial(&cache,planes,4);
    for(unsigned i=0;i<1000;i++)assert(HLP_ViewSerial(&cache,planes,4)==first);
    for(unsigned i=0;i<20;i++){
        float old=planes[i];planes[i]+=0.01f;
        unsigned other=HLP_ViewSerial(&cache,planes,4);assert(first!=other);
        planes[i]=old;assert(HLP_ViewSerial(&cache,planes,4)==first);
    }
    assert(HLP_ViewSerial(&cache,planes,5)!=first);
    assert(HLP_ViewSerial(&cache,planes,4)==first);
    /* Eviction gives a new identity, never somebody else's cached bounds. */
    for(unsigned i=1;i<=10000;i++){planes[0]=i;assert(HLP_ViewSerial(&cache,planes,4)!=first);}
    cache.serial=UINT32_MAX;planes[0]=-1;assert(!HLP_ViewSerial(&cache,planes,4));
    puts("World views: exact planes/depth keys, intervening transforms, eviction and serial exhaustion passed");
}
