/* SPDX-License-Identifier: Apache-2.0 */
#ifndef HLP_NETWORK_MATH_H
#define HLP_NETWORK_MATH_H
#include <math.h>
#include <stdint.h>

/* Exactly Q_equal(float_value, 1.0) with EQUAL_EPSILON=0.001f.
 * Directed endpoints matter: simply changing 1.0 to 1.0f admits an extra
 * float at the upper boundary and changes the encoded/decoded value. */
static inline int HLP_UnitMultiplier(float x)
{
    return x>=0.999000012874603271484375f&&x<=1.000999927520751953125f;
}

/* Both inputs are float, so their exact product fits in double. Use the
 * FPU's residual to retain truncation at integer boundaries. Large values
 * retain the original full-range path; they are uncommon entity fields.
 * Fusing the residual is required even with implicit contraction disabled. */
static inline int HLP_TruncFloatProduct(float a,float b)
{
    float p=a*b;
    if(fabsf(p)<0x1p23f){
        int i=(int)p;
        if((float)i==p){
            float residual=fmaf(a,b,-p);
            if(p>0.0f&&residual<0.0f)--i;
            else if(p<0.0f&&residual>0.0f)++i;
        }
        return i;
    }
    return (int)((double)a*(double)b);
}

/* Q_rint(a * (double)b), including products just below a half-integer.
 * TwoSum retains the low part of adding 1/2 before the integer conversion. */
static inline int HLP_RoundFloatProduct(float a,float b)
{
    float p=a*b,offset=p<0.0f?-0.5f:0.5f,h=p+offset;
    if(fabsf(h)<0x1p23f){
        int i=(int)h;
        if((float)i==h){
            float v=h-p;
            float tail=((p-(h-v))+(offset-v))+fmaf(a,b,-p);
            if(h>0.0f&&tail<0.0f)--i;
            else if(h<0.0f&&tail>0.0f)++i;
        }
        return i;
    }
    double exact=(double)a*(double)b;
    return (int)(exact+(exact<0.0?-0.5:0.5));
}

/* A binary float modulo the integer 360 is exactly representable as a
 * float. Scaling by 2^bits is also exact. Keep GoldSrc's truncation BEFORE
 * integer division rather than rounding an angle directly to a bit field. */
static inline uint32_t HLP_EncodeBitAngle(float angle,unsigned bits)
{
    float remainder=fabsf(angle)<360.0f?angle:fmodf(angle,360.0f);
    uint32_t scale=UINT32_C(1)<<bits;
    float scaled=remainder*(float)scale;
    int64_t encoded=bits<=22?(int32_t)scaled/360:(int64_t)scaled/360;
    return (uint32_t)encoded&(scale-1u);
}
#endif
