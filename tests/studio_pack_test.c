/* SPDX-License-Identifier: MIT-0 */
#include <assert.h>
#include <stdio.h>
#include "pocket_studio_pack.h"
#include "pocket_studio_lighting.h"
#include "pocket_studio_dense.h"

int main(void)
{
    HLP_StudioLightInit();
    for(unsigned i=0;i<65536;i++){
        float want=i/1023.0f,got=HLP_StudioLightScale(i);
        assert(!memcmp(&want,&got,sizeof want));
    }
    static float positions[65536*3];
    static hlp_studio_positions_t cache;
    uint32_t random=197;
    for(unsigned pose=0;pose<70000;pose++){
        HLP_StudioPositionsBegin(&cache);
        for(unsigned j=0;j<16;j++){
            random=random*1664525u+1013904223u;
            unsigned vertex=j*4096+((random>>16)&4095);
            for(unsigned k=0;k<3;k++)positions[vertex*3+k]=((int32_t)(random+k*971))*(1.0f/524288.0f);
            /* The same pose can reference each vertex through many seams. */
            for(unsigned repeat=0;repeat<3;repeat++){
                const int32_t *actual=HLP_StudioPosition(&cache,positions,vertex);
                for(unsigned k=0;k<3;k++)assert(actual[k]==(int32_t)lrintf(positions[vertex*3+k]*256));
            }
            /* Force a collision without changing this vertex's pose. */
            unsigned collision=vertex^512;
            HLP_StudioPosition(&cache,positions,collision);
            const int32_t *actual=HLP_StudioPosition(&cache,positions,vertex);
            for(unsigned k=0;k<3;k++)assert(actual[k]==(int32_t)lrintf(positions[vertex*3+k]*256));
        }
    }
    puts("Studio position packing: pose changes, shared vertices, collisions, negative coordinates and epoch wrap passed");
    static hlp_studio_dense_t dense;
    static float lights[HLP_STUDIO_DENSE_LIMIT*3];
    for(unsigned pose=0;pose<1000;pose++){
        unsigned count=1+pose*37%HLP_STUDIO_DENSE_LIMIT;
        if(pose==999)count=HLP_STUDIO_DENSE_LIMIT;
        float lo[3],hi[3],expected_lo[3],expected_hi[3];
        for(unsigned i=0;i<count*3;i++){
            random=random*1664525u+1013904223u;
            positions[i]=(int32_t)random*(1.0f/4096.0f);
            lights[i]=(random&65535u)*(1.0f/65536.0f);
        }
        memcpy(expected_lo,positions,sizeof lo);memcpy(expected_hi,positions,sizeof hi);
        assert(HLP_StudioDensePositions(&dense,positions,count,lo,hi));
        HLP_StudioDenseColors(&dense,lights,count);
        for(unsigned i=0;i<count;i++){
            for(unsigned k=0;k<3;k++){
                float v=positions[i*3+k];
                if(v<expected_lo[k])expected_lo[k]=v;
                if(v>expected_hi[k])expected_hi[k]=v;
                assert(dense.xyz[i][k]==(int32_t)lrintf(v*256));
            }
            uint8_t r=lights[i*3]*255,g=lights[i*3+1]*255,b=lights[i*3+2]*255;
            assert(dense.rgb[i]==((r&248)<<8|((g&252)<<3)|(b>>3)));
        }
        assert(!memcmp(lo,expected_lo,sizeof lo)&&!memcmp(hi,expected_hi,sizeof hi));
        uint32_t sources[32],words[32*6];
        for(unsigned i=0;i<32;i++){
            random=random*1664525u+1013904223u;
            sources[i]=(random%count)|((random>>16)%count<<16);
        }
        for(unsigned replace=0;replace<2;replace++){
            for(unsigned i=0;i<32*6;i++)words[i]=0x87654321;
            HLP_StudioDensePacket(words,sources,32,&dense,replace);
            for(unsigned i=0;i<32;i++){
                unsigned rgb=replace?65535:dense.rgb[sources[i]>>16];
                assert(words[i*6]==(i|rgb<<16));
                for(unsigned k=0;k<3;k++)assert((int32_t)words[i*6+k+1]==dense.xyz[sources[i]&65535u][k]);
                assert(words[i*6+4]==0x87654321&&words[i*6+5]==0x87654321);
            }
        }
    }
    float lo[3],hi[3];
    assert(!HLP_StudioDensePositions(&dense,positions,0,lo,hi));
    assert(!HLP_StudioDensePositions(&dense,positions,HLP_STUDIO_DENSE_LIMIT+1,lo,hi));
    const float zeros[]={1,-1,-0.0f,-0.0f,0,0,0,-0.0f,0};
    assert(HLP_StudioDensePositions(&dense,zeros,3,lo,hi));
    assert(signbit(lo[0])&&!signbit(hi[1])&&signbit(lo[2])&&signbit(hi[2]));
    positions[0]=NAN;assert(!HLP_StudioDensePositions(&dense,positions,1,lo,hi));
    positions[0]=INFINITY;assert(!HLP_StudioDensePositions(&dense,positions,1,lo,hi));
    positions[0]=8388608.0f;assert(!HLP_StudioDensePositions(&dense,positions,1,lo,hi));
    positions[0]=-8388608.0f;assert(!HLP_StudioDensePositions(&dense,positions,1,lo,hi));
    puts("Dense studio packets: 1000 poses, exact bounds/XYZ/RGB, seams, replacement color, UV ownership and fallback bounds passed");
}
