/* SPDX-License-Identifier: MIT-0 */
#include "pocket_studio_lod_data.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef HLP_TEST_ZONE
static struct {void *p;size_t size;} allocations[256];
static unsigned live,allocation_count;
void *hlp_zone_pool_malloc(size_t bytes,const char *pool)
{
    assert(!strcmp(pool,"Pocket GPU cache")&&live<256);
    void *p=malloc(bytes);assert(p);
    allocations[live++]=(typeof(allocations[0])){p,bytes};allocation_count++;
    return p;
}
void hlp_zone_free(void *p)
{
    if(!p)return;
    unsigned i=0;while(i<live&&allocations[i].p!=p)i++;
    assert(i<live);allocations[i]=allocations[--live];free(p);
}
#endif
#define N 17
#define NV (N*N)
#define NT ((N-1)*(N-1)*2)
typedef struct {
    studiohdr_t header;
    mstudiomodel_t model;
    mstudiobone_t bone;
    mstudiotexture_t texture;
    short skin[2];
    mstudiomesh_t mesh;
    vec3_t vertices[NV],normals[NV];
    byte vertex_bones[NV],normal_bones[NV];
    short commands[NT*13+1];
} fixture;
#define OFFSET(f) ((int)offsetof(fixture,f))
static void init(fixture *f)
{
    memset(f,0,sizeof(*f));
    f->header=(studiohdr_t){.ident=IDSTUDIOHEADER,.version=STUDIO_VERSION,.length=sizeof(*f),
        .numbones=1,.boneindex=OFFSET(bone),.numtextures=1,.textureindex=OFFSET(texture),
        .numskinref=1,.numskinfamilies=1,.skinindex=OFFSET(skin)};
    f->bone.parent=-1;
    f->model=(mstudiomodel_t){.numverts=NV,.vertindex=OFFSET(vertices),.vertinfoindex=OFFSET(vertex_bones),
        .numnorms=NV,.normindex=OFFSET(normals),.norminfoindex=OFFSET(normal_bones),.nummesh=1,.meshindex=OFFSET(mesh)};
    f->texture.width=f->texture.height=128;f->texture.index=197;
    f->mesh=(mstudiomesh_t){.numtris=NT,.triindex=OFFSET(commands),.numnorms=NV};
    for(unsigned y=0;y<N;y++)for(unsigned x=0;x<N;x++){
        unsigned i=y*N+x;f->vertices[i][0]=x*0.5f;f->vertices[i][1]=y*0.5f;f->normals[i][2]=1;
    }
    short *p=f->commands;
    for(unsigned y=0;y<N-1;y++)for(unsigned x=0;x<N-1;x++){
        unsigned a=y*N+x,b=a+1,c=a+N,d=c+1,indices[6]={a,b,c,b,d,c};
        for(unsigned t=0;t<2;t++){
            *p++=3;
            for(unsigned k=0;k<3;k++){
                unsigned v=indices[t*3+k];*p++=v;*p++=v;*p++=(v%N)*4;*p++=(v/N)*4;
            }
        }
    }
    *p=0;
}
int main(void)
{
    fixture *f=malloc(sizeof(*f)),*before=malloc(sizeof(*f));assert(f&&before);init(f);*before=*f;
    hlp_studio_lod_data *d=HLP_StudioLODCreate(&f->header,&f->model,2,2,1024*1024);
    assert(d&&d->model.numverts<NV&&d->model.numnorms<NV&&!memcmp(f,before,sizeof(*f)));
    byte *base=(void *)d;
    mstudiotexture_t *texture=(void *)(base+d->header.textureindex);
    mstudiomesh_t *mesh=(void *)(base+d->model.meshindex);
    assert(texture->index==197&&texture->width==128&&mesh->numtris<=NT/2);
    assert(mesh->numnorms==d->model.numnorms);
    const short *p=(void *)(base+mesh->triindex);unsigned tris=0;
    while(*p){
        assert(*p++==3);
        for(unsigned k=0;k<3;k++,p+=4){
            assert(p[0]>=0&&p[0]<d->model.numverts&&p[1]>=0&&p[1]<d->model.numnorms);
            const float *pos=(void *)(base+d->model.vertindex+p[0]*12);
            assert(pos[0]*8==p[2]&&pos[1]*8==p[3]); /* matching original texture coordinates */
        }
        tris++;
    }
    assert(tris==(unsigned)mesh->numtris&&(byte *)(p+1)==base+d->header.length);
    HLP_StudioLODDestroy(d);
    assert(!HLP_StudioLODCreate(&f->header,&f->model,2,2,128));
    f->texture.flags=STUDIO_NF_MASKED;
    assert(!HLP_StudioLODCreate(&f->header,&f->model,2,2,1024*1024));
    *f=*before;f->commands[2]=NV;
    assert(!HLP_StudioLODCreate(&f->header,&f->model,2,2,1024*1024));
    *f=*before;f->mesh.triindex=sizeof(*f)-1;
    assert(!HLP_StudioLODCreate(&f->header,&f->model,2,2,1024*1024));
    *f=*before;f->mesh.numnorms=NV-1;
    assert(!HLP_StudioLODCreate(&f->header,&f->model,2,2,1024*1024));
    *f=*before;f->bone.parent=0;
    assert(!HLP_StudioLODCreate(&f->header,&f->model,2,2,1024*1024));
    HLP_StudioLODDestroy(NULL);free(f);free(before);
#ifdef HLP_TEST_ZONE
    assert(!live&&allocation_count>20);
    puts("studio LOD allocator: temporary and retained allocations return to the shared arena");
#endif
    puts("studio LOD data: compact indices/normal ranges, UVs, texture identity, source immutability, budget and malformed input passed");
}
