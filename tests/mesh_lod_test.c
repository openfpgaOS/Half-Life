/* SPDX-License-Identifier: MIT-0 */
#include "pocket_mesh_lod.h"
#include "pocket_lod_policy.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#define SIDE 17
#define NV (SIDE*SIDE)
#define NT ((SIDE-1)*(SIDE-1)*2)
static hlp_lod_vertex vertices[NV];
static hlp_lod_triangle triangles[NT],original[NT];

static void fixture(void)
{
    memset(vertices,0,sizeof vertices);
    for(unsigned y=0;y<SIDE;y++)for(unsigned x=0;x<SIDE;x++){
        hlp_lod_vertex *v=vertices+y*SIDE+x;
        v->xyz[0]=v->bind[0]=x*0.5f;v->xyz[1]=v->bind[1]=y*0.5f;
        v->normal[2]=1;v->uv[0]=x*4;v->uv[1]=y*4;
    }
    unsigned n=0;
    for(unsigned y=0;y<SIDE-1;y++)for(unsigned x=0;x<SIDE-1;x++){
        unsigned a=y*SIDE+x,b=a+1,c=a+SIDE,d=c+1;
        triangles[n++]=(hlp_lod_triangle){{a,b,c}};
        triangles[n++]=(hlp_lod_triangle){{b,d,c}};
    }
    memcpy(original,triangles,sizeof triangles);
}
static void check(unsigned n,const uint16_t *map,float error)
{
    for(unsigned i=0;i<NV;i++){
        assert(map[i]<NV&&vertices[i].bone==vertices[map[i]].bone);
        float distance=0;
        for(unsigned k=0;k<3;k++){
            float d=vertices[i].xyz[k]-vertices[map[i]].xyz[k];distance+=d*d;
        }
        assert(distance<=error*error+1e-6f);
        if(vertices[i].locked||i<SIDE||i>=NV-SIDE||i%SIDE==0||i%SIDE==SIDE-1)assert(map[i]==i);
    }
    float area=0;
    for(unsigned i=0;i<n;i++){
        const float *a=vertices[triangles[i].v[0]].bind,*b=vertices[triangles[i].v[1]].bind,*c=vertices[triangles[i].v[2]].bind;
        float twice=(b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]);
        assert(twice>0);area+=twice*0.5f;
    }
    assert(fabsf(area-64.0f)<1e-5f); /* same boundary, no holes or overlaps */
}
int main(void)
{
    uint16_t map[NV];
    fixture();
    unsigned n=HLP_MeshReduce(vertices,NV,triangles,NT,NT/2,1.25f,map);
    assert(n<=NT/2);check(n,map,1.25f);
    fixture();
    for(unsigned i=0;i<NV;i++){
        vertices[i].bone=vertices[i].normal_bone=i%SIDE<SIDE/2?0:1;
        if(i%SIDE==5)vertices[i].locked=1;
    }
    n=HLP_MeshReduce(vertices,NV,triangles,NT,NT/3,2.0f,map);
    assert(n<NT);check(n,map,2.0f);
    fixture();for(unsigned i=0;i<NV;i++)vertices[i].locked=1;
    assert(HLP_MeshReduce(vertices,NV,triangles,NT,1,100.0f,map)==NT);
    assert(!memcmp(original,triangles,sizeof triangles));
    fixture();vertices[10].xyz[0]=NAN;
    assert(HLP_MeshReduce(vertices,NV,triangles,NT,1,3,map)==NT);
    assert(!memcmp(original,triangles,sizeof triangles));
    fixture();triangles[0].v[0]=NV;
    assert(HLP_MeshReduce(vertices,NV,triangles,NT,1,3,map)==NT);
    /* Near and large models retain detail; threshold jitter cannot alternate
     * levels. A camera turn/FOV change can immediately restore finer detail. */
    assert(HLP_LODLevel(100,72,160,2)==0);
    assert(HLP_LODLevel(300,72,160,0)==1);
    assert(HLP_LODLevel(700,72,160,0)==2);
    assert(HLP_LODLevel(300,300,160,2)==0);
    assert(HLP_LODLevel(179,72,160,0)==0);
    assert(HLP_LODLevel(179,72,160,1)==1);
    assert(HLP_LODLevel(159,72,160,1)==0);
    assert(HLP_LODLevel(161,72,160,0)==0);
    assert(HLP_LODLevel(300,72,400,2)==0);
    puts("mesh LOD: rigid bones, displacement bound, pinned edges/seams, topology, invalid input and hysteresis passed");
}
