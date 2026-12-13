/* SPDX-License-Identifier: GPL-3.0-or-later
 * Keep the wire format and original quantization. Coalesce runs of unchanged
 * entity fields into one bounded write; custom encoders still run first.
 */
static void HLP_DeltaBitRun(sizebuf_t *msg,unsigned bits,unsigned count)
{
    if((int)count<=msg->nDataBits-msg->iCurBit)MSG_WriteUBitLong(msg,bits,count);
    else for(unsigned i=0;i<count;i++)MSG_WriteOneBit(msg,(bits>>i)&1u);
}
static int HLP_DeltaWriteFields(sizebuf_t *msg,delta_t *field,int count,
    const void *from,const void *to,double timebase)
{
    unsigned zeroes=0;int changed=0;
    for(int i=0;i<count;i++,field++){
        if(Delta_CompareField(field,from,to)){
            if(++zeroes==32){HLP_DeltaBitRun(msg,0,32);zeroes=0;}
        }else{
            HLP_DeltaBitRun(msg,1u<<zeroes,zeroes+1);zeroes=0;
            Delta_WriteField_(msg,field,from,to,timebase);changed++;
        }
    }
    if(zeroes)HLP_DeltaBitRun(msg,0,zeroes);
    return changed;
}
