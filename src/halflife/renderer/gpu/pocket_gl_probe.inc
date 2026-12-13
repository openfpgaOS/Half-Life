/* SPDX-License-Identifier: GPL-3.0-or-later */
static void hlp_gl_probe(void)
{
    if(!OFQ2_Supports(OFQ2_CAP_VERT_TRI_RGB))return;
    void *raw=malloc(576);
    uint16_t *memory=raw?(uint16_t *)(((uintptr_t)raw+63)&~(uintptr_t)63):NULL;
    int rgb_ok=0,geometry_ok=0,fragment_ok=0,alpha_ok=0,wide_ok=0,offset_ok=0,fetch_ok=0,indexed_ok=0,fog_ok=0;
    if(memory){
        memset(memory,0,512);memory[64]=65535;OFQ2_CacheClean(memory,512);
        ofq2_tri_state_t state={0};
        state.fb_base=(uintptr_t)memory;state.fb_major_step=16;state.fb_minor_step=2;
        state.tex_addr=(uintptr_t)(memory+64);state.tex_width=1;
        state.flags=OFQ2_EMIT_TRUECOLOR|OFQ2_EMIT_PERSP;
        state.clip_x1=8;state.clip_y1=8;state.subpix_y=1;
        OFQ2_SetTriState(&state);
        uint32_t tri[17]={0,64,64u<<16,0,0,0,0,0,0,65536,65536,65536,
                         0xf800f800u,0xf800,1u<<26,1u<<26,1u<<26};
        OFQ2_DrawVertTriRGBPacked(tri);OFQ2_Finish();
        of_cache_inval_range(memory,128);
        rgb_ok=memory[0]==0xf800&&memory[9]==0xf800&&memory[63]==0;
        if(rgb_ok&&OFQ2_Supports(HLP_GPU_CAP_FRAGMENT)){
            for(unsigned i=0;i<64;i++)memory[i]=0x8410;
            OFQ2_CacheClean(memory,128);
            state.flags|=OFQ2_EMIT_BLEND;state.const_alpha=255;OFQ2_SetTriState(&state);
            tri[12]=0x84108410u;tri[13]=0x8410;
            HLP_GPU_SetFragmentState(HLP_FRAGMENT_ENABLE|(3u<<3)|3u,0,0);
            OFQ2_DrawVertTriRGBPacked(tri);OFQ2_Finish();of_cache_inval_range(memory,128);
            fragment_ok=memory[0]==0x4208&&memory[9]==0x4208&&memory[63]==0x8410;
            uint32_t table[512]={0};HLP_GPU_LoadFogTable(table);
            state.flags&=~OFQ2_EMIT_BLEND;OFQ2_SetTriState(&state);
            HLP_GPU_SetFragmentState(HLP_FRAGMENT_ENABLE|HLP_FRAGMENT_FOG|(3u<<3),63u*256<<16,0);
            OFQ2_DrawVertTriRGBPacked(tri);OFQ2_Finish();of_cache_inval_range(memory,128);
            /* Fog is reported, not required: a core built without it (gc co-design,
             * GC_NO_FOG) ignores the fog bit and draws the unfogged triangle. The
             * state commands stay the same; only distance fog is lost there. */
            fog_ok=fragment_ok&&memory[0]==0x07e0&&memory[9]==0x07e0&&memory[63]==0x8410;
            if(fragment_ok&&OFQ2_Supports(HLP_GPU_CAP_ALPHA_PLANE)){
                /* Separate lines prevent probe writes from invalidating a
                 * texture fetch. Exercise port-B alpha and threshold reject. */
                for(unsigned i=0;i<64;i++)memory[i]=0x8410;
                ((uint8_t *)memory)[192]=128;OFQ2_CacheClean(memory,256);
                state.flags|=OFQ2_EMIT_BLEND|OFQ2_EMIT_COLORMAP;OFQ2_SetTriState(&state);
                tri[12]=0xffffffffu;tri[13]=65535;
                HLP_GPU_SetFragmentState(HLP_FRAGMENT_ENABLE|(3u<<3)|(255u<<8),0,0);
                HLP_GPU_SetAlphaState((uint32_t)(uintptr_t)((uint8_t *)memory+192)-of_get_caps()->sdram_base,1u<<20);
                OFQ2_DrawVertTriRGBPacked(tri);OFQ2_Finish();of_cache_inval_range(memory,128);
                alpha_ok=memory[0]==0xc618&&memory[9]==0xc618&&memory[63]==0x8410;
                HLP_GPU_SetAlphaState((uint32_t)(uintptr_t)((uint8_t *)memory+192)-of_get_caps()->sdram_base,
                    (1u<<20)|(1u<<19)|(4u<<16)|65025u);
                tri[12]=0xf800f800u;tri[13]=0xf800;
                OFQ2_DrawVertTriRGBPacked(tri);OFQ2_Finish();of_cache_inval_range(memory,128);
                alpha_ok=alpha_ok&&memory[0]==0xc618&&memory[9]==0xc618;
                HLP_GPU_SetAlphaState(0,0);
            }
            HLP_GPU_SetFragmentState(0,0,0);
            state.flags=OFQ2_EMIT_TRUECOLOR|OFQ2_EMIT_PERSP;OFQ2_SetTriState(&state);
        }
        if(rgb_ok&&OFQ2_Supports(OFQ2_CAP_GEOMETRY)){
            memset(memory,0,128);OFQ2_CacheClean(memory,128);
            ofq2_object_state_t object={0};object.rows=3;
            object.matrix[0][0]=65536;object.matrix[1][1]=-65536;
            object.matrix[2][3]=65536;object.xscale=4096;object.yscale=65536;object.near_clip=1;
            uint32_t vertices[15]={0,0,0x07e00000,0,0,
                                  1,64,0x07e00000,0,0,
                                  2,64u<<16,0x07e00000,0,0};
            OFQ2_SetObjectState(&object);OFQ2_DrawGeometryFan(vertices,3,0);OFQ2_Finish();
            of_cache_inval_range(memory,128);
            geometry_ok=memory[0]==0x07e0&&memory[9]==0x07e0&&memory[63]==0;
            if(geometry_ok&&OFQ2_Supports(HLP_GPU_CAP_WIDE)){
                memset(memory,0,128);OFQ2_CacheClean(memory,128);
                /* Same matrix, positions with six additional fractional
                 * bits, distinct blue result. Unsupported opcodes fail shut. */
                uint32_t wide[18]={0x001f0000,0,0,0,0,0,
                                  0x001f0001,4096,0,0,0,0,
                                  0x001f0002,0,4096,0,0,0};
                HLP_GPU_DrawWideFan(wide,3,0);OFQ2_Finish();
                of_cache_inval_range(memory,128);
                wide_ok=memory[0]==0x001f&&memory[9]==0x001f&&memory[63]==0;
                if(wide_ok&&OFQ2_Supports(HLP_GPU_CAP_FETCH)){
                    /* The geometry source owns separate cache lines. Check
                     * the SDRAM master and generated fan indices at boot. */
                    uint32_t *stored=(uint32_t *)(memory+192);
                    memcpy(stored,wide,sizeof wide);
                    for(unsigned i=0;i<3;i++)stored[i*6]=i|0xf81f0000u;
                    OFQ2_CacheClean(stored,128);
                    hlp_wide_fan_t fan={stored,3,1};
                    HLP_GPU_DrawWideFans(&fan,1,0);OFQ2_Finish();
                    of_cache_inval_range(memory,128);
                    fetch_ok=memory[0]==0xf81f&&memory[9]==0xf81f&&memory[63]==0;
                    if(fetch_ok&&OFQ2_Supports(HLP_GPU_CAP_INDEXED_FETCH)){
                        stored[0]=0x5d000012u;memcpy(stored+1,wide,sizeof wide);
                        for(unsigned i=0;i<3;i++)stored[1+i*6]=i|0xffe00000u;
                        stored[19]=0x5b000001u;stored[20]=(1u<<5)|(2u<<10);
                        OFQ2_CacheClean(stored,128);
                        hlp_gpu_list_t list={stored,21};
                        HLP_GPU_DrawLists(&list,1);OFQ2_Finish();of_cache_inval_range(memory,128);
                        indexed_ok=memory[0]==0xffe0&&memory[9]==0xffe0&&memory[63]==0;
                    }
                }
            }
        }
        if(fragment_ok&&OFQ2_Supports(HLP_GPU_CAP_OFFSET)){
            /* Sloped depth has exact power-of-two derivatives. Check the
             * resulting packed depth and a subsequent constant-only draw. */
            memset(memory+128,0,128);OFQ2_CacheClean(memory+128,128);
            state.z_mode=1;state.z_base=(uintptr_t)(memory+128);
            state.z_major_step=16;state.z_minor_step=2;
            state.flags=OFQ2_EMIT_TRUECOLOR|OFQ2_EMIT_PERSP;
            OFQ2_SetTriState(&state);
            HLP_GPU_SetFragmentState(HLP_FRAGMENT_ENABLE|(7u<<3),0,0);
            tri[14]=1u<<26;tri[15]=1u<<27;tri[16]=1u<<26;
            HLP_GPU_SetPolygonOffset(2,65536);
            OFQ2_DrawVertTriRGBPacked(tri);OFQ2_Finish();of_cache_inval_range(memory+128,128);
            offset_ok=memory[128]==hlp_depth_pack((1u<<26)+(1u<<23)+(1u<<24)+65536);
            HLP_GPU_SetDepthBias(0);
            OFQ2_DrawVertTriRGBPacked(tri);OFQ2_Finish();of_cache_inval_range(memory+128,128);
            offset_ok=offset_ok&&memory[128]==hlp_depth_pack((1u<<26)+(1u<<23));
            HLP_GPU_SetFragmentState(0,0,0);
            /* The probe also wrote colour. Return the entire allocation to
             * CPU ownership before its storage is reused by the zone arena. */
            of_cache_inval_range(memory,384);
        }
        free(raw);
    }
    if(!rgb_ok)HLP_GPU_DisableCapabilities(OFQ2_CAP_VERT_TRI_RGB|OFQ2_CAP_XFORM_RGB|OFQ2_CAP_CLIP_LOAD);
    if(!geometry_ok)HLP_GPU_DisableCapabilities(OFQ2_CAP_GEOMETRY|OFQ2_CAP_GEOMETRY_WORKER);
    if(!fragment_ok)HLP_GPU_DisableCapabilities(HLP_GPU_CAP_FRAGMENT);
    if(!alpha_ok)HLP_GPU_DisableCapabilities(HLP_GPU_CAP_ALPHA_PLANE);
    if(!wide_ok)HLP_GPU_DisableCapabilities(HLP_GPU_CAP_WIDE);
    if(!offset_ok)HLP_GPU_DisableCapabilities(HLP_GPU_CAP_OFFSET);
    if(!fetch_ok)HLP_GPU_DisableCapabilities(HLP_GPU_CAP_FETCH);
    if(!indexed_ok)HLP_GPU_DisableCapabilities(HLP_GPU_CAP_INDEXED_FETCH);
    OFQ2_ObjectStateReset();
    Com_Printf("HLP_GPU_PROBE rgb565=%d geometry=%d fragments=%d alpha=%d wide=%d offset=%d fetch=%d indexed=%d (unsupported paths use CPU fallback)\n",rgb_ok,geometry_ok,fragment_ok,alpha_ok,wide_ok,offset_ok,fetch_ok,indexed_ok);
    Com_Printf("HLP_GPU_PROBE2 fog=%d upload_cmd=%d lightmap_unit=%d\n",fog_ok,OFQ2_Supports(HLP_GPU_CAP_UPLOAD_CMD),OFQ2_Supports(HLP_GPU_CAP_LIGHTMAP));
}
