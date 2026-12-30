/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pocket_mesh_lod.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "pocket_lod_alloc.h"

typedef struct { uint16_t a,b; float cost; } edge;
typedef struct {
    unsigned head,tail,parent;
    float radius;
    unsigned char locked;
} vertex_work;
#define NONE (~0u)

/* Order by cost, then by the two vertices. Edges that compare equal are equal
 * in every field, so the sorted array does not depend on the method. */
static inline int edge_after(const edge *a,const edge *b)
{
    if(a->cost!=b->cost)return a->cost>b->cost;
    return ((uint32_t)a->a<<16|a->b)>((uint32_t)b->a<<16|b->b);
}
static int edge_order(const void *a,const void *b)
{ return edge_after(a,b)-edge_after(b,a); }
/* Quicksort in place, much faster than the C library's qsort. That one takes
 * over should the pivots be bad. */
static void sort_edges(edge *e,unsigned n,unsigned depth)
{
    while(n>10){
        if(!depth--){qsort(e,n,sizeof(*e),edge_order);return;}
        edge *m=e+(n-1)/2,*z=e+n-1,x;
        if(edge_after(e,m)){x=*e;*e=*m;*m=x;}
        if(edge_after(m,z)){x=*m;*m=*z;*z=x;if(edge_after(e,m)){x=*e;*e=*m;*m=x;}}
        const edge pivot=*m;
        edge *i=e-1,*j=e+n;
        for(;;){
            do i++;while(edge_after(&pivot,i));
            do j--;while(edge_after(j,&pivot));
            if(i>=j)break;
            x=*i;*i=*j;*j=x;
        }
        unsigned low=(unsigned)(j-e)+1; /* 1 to n-1 */
        if(low<n-low){sort_edges(e,low,depth);e+=low;n-=low;}
        else{sort_edges(e+low,n-low,depth);n=low;}
    }
    for(unsigned i=1;i<n;i++){
        const edge v=e[i];unsigned j=i;
        for(;j&&edge_after(e+j-1,&v);j--)e[j]=e[j-1];
        e[j]=v;
    }
}
static unsigned root(vertex_work *w,unsigned i)
{
    unsigned r=i;
    while(w[r].parent!=r)r=w[r].parent;
    while(w[i].parent!=i){unsigned n=w[i].parent;w[i].parent=r;i=n;}
    return r;
}
static float dot(const float *a,const float *b)
{ return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
static void face(const float *a,const float *b,const float *c,float *n)
{
    float x[3],y[3];
    for(unsigned k=0;k<3;k++){x[k]=b[k]-a[k];y[k]=c[k]-a[k];}
    n[0]=x[1]*y[2]-x[2]*y[1];n[1]=x[2]*y[0]-x[0]*y[2];n[2]=x[0]*y[1]-x[1]*y[0];
}
static float uv_area(const hlp_lod_vertex *a,const hlp_lod_vertex *b,const hlp_lod_vertex *c)
{
    return ((float)b->uv[0]-a->uv[0])*((float)c->uv[1]-a->uv[1])-
           ((float)b->uv[1]-a->uv[1])*((float)c->uv[0]-a->uv[0]);
}
static int alive(const hlp_lod_triangle *t){return t->v[0]!=UINT16_MAX;}
static int contains(const hlp_lod_triangle *t,unsigned v)
{ return t->v[0]==v||t->v[1]==v||t->v[2]==v; }

static int can_collapse(const hlp_lod_vertex *v,const hlp_lod_triangle *t,
    const vertex_work *w,const unsigned *next,unsigned a,unsigned b)
{
    unsigned shared[2],ns=0;
    /* The link condition prevents pinching a surface or joining separate
     * sheets. Open/nonmanifold edges were pinned before the first pass. */
    for(unsigned n=w[a].head;n!=NONE;n=next[n]){
        const hlp_lod_triangle *p=t+n/3;
        if(!alive(p)||!contains(p,b))continue;
        if(ns==2)return 0;
        for(unsigned k=0;k<3;k++)if(p->v[k]!=a&&p->v[k]!=b)shared[ns++]=p->v[k];
    }
    if(ns!=2||shared[0]==shared[1])return 0;
    for(unsigned n=w[a].head;n!=NONE;n=next[n]){
        const hlp_lod_triangle *p=t+n/3;
        if(!alive(p))continue;
        for(unsigned k=0;k<3;k++){
            unsigned c=p->v[k];
            if(c==a||c==b||c==shared[0]||c==shared[1])continue;
            for(unsigned m=w[b].head;m!=NONE;m=next[m])
                if(alive(t+m/3)&&contains(t+m/3,c))return 0;
        }
        if(contains(p,b))continue; /* the two incident faces disappear */
        const hlp_lod_vertex *old[3],*neu[3];
        for(unsigned k=0;k<3;k++){old[k]=v+p->v[k];neu[k]=v+(p->v[k]==a?b:p->v[k]);}
        float x[3],y[3];face(old[0]->bind,old[1]->bind,old[2]->bind,x);
        face(neu[0]->bind,neu[1]->bind,neu[2]->bind,y);
        float d=dot(x,y),xx=dot(x,x),yy=dot(y,y);
        if(!(d>0.0f)||d*d<0.25f*xx*yy||yy<1e-12f)return 0;
        float u=uv_area(old[0],old[1],old[2]),z=uv_area(neu[0],neu[1],neu[2]);
        if(u!=0.0f&&u*z<=0.0f)return 0;
    }
    return 1;
}

unsigned HLP_MeshReduce(const hlp_lod_vertex *v,unsigned nv,hlp_lod_triangle *t,
    unsigned nt,unsigned target,float max_error,uint16_t *remap)
{
    if(remap&&nv<=4096)for(unsigned i=0;i<nv;i++)remap[i]=i;
    if(nv>4096||nt>8192||nv<3||nt<4||target>=nt||!(max_error>0.0f))return nt;
    for(unsigned i=0;i<nt;i++)for(unsigned k=0;k<3;k++)if(t[i].v[k]>=nv)return nt;
    for(unsigned i=0;i<nv;i++)for(unsigned k=0;k<3;k++)
        if(!isfinite(v[i].xyz[k])||!isfinite(v[i].bind[k])||!isfinite(v[i].normal[k]))return nt;
    vertex_work *w=calloc(nv,sizeof(*w));
    unsigned *next=malloc(nt*3*sizeof(*next));
    edge *edges=malloc(nt*3*sizeof(*edges));
    if(!w||!next||!edges){free(w);free(next);free(edges);return nt;}
    for(unsigned i=0;i<nv;i++)w[i]=(vertex_work){.head=NONE,.tail=NONE,.parent=i,
        .locked=v[i].locked||v[i].bone!=v[i].normal_bone};
    unsigned ne=0;
    for(unsigned i=0;i<nt;i++){
        for(unsigned k=0;k<3;k++){
            unsigned a=t[i].v[k],b=t[i].v[(k+1)%3],n=i*3+k;
            next[n]=w[a].head;w[a].head=n;if(w[a].tail==NONE)w[a].tail=n;
            edges[ne++]=(edge){a<b?a:b,a<b?b:a,0};
        }
    }
    sort_edges(edges,ne,40); /* all costs are 0 here */
    for(unsigned i=0;i<ne;){
        unsigned j=i+1;while(j<ne&&edges[i].a==edges[j].a&&edges[i].b==edges[j].b)j++;
        if(j-i!=2){w[edges[i].a].locked=1;w[edges[i].b].locked=1;}
        i=j;
    }
    unsigned left=nt;
    for(unsigned pass=0;pass<8&&left>target;pass++){
        ne=0;
        for(unsigned i=0;i<nt;i++)if(alive(t+i))for(unsigned k=0;k<3;k++){
            unsigned a=t[i].v[k],b=t[i].v[(k+1)%3];
            if((w[a].locked&&w[b].locked)||v[a].bone!=v[b].bone||v[a].mesh!=v[b].mesh)continue;
            float d[3];for(unsigned j=0;j<3;j++)d[j]=v[a].xyz[j]-v[b].xyz[j];
            float length=dot(d,d);
            if(length>max_error*max_error||dot(v[a].normal,v[b].normal)<0.5f)continue;
            edges[ne++]=(edge){a<b?a:b,a<b?b:a,length};
        }
        sort_edges(edges,ne,40);
        unsigned before=left;
        for(unsigned i=0;i<ne&&left>target;i++){
            unsigned a=root(w,edges[i].a),b=root(w,edges[i].b);
            if(a==b||v[a].bone!=v[b].bone||v[a].mesh!=v[b].mesh)continue;
            float d[3];for(unsigned j=0;j<3;j++)d[j]=v[a].xyz[j]-v[b].xyz[j];
            float distance=sqrtf(dot(d,d));
            if(w[a].locked||(!w[b].locked&&w[a].radius>w[b].radius)){unsigned c=a;a=b;b=c;}
            if(w[a].locked||w[a].radius+distance>max_error||
                dot(v[a].normal,v[b].normal)<0.5f||!can_collapse(v,t,w,next,a,b))continue;
            float radius=w[a].radius+distance;
            if(radius>w[b].radius)w[b].radius=radius;
            for(unsigned n=w[a].head;n!=NONE;n=next[n]){
                hlp_lod_triangle *p=t+n/3;
                if(!alive(p))continue;
                if(contains(p,b)){p->v[0]=UINT16_MAX;left--;}
                else for(unsigned k=0;k<3;k++)if(p->v[k]==a)p->v[k]=b;
            }
            next[w[a].tail]=w[b].head;
            if(w[b].tail==NONE)w[b].tail=w[a].tail;
            w[b].head=w[a].head;w[a].head=w[a].tail=NONE;w[a].parent=b;
        }
        if(left==before)break;
    }
    unsigned out=0;for(unsigned i=0;i<nt;i++)if(alive(t+i))t[out++]=t[i];
    if(remap)for(unsigned i=0;i<nv;i++)remap[i]=root(w,i);
    free(w);free(next);free(edges);return out;
}
