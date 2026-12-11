/* SPDX-License-Identifier: GPL-3.0-or-later
 * The server has selected a sentence, but the client has not loaded its first
 * word yet. Parse a private copy using the playback parser. Never register an
 * sfx or alter VOX_IN_CACHE, playback cursors, channel state or random state. */
static int hlp_sentence_prefetch(const char *sentence,int check)
{
    if(!sentence)return -1;
    while(*sentence==' '||*sentence=='\t')sentence++;
    /* The legacy directory parser writes a terminator at len. Validate the
     * hint first so malformed optional data cannot write past its buffer. */
    const char *start=sentence+(*sentence=='/');
    const char *slash=Q_strrchr(start,'/');
    char directory[32]={0},buffer[512]={0};
    if(slash&&slash-start+1>=sizeof directory)return -1;
    const char *words=VOX_GetDirectory(directory,sentence,sizeof directory);
    if(!words||Q_strlen(words)>=sizeof buffer)return -1;
    /* VOX_ParseString expects balanced parameter brackets. A hint may ignore
     * malformed sentences; the original demand path retains error handling. */
    int brackets=0;
    for(const char *p=words;*p;p++){
        if(*p=='('){if(brackets++)return -1;}
        if(*p==')'){if(--brackets<0)return -1;}
    }
    if(brackets)return -1;
    Q_strncpy(buffer,words,sizeof buffer);
    char *parsed[CVOXWORDMAX]={0};
    int count=VOX_ParseString(buffer,parsed),hinted=0;
    voxword_t defaults,word;
    VOX_MakeDefaultWordParams(&defaults);
    for(int i=0;i<count&&hinted<4;i++){
        if(!VOX_ParseWordParams(parsed[i],&word,&defaults))continue;
        char name[MAX_QPATH];
        if(Q_snprintf(name,sizeof name,"%s%s",directory,parsed[i])<0)return -1;
        extern int HLP_SoundReady(const char *);
        if(check)return HLP_SoundReady(name);
        extern void HLP_PrefetchSoundName(const char *);
        HLP_PrefetchSoundName(name);hinted++;
    }
    return -1;
}
void HLP_PrefetchSentence(int index)
{
    if(index<0||index>=cszrawsentences||!rgpszrawsentence[index])return;
    hlp_sentence_prefetch(rgpszrawsentence[index]+Q_strlen(rgpszrawsentence[index])+1,0);
}
int HLP_SentenceReady(const char *name)
{
    return name&&*name?hlp_sentence_prefetch(VOX_LookupString(name),1):-1;
}
