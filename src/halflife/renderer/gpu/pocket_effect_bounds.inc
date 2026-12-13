/* SPDX-License-Identifier: GPL-3.0-or-later
 * Water's source positions are immutable. Cache their box and inflate it by
 * the full possible wave displacement before culling or sharing GPU bounds. */
static struct {
    const void *key;
    unsigned count,age;
    float center[3],extent[3];
} hlp_effect_boxes[256];
static unsigned hlp_effect_age;
static int hlp_effect_ready;
static float hlp_effect_range[2];
static void hlp_effect_reset(void)
{
    memset(hlp_effect_boxes,0,sizeof hlp_effect_boxes);
    hlp_effect_ready=0;
}
int HLP_GL_EffectBegin(const void *key,const float *v,unsigned count,unsigned stride,float wave)
{
    hlp_effect_ready=0;
    if(count<3||count>32||!ofgl_finite(wave)||hlp_light_active||
       ofgl_depth_scale!=1||!ofgl_supports(HLP_GPU_CAP_WIDE)||
       !ofgl_geometry_cv->value||!hlp_gpu_cv->value)return 0;
    unsigned first=((((uint32_t)(uintptr_t)key>>3)*2654435761u)>>26)*4,best=first;
    for(unsigned i=first;i<first+4;i++){
        if(hlp_effect_boxes[i].key==key&&hlp_effect_boxes[i].count==count){best=i;break;}
        if(!hlp_effect_boxes[i].key||hlp_effect_boxes[i].age<hlp_effect_boxes[best].age)best=i;
    }
    if(hlp_effect_boxes[best].key!=key||hlp_effect_boxes[best].count!=count){
        float lo[3],hi[3];memcpy(lo,v,sizeof lo);memcpy(hi,v,sizeof hi);
        for(unsigned i=0;i<count;i++)for(unsigned k=0;k<3;k++){
            float f=v[i*stride+k];if(!ofgl_finite(f)||fabsf(f)>8388600)return 0;
            if(f<lo[k])lo[k]=f;if(f>hi[k])hi[k]=f;
        }
        for(unsigned k=0;k<3;k++){
            float center=(hi[k]+lo[k])*0.5f;
            hlp_effect_boxes[best].center[k]=center;
            hlp_effect_boxes[best].extent[k]=(hi[k]-lo[k])*0.5f+0.01f+fabsf(center)*0.00001f;
        }
        hlp_effect_boxes[best].key=key;hlp_effect_boxes[best].count=count;
    }
    hlp_effect_boxes[best].age=++hlp_effect_age;
    float extent[3];memcpy(extent,hlp_effect_boxes[best].extent,sizeof extent);
    extent[2]+=32.0f*fabsf(wave);
    ofgl_prepare_projection();ofgl_world_prepare();
    if(!ofgl_world_raw_matrix)return 0;
    int inside=ofgl_box_bounds(hlp_effect_boxes[best].center,extent,hlp_effect_range,hlp_effect_range+1);
    if(inside<0)return -1;
    hlp_effect_ready=(inside&OFGL_BOUNDS_GUARD)&&hlp_effect_range[0]>=16&&hlp_effect_range[1]<=4096&&
        4*fmaxf(fabsf(ofgl_pc_xs),fabsf(ofgl_pc_ys))/(256.0f*hlp_effect_range[0])<=1.0f/32;
    return hlp_effect_ready;
}
