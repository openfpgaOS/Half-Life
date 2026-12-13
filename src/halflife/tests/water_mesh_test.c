/* SPDX-License-Identifier: MIT-0
 * Water patches against the upstream polygon chain: order, winding, corners,
 * and the moving values of each corner. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "pocket_water.h"
#include "pocket_water_mesh.h"
static float turbsin[256]; /* upstream: a table of 8*sin, six digits */
static int16_t sine[256];
static float unit(void){return rand()/(float)RAND_MAX;}
typedef struct {unsigned n;float v[8][5];} poly_t;
static poly_t polys[4096];
static unsigned npolys;
static union {uint32_t words[2048];hlp_water_vert_t v[1];} store[4096];
static unsigned nv[4096],nstore;
static void flush(hlp_water_build_t *b)
{
    if(!b->np)return;
    assert(HLP_WaterMeshBytes(b)<=sizeof *store);
    HLP_WaterMeshWrite(b,store+nstore);nv[nstore++]=b->nv;memset(b,0,sizeof *b);
}
static void add(hlp_water_build_t *b,const poly_t *p)
{
    if(HLP_WaterAdd(b,p->v,p->n))return;
    flush(b);assert(HLP_WaterAdd(b,p->v,p->n));
}
static void cut(hlp_water_build_t *b,float x0,float y0,float x1,float y1,float z,float su,float sv)
{
    /* Same order as SubdividePolygon_r for a rectangle: longest side, upper half first. */
    for(unsigned j=0,k=y1-y0>x1-x0;j<2;j++,k^=1){
        float lo=k?y0:x0,hi=k?y1:x1,m=64*floorf((lo+hi)*0.5f/64+0.5f);
        if(hi-m<8||m-lo<8)continue;
        if(!k){cut(b,m,y0,x1,y1,z,su,sv);cut(b,x0,y0,m,y1,z,su,sv);}
        else{cut(b,x0,m,x1,y1,z,su,sv);cut(b,x0,y0,x1,m,z,su,sv);}
        return;
    }
    poly_t *p=polys+npolys++;const float c[4][2]={{x0,y0},{x0,y1},{x1,y1},{x1,y0}};
    p->n=4;for(unsigned i=0;i<4;i++){p->v[i][0]=c[i][0];p->v[i][1]=c[i][1];p->v[i][2]=z;p->v[i][3]=c[i][0]+su;p->v[i][4]=-c[i][1]+sv;}
    add(b,p);
}
int main(void)
{
    for(unsigned i=0;i<256;i++){turbsin[i]=8*sinf(i*(2*3.14159265f/256));sine[i]=(int16_t)lrintf(turbsin[i]*256);}
    hlp_water_build_t b={0};double worst_z=0,worst_st=0;unsigned corners=0,kept=0,patches=0;
    for(unsigned round=0;round<60;round++){
        npolys=nstore=0;
        float x=floorf(unit()*6000-3000),y=floorf(unit()*6000-3000),z=unit()*2000-1000;
        cut(&b,x,y,x+64+floorf(unit()*1400),y+64+floorf(unit()*1400),z,unit()*512-256,unit()*512-256);flush(&b);
        patches+=nstore;
        double time=unit()*5000;float wave=(unit()-0.5f)*4;
        hlp_water_phase_t phase=HLP_WaterPhase(time);
        hlp_water_now_t now={.a=(uint32_t)(fmod(time*160,256)*256),.b=(uint32_t)(fmod(time*171,256)*256),
            .warp=(uint32_t)(fmod(time*(256/(2*3.14159265358979323846)),256)*256),.height=(int32_t)lrintf(wave*(16384.0f/5))};
        unsigned at=npolys; /* drawn last to first */
        for(unsigned s=nstore;s--;){
            const hlp_water_vert_t *v=store[s].v;const hlp_water_mesh_t *m=(const void *)(v+nv[s]);
            const uint8_t *d=m->index;unsigned nt=0;kept+=nv[s];
            assert(nv[s]<=HLP_WATER_VERTS&&m->ntris<=HLP_WATER_TRIS);
            for(unsigned i=0;i<m->npolys;i++){
                const poly_t *p=polys+--at;unsigned n=*d++;assert(n==p->n);nt+=n-2;corners+=n;
                for(unsigned k=0;k<n;k++){
                    const hlp_water_vert_t *q=v+d[k];const float *o=p->v[k];assert(d[k]<nv[s]);
                    int32_t vz,vs,vt;HLP_WaterMove(q,&now,sine,0,&vz,&vs,&vt);
                    assert(fabsf(q->x/256.0f-o[0])<=0.002f&&fabsf(q->y/256.0f-o[1])<=0.002f&&fabsf(q->z/256.0f-o[2])<=0.002f);
                    for(unsigned a=0;a<3;a++)assert(fabsf(o[a]-m->center[a])<=m->extent[a]);
                    float w=turbsin[HLP_WaterWaveA(&phase,o[0],o[1])]+8;
                    w=(turbsin[HLP_WaterWaveB(&phase,o[0],o[1])]+8)*0.8f+w;
                    double ez=fabs(vz/256.0-(w*wave+o[2]));
                    double es=fabs(vs/1024.0+m->base[0]-(o[3]+turbsin[HLP_WaterWarp(&phase,o[4])]));
                    double et=fabs(vt/1024.0+m->base[1]-(o[4]+turbsin[HLP_WaterWarp(&phase,o[3])]));
                    if(ez>worst_z)worst_z=ez;if(es>worst_st)worst_st=es;if(et>worst_st)worst_st=et;
                    assert(vs>=0&&vt>=0&&vs<=m->max_st*1024&&vt<=m->max_st*1024);
                    HLP_WaterMove(q,&now,sine,1,&vz,&vs,&vt);assert(vs==q->s&&vt==q->t);
                }
                d+=n;
            }
            assert(nt==m->ntris);
        }
        assert(!at);
    }
    printf("water: %u corners stored as %u in %u patches; worst height error %.3f units, worst texture error %.3f/64 repeat\n",corners,kept,patches,worst_z,worst_st);
    assert(corners>2*kept);
    /* One step of the 256-entry sine table moves 0.2; both waves at height 2: 0.9. */
    assert(worst_st<0.21&&worst_z<0.95);
    puts("Water patches: upstream order, winding, corners, bounds and motion passed");
}
