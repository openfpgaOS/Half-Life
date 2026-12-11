/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "memo_storage.h"
hlp_memo_storage_t *hlp_memo;
unsigned hlp_studio_generation=1;
static hlp_memo_storage_t storage;
extern float __real_sinf(float), __real_cosf(float);
extern double __real_sin(double), __real_cos(double);
extern int HLP_TrigVisual(int);
extern void HLP_DegSinCos(float,float *,float *);
extern void HLP_GameSinCos(float,float *,float *);
extern float HLP_SinOnce(float);
extern void HLP_SlerpAngle(float,float *,float *);

/* The uncached sine and the slerp angle memo return the wrapped results. */
static void check_slerp(float x, float cosom)
{
    float once = HLP_SinOnce(x), wrapped = sinf(x);
    assert(!memcmp(&once, &wrapped, sizeof once));
    for (unsigned repeat = 0; repeat < 2; repeat++) {
        float omega, sinom, expected = acosf(cosom), expected_sin = sinf(expected);
        HLP_SlerpAngle(cosom, &omega, &sinom);
        assert(!memcmp(&omega, &expected, sizeof omega));
        assert(!memcmp(&sinom, &expected_sin, sizeof sinom));
    }
}

static int same_float(float a,float b,float angle)
{
    if(isnan(a)&&isnan(b))return 1;
    if(!memcmp(&a,&b,4))return 1;
    return isfinite(angle)&&fabsf(angle)<=32768.0f&&angle!=0.0f&&fabsf(a-b)<=2.5e-7f;
}

static void check(double x)
{
    float f = (float)x;
    for (unsigned repeat = 0; repeat < 3; repeat++) {
        float gs,gc,es=__real_sin((double)f),ec=__real_cos((double)f);
        HLP_GameSinCos(f,&gs,&gc);
        assert(same_float(es,gs,f));
        assert(same_float(ec,gc,f));
        errno = 0; float fs = __real_sinf(f); int e = errno;
        errno = 0; float cs = sinf(f); assert(errno == e);
        assert(same_float(fs,cs,f));
        float fc = __real_cosf(f), cc = cosf(f);
        assert(same_float(fc,cc,f));
        errno = 0; double ds = __real_sin(x); e = errno;
        errno = 0; double vs = sin(x); assert(errno == e);
        assert((isnan(ds) && isnan(vs)) || !memcmp(&ds, &vs, sizeof ds));
        double dc = __real_cos(x), vc = cos(x);
        assert((isnan(dc) && isnan(vc)) || !memcmp(&dc, &vc, sizeof dc));
    }
}
int main(void)
{
    const double corners[] = {0., -0., 1e-30, -1e-30, 1e30, -1e30, INFINITY, -INFINITY, NAN};
    for (unsigned i = 0; i < sizeof corners / sizeof *corners; i++) check(corners[i]);
    uint32_t rng = 197;
    for (unsigned i = 0; i < 20000; i++) {
        rng = rng * 1664525u + 1013904223u;
        check((int32_t)rng * (1.0 / 16777216.0));
        check(1.5707963267948966); check(-0.0); check(0.0);
    }
    for(unsigned i=0;i<100000;i++){
        rng=rng*1664525u+1013904223u;
        float x=(int32_t)rng*(1.0f/65536.0f);
        check(x); /* visual and simulation caches must remain independent */
        float angle=(float)((double)x*(3.14159265358979323846/180.0));
        float rs=__real_sinf(angle),rc=__real_cosf(angle),cs,cc;
        HLP_DegSinCos(x,&cs,&cc);
        assert(same_float(rs,cs,angle)&&same_float(rc,cc,angle));
        assert(HLP_TrigVisual(1)==0);
        assert(fabsf(sinf(x)-__real_sinf(x))<=2.5e-7f);
        assert(fabsf(cosf(x)-__real_cosf(x))<=2.5e-7f);
        HLP_DegSinCos(x,&cs,&cc);
        assert(fabsf(cs-rs)<=2.5e-7f&&fabsf(cc-rc)<=2.5e-7f);
        double d=x,ds=__real_sin(d),dc=__real_cos(d),s=sin(d),c=cos(d);
        assert(!memcmp(&ds,&s,sizeof d)&&!memcmp(&dc,&c,sizeof d));
        assert(HLP_TrigVisual(0)==1);
        check(x);
    }
    HLP_MemoInit(&storage);
    for(unsigned run=0;run<4;run++){
        unsigned mode=run&1;
        hlp_memo=run<2?&storage:NULL; /* with and without memo storage */
        HLP_TrigVisual(mode);
        for(unsigned i=0;i<sizeof corners/sizeof *corners;i++)check_slerp((float)corners[i],(float)corners[i]);
        for(unsigned i=0;i<200000;i++){
            rng=rng*1664525u+1013904223u;
            float x=(int32_t)rng*(1.0f/(i&1?65536.0f:1e9f));
            float c=(float)(rng>>8)*(2.0f/16777216.0f)-1.0f;
            check_slerp(x,(i%7)?c:(float)((rng>>20)&15)*0.125f-1.0f); /* repeated cosines */
        }
    }
    hlp_memo=NULL;
    HLP_TrigVisual(1);
    for(unsigned i=0;i<sizeof corners/sizeof *corners;i++)check(corners[i]);
    HLP_TrigVisual(0);
    puts("Trig cache: bounded float error, exact double APIs, scope isolation, collisions, signed zero, nonfinite errors, uncached sines and slerp angles passed");
}
