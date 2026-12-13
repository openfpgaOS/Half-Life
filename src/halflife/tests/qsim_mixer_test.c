/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../tools/qsim_mixer.h"
typedef struct { uint32_t sdram_base, sdram_alias_base, sdram_size; uint8_t *sdram; } cpu_t;
typedef struct { int strict; uint8_t *C; uint32_t env_pc; } lint_t;
typedef struct { cpu_t *cpu; lint_t *lint; uint64_t vt_us; pocket_mixer hw_audio; } qenv;
static void lint_gpu_rd(lint_t *l,uint32_t off) { (void)l;(void)off; }
static void lint_cbo_range(lint_t *l,unsigned op,uint32_t off,uint32_t bytes,uint32_t pc)
{ (void)op;(void)pc;assert(off+bytes<=65536);(void)l; }
static uint64_t fnv1a64(uint64_t h,const uint8_t *p,size_t n)
{ while(n--)h=(h^*p++)*UINT64_C(1099511628211);return h; }
#include "../../../tools/qsim_mixer.c"

int main(void)
{
    uint8_t ram[65536]={0};cpu_t cpu={0x10000000,0x50000000,sizeof(ram),ram};qenv e={.cpu=&cpu};
    for(unsigned i=0;i<32768;i++) { ram[i*2]=10000&255;ram[i*2+1]=10000>>8; }
    uint32_t a[8]={3,0x50000000,2000,22050,0,255},r0,r1;
    pocket_mixer_service(&e,73,a,&r0,&r1);uint64_t h=r0|(uint64_t)r1<<32;
    assert(h&&e.hw_audio.starts==1);
    a[0]=h;a[1]=h>>32;a[2]=30105;a[3]=255;a[4]=128;
    pocket_mixer_service(&e,89,a,&r0,&r1);
    e.vt_us=50000;pocket_mixer_advance(&e);
    pocket_mixer_service(&e,86,a,&r0,&r1);assert(r0==1102);
    /* 10000 * 253 >> 8 = 9882 before the core's /4 mix-down (API 0.9.1). */
    assert(e.hw_audio.nonzero>2300&&e.hw_audio.sum_peak==9882&&e.hw_audio.peak==2470&&
           e.hw_audio.clipped==0&&e.hw_audio.errors==0);
    e.vt_us=100000;pocket_mixer_advance(&e);
    pocket_mixer_service(&e,76,a,&r0,&r1);assert(!r0&&e.hw_audio.ends==1);
    h=pocket_mixer_play(&e,0x10000000,1000,22050,255);assert(h);
    /* A position write stops the voice, as in the mixer RTL: it neither
     * moves nor ends until the next control write (here, the loop mode). */
    a[0]=h;a[1]=h>>32;a[2]=255;pocket_mixer_service(&e,87,a,&r0,&r1);
    unsigned ends=e.hw_audio.ends;e.vt_us+=100000;pocket_mixer_advance(&e);
    pocket_mixer_service(&e,86,a,&r0,&r1);assert(r0==255&&e.hw_audio.ends==ends);
    pocket_mixer_service(&e,76,a,&r0,&r1);assert(r0);
    a[2]=(uint32_t)-1;a[3]=0;pocket_mixer_service(&e,81,a,&r0,&r1);
    e.vt_us+=1000;pocket_mixer_advance(&e);
    pocket_mixer_service(&e,86,a,&r0,&r1);assert(r0>255&&!e.hw_audio.errors);
    a[2]=799;pocket_mixer_service(&e,87,a,&r0,&r1);
    a[2]=200;a[3]=800;pocket_mixer_service(&e,81,a,&r0,&r1);
    e.vt_us+=100000;pocket_mixer_advance(&e);
    pocket_mixer_service(&e,86,a,&r0,&r1);assert(r0>=200&&r0<800);
    a[2]=a[3]=a[4]=0;pocket_mixer_service(&e,89,a,&r0,&r1);
    uint64_t phase=pocket_mixer_lookup(&e,h)->phase;
    e.vt_us+=100000;pocket_mixer_advance(&e);assert(pocket_mixer_lookup(&e,h)->phase==phase);
    pocket_mixer_service(&e,21,a,&r0,&r1);
    for(int i=0;i<31;i++)assert(pocket_mixer_play(&e,0x50000000,100,0,0));
    assert(!pocket_mixer_play(&e,0x50000000,100,0,0)&&e.hw_audio.rejected==1);
    h=e.hw_audio.voices[30].handle;a[0]=h;a[1]=h>>32;pocket_mixer_service(&e,75,a,&r0,&r1);
    uint64_t fresh=pocket_mixer_play(&e,0x50000000,100,0,0);assert((fresh&255)==30&&fresh!=h);
    pocket_mixer_service(&e,75,a,&r0,&r1);assert(pocket_mixer_lookup(&e,fresh)->active);
    assert(!pocket_mixer_play(&e,0x5000ffff,100,0,0)&&e.hw_audio.errors==1);
    /* Older cores mix /16; a full-scale stack clips after /4 and not /16. */
    {
        uint8_t loud[65536];cpu_t lc={0x10000000,0x50000000,sizeof(loud),loud};
        for(unsigned i=0;i<32768;i++){loud[i*2]=32767&255;loud[i*2+1]=32767>>8;}
        for(unsigned shift=2;shift<=4;shift+=2){
            qenv q={.cpu=&lc};q.hw_audio.mixdown_shift=shift;
            /* Centre pan (128): L = 255*180>>8 = 179, R = 255*181>>8 = 180,
             * then * (255*255>>8) >> 8: 177 and 178. */
            for(int i=0;i<8;i++)assert(pocket_mixer_play(&q,0x10000000,30000,48000,255));
            q.vt_us=5000;pocket_mixer_advance(&q);
            assert(q.hw_audio.sum_peak==8u*(32767u*178u>>8));
            assert(q.hw_audio.peak==(shift==2?32767u:(8u*(32767u*178u>>8))>>4));
            assert(shift==2?q.hw_audio.clipped>0:q.hw_audio.clipped==0);
        }
    }
    /* Kernel handle services (hal/mixer.c) over the core's voice registers. */
    {
        qenv q={.cpu=&cpu};uint32_t b[8]={0};
        b[0]=1;b[1]=0x10000000;b[2]=30000;b[3]=48000;b[4]=0;b[5]=255;      /* MUSIC: lowest slot */
        pocket_mixer_service(&q,73,b,&r0,&r1);uint64_t m=r0|(uint64_t)r1<<32;
        assert((m&255)==0);pocket_mixer_voice *v=pocket_mixer_lookup(&q,m);
        assert(v->left==179&&v->right==180&&v->ramp==8&&v->group==1);
        b[0]=m;b[1]=m>>32;
        pocket_mixer_service(&q,77,b,&r0,&r1);assert(r0==1);
        pocket_mixer_service(&q,78,b,&r0,&r1);assert(r0==0);
        b[2]=128;pocket_mixer_service(&q,79,b,&r0,&r1);assert(v->volume==128&&v->left==90&&v->right==90);
        b[2]=0;pocket_mixer_service(&q,80,b,&r0,&r1);assert(v->left==127&&v->right==0);
        b[2]=255;pocket_mixer_service(&q,80,b,&r0,&r1);assert(v->left==0&&v->right==127);
        b[2]=7;b[3]=9;pocket_mixer_service(&q,84,b,&r0,&r1);assert(v->left==7&&v->right==9&&v->volume==128);
        b[2]=24000;pocket_mixer_service(&q,82,b,&r0,&r1);assert(v->rate==32768);
        b[2]=12345;pocket_mixer_service(&q,83,b,&r0,&r1);assert(v->rate==12345);
        b[2]=48000;b[3]=200;b[4]=100;pocket_mixer_service(&q,88,b,&r0,&r1);
        assert(v->rate==65536&&v->left==200&&v->right==100);
        b[2]=1;pocket_mixer_service(&q,85,b,&r0,&r1);assert(!q.hw_audio.errors);  /* bidi: kernel no-op */
        /* VOL_RATE: step 0 lands on the target at once, step 1 moves by one. */
        b[2]=0;pocket_mixer_service(&q,90,b,&r0,&r1);
        q.vt_us+=1000;pocket_mixer_advance(&q);assert(v->current_left==200*254/256&&v->current_right==100*254/256);
        b[2]=1;pocket_mixer_service(&q,90,b,&r0,&r1);b[2]=48000;b[3]=0;b[4]=0;pocket_mixer_service(&q,88,b,&r0,&r1);
        unsigned before=v->current_left;q.vt_us+=21;pocket_mixer_advance(&q);assert(v->current_left==before-1);
        /* Group and master volume: target * (group * master >> 8) >> 8. */
        b[3]=255;b[4]=255;pocket_mixer_service(&q,88,b,&r0,&r1);
        b[0]=1;b[1]=128;pocket_mixer_service(&q,57,b,&r0,&r1);b[0]=m;b[1]=m>>32;
        b[2]=0;pocket_mixer_service(&q,90,b,&r0,&r1);q.vt_us+=1000;pocket_mixer_advance(&q);
        assert(v->current_left==(255u*(128u*255u>>8)>>8));
        b[0]=200;pocket_mixer_service(&q,58,b,&r0,&r1);b[0]=m;b[1]=m>>32;q.vt_us+=1000;pocket_mixer_advance(&q);
        assert(v->current_left==(255u*(128u*200u>>8)>>8));
        /* A one-shot that ends stays in the kernel's set until reaped; then its
         * handle is queued once and every handle service refuses it. */
        q.vt_us+=1000000;pocket_mixer_advance(&q);assert(!v->active&&v->owned);
        pocket_mixer_service(&q,86,b,&r0,&r1);assert(r0==30000);
        assert(pocket_mixer_poll_ended(&q.hw_audio,NULL,0)==1);
        uint64_t got[4];assert(pocket_mixer_poll_ended(&q.hw_audio,got,4)==1&&got[0]==m);
        assert(pocket_mixer_poll_ended(&q.hw_audio,got,4)==0);
        pocket_mixer_service(&q,76,b,&r0,&r1);assert(!r0);
        pocket_mixer_service(&q,86,b,&r0,&r1);assert(r0==(uint32_t)-1);
        pocket_mixer_service(&q,78,b,&r0,&r1);assert(r0==0);          /* generation only */
        /* Stopped voices are not queued. */
        uint64_t s1=pocket_mixer_play(&q,0x10000000,100,48000,0);b[0]=s1;b[1]=s1>>32;
        pocket_mixer_service(&q,75,b,&r0,&r1);q.vt_us+=100000;
        pocket_mixer_service(&q,76,b,&r0,&r1);assert(!r0&&pocket_mixer_poll_ended(&q.hw_audio,NULL,0)==0);
        /* Full: steal the lowest priority below the request, own group first. */
        pocket_mixer_service(&q,21,b,&r0,&r1);
        for(int i=0;i<31;i++){b[0]=i<16?0:2;b[1]=0x10000000;b[2]=30000;b[3]=48000;b[4]=i==20?-3:i==5?-1:0;b[5]=0;
            pocket_mixer_service(&q,73,b,&r0,&r1);assert(r0);}
        uint64_t victim=q.hw_audio.voices[25].handle;   /* SFX scans high to low: slot 30-i */
        assert(q.hw_audio.voices[25].priority==-1);
        b[0]=0;b[4]=0;pocket_mixer_service(&q,73,b,&r0,&r1);uint64_t st=r0|(uint64_t)r1<<32;
        assert((st&255)==25&&st!=victim&&!pocket_mixer_lookup(&q,victim));
        b[0]=3;b[4]=0;pocket_mixer_service(&q,73,b,&r0,&r1);st=r0|(uint64_t)r1<<32;   /* no AUX voice: any group */
        assert((st&255)==10);
        b[4]=0;pocket_mixer_service(&q,73,b,&r0,&r1);assert(!r0&&q.hw_audio.rejected==1);
    }
    puts("Mixer observer: exact fixed-point clocks, gain, /4 and /16 mix-down, loop seam, pause, end, 31-slot overflow, stale handles, DMA bounds, kernel handle services, pan, ramp rate, group/master volume, ended queue and priority stealing passed");
}
