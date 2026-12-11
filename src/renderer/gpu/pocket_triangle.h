/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HLP_POCKET_TRIANGLE_H
#define HLP_POCKET_TRIANGLE_H
#include <stdint.h>
#include <limits.h>

/* GPU float-compressed inverse depth, shared with software fallback pixels. */
static inline uint16_t hlp_depth_pack(uint32_t z)
{
    if(!z)return 0;
    unsigned e=31-__builtin_clz(z);
    return (e<<11)|((e>=11?z>>(e-11):z<<(11-e))&2047);
}
static inline int32_t hlp_sat32(int64_t x)
{return x>INT32_MAX?INT32_MAX:x<INT32_MIN?INT32_MIN:(int32_t)x;}
/* Signed 64x31 multiply, arithmetic shift and saturation without __int128
 * (RV32 does not provide that type). All intermediate arithmetic is unsigned. */
static int32_t hlp_scale_gradient(int64_t num,uint32_t recip,int shift,int detnegative)
{
    uint64_t n=num<0?0-(uint64_t)num:(uint64_t)num;
    uint64_t lo=(n&0xffffffffu)*recip;
    uint64_t hi=(n>>32)*recip+(lo>>32);
    uint64_t result;
    int remainder;
    if(shift>=32){
        result=hi>>(shift-32);
        remainder=(uint32_t)lo!=0 || (hi&(((uint64_t)1<<(shift-32))-1))!=0;
    } else {
        result=hi>UINT64_MAX/2?UINT64_MAX:(hi<<1)|((uint32_t)lo>>31);
        remainder=((uint32_t)lo&0x7fffffffu)!=0;
    }
    if(num<0&&remainder&&result!=UINT64_MAX)result++;
    int negative=(num<0)^detnegative;
    if(negative)return result>=0x80000000u?INT32_MIN:-(int32_t)result;
    return result>INT32_MAX?INT32_MAX:(int32_t)result;
}
static void hlp_depth_plane(const int16_t xy[3][2],const int32_t z[3],int32_t p[3])
{
    unsigned i[3]={0,1,2},t;
    if(xy[i[1]][1]<xy[i[0]][1]){t=i[0];i[0]=i[1];i[1]=t;}
    if(xy[i[2]][1]<xy[i[1]][1]){t=i[1];i[1]=i[2];i[2]=t;}
    if(xy[i[1]][1]<xy[i[0]][1]){t=i[0];i[0]=i[1];i[1]=t;}
    int64_t dx1=xy[i[1]][0]-xy[i[0]][0],dx2=xy[i[2]][0]-xy[i[0]][0];
    int64_t dy1=xy[i[1]][1]-xy[i[0]][1],dy2=xy[i[2]][1]-xy[i[0]][1];
    int64_t det=dx1*dy2-dx2*dy1;
    uint64_t mag=det<0?-det:det;
    int n=mag<=8192?31:44;
    if(!mag)mag=1;
    uint64_t recip=(((uint64_t)1<<n)+(mag>>1))/mag;
    if(recip>INT32_MAX)recip=INT32_MAX;
    int64_t a=hlp_sat32((int64_t)z[i[1]]-z[i[0]]),b=hlp_sat32((int64_t)z[i[2]]-z[i[0]]);
    p[1]=hlp_scale_gradient(16*(a*dy2-b*dy1),recip,n,det<0);
    p[2]=hlp_scale_gradient(16*(b*dx1-a*dx2),recip,n,det<0);
    p[0]=(uint32_t)((int64_t)z[i[0]]-(((int64_t)p[1]*xy[i[0]][0])>>4)
             -(((int64_t)p[2]*xy[i[0]][1])>>4)+(p[1]>>1)+(p[2]>>1));
}

typedef void (*hlp_triangle_span_fn)(void *,int,int,int);
/* Exact top/left Q12.4 edge coverage used by the hardware, including clipping. */
static void hlp_triangle_spans(const int16_t xy[3][2],int x0,int y0,int x1,int y1,
                               hlp_triangle_span_fn draw,void *context)
{
    int x[3]={xy[0][0],xy[1][0],xy[2][0]},y[3]={xy[0][1],xy[1][1],xy[2][1]};
    #define HLP_SWAP(a,b) do{int t=x[a];x[a]=x[b];x[b]=t;t=y[a];y[a]=y[b];y[b]=t;}while(0)
    if(y[1]<y[0])HLP_SWAP(0,1);if(y[2]<y[1])HLP_SWAP(1,2);if(y[1]<y[0])HLP_SWAP(0,1);
    #undef HLP_SWAP
    int64_t det=(int64_t)(x[1]-x[0])*(y[2]-y[0])-(int64_t)(x[2]-x[0])*(y[1]-y[0]);
    if(!det)return;
    int ll=det>0;
    int64_t sl[3];int ia[3]={0,0,1},ib[3]={2,1,2};
    for(int k=0;k<3;k++){
        int dx=x[ib[k]]-x[ia[k]],dy=y[ib[k]]-y[ia[k]];
        sl[k]=dy?((int64_t)(dx<0?-dx:dx)<<16)/(dy<0?-dy:dy):0;
        if((dx<0)^(dy<0))sl[k]=-sl[k];
    }
    int ys=(y[0]+7)>>4,ym=(y[1]+7)>>4,ye=(y[2]+7)>>4;
    if(ys<y0)ys=y0;if(ye>y1)ye=y1;
    int bottom=ys>=ym;
    int64_t xl=(int64_t)x[0]*4096+((sl[0]*((int64_t)ys*16+8-y[0]))>>4);
    int64_t xr=(int64_t)x[bottom?1:0]*4096+((sl[bottom?2:1]*((int64_t)ys*16+8-y[bottom?1:0]))>>4);
    if(!ll){int64_t t=xl;xl=xr;xr=t;}
    int64_t mid=(sl[2]*((int64_t)ym*16+8-y[1]))>>4;
    for(int yy=ys;yy<ye;yy++){
        int a=(xl+32767)>>16,b=(xr+32767)>>16;
        if(a<x0)a=x0;if(b>x1)b=x1;
        if(b>a)draw(context,yy,a,b);
        if(!bottom&&yy+1>=ym){bottom=1;if(ll){xl+=sl[0];xr=(int64_t)x[1]*4096+mid;}else{xr+=sl[0];xl=(int64_t)x[1]*4096+mid;}}
        else if(ll){xl+=sl[0];xr+=sl[bottom?2:1];}else{xr+=sl[0];xl+=sl[bottom?2:1];}
    }
}
#endif
