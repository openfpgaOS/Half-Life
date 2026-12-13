"""Late audio must wait independently of the frame and obey channel control."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


class DeferredSoundTests(unittest.TestCase):
    def test_pending_events(self):
        code = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define MAX_QPATH 64
#define CHAN_AUTO 0
#define CHAN_STATIC 6
#define CVOXWORDMAX 64
#define SND_STOP 1
#define SND_CHANGE_VOL 2
#define SND_CHANGE_PITCH 4
#define ca_active 5
#define Q_strlen strlen
#define Q_strcmp strcmp
#define Q_strncpy(a,b,n) snprintf(a,n,"%s",b)
#define VectorCopy(a,b) memcpy(b,a,sizeof(vec3_t))
#define VectorCompare(a,b) (!memcmp(a,b,sizeof(vec3_t)))
typedef float vec3_t[3];
typedef int sound_t;
typedef struct {char name[MAX_QPATH];void *cache;} sfx_t;
typedef struct {sfx_t *sfx;} voxword_t;
typedef struct {voxword_t *words;int word_index;} channel_t;
static struct {int state;} cls={ca_active};
static struct {vec3_t vieworg;} refState={{10,20,30}};
static int ready,enabled=1,starts,registrations;
static sfx_t immediate;
static vec3_t last_pos;
static float last_vol;
static int last_pitch;
int HLP_PrefetchEnabled(void){return enabled;}
int HLP_SoundReady(const char *name){(void)name;return ready;}
int HLP_SentenceReady(const char *name){(void)name;return ready;}
sound_t S_RegisterSound(const char *name){registrations++;strcpy(immediate.name,name);return 7;}
void S_StartSound(const vec3_t,int,int,sound_t,float,float,int,int);
void S_AmbientSound(const vec3_t,int,sound_t,float,float,int,int);
#include "pocket_deferred_sound.inc"
void S_StartSound(const vec3_t pos,int ent,int chan,sound_t h,float vol,float attn,int pitch,int flags){
 assert(h==7);assert(!hlp_defer_sound(pos,ent,chan,&immediate,vol,attn,pitch,flags,0));
 starts++;VectorCopy(pos,last_pos);last_vol=vol;last_pitch=pitch;
}
static int ambient_starts;
void S_AmbientSound(const vec3_t pos,int ent,sound_t h,float vol,float attn,int pitch,int flags){
 (void)pos;(void)ent;(void)h;(void)vol;(void)attn;(void)pitch;(void)flags;ambient_starts++;
}
static int event(const char *name,int ent,int chan,float vol,int pitch,int flags){
 sfx_t s={0};strcpy(s.name,name);return hlp_defer_sound(NULL,ent,chan,&s,vol,1,pitch,flags,0);
}
int main(void){
 assert(event("!17",3,2,0.5f,100,0)&&!starts&&!registrations);
 for(int i=0;i<5;i++)HLP_DeferredSoundTick();
 assert(!starts&&!registrations&&hlp_deferred_count==1);
 /* Mutable immediate handles and caller positions cannot change queued data. */
 strcpy(immediate.name,"!99");refState.vieworg[0]=100;
 assert(event("!42",3,2,0.8f,120,SND_CHANGE_VOL|SND_CHANGE_PITCH));
 ready=1;HLP_DeferredSoundTick();
 assert(starts==1&&registrations==1&&!strcmp(immediate.name,"!17"));
 assert(last_pos[0]==10&&last_vol==0.8f&&last_pitch==120&&!hlp_deferred_count);
 assert(!event("!1",1,2,1,100,0)); /* resident sounds stay on the immediate path */
 ready=0;assert(event("!1",1,2,1,100,0));assert(event("!2",1,2,1,100,0));
 assert(hlp_deferred_count==1); /* same entity/channel supersedes */
 assert(!event("!1",1,2,1,100,SND_STOP)&&!hlp_deferred_count);
 assert(event("one.wav",1,2,1,100,0));
 assert(!event("other.wav",1,2,1,100,SND_STOP)&&hlp_deferred_count==1);
 assert(!event("one.wav",1,2,1,100,SND_STOP)&&!hlp_deferred_count);
 for(int i=0;i<HLP_DEFERRED_SOUNDS;i++)assert(event("!2",1,CHAN_AUTO,1,100,0));
 assert(!event("!3",1,CHAN_AUTO,1,100,0)); /* bounded overflow uses normal loader */
 HLP_DeferredSoundReset();assert(!hlp_deferred_count);
 assert(event("!2",1,2,1,100,0));cls.state=0;HLP_DeferredSoundTick();
 assert(!hlp_deferred_count&&starts==1);cls.state=ca_active;
 ready=-1;assert(!event("!invalid",1,2,1,100,0));
 ready=0;assert(event("!2",1,2,1,100,0));
 for(int i=0;i<60;i++)HLP_DeferredSoundTick();
 assert(starts==1&&hlp_deferred_count==1);HLP_DeferredSoundTick();
 assert(starts==2&&!hlp_deferred_count); /* persistent failure cannot hang playback */
 assert(event("!2",1,2,1,100,0));enabled=0;HLP_DeferredSoundTick();
 assert(starts==3&&!hlp_deferred_count&&!event("!3",1,2,1,100,0));
 enabled=1;ready=0;HLP_DeferredSoundReset();
 sfx_t sentence={.name="!3"};
 assert(hlp_defer_sound(NULL,2,CHAN_STATIC,&sentence,1,1,100,0,1));
 assert(hlp_defer_sound(NULL,2,CHAN_STATIC,&sentence,1,1,100,0,1));
 assert(hlp_deferred_count==2); /* static sentences may overlap */
 ready=1;HLP_DeferredSoundTick();assert(ambient_starts==2&&!hlp_deferred_count);
 sfx_t next={.name="next.wav"};voxword_t words[3]={{0},{&next},{0}};
 channel_t ch={words,0};ready=0;
 assert(!HLP_DeferredWordReady(&ch)&&hlp_word_wait_count==1);
 for(int i=0;i<100;i++)assert(!HLP_DeferredWordReady(&ch)); /* polls are not frames */
 assert(ch.word_index==0&&words[1].sfx==&next);
 ready=1;assert(HLP_DeferredWordReady(&ch)&&!hlp_word_wait_count);
 ready=0;assert(!HLP_DeferredWordReady(&ch));HLP_DeferredWordCancel(&ch);assert(!hlp_word_wait_count);
 assert(!HLP_DeferredWordReady(&ch));
 for(int i=0;i<60;i++)HLP_DeferredSoundTick();
 assert(HLP_DeferredWordReady(&ch)&&!hlp_word_wait_count);
 assert(!HLP_DeferredWordReady(&ch));HLP_DeferredSoundReset();assert(!hlp_word_wait_count);
 ch.word_index=1;assert(HLP_DeferredWordReady(&ch)); /* terminator */
 puts("Deferred audio: nonblocking first sample, owned names/positions, channel updates/stops/replacement, overflow, reset and fallback passed");
}
'''
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            (out/'test.c').write_text(code)
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I'+str(ROOT/'src/halflife/xash'),
                            str(out/'test.c'), '-o', str(out/'test')], check=True)
            subprocess.run([str(out/'test')], check=True,
                           env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})


if __name__ == '__main__':
    unittest.main()
