"""Compare optional sentence hints to the real playback parser, without state changes."""
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


class AsyncAssetTests(unittest.TestCase):
    def test_sentence_lookahead(self):
        source = (ROOT/'src/halflife/vendor/xash3d/engine/client/sound/s_vox.c').read_text()
        parser = source[source.index('static const char *VOX_GetDirectory('):
                        source.index('static void VOX_ReadSentenceFile_(')]
        parser = parser.replace('void VOX_LoadSound(', '#include "pocket_vox_prefetch.inc"\nvoid VOX_LoadSound(', 1)
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdarg.h>
#define CVOXWORDMAX 64
#define MAX_QPATH 64
#define MAX_SYSPATH 1024
#define FL_VOXWORD_IN_CACHE 1
#define S_WARN ""
#define S_ERROR ""
#define true 1
#define false 0
#define bound(a,b,c) ((b)<(a)?(a):((b)>(c)?(c):(b)))
#define Q_strlen strlen
#define Q_strrchr strrchr
#define Q_stricmp strcasecmp
#define Q_atoi atoi
#define SetBits(x,b) ((x)|=(b))
#define Q_strncpy(a,b,n) snprintf(a,n,"%s",b)
#define Mem_Malloc(pool,n) malloc(n)
#define Mem_Free2(p) do {free(*(p));*(p)=NULL;} while(0)
typedef unsigned char byte;
typedef int qboolean;
typedef struct {int unused;} sfx_t;
typedef struct {int volume,pitch,start,end,timecompress,flags;sfx_t *sfx;} voxword_t;
typedef struct {voxword_t *words;sfx_t *sfx;int word_index;} channel_t;
static int cszrawsentences=1;
static char *rgpszrawsentence[4096];
static const char *voxperiod="_period",*voxcomma="_comma";
static unsigned hints,loads,rejected;
static char hinted[4][MAX_QPATH],loaded[CVOXWORDMAX][MAX_SYSPATH];
static sfx_t fake_sfx[CVOXWORDMAX];
static int Q_isdigit(const char *s){if(!*s)return 0;for(;*s;s++)if(!isdigit((byte)*s))return 0;return 1;}
static int Q_snprintf(char *dst,size_t cap,const char *fmt,...){
 va_list a;va_start(a,fmt);int n=vsnprintf(dst,cap,fmt,a);va_end(a);return n<0||(size_t)n>=cap?-1:n;
}
static void Con_Printf(const char *fmt,...){(void)fmt;}
static void VOX_FreeWord(channel_t *ch){(void)ch;}
static void VOX_LoadWord(channel_t *ch){(void)ch;}
static sfx_t *S_FindName(const char *name,int *in_cache){
 assert(loads<CVOXWORDMAX);strcpy(loaded[loads],name);*in_cache=0;return &fake_sfx[loads++];
}
void HLP_PrefetchSoundName(const char *name){assert(hints<4);strcpy(hinted[hints++],name);}
static char checked[MAX_QPATH];
int HLP_SoundReady(const char *name){strcpy(checked,name);return 0;}
'''
        code += parser + r'''
static void check(const char *sentence){
 char entry[2048]={"TEST"};assert(strlen(sentence)<sizeof entry-5);strcpy(entry+5,sentence);
 char original[2048];memcpy(original,entry,sizeof entry);rgpszrawsentence[0]=entry;
 hints=loads=0;HLP_PrefetchSentence(0);assert(!loads&&!memcmp(original,entry,sizeof entry));
 int brackets=0,malformed=0;
 for(const char *p=sentence;*p;p++){
  if(*p=='('){if(brackets++)malformed=1;}
  if(*p==')'){if(--brackets<0)malformed=1;}
 }
 if(brackets||malformed){assert(!hints);rejected++;return;}
 unsigned count=hints;channel_t channel={0};VOX_LoadSound(&channel,"0");
 if(count!=(loads>4?4:loads))fprintf(stderr,"hints=%u loads=%u sentence=%s\n",count,loads,sentence);
 assert(count==(loads>4?4:loads));
 for(unsigned i=0;i<count;i++)assert(!strcmp(hinted[i],loaded[i]));
 if(count){assert(HLP_SentenceReady("0")==0&&!strcmp(checked,loaded[0]));}
 free(channel.words);
}
int main(int argc,char **argv){
 check("scientist/hello, doctor. (p120 v90) weartie(s10 e80) one two three");
 check("/fvox/(v50) _period four . five");check("(p120) hello world");check("barney/yup");
 hints=0;HLP_PrefetchSentence(-1);HLP_PrefetchSentence(1);assert(!hints);
 char malformed[]="TEST\0scientist/hello(p100";rgpszrawsentence[0]=malformed;HLP_PrefetchSentence(0);assert(!hints);
 char longdir[]="TEST\0abcdefghijklmnopqrstuvwxyz12345/hello";
 rgpszrawsentence[0]=longdir;HLP_PrefetchSentence(0);assert(!hints);
 unsigned retail=0;
 if(argc==2){
  FILE *f=fopen(argv[1],"r");assert(f);char line[2048];
  while(fgets(line,sizeof line,f)){
   char *p=line;while(isspace((byte)*p))p++;
   if(!*p||*p=='/'||*p=='#')continue;
   while(*p&&!isspace((byte)*p))p++;
   while(isspace((byte)*p))p++;
   p[strcspn(p,"\r\n")]=0;if(!*p)continue;
   check(p);retail++;
  }fclose(f);assert(retail>1000);
 }
 printf("Async sentence hints: exact playback words, parameters, punctuation, invalid inputs and %u retail sentences (%u malformed hints skipped); no sfx registration or mutation\n",retail,rejected);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            (out/'test.c').write_text(code)
            subprocess.run([os.environ.get('CC','cc'),'-std=c11','-O2','-fsanitize=address,undefined',
                            '-I'+str(ROOT/'src/halflife/xash'),str(out/'test.c'),'-o',str(out/'test')],check=True)
            args = [str(out/'test')]
            pak = ROOT/'build/game-data/hlvalve.pak'
            if pak.exists():
                with pak.open('rb') as stream:
                    magic, offset, size = struct.unpack('<4sII',stream.read(12))
                    self.assertEqual(magic,b'PACK')
                    stream.seek(offset)
                    entries = list(struct.iter_unpack('<56sII',stream.read(size)))
                    for name, offset, size in entries:
                        if name.split(b'\0')[0] == b'sound/sentences.txt':
                            stream.seek(offset); (out/'sentences.txt').write_bytes(stream.read(size))
                            args.append(str(out/'sentences.txt'));break
                    else:self.fail('Retail sentence fixture is missing from local PACK')
            subprocess.run(args,env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'},check=True)


if __name__ == '__main__':
    unittest.main()
