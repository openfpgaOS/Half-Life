/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
typedef unsigned uint;
typedef int qboolean;
#define FBitSet(x,b) ((x)&(b))
#define SetBits(x,b) ((x)|=(b))
#define FL_CHAN_USE_LOOP 1
#define FL_CHAN_FINISHED 32
#define SOUND_LOOPED 1
#define Q_min(a,b) ((a)<(b)?(a):(b))
#define Q_max(a,b) ((a)>(b)?(a):(b))
#define Q_equal(a,b) (fabs((a)-(b))<0.00001)
#define bound(a,v,b) Q_min(Q_max(a,v),b)
typedef struct {int left,right;} portable_samplepair_t;
typedef struct {int samples,loop_start,rate,width,channels,flags;uint8_t *buffer;} wavdata_t;
typedef struct {wavdata_t *cache;} sfx_t;
typedef struct {sfx_t *sfx;int flags,leftvol,rightvol;double sample,forced_end;} channel_t;
static struct {float value;} s_lerping;
#include "sound-mix-reference.inc"
#include "../src/xash/pocket_sound_mix.inc"
#define CLIP16(x) ((x)>32767?32767:(x)<-32768?-32768:(x))
#include "../src/xash/pocket_sound_transfer.h"
static uint32_t random_state=197;
static uint32_t random_value(void)
{random_state^=random_state<<13;random_state^=random_state>>17;random_state^=random_state<<5;return random_state;}
int main(void)
{
    for(unsigned i=0;i<100000;i++){
        uint32_t expected=random_value()&0x7fffffff,actual=0;
        double value=(double)expected*0.5;
        assert(hlp_half_cursor(value,&actual)&&actual==expected&&hlp_half_double(expected)==value);
    }
    const double invalid[]={-0.5,0.25,1.25,INFINITY,NAN,1073741824.0,nextafter(1.0,2.0)};
    for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);i++){uint32_t half;assert(!hlp_half_cursor(invalid[i],&half));}
    int16_t pcm[2048];for(unsigned i=0;i<2048;i++)pcm[i]=(int16_t)random_value();
    portable_samplepair_t a[1100],b[1100];
    for(unsigned trial=0;trial<40000;trial++){
        wavdata_t wave={.samples=1+(int)(random_value()%511),.rate=(int[]){11025,22050,44100}[trial%3],
            .width=1+(trial&1),.channels=1+((trial>>1)&1),.flags=(trial&4)?SOUND_LOOPED:0,.buffer=(uint8_t *)pcm};
        wave.loop_start=random_value()%(wave.samples+1);
        sfx_t sfx={&wave};
        channel_t reference={.sfx=&sfx,.flags=(trial&8)?FL_CHAN_USE_LOOP:0,
            .leftvol=(int)(random_value()%511)-128,.rightvol=(int)(random_value()%511)-128,
            .sample=(double)(random_value()%((unsigned)wave.samples*4))*0.5};
        if(trial%17==0)reference.sample=100000000.5;
        if(trial%5==0)reference.forced_end=reference.sample+(random_value()%1024)*0.5;
        if(trial%31==0)reference.flags|=FL_CHAN_FINISHED;
        channel_t candidate=reference;
        unsigned count=random_value()%1025,offset=random_value()%32;
        s_lerping.value=(trial&16)?1:0;
        for(unsigned i=0;i<1100;i++){a[i].left=(int)(random_value()%65000)-32000;a[i].right=-a[i].left;}
        memcpy(b,a,sizeof(a));
        int expected=S_MixChannelToBuffer(a,&reference,count,22050,1.0,offset,0);
        int volumes[]={bound(0,candidate.leftvol,255),bound(0,candidate.rightvol,255)};
        int actual=HLP_MixRegularRate(b,&candidate,count,22050,1.0,offset,0,volumes);
        assert(actual==expected&&candidate.flags==reference.flags&&candidate.sample==reference.sample);
        assert(!memcmp(a,b,sizeof(a)));
        candidate=reference;memcpy(a,b,sizeof(a));
        assert(HLP_MixRegularRate(b,&candidate,count,22050,1.01,offset,0,volumes)==-1);
        assert(!memcmp(a,b,sizeof(a))&&!memcmp(&candidate,&reference,sizeof(candidate)));
        assert(HLP_MixRegularRate(b,&candidate,count,22050,1.0,offset,10,volumes)==-1);
    }
    puts("Sound mixer: 40000 PCM/cursor/flag parity cases against upstream; mono/stereo, 8/16-bit, loops, forced ends and interpolation passed");
    for(unsigned trial=0;trial<20000;trial++){
        int room[2048],direct[2048];short expected[2048],actual[2048];
        int count=random_value()%2049,gain=random_value()%513,raw=trial&1;
        if(trial%5==0)gain=256;
        for(int i=0;i<count;i++){
            room[i]=(int)(random_value()%2000001)-1000000;
            direct[i]=(int)(random_value()%2000001)-1000000;
            int mixed=gain==256?room[i]:(room[i]*gain)>>8;
            if(raw)mixed+=direct[i];
            expected[i]=CLIP16(mixed);
        }
        HLP_WriteDryStereo(actual,room,raw?direct:NULL,count,gain);
        assert(!memcmp(expected,actual,count*sizeof(short)));
    }
    puts("Dry audio: 20000 gain/merge/clip cases, raw streams and clipping extremes match the original two-pass mixer");
}
