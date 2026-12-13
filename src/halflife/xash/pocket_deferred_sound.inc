/* SPDX-License-Identifier: GPL-3.0-or-later
 * Hold a late sound start, not the frame, while its first sample is on SD.
 * Pending events own names/positions, never borrowed sentence handles. Stops,
 * updates and replacements apply before playback; a map/reset clears them.
 * The normal path handles unsupported data, overflow and persistent failures.
 */
#define HLP_DEFERRED_SOUNDS 16
typedef struct {
    char name[MAX_QPATH];
    vec3_t origin;
    int ent,chan,pitch,flags,ambient;
    float volume,attenuation;
    unsigned used,attempts;
} hlp_deferred_sound;
static hlp_deferred_sound hlp_deferred_sounds[HLP_DEFERRED_SOUNDS];
static unsigned hlp_deferred_count;
static int hlp_deferred_replaying;
static unsigned hlp_audio_frame;
static struct { const channel_t *channel; const sfx_t *next; unsigned frame; } hlp_word_waits[16];
static unsigned hlp_word_wait_count;

void HLP_DeferredWordCancel(const channel_t *ch)
{
    for(unsigned i=0;hlp_word_wait_count&&i<16;i++)if(hlp_word_waits[i].channel==ch){
        hlp_word_waits[i].channel=NULL;hlp_word_wait_count--;
    }
}
int HLP_DeferredWordReady(const channel_t *ch)
{
    extern int HLP_PrefetchEnabled(void);
    extern int HLP_SoundReady(const char *);
    if(ch->word_index<0||ch->word_index+1>=CVOXWORDMAX)return 1;
    const sfx_t *next=ch->words[ch->word_index+1].sfx;
    if(!next||next->cache||cls.state!=ca_active||!HLP_PrefetchEnabled()||HLP_SoundReady(next->name)!=0){
        HLP_DeferredWordCancel(ch);return 1;
    }
    unsigned free_slot=16;
    for(unsigned i=0;i<16;i++){
        if(!hlp_word_waits[i].channel)free_slot=i;
        else if(hlp_word_waits[i].channel==ch){
            if(hlp_word_waits[i].next!=next){
                hlp_word_waits[i].next=next;hlp_word_waits[i].frame=hlp_audio_frame;
            }
            if(hlp_audio_frame-hlp_word_waits[i].frame<60)return 0;
            HLP_DeferredWordCancel(ch);return 1; /* original loader handles failure */
        }
    }
    if(free_slot==16)return 1;
    hlp_word_waits[free_slot].channel=ch;hlp_word_waits[free_slot].next=next;
    hlp_word_waits[free_slot].frame=hlp_audio_frame;hlp_word_wait_count++;return 0;
}

void HLP_DeferredSoundReset(void)
{
    memset(hlp_deferred_sounds,0,sizeof hlp_deferred_sounds);
    memset(hlp_word_waits,0,sizeof hlp_word_waits);
    hlp_deferred_count=hlp_word_wait_count=hlp_audio_frame=0;hlp_deferred_replaying=0;
}
static int hlp_sound_ready(const char *name)
{
    extern int HLP_SentenceReady(const char *);
    extern int HLP_SoundReady(const char *);
    return name[0]=='!'?HLP_SentenceReady(name+1):HLP_SoundReady(name);
}
static int hlp_defer_sound(const vec3_t pos,int ent,int chan,const sfx_t *sfx,
    float volume,float attenuation,int pitch,int flags,int ambient)
{
    if(hlp_deferred_replaying)return 0;
    int altered=0;
    for(unsigned i=0;hlp_deferred_count&&i<HLP_DEFERRED_SOUNDS;i++){
        hlp_deferred_sound *p=hlp_deferred_sounds+i;
        if(!p->used||p->ent!=ent||p->chan!=chan)continue;
        if(flags&(SND_STOP|SND_CHANGE_VOL|SND_CHANGE_PITCH)){
            /* Sentences share one voice, like S_AlterChannel. Regular sound
             * control messages only match the requested sample. */
            if(sfx->name[0]=='!'?p->name[0]!='!':Q_strcmp(p->name,sfx->name))continue;
            if(flags&SND_STOP){p->used=0;hlp_deferred_count--;}
            else{
                if(flags&SND_CHANGE_VOL)p->volume=volume;
                if(flags&SND_CHANGE_PITCH)p->pitch=pitch;
                altered=1;
            }
        }else if((chan!=CHAN_AUTO&&chan!=CHAN_STATIC)||
            (chan==CHAN_STATIC&&sfx->name[0]!='!'&&!Q_strcmp(p->name,sfx->name)&&
             VectorCompare(p->origin,pos?pos:refState.vieworg))){p->used=0;hlp_deferred_count--;}
    }
    if(altered)return 1;
    if(flags&(SND_STOP|SND_CHANGE_VOL|SND_CHANGE_PITCH))return 0;
    if(sfx->cache)return 0;
    extern int HLP_PrefetchEnabled(void);
    if(cls.state!=ca_active||!HLP_PrefetchEnabled()||
       Q_strlen(sfx->name)>=MAX_QPATH||hlp_deferred_count==HLP_DEFERRED_SOUNDS)return 0;
    if(hlp_sound_ready(sfx->name)!=0)return 0;
    for(unsigned i=0;i<HLP_DEFERRED_SOUNDS;i++)if(!hlp_deferred_sounds[i].used){
        hlp_deferred_sound *p=hlp_deferred_sounds+i;
        Q_strncpy(p->name,sfx->name,sizeof p->name);
        VectorCopy(pos?pos:refState.vieworg,p->origin);
        p->ent=ent;p->chan=chan;p->pitch=pitch;p->flags=flags;p->ambient=ambient;
        p->volume=volume;p->attenuation=attenuation;p->attempts=0;p->used=1;
        hlp_deferred_count++;return 1;
    }
    return 0;
}
void HLP_DeferredSoundTick(void)
{
    hlp_audio_frame++;
    if(!hlp_deferred_count)return;
    if(cls.state!=ca_active){HLP_DeferredSoundReset();return;}
    extern int HLP_PrefetchEnabled(void);
    for(unsigned i=0;hlp_deferred_count&&i<HLP_DEFERRED_SOUNDS;i++){
        hlp_deferred_sound *p=hlp_deferred_sounds+i;
        if(!p->used)continue;
        /* One attempt per frame, no waiting loop. After 60 unsuccessful
         * attempts use the original loader's error/fallback policy. */
        if(HLP_PrefetchEnabled()&&p->attempts++<60&&hlp_sound_ready(p->name)==0)continue;
        hlp_deferred_sound event=*p;
        p->used=0;hlp_deferred_count--;
        hlp_deferred_replaying=1;
        sound_t handle=S_RegisterSound(event.name);
        if(event.ambient)S_AmbientSound(event.origin,event.ent,handle,event.volume,
            event.attenuation,event.pitch,event.flags);
        else S_StartSound(event.origin,event.ent,event.chan,handle,event.volume,
            event.attenuation,event.pitch,event.flags);
        hlp_deferred_replaying=0;
    }
}
