/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Stock effects commonly advance by exactly 1/2, 1 or 2 source samples.
 * Keep those bounded mixing intervals in half-sample integers, avoiding
 * RV32 soft-double ceil/floor/division. Arbitrary pitch/time compression and
 * non-half-integral cursors retain the upstream path. PCM/DSP stay unchanged. */
static int hlp_half_cursor(double value,uint32_t *out)
{
    uint64_t bits;memcpy(&bits,&value,sizeof(bits));
    if(!bits){*out=0;return 1;}
    int exponent=(int)((bits>>52)&2047)-1022;
    if((bits>>63)||exponent<0||exponent>30)return 0;
    uint64_t mantissa=(bits&UINT64_C(0xfffffffffffff))|UINT64_C(0x10000000000000);
    unsigned shift=52-(unsigned)exponent;
    if(mantissa&((UINT64_C(1)<<shift)-1))return 0;
    *out=(uint32_t)(mantissa>>shift);return 1;
}
static double hlp_half_double(uint32_t half)
{
    uint64_t bits=0;
    if(half){
        unsigned exponent=31u-(unsigned)__builtin_clz(half);
        bits=((uint64_t)(exponent+1022)<<52)|
            (((uint64_t)half<<(52-exponent))&UINT64_C(0xfffffffffffff));
    }
    double value;memcpy(&value,&bits,sizeof(value));return value;
}
/* Nearest-neighbour half-rate playback repeats each sample twice. Share the
 * sample loads and volume multiplies for the pair, including an odd initial
 * half phase and odd output tail. Interpolated playback retains S_MixAudio. */
#define HLP_HALF_MIX(width,channels) \
static void hlp_mix_half_##width##_##channels(portable_samplepair_t *dst,const int vol[2],const void *pcm,int fraction,int count) \
{ \
    const int##width##_t *src=pcm;int i=0,j=0; \
    if(fraction&&count){ \
        dst[i].left+=(src[j*channels]*vol[0])>>(width-8); \
        dst[i].right+=(src[j*channels+channels-1]*vol[1])>>(width-8);i++;j++; \
    } \
    _Pragma("GCC unroll 2") /* fewer taken loop branches */ \
    for(;i+1<count;i+=2,j++){ \
        int l=(src[j*channels]*vol[0])>>(width-8),r=(src[j*channels+channels-1]*vol[1])>>(width-8); \
        dst[i].left+=l;dst[i].right+=r;dst[i+1].left+=l;dst[i+1].right+=r; \
    } \
    if(i<count){ \
        dst[i].left+=(src[j*channels]*vol[0])>>(width-8); \
        dst[i].right+=(src[j*channels+channels-1]*vol[1])>>(width-8); \
    } \
}
HLP_HALF_MIX(8,1)
HLP_HALF_MIX(8,2)
HLP_HALF_MIX(16,1)
HLP_HALF_MIX(16,2)
#undef HLP_HALF_MIX
/* -1 means the caller must use its original general mixer. */
static int HLP_MixRegularRate(portable_samplepair_t *pbuf,channel_t *chan,
    int num_samples,int out_rate,double pitch,int offset,int timecompress,const int pvol[2])
{
    uint64_t pitch_bits;memcpy(&pitch_bits,&pitch,sizeof(pitch_bits));
    if(timecompress||pitch_bits!=UINT64_C(0x3ff0000000000000)||out_rate!=22050||
       num_samples<0||num_samples>4096)return -1;
    const wavdata_t *wav=chan->sfx->cache;
    unsigned step=wav->rate==11025?1:wav->rate==22050?2:wav->rate==44100?4:0;
    uint32_t position,forced;
    if(!step||!hlp_half_cursor(chan->sample,&position)||
       !hlp_half_cursor(chan->forced_end,&forced)||position>UINT32_C(0x7fff0000))return -1;
    if(FBitSet(chan->flags,FL_CHAN_FINISHED))return 0;
    if(forced&&position+(unsigned)num_samples*step>=forced){
        if(forced<position)return -1;
        SetBits(chan->flags,FL_CHAN_FINISHED);
        num_samples=(int)((forced-position)/step);
    }
    int mixed=0,lookahead=s_lerping.value?1:0;
    const double rate=step==1?0.5:step==2?1.0:2.0;
    while(num_samples>0){
        uint32_t end=position+(unsigned)num_samples*step;
        int request=(int)((end+1)/2-position/2)+lookahead;
        const void *audio=NULL;
        int available=S_RetrieveAudioSamples(wav,&audio,(int)(position/2),request,
            FBitSet(chan->flags,FL_CHAN_USE_LOOP));
        if(!available)break;
        int fraction=position&1;
        qboolean lerp=lookahead&&available>=2;
        int count=num_samples;
        if(request>available){
            count=lerp?((available-1)*2-fraction)/(int)step:
                (available*2-fraction+(int)step-1)/(int)step;
            if(count>num_samples)count=num_samples;
        }
        if(count<=0){lerp=false;count=1;}
        portable_samplepair_t *dst=pbuf+offset+mixed;
        if(step==1&&!lerp){
            if(wav->channels==1){
                if(wav->width==1)hlp_mix_half_8_1(dst,pvol,audio,fraction,count);
                else hlp_mix_half_16_1(dst,pvol,audio,fraction,count);
            }else{
                if(wav->width==1)hlp_mix_half_8_2(dst,pvol,audio,fraction,count);
                else hlp_mix_half_16_2(dst,pvol,audio,fraction,count);
            }
        }else S_MixAudio(dst,pvol,audio,wav->channels,wav->width,
            fraction?0.5:0.0,rate,count,lerp);
        position+=(unsigned)count*step;mixed+=count;num_samples-=count;
    }
    chan->sample=hlp_half_double(position);
    if(num_samples>0)SetBits(chan->flags,FL_CHAN_FINISHED);
    return mixed;
}
