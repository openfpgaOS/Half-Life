/* SPDX-License-Identifier: MIT-0 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned short GLushort;
static int allocation_fails,allocation_attempts;
void *hlp_zone_cache_malloc(size_t bytes,size_t capacity)
{
    assert(bytes<=capacity);allocation_attempts++;
    return allocation_fails?NULL:malloc(bytes);
}
void *hlp_zone_algorithm_malloc(size_t n){return malloc(n);}
void *hlp_zone_pool_malloc(size_t n,const char *pool){(void)pool;return malloc(n);}
static unsigned frame;
#define HLP_MODEL_FRAME frame
#include "pocket_gl_topology.inc"

static void check_packet(const hlp_array_packet *p,const GLushort *indices,unsigned first,unsigned count)
{
    assert(p->first==first&&p->end>first&&p->end<=count);
    assert(p->count>=1&&p->count<=32&&p->triangles>=1&&p->triangles<=30);
    assert(p->end-first==p->triangles*3u);
    for(unsigned t=0;t<p->triangles;t++)for(unsigned k=0;k<3;k++){
        unsigned slot=(p->indices[t]>>(5*k))&31;
        assert(slot<p->count);
        unsigned i=first+t*3+k;
        assert(p->vertices[slot]==(indices?indices[i]:i));
    }
}
static unsigned random_state=197;
static unsigned next_random(void){random_state=random_state*1664525u+1013904223u;return random_state;}

int main(void)
{
    GLushort indices[6000];
    static unsigned keys[180];
    for(unsigned pattern=0;pattern<180;pattern++){
        unsigned count=3*(1+next_random()%2000);
        for(unsigned i=0;i<count;i++){
            switch(pattern%4){
            case 0:indices[i]=i;break;
            case 1:indices[i]=(i%3)*256;break; /* deliberately collide */
            case 2:indices[i]=next_random()%16;break;
            default:indices[i]=next_random();break;
            }
        }
        unsigned packets=0;
        for(unsigned first=0;first<count;){
            hlp_array_packet p;
            hlp_array_partition(indices,count,first,&p);
            check_packet(&p,indices,first,count);first=p.end;packets++;
        }
        assert(packets<=(count/3+9)/10);
        HLP_GL_ArrayTopology(&keys[pattern]);
        hlp_topology_entry *e=hlp_topology_get(indices,count);
        if(e){
            unsigned first=0;
            for(unsigned i=0;i<e->count;i++){
                check_packet(&e->packets[i],indices,first,count);first=e->packets[i].end;
            }
            assert(first==count&&e->count==packets);
            assert(hlp_topology_get(indices,count)==e);
            hlp_topology_pinned=1;hlp_topology_reset();
            assert(e->key==&keys[pattern]);hlp_topology_pinned=0;
        }
        assert(hlp_topology_bytes<=HLP_TOPOLOGY_BUDGET);
    }
    /* 200 meshes of characters in view are all kept, whatever their addresses;
     * what is out of view makes room, what is in view never does. */
    hlp_topology_reset();
    static short meshes[256*400];
    for(unsigned pass=0;pass<6;pass++){
        unsigned before=hlp_topology_builds;frame++;
        for(unsigned i=0;i<200;i++){
            HLP_GL_ArrayTopology(meshes+i*(pass&1?400:400));
            hlp_topology_entry *e=hlp_topology_get(indices,60+i%40*3);assert(e&&e->key==meshes+i*400);
        }
        assert(hlp_topology_builds-before==(pass?0u:200u));
    }
    unsigned held=0,refused=hlp_topology_refused;
    for(unsigned i=0;i<56;i++){HLP_GL_ArrayTopology(meshes+(200+i)*400);assert(hlp_topology_get(indices,60));}
    HLP_GL_ArrayTopology(indices);assert(!hlp_topology_get(indices,60)&&hlp_topology_refused==refused+1);
    frame+=2;HLP_GL_ArrayTopology(indices);assert(hlp_topology_get(indices,60)&&hlp_topology_refused==refused+1);
    for(unsigned round=0;round<60000;round++){
        if(round%300==0)frame++;
        unsigned i=next_random()%(round/300%2?250:90),n=60+(next_random()%3?i%40:next_random()%600)*3;
        HLP_GL_ArrayTopology(meshes+i*400);hlp_topology_entry *e=hlp_topology_get(indices,n);
        if(e){assert(e->key==meshes+i*400&&e->elements==(int)n&&e->packets);held++;}
        if(next_random()%500==0)hlp_topology_reset();
        else if(e&&next_random()%50==0)hlp_topology_drop(e);
        unsigned bytes=0,linked=0,hashed=0;
        if(round%97==0){
            for(unsigned k=hlp_topology_oldest;k;k=hlp_topology[k-1].next){bytes+=hlp_topology[k-1].bytes;linked++;}
            for(unsigned b=0;b<HLP_TOPOLOGY_HASH;b++)for(unsigned k=hlp_topology_hash[b];k;k=hlp_topology[k-1].chain)hashed++;
            assert(bytes==hlp_topology_bytes&&linked==hashed&&bytes<=HLP_TOPOLOGY_BUDGET);
        }
    }
    assert(held>20000);
    hlp_topology_reset();
    for(unsigned first=0;first<65535;){
        hlp_array_packet p;
        hlp_array_partition(NULL,65535,first,&p);
        check_packet(&p,NULL,first,65535);first=p.end;
    }
    allocation_fails=1;HLP_GL_ArrayTopology(keys);
    assert(!hlp_topology_get(indices,300));
    int attempts=allocation_attempts;
    assert(!hlp_topology_get(indices,300)&&allocation_attempts==attempts);
    hlp_topology_reset();allocation_fails=0;HLP_GL_ArrayTopology(keys);
    assert(hlp_topology_get(indices,300));
    hlp_topology_reset();assert(!hlp_topology_bytes&&!hlp_topology_key);
    /* A strip followed by a fan, with UV/normal seams on shared positions. */
    short commands[2+4*12+1],*cursor=commands;
    *cursor++=7;
    for(int i=0;i<7;i++){
        *cursor++=i%4;*cursor++=i%6;*cursor++=i*11-17;*cursor++=i*3;
    }
    *cursor++=-5;
    for(int i=0;i<5;i++){
        *cursor++=i%4;*cursor++=(i+1)%6;*cursor++=i*11+14;*cursor++=i*7;
    }
    *cursor=0;
    const GLushort expected[]={0,1,2,2,1,3,2,3,4,4,3,5,4,5,6,7,8,9,7,9,10,7,10,11};
    hlp_topology_entry *studio=hlp_studio_topology(commands,12,24,indices,1.0f/128,1.0f/64,4,6);
    assert(studio&&studio->studio_count==12&&!memcmp(expected,indices,sizeof expected));
    unsigned first=0;
    for(unsigned i=0;i<studio->count;i++){
        check_packet(&studio->packets[i],expected,first,24);first=studio->packets[i].end;
    }
    assert(studio->studio[0].s==-17.0f/128&&studio->studio[7].normal==1);
    /* Skin size changes update UVs while positions/normals stay live inputs. */
    assert(hlp_studio_topology(commands,12,24,indices,1.0f/64,1.0f/32,4,6)==studio);
    assert(studio->studio[0].s==-17.0f/64);
    /* Bounds must follow skin rescaling and include every referenced UV,
     * even when seam duplicates share a position but not a texture index. */
    for(unsigned i=0;i<studio->count;i++){
        hlp_array_packet *p=&studio->packets[i];
        float lo[2]={1e30f,1e30f},hi[2]={-1e30f,-1e30f};
        for(unsigned j=0;j<p->count;j++){
            const hlp_studio_reference *v=&studio->studio[p->vertices[j]];
            assert(p->sources[j]==(v->vertex|((uint32_t)v->normal<<16)));
            float uv[2]={v->s,v->t};
            for(unsigned k=0;k<2;k++){
                if(uv[k]<lo[k])lo[k]=uv[k];
                if(uv[k]>hi[k])hi[k]=uv[k];
            }
        }
        assert(!memcmp(lo,p->uv_min,sizeof lo)&&!memcmp(hi,p->uv_max,sizeof hi));
    }
    assert(hlp_studio_topology(commands,12,24,indices,0,0,4,6)==studio);
    assert(studio->packets[0].uv_min[0]==0&&studio->packets[0].uv_max[1]==0);
    hlp_topology_reset();
    /* Weld exact corners in separate strips, while preserving a UV seam. */
    short welded[]={3, 0,0,0,0, 1,1,16,0, 2,2,0,16,
                    3, 1,1,16,0, 3,3,16,16, 2,2,0,16,
                    3, 0,0,1,0, 1,1,16,0, 2,2,0,16, 0};
    studio=hlp_studio_topology(welded,9,9,indices,1.0f/16,1.0f/16,4,4);
    const GLushort welded_indices[]={0,1,2,1,3,2,4,1,2};
    assert(studio&&studio->studio_count==5&&!memcmp(indices,welded_indices,sizeof welded_indices));
    assert(studio->packets[0].count==5&&studio->packets[0].triangles==3);
    hlp_topology_reset();
    puts("GPU topology: triangle order/winding, 16-bit indices, hash collisions, eviction and allocation fallback passed");
}
