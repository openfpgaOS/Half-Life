"""The entities remembered around a short trace against the upstream area walk."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[3]
CODE=r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
enum {SOLID_NOT,SOLID_TRIGGER,SOLID_BBOX,SOLID_BSP};
typedef struct link_s {struct link_s *next,*prev;} link_t;
typedef struct {struct {int solid;float absmin[3],absmax[3];} v;link_t area;} edict_t;
typedef struct area_s {int axis;float dist;struct area_s *children[2];link_t solid_edicts;} areanode_t;
typedef struct {float boxmins[3],boxmaxs[3];} moveclip_t;
static areanode_t sv_areanodes[31];
static edict_t entities[300];
static unsigned hlp_link_serial;
#define EDICT_FROM_AREA(p) ((edict_t *)((char *)(p)-offsetof(edict_t,area)))
static int BoundsIntersect(const float *a,const float *b,const float *c,const float *d)
{for(int i=0;i<3;i++)if(a[i]>d[i]||b[i]<c[i])return 0;return 1;}
static edict_t *seen[2][300];static int count[2],which,stop_at;
static int SV_ClipToEntity(edict_t *e,moveclip_t *c)
{(void)c;seen[which][count[which]++]=e;return count[which]!=stop_at;}
#include "pocket_clip_region.inc"
static int walk(areanode_t *n,moveclip_t *c)
{
    for(link_t *l=n->solid_edicts.next;l!=&n->solid_edicts;l=l->next){
        edict_t *t=EDICT_FROM_AREA(l);
        if(t->v.solid!=SOLID_TRIGGER&&!BoundsIntersect(c->boxmins,c->boxmaxs,t->v.absmin,t->v.absmax))continue;
        if(!SV_ClipToEntity(t,c))return 0; /* upstream leaves this node only */
    }
    if(n->axis==-1)return 1;
    if(c->boxmaxs[n->axis]>n->dist)walk(n->children[0],c);
    if(c->boxmins[n->axis]<n->dist)walk(n->children[1],c);
    return 1;
}
static float unit(void){return rand()/(float)RAND_MAX;}
static void unlink_(edict_t *e){if(!e->area.prev)return;hlp_link_serial++;e->area.next->prev=e->area.prev;e->area.prev->next=e->area.next;e->area.next=e->area.prev=NULL;}
static void link_(edict_t *e)
{
    areanode_t *n=sv_areanodes;unlink_(e);
    for(int k=0;k<3;k++){float at=(unit()*3000-1500)*(k==2?0.08f:1),r=8+unit()*unit()*200;e->v.absmin[k]=at-r;e->v.absmax[k]=at+r;}
    while(n->axis!=-1){
        if(e->v.absmin[n->axis]>n->dist)n=n->children[0];else if(e->v.absmax[n->axis]<n->dist)n=n->children[1];else break;
    }
    hlp_link_serial++;e->area.next=&n->solid_edicts;e->area.prev=n->solid_edicts.prev;e->area.prev->next=&e->area;n->solid_edicts.prev=&e->area;
}
int main(void)
{
    for(int i=0;i<31;i++){
        areanode_t *n=sv_areanodes+i;n->solid_edicts.next=n->solid_edicts.prev=&n->solid_edicts;
        n->axis=i<15?(i==0?0:i<3?1:i<7?0:1):-1;
        if(i<15){n->children[0]=sv_areanodes+2*i+1;n->children[1]=sv_areanodes+2*i+2;}
    }
    float lo[31][2],hi[31][2];lo[0][0]=lo[0][1]=-1500;hi[0][0]=hi[0][1]=1500;
    for(int i=0;i<15;i++){int a=sv_areanodes[i].axis;sv_areanodes[i].dist=(lo[i][a]+hi[i][a])/2;
        for(int c=0;c<2;c++){int j=2*i+1+c;memcpy(lo[j],lo[i],8);memcpy(hi[j],hi[i],8);(c?hi:lo)[j][a]=sv_areanodes[i].dist;}}
    unsigned served=0,refused=0,touched=0;
    for(int round=0;round<4000;round++){
        if(round%400==0)for(int i=0;i<300;i++){if(i<(round/400)*30+8){entities[i].v.solid=SOLID_BBOX+rand()%2;link_(entities+i);}else unlink_(entities+i);}
        for(int k=rand()%4;k>0;k--)link_(entities+rand()%((round/400)*30+8));
        float at[3];for(int k=0;k<3;k++)at[k]=(unit()*2800-1400)*(k==2?0.08f:1);
        for(int n=0;n<40;n++){
            moveclip_t c;
            for(int k=0;k<3;k++){float p=at[k]+unit()*100-50,r=unit()*40;c.boxmins[k]=p-r;c.boxmaxs[k]=p+r+(n%9==0?unit()*300:0);}
            /* The game may change what is solid without linking it. */
            if(n%7==0){edict_t *e=entities+rand()%300;if(e->area.prev)e->v.solid=e->v.solid==SOLID_BSP?SOLID_BBOX:SOLID_BSP;}
            if(n==20)link_(entities+rand()%8);
            count[0]=count[1]=0;stop_at=-1;
            which=0;walk(sv_areanodes,&c);which=1;
            if(!hlp_clip_region(&c)){assert(!count[1]);refused++;continue;}
            served++;touched+=count[0];
            assert(count[0]==count[1]&&!memcmp(seen[0],seen[1],count[0]*sizeof(edict_t *)));
        }
    }
    printf("Clip regions: %u traces saw the same entities in the same order (%u seen), %u left to the walk\n",served,touched,refused);
    fflush(stdout);
    assert(served>120000&&refused>1000&&touched>20000);
}
'''
class ClipRegion(unittest.TestCase):
    def test_same_entities(self):
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp);(p/'test.c').write_text(CODE)
            subprocess.run([os.environ.get('CC','cc'),'-std=gnu11','-O2','-Wall','-Wextra','-fsanitize=address,undefined',
                '-I'+str(ROOT/'src/halflife/xash'),str(p/'test.c'),'-o',str(p/'test')],check=True)
            subprocess.run([p/'test'],check=True,env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'})
