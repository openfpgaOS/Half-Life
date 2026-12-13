/* SPDX-License-Identifier: GPL-3.0-or-later
 * A sentence is one autonomous voice. Compatible resident words are copied
 * into a bounded immutable buffer; no word boundary waits for the CPU or SD.
 * Time compression, different rates/pitches/volumes and uncached words retain
 * the software path. The current source cursor remains suitable for saves.
 */
extern int HLP_VOXRange(const voxword_t *,wavdata_t *,unsigned *,unsigned *);
static void hlp_hw_mouth(channel_t *,const wavdata_t *,int,int);

static int hlp_hw_sentence_valid(const channel_t *ch)
{
    return ch->word_index<CVOXWORDMAX &&
        !FBitSet(ch->flags,FL_CHAN_SENTENCE_FINISHED) &&
        ch->words[ch->word_index].sfx==ch->sfx &&
        !ch->words[ch->word_index].timecompress;
}

int HLP_HWAudioPins(const wavdata_t *wave)
{
    for(unsigned i=0;i<MAX_CHANNELS;i++){
        const hlp_hw_sentence *s=hlp_hw_channels[i].sentence;
        if(s)for(unsigned j=s->current+1;j<s->count;j++)
            if(s->word[j].wave==wave)return 1;
    }
    return 0;
}

static hlp_hw_sample *hlp_hw_sentence_build(channel_t *ch,hlp_hw_channel *voice)
{
    /* Check without allocation or I/O first. Nothing is speculatively loaded. */
    const voxword_t *first=&ch->words[ch->word_index];
    wavdata_t *wave=first->sfx->cache;
    if(!hlp_hw_wave_valid(wave)||FBitSet(wave->flags,SOUND_LOOPED))return NULL;
    unsigned count=0,total=0;
    hlp_hw_sentence scratch={.first=ch->word_index};
    for(unsigned i=ch->word_index;i<CVOXWORDMAX;i++){
        const voxword_t *word=ch->words+i;
        if(!word->sfx)break;
        wavdata_t *w=word->sfx->cache;
        unsigned start,end;
        if(!hlp_hw_wave_valid(w)||w->rate!=wave->rate||FBitSet(w->flags,SOUND_LOOPED)||
           word->timecompress||word->pitch!=first->pitch||word->volume!=first->volume||
           !HLP_VOXRange(word,w,&start,&end))return NULL;
        if(!count){
            if(!(ch->sample>=start&&ch->sample<end))return NULL;
            start=(unsigned)ch->sample;
        }
        if(end-start>HLP_HW_CACHE_BYTES/2-total)return NULL;
        scratch.word[count].wave=w;scratch.word[count].offset=total;
        scratch.word[count].start=start;scratch.word[count].end=end;
        total+=end-start;count++;
    }
    if(count<2)return NULL;
    scratch.count=count;
    hlp_hw_sentence *s=HLP_HW_ALLOC(sizeof(*s));
    if(!s)return NULL;
    *s=scratch;
    /* Pin future source words before an allocator can reclaim retired audio. */
    voice->sentence=s;
    int16_t *pcm;
    hlp_hw_sample *sample=hlp_hw_reserve(total,&pcm);
    if(!sample)return NULL; /* caller releases the sentence on fallback */
    for(unsigned j=0;j<count;j++)
        hlp_hw_copy(pcm+s->word[j].offset,s->word[j].wave,s->word[j].start,
            s->word[j].end-s->word[j].start);
    sample->pcm=hlp_hw_publish(pcm,total*sizeof(*pcm));
    return sample; /* key NULL: freed as soon as the voice releases it */
}

static void hlp_hw_sentence_cursor(channel_t *ch,hlp_hw_channel *voice,unsigned cursor)
{
    hlp_hw_sentence *s=voice->sentence;
    unsigned current=s->current;
    while(current+1<s->count&&cursor>=s->word[current+1].offset){
        VOX_FreeWord(ch);
        current++;s->current=current;ch->word_index=s->first+current;
        ch->sfx=ch->words[ch->word_index].sfx;
        /* Every future word was resident and pinned. VOX_LoadWord also
         * preserves the original flags, trimming and prefetch hints. */
        VOX_LoadWord(ch);
        voice->sfx=ch->sfx;
    }
    unsigned position=s->word[current].start+cursor-s->word[current].offset;
    if(position>s->word[current].end)position=s->word[current].end;
    unsigned previous=ch->sample;
    if(previous>position)previous=position;
    hlp_hw_mouth(ch,s->word[current].wave,previous,position);
    ch->sample=position;
}
