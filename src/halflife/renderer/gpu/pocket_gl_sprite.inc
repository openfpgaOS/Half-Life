/* SPDX-License-Identifier: GPL-3.0-or-later
 * One sprite: a rectangle in one colour with the whole texture on it. glBegin
 * to glEnd take it through the vertex store, the array views and a batch made
 * for up to 32 vertices of any kind, which looks for a colour, a smallest
 * texture coordinate and an order of triangles that are known here. The same
 * tests lead to the same words for the GPU: through the worker with the world's
 * matrix, through the worker with a finer grid around the sprite (closer than
 * 80 units: smoke, blood, the player's own muzzle flash), or triangle by
 * triangle (pocket_gl_near.inc) if it reaches out of the guard band or closer
 * than 16 units. Returns 0 for whatever is out of the ordinary (a second
 * texture unit, the CPU's lightmap pass): the caller then draws the corners with
 * glBegin.
 * v: bottom left, top left, top right, bottom right. */
int HLP_GL_SpriteQuad(const float v[4][3])
{
    if(!hlp_short(2)||hlp_in_begin||hlp_light_active||hlp_effect_ready||hlp_water_mode||ofgl_depth_scale!=1||
       !ofgl_tex2d_enabled||ofgl_tex2d_on[1]||ofgl_texenv_mode(0)==GL_REPLACE||
       !ofgl_supports(OFQ2_CAP_GEOMETRY|HLP_GPU_CAP_WIDE)||!ofgl_geometry_cv->value||!hlp_gpu_cv->value)return 0;
    hlp_world_flush();
    hlp_water_close();
    float center[3],extent[3],min_z,max_z,sum=0;
    int range=1;
    for(int k=0;k<3;k++){
        const float a=v[0][k],b=v[1][k],c=v[2][k],d=v[3][k];
        const float lo=__builtin_fminf(__builtin_fminf(a,b),__builtin_fminf(c,d));
        const float hi=__builtin_fmaxf(__builtin_fmaxf(a,b),__builtin_fmaxf(c,d));
        center[k]=(lo+hi)*0.5f;extent[k]=(hi-lo)*0.5f+0.01f;
        range&=(lo>=-8388600.0f)&(hi<=8388600.0f);
        sum+=(a+b)+(c+d);
    }
    if(!range||!ofgl_finite(sum))return 0; /* a NaN is lost in the smallest and largest, not in the sum */
    ofgl_prepare_projection();ofgl_world_prepare();
    const int inside=ofgl_box_bounds(center,extent,&min_z,&max_z);
    const ofq2_texture_t *tex;float tw,th;
    const void *const array=ofgl_va_vertex.ptr;
    if(!array)ofgl_va_vertex.ptr=(const uint8_t *)v; /* begin3d draws nothing without one */
    const int open=ofgl_begin3d(&tex,&tw,&th,0);
    ofgl_va_vertex.ptr=array;
    if(!open)goto drawn;
    if(hlp_batch_cpu_reason||hlp_light_active||!hlp_gpu_offset_supported())return 0;
    const unsigned a=hlp_cur_color_bytes[3];
    if(hlp_alpha_test&&hlp_alpha_func==GL_GREATER&&(int)a<=hlp_alpha_ref*255.0f)goto done; /* hlp_alpha_discard */
    if(ofgl_blend_on&&a==0&&!hlp_alpha_enabled()){
        if(ofgl_depth_test&&ofgl_depth_mask)return 0;
        goto done;
    }
    if(inside<0)goto done;
    static const uint32_t triangles[2]={0|(1<<5)|(2<<10),0|(2<<5)|(3<<10)};
    const uint32_t rgb=(uint32_t)(((hlp_cur_color_bytes[0]&0xF8)<<8)|((hlp_cur_color_bytes[1]&0xFC)<<3)|
        (hlp_cur_color_bytes[2]>>3));
    const float max_st=fmaxf(1,fmaxf(tw,th));
    ofq2_object_state_t local;
    float scale=0; /* 256: the world's matrix and the wide vertices' grid; 0: not for the worker */
    if((inside&OFGL_BOUNDS_GUARD)&&min_z>=16&&max_z<=4096&&ofgl_world_raw_matrix&&max_st<=32767&&min_z>=max_st/32&&
       ofgl_world_precision(max_st,min_z,max_z))
        scale=fmaxf(fabsf(ofgl_pc_xs),fabsf(ofgl_pc_ys))<=2*min_z?256:hlp_local_basis(&local,center,
            __builtin_fmaxf(1,__builtin_fmaxf(__builtin_fmaxf(extent[0],extent[1]),extent[2])),min_z);
    if(!scale){
        ofgl_cvert_t corners[4];
        if(!hlp_near_plain(tw,th,a))return 0;
        for(unsigned i=0;i<4;i++){corners[i].s=i&2?tw:0;corners[i].t=(i+1)&2?0:th;corners[i].rgb=(uint16_t)rgb;}
        hlp_near_packet((const uint8_t *)v,sizeof v[0],corners,4,triangles,2);
        hlp_sprite_quads++;
        goto done;
    }
    const int alpha=(ofgl_blend_on||hlp_alpha_test)?(int)a:255;
    if(alpha!=ofgl_batch_alpha){
        ofgl_setup_tri_state(ofgl_batch_tex,alpha);
        ofgl_batch_alpha=alpha;
    }
    hlp_gpu_offset_setup();
    const unsigned cull=ofgl_cull_on?((ofgl_cull_face==GL_FRONT)==(ofgl_front_face==GL_CCW)?1:2):0;
    const uint32_t s=(uint32_t)tex->width<<16,t=(uint32_t)tex->height<<16;
    if(scale==256){
        if(!ofgl_geometry_state_ready&&!OFQ2_SetObjectState(&ofgl_world_object))return 0;
        uint32_t *w=HLP_GPU_BeginWideBatch(4,triangles,2,cull);
        if(!w)return 0;
        for(unsigned i=0;i<4;i++,w+=6){
            const int32_t x=(int32_t)lrintf(v[i][0]*256),y=(int32_t)lrintf(v[i][1]*256),z=(int32_t)lrintf(v[i][2]*256);
            w[0]=rgb<<16|i;w[1]=x;w[2]=y;w[3]=z;
            w[4]=i&2?s:0;w[5]=(i+1)&2?0:t;
        }
        HLP_GPU_CommitWideBatch();
        ofgl_geometry_state_ready=1;
    }else{
        uint32_t words[20],order[2],*w=words;
        for(unsigned i=0;i<4;i++,w+=5){
            const int32_t x=(int32_t)lrintf((v[i][0]-center[0])*scale),y=(int32_t)lrintf((v[i][1]-center[1])*scale);
            const int32_t z=(int32_t)lrintf((v[i][2]-center[2])*scale);
            w[0]=i;w[1]=(uint16_t)x|(uint32_t)(uint16_t)y<<16;w[2]=(uint16_t)z|rgb<<16;
            w[3]=i&2?s:0;w[4]=(i+1)&2?0:t;
        }
        order[0]=triangles[0]|cull<<15;order[1]=triangles[1]|cull<<15;
        ofgl_geometry_state_ready=0; /* the sprite's matrix instead of the world's */
        if(!OFQ2_SetObjectState(&local)||!HLP_GPU_DrawGeometryBatch(words,4,order,2))return 0;
    }
    ofgl_gpu_slots_valid=0;ofgl_gpu_pending=1;
    hlp_raw_batches++;hlp_raw_vertices+=4;hlp_geometry_triangles+=2;
    hlp_sprite_quads++;
done:
    ofgl_end3d();
drawn: /* the last glTexCoord2f */
    hlp_texcoord[0][0]=hlp_texcoord[0][1]=1;
    return 1;
}
