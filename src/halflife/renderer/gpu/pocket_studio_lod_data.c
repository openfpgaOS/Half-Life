/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pocket_studio_lod_data.h"
#include "pocket_mesh_lod.h"
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "pocket_lod_alloc.h"

static const void *span(const studiohdr_t *h,int offset,int count,size_t stride)
{
    if(offset<0||count<0||h->length<0||offset>h->length||
        (size_t)count>(size_t)(h->length-offset)/stride)return NULL;
    return (const unsigned char *)h+offset;
}
static size_t aligned(size_t n){return (n+3u)&~(size_t)3;}
static int corner_equal(const hlp_lod_vertex *v,const short *p,unsigned mesh)
{return v->vertex==(unsigned)p[0]&&v->norm==(unsigned)p[1]&&v->uv[0]==p[2]&&v->uv[1]==p[3]&&v->mesh==mesh;}
void HLP_StudioLODDestroy(hlp_studio_lod_data *data)
{
#ifdef __OPENFPGAOS__
    extern void hlp_zone_free(void *);
    hlp_zone_free(data);
#else
    free(data);
#endif
}
static int bind_matrices(const studiohdr_t *h,float matrix[][3][4])
{
    const mstudiobone_t *bones=span(h,h->boneindex,h->numbones,sizeof(*bones));
    if(!bones)return 0;
    for(int i=0;i<h->numbones;i++){
        if(bones[i].parent>=i||bones[i].parent<-1)return 0;
        const float *v=bones[i].value;
        float sx=sinf(v[3]*0.5f),cx=cosf(v[3]*0.5f),sy=sinf(v[4]*0.5f),cy=cosf(v[4]*0.5f),
            sz=sinf(v[5]*0.5f),cz=cosf(v[5]*0.5f);
        float x=sx*cy*cz-cx*sy*sz,y=cx*sy*cz+sx*cy*sz,z=cx*cy*sz-sx*sy*cz,w=cx*cy*cz+sx*sy*sz;
        float m[3][4]={{1-2*(y*y+z*z),2*(x*y-w*z),2*(x*z+w*y),v[0]},
            {2*(x*y+w*z),1-2*(x*x+z*z),2*(y*z-w*x),v[1]},
            {2*(x*z-w*y),2*(y*z+w*x),1-2*(x*x+y*y),v[2]}};
        if(bones[i].parent<0)memcpy(matrix[i],m,sizeof m);
        else for(unsigned r=0;r<3;r++)for(unsigned c=0;c<4;c++){
            const float *p=matrix[bones[i].parent][r];
            matrix[i][r][c]=p[0]*m[0][c]+p[1]*m[1][c]+p[2]*m[2][c]+(c==3?p[3]:0);
        }
    }
    return 1;
}

hlp_studio_lod_data *HLP_StudioLODCreate(const studiohdr_t *h,const mstudiomodel_t *m,
    float error,unsigned divisor,size_t budget)
{
    if(!h||!m||divisor<2||h->ident!=IDSTUDIOHEADER||h->version!=STUDIO_VERSION||
        (h->flags&STUDIO_HAS_BONEWEIGHTS)||h->numbones<1||h->numbones>MAXSTUDIOBONES||
        m->numverts<16||m->numverts>4096||m->numnorms<1||m->numnorms>4096||
        m->nummesh<1||m->nummesh>64||h->numtextures<1||h->numtextures>256||
        h->numskinref<1||h->numskinref>256||h->numskinfamilies<1||h->numskinfamilies>256)return NULL;
    const mstudiomesh_t *meshes=span(h,m->meshindex,m->nummesh,sizeof(*meshes));
    const float (*pos)[3]=span(h,m->vertindex,m->numverts,sizeof(*pos));
    const float (*normal)[3]=span(h,m->normindex,m->numnorms,sizeof(*normal));
    const uint8_t *bones=span(h,m->vertinfoindex,m->numverts,1),*nb=span(h,m->norminfoindex,m->numnorms,1);
    const mstudiotexture_t *textures=span(h,h->textureindex,h->numtextures,sizeof(*textures));
    const short *skins=span(h,h->skinindex,h->numskinref*h->numskinfamilies,sizeof(*skins));
    if(!meshes||!pos||!normal||!bones||!nb||!textures||!skins)return NULL;
    float matrices[MAXSTUDIOBONES][3][4];
    unsigned char protected_mesh[64]={0};
    if(!bind_matrices(h,matrices))return NULL;
    for(int j=0;j<m->nummesh;j++){
        if(meshes[j].skinref<0||meshes[j].skinref>=h->numskinref)return NULL;
        for(int k=0;k<h->numskinfamilies;k++){
            unsigned tex=(unsigned)skins[k*h->numskinref+meshes[j].skinref];
            if(tex>=(unsigned)h->numtextures)return NULL;
            /* Thin alpha surfaces and generated/extended UVs retain full
             * detail. Ordinary skin-family swaps share the reduced mesh. */
            if(textures[tex].flags&(STUDIO_NF_CHROME|STUDIO_NF_UV_COORDS|STUDIO_NF_MASKED|STUDIO_NF_ADDITIVE))protected_mesh[j]=1;
        }
    }
    hlp_lod_vertex *verts=malloc(4096*sizeof(*verts));
    hlp_lod_triangle *tris=malloc(8192*sizeof(*tris));
    unsigned *hash=calloc(8192,sizeof(*hash));
    int *first=malloc(m->numverts*sizeof(*first));
    int *vm=malloc(m->numverts*sizeof(*vm)),*nm=malloc(m->numnorms*sizeof(*nm));
    hlp_studio_lod_data *result=NULL;
    if(!verts||!tris||!hash||!first||!vm||!nm)goto done;
    for(int i=0;i<m->numverts;i++)first[i]=-1;
    unsigned nv=0,nt=0;
    unsigned normal_start=0;
    for(int j=0;j<m->nummesh;j++){
        if(meshes[j].numnorms<0||(unsigned)meshes[j].numnorms>(unsigned)m->numnorms-normal_start)goto done;
        unsigned normal_end=normal_start+meshes[j].numnorms;
        unsigned offset=meshes[j].triindex;
        for(;;){
            const short *p=span(h,offset,1,sizeof(*p));if(!p)goto done;
            int count=*p++;offset+=2;
            if(!count)break;
            int strip=count>0;if(count<0)count=-count;
            if(count<3||count>4096||!span(h,offset,count,8)||nt+(unsigned)count-2>8192)goto done;
            unsigned previous[2]={0,0},base=0;
            for(int i=0;i<count;i++,p+=4){
                if((unsigned)p[0]>=(unsigned)m->numverts||(unsigned)p[1]>=(unsigned)m->numnorms||
                    (unsigned)p[1]<normal_start||(unsigned)p[1]>=normal_end||
                    bones[p[0]]>=h->numbones||nb[p[1]]>=h->numbones)goto done;
                unsigned key=((unsigned)p[0]*2654435761u)^((unsigned)p[1]*2246822519u)^
                    ((unsigned)(uint16_t)p[2]*3266489917u)^((unsigned)(uint16_t)p[3]*668265263u)^(unsigned)j;
                unsigned slot=key&8191u;
                while(hash[slot]&&!corner_equal(verts+hash[slot]-1,p,j))slot=(slot+1)&8191u;
                unsigned v;
                if(hash[slot])v=hash[slot]-1;
                else{
                    if(nv==4096)goto done;
                    hash[slot]=(v=nv++)+1;
                    verts[v]=(hlp_lod_vertex){.vertex=p[0],.norm=p[1],.mesh=j,
                        .bone=bones[p[0]],.normal_bone=nb[p[1]],.uv={p[2],p[3]},.locked=protected_mesh[j]};
                    memcpy(verts[v].xyz,pos[p[0]],sizeof verts[v].xyz);
                    memcpy(verts[v].normal,normal[p[1]],sizeof verts[v].normal);
                    for(unsigned c=0;c<3;c++){
                        const float *row=matrices[bones[p[0]]][c];
                        verts[v].bind[c]=row[0]*pos[p[0]][0]+row[1]*pos[p[0]][1]+row[2]*pos[p[0]][2]+row[3];
                    }
                    if(first[p[0]]>=0){verts[v].locked=1;verts[first[p[0]]].locked=1;}
                    else first[p[0]]=v;
                }
                if(i==0)base=v;
                if(i>=2){
                    unsigned a=strip?previous[0]:base,b=previous[1];
                    if(strip&&(i&1)){unsigned swap=a;a=b;b=swap;}
                    if(a!=b&&a!=v&&b!=v)tris[nt++]=(hlp_lod_triangle){{a,b,v}};
                }
                previous[0]=previous[1];previous[1]=v;
            }
            offset+=(unsigned)count*8;
        }
        normal_start=normal_end;
    }
    if(nt<32)goto done;
    unsigned reduced=HLP_MeshReduce(verts,nv,tris,nt,nt/divisor,error,NULL);
    if(reduced>=nt-nt/8)goto done; /* do not spend cache space on tiny savings */
    memset(vm,0xff,m->numverts*sizeof(*vm));
    memset(nm,0xff,m->numnorms*sizeof(*nm));
    unsigned numv=0,numn=0;
    unsigned mesh_norms[64]={0},mesh_tris[64]={0};
    /* Original normal ranges are disjoint between material meshes. Keep
     * that layout because upstream lighting advances a single normal cursor. */
    for(unsigned i=0;i<reduced;i++)for(unsigned k=0;k<3;k++){
        const hlp_lod_vertex *v=verts+tris[i].v[k];
        if(vm[v->vertex]<0)vm[v->vertex]=numv++;
    }
    for(int j=0;j<m->nummesh;j++){
        unsigned before=numn;
        for(unsigned i=0;i<reduced;i++)if(verts[tris[i].v[0]].mesh==(unsigned)j){
            mesh_tris[j]++;
            for(unsigned k=0;k<3;k++){
                const hlp_lod_vertex *v=verts+tris[i].v[k];
                if(v->mesh!=(unsigned)j)goto done;
                if(nm[v->norm]<0)nm[v->norm]=numn++;
            }
        }
        mesh_norms[j]=numn-before;
    }
    size_t total=sizeof(*result);
    size_t tex_at=total;total+=h->numtextures*sizeof(*textures);
    size_t skin_at=total;total=aligned(total+h->numskinref*h->numskinfamilies*sizeof(*skins));
    size_t mesh_at=total;total+=m->nummesh*sizeof(*meshes);
    size_t pos_at=total;total+=numv*sizeof(*pos);
    size_t norm_at=total;total+=numn*sizeof(*normal);
    size_t bone_at=total;total=aligned(total+numv);
    size_t nb_at=total;total=aligned(total+numn);
    size_t tri_at=total;total+=reduced*26u+m->nummesh*2u;
    if(total>budget)goto done;
#ifdef __OPENFPGAOS__
    extern void *hlp_zone_pool_malloc(size_t,const char *);
    result=hlp_zone_pool_malloc(total,"Pocket GPU cache");
#else
    result=malloc(total);
#endif
    if(!result)goto done;
    memset(result,0,total);
    result->header=*h;result->header.length=total;
    result->header.textureindex=tex_at;result->header.skinindex=skin_at;
    result->model=*m;result->model.meshindex=mesh_at;
    result->model.numverts=numv;result->model.vertindex=pos_at;result->model.vertinfoindex=bone_at;
    result->model.numnorms=numn;result->model.normindex=norm_at;result->model.norminfoindex=nb_at;
    unsigned char *out=(void *)result;
    memcpy(out+tex_at,textures,h->numtextures*sizeof(*textures));
    memcpy(out+skin_at,skins,h->numskinref*h->numskinfamilies*sizeof(*skins));
    for(int i=0;i<m->numverts;i++)if(vm[i]>=0){
        memcpy(out+pos_at+vm[i]*sizeof(*pos),pos[i],sizeof(*pos));out[bone_at+vm[i]]=bones[i];
    }
    for(int i=0;i<m->numnorms;i++)if(nm[i]>=0){
        memcpy(out+norm_at+nm[i]*sizeof(*normal),normal[i],sizeof(*normal));out[nb_at+nm[i]]=nb[i];
    }
    for(int j=0;j<m->nummesh;j++){
        mstudiomesh_t *mesh=(void *)(out+mesh_at+j*sizeof(*mesh));
        *mesh=meshes[j];mesh->numnorms=mesh_norms[j];mesh->numtris=mesh_tris[j];mesh->triindex=tri_at;
        short *stream=(void *)(out+tri_at);
        for(unsigned i=0;i<reduced;i++)if(verts[tris[i].v[0]].mesh==(unsigned)j){
            *stream++=3;
            for(unsigned k=0;k<3;k++){
                const hlp_lod_vertex *v=verts+tris[i].v[k];
                *stream++=vm[v->vertex];*stream++=nm[v->norm];*stream++=v->uv[0];*stream++=v->uv[1];
            }
        }
        *stream++=0;tri_at=(unsigned char *)stream-out;
    }
done:
    free(verts);free(tris);free(hash);free(first);free(vm);free(nm);
    return result;
}
