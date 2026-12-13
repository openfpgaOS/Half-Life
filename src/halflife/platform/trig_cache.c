/* SPDX-License-Identifier: Apache-2.0 */
#include <stdint.h>
#include <string.h>
#include "render_math.h"
#include "float_math.h"
#include "memo_storage.h"

/* Memoize float trig without angle quantization. Bounded simulation angles
 * use the compensated float kernel; visuals keep their established kernel.
 * Huge/nonfinite arguments and genuine double APIs retain original libm.
 * The engine is single threaded and retains the default rounding mode. */
#define SLOTS 128
static struct { uint32_t key, valid; float value[2]; } floats[2][SLOTS];
static struct { uint64_t key; uint32_t valid; double value[2]; } doubles[SLOTS];
static struct { uint32_t key,valid; float sine,cosine; } degrees[2][SLOTS];
static struct { uint32_t key,valid; float sine,cosine; } game_angles[SLOTS];
/* Read directly by the inline bone quaternion memo key. */
unsigned hlp_trig_visual_math;
#define visual_math hlp_trig_visual_math
int HLP_TrigVisualMode(void){return visual_math;}
int HLP_TrigVisual(int enabled)
{
    int previous=visual_math;
    visual_math=enabled!=0;
    return previous;
}
extern float __real_sinf(float), __real_cosf(float);
extern double __real_sin(double), __real_cos(double);

static unsigned index_for(uint32_t key)
{
    key ^= key >> 16;
    key *= 0x7feb352du;
    key ^= key >> 15;
    return key & (SLOTS - 1);
}

static float cached_float(float x, unsigned cosine)
{
    uint32_t key;
    memcpy(&key, &x, sizeof key);
    if ((key & 0x7f800000u) == 0x7f800000u)
        return cosine ? __real_cosf(x) : __real_sinf(x);
    __typeof__(floats[0]) *table=&floats[visual_math];
    unsigned i = index_for(key), bit = 1u << cosine;
    if ((*table)[i].key != key) {
        (*table)[i].key = key;
        (*table)[i].valid = 0;
    }
    if (!((*table)[i].valid & bit)) {
        /* Keep visual and simulation results in separate tables. */
        if(visual_math && (key&0x7fffffffu)>=0x39800000u && fabsf(x)<=32768.0f){
            hlp_render_sincos(x,&(*table)[i].value[0],&(*table)[i].value[1]);
            (*table)[i].valid=3;
        }else if(!visual_math && hlp_float_sincos(x,
                    &(*table)[i].value[0],&(*table)[i].value[1])){
            (*table)[i].valid=3;
        }else{
            (*table)[i].value[cosine] = cosine ? __real_cosf(x) : __real_sinf(x);
            (*table)[i].valid |= bit;
        }
    }
    return (*table)[i].value[cosine];
}

/* Memoize before degree-to-radian conversion. Keep the original rounded
 * angle; repeated axes need neither the conversion nor two trig lookups. */
void HLP_DegSinCos(float x,float *sine,float *cosine)
{
    uint32_t key;memcpy(&key,&x,sizeof key);
    if((key&0x7f800000u)==0x7f800000u){
        float angle=(float)((double)x*0.017453292519943295);
        *sine=cached_float(angle,0);*cosine=cached_float(angle,1);return;
    }
    __typeof__(degrees[0][0]) *entry=&degrees[visual_math][index_for(key)];
    if(!entry->valid||entry->key!=key){
        float angle=(float)((double)x*0.017453292519943295);
        entry->key=key;entry->sine=cached_float(angle,0);entry->cosine=cached_float(angle,1);entry->valid=1;
    }
    *sine=entry->sine;*cosine=entry->cosine;
}

static double cached_double(double x, unsigned cosine)
{
    uint64_t key;
    memcpy(&key, &x, sizeof key);
    if ((key & UINT64_C(0x7ff0000000000000)) == UINT64_C(0x7ff0000000000000))
        return cosine ? __real_cos(x) : __real_sin(x);
    unsigned i = index_for((uint32_t)key ^ (uint32_t)(key >> 32)), bit = 1u << cosine;
    if (doubles[i].key != key) {
        doubles[i].key = key;
        doubles[i].valid = 0;
    }
    if (!(doubles[i].valid & bit)) {
        doubles[i].value[cosine] = cosine ? __real_cos(x) : __real_sin(x);
        doubles[i].valid |= bit;
    }
    return doubles[i].value[cosine];
}

/* Exactly cached_float(x, 0) for the current mode, without the table: the
 * fractional slerp angles below are nearly always new, so the lookup and
 * the second (cosine) store only cost. The cache is a pure memo. */
float HLP_SinOnce(float x)
{
    uint32_t key;
    float s, c;
    memcpy(&key, &x, sizeof key);
    if ((key & 0x7f800000u) == 0x7f800000u)
        return __real_sinf(x);
    if (visual_math) {
        if ((key & 0x7fffffffu) >= 0x39800000u && fabsf(x) <= 32768.0f) {
            hlp_render_sincos(x, &s, &c);
            return s;
        }
    } else if (hlp_float_sincos(x, &s, &c))
        return s;
    return __real_sinf(x);
}

/* Slerp: omega = acos(cosom) and sin(omega) depend on cosom alone, and
 * keyframe pairs repeat far more often than their fractions. Same calls as
 * the original (float acos, wrapped sin under the current mode). Without
 * memo storage (memo_storage.h) both are computed every time. */
void HLP_SlerpAngle(float cosom, float *omega, float *sinom)
{
    if (!hlp_memo) {
        *omega = acosf(cosom);
        *sinom = cached_float(*omega, 0);
        return;
    }
    uint32_t key;
    memcpy(&key, &cosom, sizeof key);
    uint32_t h = key ^ (key >> 16);
    h *= 0x7feb352du;
    __typeof__(hlp_memo->slerp_angles[0][0]) *entry =
        &hlp_memo->slerp_angles[visual_math][(h ^ (h >> 15)) & (HLP_SLERP_ANGLE_SLOTS - 1)];
    if (!entry->valid || entry->key != key) {
        entry->omega = acosf(cosom);
        entry->sine = cached_float(entry->omega, 0);
        entry->key = key;
        entry->valid = 1;
    }
    *omega = entry->omega;
    *sinom = entry->sine;
}

float __wrap_sinf(float x) { return cached_float(x, 0); }
float __wrap_cosf(float x) { return cached_float(x, 1); }
double __wrap_sin(double x) { return cached_double(x, 0); }
double __wrap_cos(double x) { return cached_double(x, 1); }

/* Shared movement already supplies float radians and consumes float axes.
 * Avoid promoting every cache miss into the double libm implementation. */
void HLP_GameSinCos(float x,float *sine,float *cosine)
{
    uint32_t key;memcpy(&key,&x,4);
    if((key&0x7f800000u)==0x7f800000u){
        *sine=__real_sin((double)x);*cosine=__real_cos((double)x);return;
    }
    __typeof__(game_angles[0]) *entry=&game_angles[index_for(key)];
    if(!entry->valid||entry->key!=key){
        if(!hlp_float_sincos(x,&entry->sine,&entry->cosine)){
            entry->sine=cached_double((double)x,0);
            entry->cosine=cached_double((double)x,1);
        }
        entry->key=key;entry->valid=1;
    }
    *sine=entry->sine;*cosine=entry->cosine;
}
