/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#define HLP_GPU_CAP_WIDE 1
#define OFGL_BOUNDS_GUARD 2
static int hlp_light_active,ofgl_world_raw_matrix=1,wide=1;
static float ofgl_depth_scale=1,ofgl_pc_xs=160,ofgl_pc_ys=160;
static struct cv {float value;} cv={1},*ofgl_geometry_cv=&cv,*hlp_gpu_cv=&cv;
static int ofgl_finite(float x){return isfinite(x);}
static int ofgl_supports(int bit){return bit&&wide;}
static void ofgl_prepare_projection(void){}
static void ofgl_world_prepare(void){}
static float seen_center[3],seen_extent[3],depth_min=128,depth_max=256;
static int classification=OFGL_BOUNDS_GUARD,calls;
static int ofgl_box_bounds(const float *center,const float *extent,float *lo,float *hi)
{memcpy(seen_center,center,12);memcpy(seen_extent,extent,12);*lo=depth_min;*hi=depth_max;calls++;return classification;}
#include "../src/renderer/gpu/pocket_effect_bounds.inc"
int main(void)
{
    float poly[4][5]={{-20,-10,2,0,0},{20,-10,2,0,0},{20,10,2,0,0},{-20,10,2,0,0}};
    hlp_effect_reset();
    assert(HLP_GL_EffectBegin(poly,poly[0],4,5,0)==1&&hlp_effect_ready);
    assert(seen_center[0]==0&&seen_center[1]==0&&seen_center[2]==2);
    assert(seen_extent[0]>=20&&seen_extent[1]>=10&&seen_extent[2]>0);
    for(int wave=-8;wave<=8;wave++){
        assert(HLP_GL_EffectBegin(poly,poly[0],4,5,wave)==1);
        assert(seen_extent[2]>=32*fabsf((float)wave));
    }
    /* Only immutable source bounds are cached. Camera/depth and wave bounds
     * must be recalculated even with the same polygon address. */
    depth_min=8;assert(!HLP_GL_EffectBegin(poly,poly[0],4,5,0)&&!hlp_effect_ready);
    depth_min=128;classification=-1;assert(HLP_GL_EffectBegin(poly,poly[0],4,5,0)==-1);
    classification=OFGL_BOUNDS_GUARD;poly[0][0]=-100;
    hlp_effect_reset();assert(HLP_GL_EffectBegin(poly,poly[0],4,5,0)==1&&seen_extent[0]>=60);
    hlp_light_active=1;assert(!HLP_GL_EffectBegin(poly,poly[0],4,5,0));hlp_light_active=0;
    wide=0;assert(!HLP_GL_EffectBegin(poly,poly[0],4,5,0));wide=1;
    assert(!HLP_GL_EffectBegin(poly,poly[0],33,5,0));
    assert(!HLP_GL_EffectBegin(poly,poly[0],2,5,0)&&!hlp_effect_ready);
    assert(!HLP_GL_EffectBegin(poly,poly[0],4,5,NAN));
    hlp_effect_reset();poly[0][0]=NAN;assert(!HLP_GL_EffectBegin(poly,poly[0],4,5,0));
    assert(calls>=20);
    puts("Effect bounds: full wave envelope, live camera, reset, format/state and nonfinite fallback passed");
}
