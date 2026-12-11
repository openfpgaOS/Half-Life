/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The dry mixer needs no intermediate gain/merge pass. Preserve the original
 * integer multiplication, shift, addition and final clipping order.
 * The usual case (master gain below 1, no raw stream) handles eight
 * independent samples per iteration, so each load and multiply has time to
 * complete before its result is used, and the rare clipping is moved out of
 * the straight path (a taken branch costs the core two cycles). The results
 * are the same. */
static inline int HLP_Clip16(int x)
{
    /* CLIP16 is the identity on [lo, hi]: one unsigned range check. */
    const int lo = CLIP16(-0x7fffffff - 1), hi = CLIP16(0x7fffffff);
    if(__builtin_expect((unsigned)x - (unsigned)lo > (unsigned)hi - (unsigned)lo, 0)) return CLIP16(x);
    return x;
}
static void HLP_WriteDryStereo(short *restrict out,const int *restrict room,
    const int *restrict direct,int count,int gain)
{
    int i=0;
    if(gain!=256&&!direct)
        for(;i+8<=count;i+=8){
            int a=room[i],b=room[i+1],c=room[i+2],d=room[i+3];
            int e=room[i+4],f=room[i+5],g=room[i+6],h=room[i+7];
            a=(a*gain)>>8;b=(b*gain)>>8;c=(c*gain)>>8;d=(d*gain)>>8;
            e=(e*gain)>>8;f=(f*gain)>>8;g=(g*gain)>>8;h=(h*gain)>>8;
            out[i]=HLP_Clip16(a);out[i+1]=HLP_Clip16(b);out[i+2]=HLP_Clip16(c);out[i+3]=HLP_Clip16(d);
            out[i+4]=HLP_Clip16(e);out[i+5]=HLP_Clip16(f);out[i+6]=HLP_Clip16(g);out[i+7]=HLP_Clip16(h);
        }
    for(;i<count;i++){
        int value=gain==256?room[i]:(room[i]*gain)>>8;
        if(direct)value+=direct[i];
        out[i]=CLIP16(value);
    }
}
