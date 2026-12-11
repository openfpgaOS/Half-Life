/* SPDX-License-Identifier: GPL-3.0-or-later */
int HLP_VOXRange(const voxword_t *word,wavdata_t *wave,unsigned *start,unsigned *end)
{
    if(!wave||wave->channels!=1||wave->type!=WF_PCMDATA||
       (wave->width!=1&&wave->width!=2)||!wave->samples||
       wave->samples>1024u*1024u/2||
       (size_t)wave->samples*wave->width>wave->size)return 0;
    channel_t temp={0};
    int a=word->start,b=word->end;
    if(b<=a)b=0;
    S_TrimStartEndTimes(&temp,wave,round(a*0.01f*wave->samples),round(b*0.01f*wave->samples));
    if(!(temp.sample>=0&&temp.sample<temp.forced_end&&temp.forced_end<=wave->samples))return 0;
    *start=(unsigned)temp.sample;*end=(unsigned)temp.forced_end;return 1;
}
