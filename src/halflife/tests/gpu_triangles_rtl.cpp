/* SPDX-License-Identifier: GPL-3.0-or-later */
#define main upstream_acceptance_main
#include "tb_gpu_acceptance_main.cpp"
#undef main
#include "gpu.h"
#include "pocket_triangle.h"
#include "pocket_fragment.h"

static void triangle_case(int variant,int fragment=-1,int alpha=-1,bool fast=false,int offset=100,int32_t units=32768)
{
    gpu_init();
    mmio_write(14,fast?1:0);
    FbModel expected=preload_with_sentinel();
    const uint32_t zb=0x00200000u;
    std::vector<uint8_t> texture(32*32*2);
    for(unsigned i=0;i<1024;i++){
        uint16_t t=(i%17==0)?0:(uint16_t)(i*1591+417);
        texture[i*2]=t;texture[i*2+1]=t>>8;
    }
    upload_texture(TEX_BASE_BYTE,texture);
    const uint32_t alpha_base=TEX_BASE_BYTE+0x4000;
    if(alpha>=0){
        std::vector<uint8_t> plane(1024);
        const uint8_t values[8]={0,1,127,128,129,254,255,43};
        for(unsigned i=0;i<1024;i++)plane[i]=values[(i+i/32)&7];
        upload_texture(alpha_base,plane);
    }
    sdram_fill(FB_BASE_BYTE,640*240,0x55);
    sdram_fill(zb,640*240,0);
    expected.snapshot_from_sdram();
    gpu_config_t config;gpu_default_config(&config);
    config.compact_span=config.column_list=config.transluc=config.palette=config.param_q29=0;
    gpu_mem_if_t memory={};memory.base=expected.mem.data();memory.mask=SDRAM_BYTES-1;
    gpu_t *model=gpu_create(&config,&memory);
    ParamSpanListWire p={};p.fb_base=FB_BASE_BYTE;p.fb_major_step=640;p.fb_minor_step=2;
    p.tex_addr=TEX_BASE_BYTE;p.tex_width=32;p.tex_w_mask=p.tex_h_mask=31;
    p.flags=SPAN_PERSP|128|((variant&1)?4:0)|((variant&16)?0:2);
    p.attr_mode=1;p.subpix_y=1;p.z_mode=3;p.z_base=zb;p.z_major_step=640;p.z_minor_step=2;
    if(variant&4){p.clamp_min[0]=0;p.clamp_max[0]=31<<16;p.clamp_max[1]=31<<16;}
    p.const_alpha=(variant&2)?143:255;
    if(alpha>=0)p.flags=(p.flags&~4u)|1u;
    auto st=encode_set_tri_state_wire(p,4,306,3,226);
    auto submit=[&](unsigned op,std::vector<uint32_t> words){
        ring_cmd(op,words.size());for(auto w:words)ring_write(w);
        words.insert(words.begin(),op<<24|uint32_t(words.size()));
        gpu_execute(model,words.data(),words.size());
    };
    if(fragment>=0){
        unsigned blend=fragment%5,depth=(fragment/5)%8,fogmode=fragment/40;
        uint32_t lut[512];hlp_fragment_fog_table(lut,fogmode,0.05f,0,96,1);
        for(unsigned i=0;i<512;i+=32){std::vector<uint32_t> words{i};words.insert(words.end(),lut+i,lut+i+32);submit(HLP_FRAGMENT_TABLE,words);}
        unsigned vertex_alpha=alpha<16?143:(alpha<32?0:255);
        // The renderer never sets the fog bit on a core that has the screen
        // tint in its place (of_emit_q2.c, hlp_fragment_control_mask).
        #ifdef HLP_RTL_SCREEN_TINT
        const uint32_t fog_bit=0;
        #else
        const uint32_t fog_bit=HLP_FRAGMENT_FOG;
        #endif
        submit(HLP_FRAGMENT_STATE,{HLP_FRAGMENT_ENABLE|fog_bit|(depth<<3)|blend|(vertex_alpha<<8),
            (23u*256/3)|((47u*256/5)<<16),17u*256/2});
        submit(0x62,{uint32_t(fragment&1?65536:-65536)});
    }
    if(alpha>=0)submit(0x63,{alpha_base,(1u<<20)|((alpha&8)?0:(1u<<19))|((alpha&7)<<16)|unsigned(128*143)});
    submit(0x4a,st);
    for(int j=0;j<4;j++){
        if(offset!=100){
            // Switch back to the constant-only path and then re-enable slopes.
            // This is how CPU-clipped and raw geometry draws share a batch.
            if(j==2)submit(0x62,{0});
            else submit(0x64,{uint32_t(offset),uint32_t(units)});
        }
        #ifdef HLP_RTL_CPU_RING
        // Retain the same GPU/cache instance across memory-domain changes.
        // The previous draw's fence precedes the route change and flush.
        bool fast_draw=fast && !(j&1);
        if(fast){mmio_write(14,fast_draw?1:0);mmio_write(REG_TEX_FLUSH,1);}
        const auto fast_before=tb->dbg_hlp_fast_fills;
        #endif
        int16_t xy[3][2]={{(int16_t)(-3*16+variant),(int16_t)(12*16+3)},
            {(int16_t)(80*16+7),(int16_t)(19*16+11)},
            {(int16_t)(16*16+5),(int16_t)(96*16+variant)}};
        int32_t s[3]={-3<<16,32<<16,10<<16},t[3]={0,16<<16,47<<16};
        int32_t zi[3]={1<<19,1<<20,1<<18};
        int32_t depth[3]={0x03000000+j*0x100000,0x05000000-j*0x100000,0x01800000};
        uint16_t rgb[3]={0xfbef,0x8fff,0xffa8};
        std::vector<uint32_t> words(17);
        for(int i=0;i<3;i++){
            int v=(variant&8)?2-i:i;
            words[i]=(uint16_t)xy[v][0]|uint32_t((uint16_t)xy[v][1])<<16;
            words[3+i]=s[v];words[6+i]=t[v];words[9+i]=zi[v];words[14+i]=depth[v];
        }
        words[12]=rgb[(variant&8)?2:0]|uint32_t(rgb[1])<<16;words[13]=rgb[(variant&8)?0:2];
        submit(0x4e,words);
        // Normal cases batch four overlapping triangles, exercising queued
        // destination/depth forwarding. Domain changes require a drain.
        if((fast || offset!=100 || j==3) && !submit_and_wait()){
            check_fail("half_life_triangle","timeout");break;
        }
        #ifdef HLP_RTL_CPU_RING
        if(fast && ((tb->dbg_hlp_fast_fills!=fast_before)!=fast_draw))
            check_fail("half_life_texture_route","wrong fill channel");
        #endif
        if(offset!=100){
            char label[120];snprintf(label,sizeof label,"half_life_offset_%d_units_%d_variant_%d_draw_%d",offset,units,variant,j);
            compare_fb_region(label,expected,zb,640,0,0,640,240);
        }
        /* Independently check the RV32-compatible depth plane math. */
        int32_t plane[3];hlp_depth_plane(xy,depth,plane);
        int16_t vx[3]={xy[0][0],xy[1][0],xy[2][0]},vy[3]={xy[0][1],xy[1][1],xy[2][1]};
        uint8_t lights[3]={};auto ref=derive_tri_planes_ref(vx,vy,s,t,depth,lights,true);
        if(plane[0]!=ref.attr_origin[2]||plane[1]!=ref.attr_du[2]||plane[2]!=ref.attr_dv[2])
            check_fail("half_life_cpu_depth","plane mismatch");
    }
    char label[100];snprintf(label,sizeof label,"half_life_triangle_%d_fragment_%d_alpha_%d_fast_%d",variant,fragment,alpha,fast);
    compare_fb_region(label,expected,FB_BASE_BYTE,640,0,0,640,240);
    snprintf(label,sizeof label,"half_life_triangle_depth_%d_fragment_%d_alpha_%d_fast_%d",variant,fragment,alpha,fast);
    compare_fb_region(label,expected,zb,640,0,0,640,240);
    gpu_destroy(model);
}
#ifdef HLP_RTL_SHADER
#include <map>
#include <string>
/* Model image of each shader case: the cases must also differ (or agree)
 * where the program says so, or matching the RTL would prove nothing. */
static std::map<std::string,uint64_t> shader_hash;
/* OS30_SHADER (0x69) programs, encoded exactly as of_gpu_set_shader() does. */
struct ShaderProgram {uint32_t flags;uint16_t tint,add,target,weight,post_target,post_weight;};
static std::vector<uint32_t> shader_words(const ShaderProgram *s)
{
    std::vector<uint32_t> w{0,0,0};
    if(!s)return w;
    unsigned weight=s->weight>256u?256u:s->weight;
    w[0]=(1u<<21)|(s->flags&0x5f0000u)|s->tint;
    w[1]=((uint32_t)s->target<<16)|s->add;
    w[2]=(s->flags&(1u<<9))|weight;
    unsigned pw=s->post_weight>256u?256u:s->post_weight;
    if(pw){
        const unsigned sh[3]={11,5,0},mask[3]={31,63,31};
        int32_t bias[3];
        for(unsigned i=0;i<3;i++)
            bias[i]=(int32_t)pw*((int32_t)((s->post_target>>sh[i])&mask[i])-(int32_t)((s->target>>sh[i])&mask[i]));
        w.push_back(((256u-pw)<<16)|(uint16_t)bias[0]);
        w.push_back(((uint32_t)(uint16_t)bias[2]<<16)|(uint16_t)bias[1]);
    }
    return w;
}
/* lit: 0x66 bound and the draws flagged COLORMAP (1: page-style shift 2;
 * 2: also an alpha plane, which takes port B). blend: fragment blend mode.
 * offset: polygon offset on (the fog curve reads the Z-test depth). */
static void shader_case(const char *name,const ShaderProgram *program,int lit,unsigned blend=0,
    int variant=0,bool offset=false,bool fog_table=true,const ShaderProgram *before=nullptr)
{
    gpu_init();
    mmio_write(14,0);
    FbModel expected=preload_with_sentinel();
    const uint32_t zb=0x00200000u,lm_base=TEX_BASE_BYTE+0x8000,alpha_base=TEX_BASE_BYTE+0x4000;
    std::vector<uint8_t> texture(32*32*2),luxels(4096*2),plane(1024);
    for(unsigned i=0;i<1024;i++){
        uint16_t t=(i%17==0)?0:(uint16_t)(i*1591+417);
        texture[i*2]=t;texture[i*2+1]=t>>8;
        const uint8_t values[8]={0,1,127,128,129,254,255,43};
        plane[i]=values[(i+i/32)&7];
    }
    for(unsigned i=0;i<4096;i++){
        uint16_t l=(uint16_t)(i*40503u+0x1234u);
        if(i%13==0)l=0xffff;if(i%11==0)l=0;
        luxels[i*2]=l;luxels[i*2+1]=l>>8;
    }
    upload_texture(TEX_BASE_BYTE,texture);
    upload_texture(lm_base,luxels);
    upload_texture(alpha_base,plane);
    sdram_fill(FB_BASE_BYTE,640*240,0x55);
    sdram_fill(zb,640*240,0);
    expected.snapshot_from_sdram();
    gpu_config_t config;gpu_default_config(&config);
    config.compact_span=config.column_list=config.transluc=config.palette=config.param_q29=0;
    gpu_mem_if_t memory={};memory.base=expected.mem.data();memory.mask=SDRAM_BYTES-1;
    gpu_t *model=gpu_create(&config,&memory);
    auto submit=[&](unsigned op,std::vector<uint32_t> words){
        ring_cmd(op,words.size());for(auto w:words)ring_write(w);
        words.insert(words.begin(),op<<24|uint32_t(words.size()));
        gpu_execute(model,words.data(),words.size());
    };
    ParamSpanListWire p={};p.fb_base=FB_BASE_BYTE;p.fb_major_step=640;p.fb_minor_step=2;
    p.tex_addr=TEX_BASE_BYTE;p.tex_width=32;p.tex_w_mask=p.tex_h_mask=31;
    p.flags=SPAN_PERSP|128|(lit?1:0)|((variant&16)?0:2);
    p.attr_mode=1;p.subpix_y=1;p.z_mode=3;p.z_base=zb;p.z_major_step=640;p.z_minor_step=2;
    if(variant&4){p.clamp_min[0]=0;p.clamp_max[0]=31<<16;p.clamp_max[1]=31<<16;}
    p.const_alpha=(variant&2)?143:255;
    auto st=encode_set_tri_state_wire(p,4,306,3,226);
    if(fog_table){
        uint32_t lut[512];hlp_fragment_fog_table(lut,0,0,0,48,1);
        for(unsigned i=0;i<512;i+=32){std::vector<uint32_t> words{i};words.insert(words.end(),lut+i,lut+i+32);submit(0x61,words);}
    }
    unsigned vertex_alpha=(variant&2)?143:255;
    submit(0x60,{0x80u|(3u<<3)|blend|(vertex_alpha<<8),0,0});
    if(offset)submit(0x64,{2u,uint32_t(-65536)});
    if(lit)submit(0x66,{lm_base,(16u<<16)|16u,0x80u|(2u<<4)|4u});
    if(lit==2)submit(0x63,{alpha_base,(1u<<20)});
    if(before)submit(0x69,shader_words(before));
    submit(0x69,shader_words(program));
    submit(0x4a,st);
    for(int j=0;j<4;j++){
        int16_t xy[3][2]={{(int16_t)(-3*16+variant),(int16_t)(12*16+3)},
            {(int16_t)(80*16+7),(int16_t)(19*16+11)},
            {(int16_t)(16*16+5),(int16_t)(96*16+variant)}};
        for(auto &v:xy){v[0]=(int16_t)(v[0]+j*40*16);}
        int32_t s[3]={-3<<16,32<<16,10<<16},t[3]={0,16<<16,47<<16};
        int32_t zi[3]={1<<19,1<<20,1<<18};
        int32_t depth[3]={0x03000000+j*0x100000,0x00a00000-j*0x10000,0x01800000};
        uint16_t rgb[3]={0xfbef,0x8fff,0xffa8};
        if(j==3){rgb[0]=rgb[1]=rgb[2]=0xffff;}
        std::vector<uint32_t> words(17);
        for(int i=0;i<3;i++){
            int v=(variant&8)?2-i:i;
            words[i]=(uint16_t)xy[v][0]|uint32_t((uint16_t)xy[v][1])<<16;
            words[3+i]=s[v];words[6+i]=t[v];words[9+i]=zi[v];words[14+i]=depth[v];
        }
        words[12]=rgb[(variant&8)?2:0]|uint32_t(rgb[1])<<16;words[13]=rgb[(variant&8)?0:2];
        submit(0x4e,words);
    }
    // Leave legacy shading for the next case, as the renderer does.
    submit(0x69,shader_words(nullptr));
    if(!submit_and_wait())check_fail(name,"timeout");
    uint64_t hash=1469598103934665603ull;
    for(unsigned i=0;i<640*240;i++)hash=(hash^expected.mem[FB_BASE_BYTE+i])*1099511628211ull;
    shader_hash[name]=hash;
    char label[140];snprintf(label,sizeof label,"half_life_shader_%s",name);
    compare_fb_region(label,expected,FB_BASE_BYTE,640,0,0,640,240);
    snprintf(label,sizeof label,"half_life_shader_depth_%s",name);
    compare_fb_region(label,expected,zb,640,0,0,640,240);
    gpu_destroy(model);
}
static void shader_cases()
{
    const uint32_t TINT=1u<<16,LM=2u<<16,X2=1u<<18,RAW=1u<<19,KILL=1u<<20,X4=1u<<22,FOG=1u<<9;
    const ShaderProgram white{0,0,0,0,0,0,0};
    shader_case("off_unlit",nullptr,0,0,0,false,true,&white);
    shader_case("off_lit_legacy_x2",nullptr,1,0,0,false,true,&white);
    shader_case("white",&white,0);
    shader_case("white_lit_suppressed",&white,1);
    for(uint32_t scale : {0u,X2,X4}){
        char name[64];
        ShaderProgram tint{TINT|scale,0x7bcf,0,0,0,0,0};
        snprintf(name,sizeof name,"tint_scale_%u",scale==X2?2:scale==X4?4:1);shader_case(name,&tint,0);
        ShaderProgram lm{LM|scale,0,0,0,0,0,0};
        snprintf(name,sizeof name,"lightmap_scale_%u",scale==X2?2:scale==X4?4:1);shader_case(name,&lm,1);
        snprintf(name,sizeof name,"lightmap_unbound_scale_%u",scale==X2?2:scale==X4?4:1);shader_case(name,&lm,0);
        snprintf(name,sizeof name,"lightmap_alpha_plane_scale_%u",scale==X2?2:scale==X4?4:1);shader_case(name,&lm,2);
    }
    const ShaderProgram raw{TINT|RAW,0xa514,0,0,0,0,0};shader_case("raw_tint",&raw,0);
    const ShaderProgram raw_lm{LM|X2|RAW,0,0,0,0,0,0};shader_case("raw_lightmap_x2",&raw_lm,1);
    const ShaderProgram kill{KILL,0,0,0,0,0,0};shader_case("discard_zero",&kill,0);
    const ShaderProgram kill_lm{LM|KILL,0,0,0,0,0,0};shader_case("discard_zero_lightmap",&kill_lm,1);
    const ShaderProgram add{TINT,0x8410,0x1863,0,0,0,0};shader_case("tint_add",&add,0);
    const ShaderProgram add_sat{TINT|X2,0xffff,0xf81f,0,0,0,0};shader_case("tint_x2_add_saturate",&add_sat,0);
    const ShaderProgram lerp{0,0,0,0xf800,100,0,0};shader_case("weight_100",&lerp,0);
    const ShaderProgram lerp_full{TINT,0x39e7,0,0x07ff,256,0,0};shader_case("weight_256",&lerp_full,0);
    const ShaderProgram lerp_over{0,0,0,0x001f,300,0,0};shader_case("weight_clamped",&lerp_over,0);
    const ShaderProgram fog{FOG,0,0,0x07e0,0,0,0};shader_case("fog",&fog,0);
    shader_case("fog_not_loaded",&fog,0,0,0,false,false);
    shader_case("fog_offset",&fog,0,0,0,true);
    const ShaderProgram fog_lit{FOG|LM|X2,0,0x0821,0x4208,0,0,0};shader_case("fog_lightmap_x2_add",&fog_lit,1);
    shader_case("fog_lightmap_x2_add_reverse",&fog_lit,1,0,8);
    shader_case("fog_lightmap_x2_add_clamp",&fog_lit,1,0,20);
    const ShaderProgram post{FOG,0,0,0x7bef,0,0x001f,64};shader_case("fog_post_tint",&post,0);
    const ShaderProgram post_only{TINT,0xc618,0,0,0,0xf800,200};shader_case("post_tint_only",&post_only,0);
    const ShaderProgram post_weight{0,0,0,0xffe0,90,0x0010,256};shader_case("weight_post_256",&post_weight,0);
    // Late blending reads the shaded colour.
    for(unsigned blend=1;blend<5;blend++){
        char name[64];snprintf(name,sizeof name,"tint_fog_blend_%u",blend);
        const ShaderProgram tf{TINT|FOG,0x6b5a,0,0x2945,0,0,0};
        shader_case(name,&tf,0,blend,2);
        snprintf(name,sizeof name,"lightmap_blend_%u",blend);
        const ShaderProgram lb{LM,0,0,0,0,0,0};
        shader_case(name,&lb,1,blend,2);
    }
    // A program replaced by NULL must leave no trace (shader_case ends each
    // case with NULL; this one also starts from a fogged tint).
    const ShaderProgram busy{TINT|FOG|X4|KILL,0x1234,0x0841,0xffff,0,0x8000,128};
    shader_case("null_after_program",nullptr,1,0,0,false,true,&busy);
    auto same=[&](const char *a,const char *b,bool want){
        bool got=shader_hash.at(a)==shader_hash.at(b);
        char label[140];snprintf(label,sizeof label,"half_life_shader_%s_%s_%s",a,want?"equals":"differs_from",b);
        if(got==want){printf("  PASS %s\n",label);++pass_count;}else check_fail(label,"model images");
    };
    // Identities of the definition: x1 white, an unloaded curve, an unbound
    // lightmap and legacy shading are the same; LIGHTMAP|DOUBLE is the legacy
    // lit result; NULL leaves nothing behind.
    same("white","off_unlit",true);
    same("fog_not_loaded","off_unlit",true);
    same("lightmap_unbound_scale_1","off_unlit",true);
    same("lightmap_scale_2","off_lit_legacy_x2",true);
    same("null_after_program","off_lit_legacy_x2",true);
    same("white_lit_suppressed","off_unlit",true);
    for(const char *c : {"tint_scale_1","tint_scale_2","tint_scale_4","raw_tint","discard_zero","tint_add",
                         "weight_100","weight_256","fog","fog_offset","fog_post_tint","post_tint_only","weight_post_256"})
        same(c,"off_unlit",false);
    for(const char *c : {"lightmap_scale_1","lightmap_scale_4","fog_lightmap_x2_add","discard_zero_lightmap","raw_lightmap_x2"})
        same(c,"off_lit_legacy_x2",false);
    same("fog","fog_post_tint",false);
    same("lightmap_alpha_plane_scale_1","lightmap_scale_1",false);
}
#endif
static void color_clear_case()
{
    gpu_init();FbModel expected=preload_with_sentinel();
    upload_texture(TEX_BASE_BYTE,std::vector<uint8_t>{255,255});
    const unsigned width=320,height=240,stride=648;
    const uint16_t color=0x4a37; // nonuniform bytes, all channels exercised
    expected.snapshot_from_sdram();
    ParamSpanListWire p={};p.fb_base=FB_BASE_BYTE;p.fb_major_step=stride;p.fb_minor_step=2;
    p.tex_addr=TEX_BASE_BYTE;p.tex_width=1;p.flags=SPAN_PERSP|128;p.subpix_y=1;p.attr_mode=1;
    auto state=encode_set_tri_state_wire(p,0,width,0,height);
    ring_cmd(0x4a,state.size());for(auto word:state)ring_write(word);
    std::vector<uint32_t> v(17);
    v[1]=width*16;v[2]=v[1]|(height*16<<16);v[9]=v[10]=v[11]=65536;
    v[12]=color|(uint32_t(color)<<16);v[13]=color;
    ring_cmd(0x4e,v.size());for(auto word:v)ring_write(word);
    v[1]=v[2];v[2]=height*16<<16;
    ring_cmd(0x4e,v.size());for(auto word:v)ring_write(word);
    for(unsigned y=0;y<height;y++)for(unsigned x=0;x<width;x++){
        expected.write(FB_BASE_BYTE+y*stride+x*2,color);
        expected.write(FB_BASE_BYTE+y*stride+x*2+1,color>>8);
    }
    if(!submit_and_wait(4000000))check_fail("half_life_color_clear","timeout");
    // Includes row padding: the shared diagonal must leave neither cracks
    // nor writes outside the requested RGB565 rectangle.
    compare_fb_region("half_life_color_clear",expected,FB_BASE_BYTE,stride,0,0,stride,height);
}
#ifdef HLP_RTL_GEOMETRY
static void geometry_case(int cull,int guard=0,bool wide=false,bool distant=false,bool pressure=false,bool offset=false,int fetch=0,bool bones=false)
{
    gpu_init();FbModel expected=preload_with_sentinel();
    const uint32_t zb=0x00200000u;
    std::vector<uint8_t> texture(32*32*2);
    for(unsigned i=0;i<1024;i++) {uint16_t c=i*43+2317;texture[i*2]=c;texture[i*2+1]=c>>8;}
    upload_texture(TEX_BASE_BYTE,texture);sdram_fill(FB_BASE_BYTE,640*240,0x33);sdram_fill(zb,640*240,0);
    expected.snapshot_from_sdram();
    gpu_config_t config;gpu_default_config(&config);
    config.compact_span=config.column_list=config.transluc=config.palette=config.param_q29=0;
    gpu_mem_if_t memory={};memory.base=expected.mem.data();memory.mask=SDRAM_BYTES-1;
    gpu_t *model=gpu_create(&config,&memory);
    auto submit=[&](unsigned op,std::vector<uint32_t> words){
        ring_cmd(op,words.size());for(auto w:words)ring_write(w);
        words.insert(words.begin(),op<<24|uint32_t(words.size()));gpu_execute(model,words.data(),words.size());
    };
    ParamSpanListWire p={};p.fb_base=FB_BASE_BYTE;p.fb_major_step=640;p.fb_minor_step=2;
    p.tex_addr=TEX_BASE_BYTE;p.tex_width=32;p.tex_w_mask=p.tex_h_mask=31;
    p.flags=SPAN_PERSP|128|2;p.attr_mode=1;p.subpix_y=1;p.z_mode=3;
    p.z_base=zb;p.z_major_step=640;p.z_minor_step=2;
    p.const_alpha=255;
    auto st=encode_set_tri_state_wire(p,0,320,0,240);submit(0x4a,st);
    std::vector<uint32_t> obj(26);obj[0]=obj[5]=obj[10]=1<<22;obj[11]=8192;
    if(distant)obj[11]=8192*256+107; // 8192+ world units; non-power-of-two reciprocal
    obj[20]=120;obj[21]=1600;obj[22]=128;obj[23]=2048;obj[24]=1024;obj[25]=3;submit(0x50,obj);
    std::vector<uint32_t> raw;
    int xyz[4][3]={{-48,-32,0},{48,-32,64},{48,64,32},{-48,64,0}};
    if(guard){
        // At constant w=8192 these project to x=-500..800 and y=-120..360.
        // Exercise clipped and wholly offscreen fan triangles with the
        // same 13-bit subpixel edge-divisor bound used by the renderer.
        const int wide[4][3]={{-620,220,0},{680,220,0},{680,-260,0},{-620,-260,0}};
        memcpy(xyz,wide,sizeof xyz);
        if(guard==2)for(auto &v:xyz)v[0]-=1600; // entirely outside left
        if(guard==3)for(auto &v:xyz)v[1]+=600; // entirely above
    }
    const uint16_t colors[4]={0xf81f,0x07ff,0xffe0,0xffff};
    for(unsigned i=0;i<32;i++){
        unsigned v=i&3;
        if(wide){
            raw.push_back(i|(uint32_t(colors[v])<<16));
            // Include fractional and negative coordinates beyond int16.
            int scale=distant?16384:64;
            raw.push_back((xyz[v][0]+(i/4)*2)*scale+13);
            raw.push_back(xyz[v][1]*scale-11);raw.push_back(xyz[v][2]*scale+7);
        }else{
            raw.push_back(i);raw.push_back((uint16_t)(xyz[v][0]+(i/4)*2)|uint32_t((uint16_t)xyz[v][1])<<16);
            raw.push_back((uint16_t)xyz[v][2]|(uint32_t(colors[v])<<16));
        }
        raw.push_back((v==1||v==2)?31<<16:0);raw.push_back(v>=2?31<<16:0);
    }
    if(bones){
        // Skinning uploads one rigid group under each bone matrix, retaining
        // all 32 projected slots. Triangles below join different groups.
        // The RTL fetches independent matrix and vertex lists from SDRAM;
        // the golden renderer consumes the ordinary inline words directly.
        for(unsigned i=0;i<32;i++){
            auto bone=obj;bone[3]+=int32_t(i%3)*173-173;bone[7]+=int32_t(i%5)*97-194;
            if(i&1){bone[0]=0;bone[1]=1<<22;bone[4]=-(1<<22);bone[5]=0;}
            bone.insert(bone.begin(),0x5000001au);
            std::vector<uint32_t> vertex(raw.begin()+i*6,raw.begin()+(i+1)*6);
            vertex.insert(vertex.begin(),0x5d000006u);
            uint32_t addr=0x00360000u+i*256;
            for(auto list:{bone,vertex}){
                for(unsigned j=0;j<list.size();j++)sdram_write((addr>>2)+j,list[j]);
                ring_cmd(0x65,2);ring_write(addr);ring_write(list.size());
                gpu_execute(model,list.data(),list.size());addr+=128;
            }
        }
    }else if(fetch){
        // Eight independent four-vertex fans. Their indices restart at zero,
        // exactly as the frontend does; the reference uses inline commands.
        for(unsigned group=0;group<8;group++){
            std::vector<uint32_t> fan(raw.begin()+group*24,raw.begin()+(group+1)*24);
            for(unsigned i=0;i<4;i++)fan[i*6]=(fan[i*6]&0xffff0000u)|i;
            uint32_t addr=0x00360000u+group*128+4*(group%8);
            for(unsigned i=0;i<fan.size();i++)sdram_write((addr>>2)+i,fan[i]);
            if(fetch==1){ring_cmd(0x5f,2);ring_write(addr);ring_write(4|(cull<<6));}
            fan.insert(fan.begin(),0x5d000018u);gpu_execute(model,fan.data(),fan.size());
            uint32_t triangles[]={0x5b000001u,(1u<<5)|(2u<<10)|(unsigned(cull)<<15),
                                  0x5b000001u,(2u<<5)|(3u<<10)|(unsigned(cull)<<15)};
            if(fetch==2){
                // An ordinary indexed packet, fetched verbatim. The golden
                // model consumes inline words independently of the frontend.
                std::vector<uint32_t> list=fan;
                list.insert(list.end(),triangles,triangles+4);
                for(unsigned i=0;i<list.size();i++)sdram_write((addr>>2)+i,list[i]);
                ring_cmd(0x65,2);ring_write(addr);ring_write(list.size());
            }
            gpu_execute(model,triangles,4);
        }
    }else submit(wide?0x5d:0x59,raw);
    // The worker transforms on upload. Changing the matrix before indexed
    // draws must not move already-cached vertices or alter their colors.
    obj[3]+=4096;submit(0x50,obj);
    for(unsigned group=0;!fetch&&group<8;group++) {
        if(offset){
            const int factors[7]={-4,-2,-1,0,1,2,4};
            submit(HLP_FRAGMENT_STATE,{HLP_FRAGMENT_ENABLE|(3u<<3)|(255u<<8),0,0});
            if(group==7)submit(0x62,{0});
            else submit(0x64,{uint32_t(factors[group]),uint32_t((group&1)?-32768:32768)});
        }
        unsigned i=group*4;
        submit(0x5b,{uint32_t(i|((i+1)<<5)|((i+2)<<10)|(cull<<15))});
        submit(0x5b,{uint32_t(i|((i+2)<<5)|((i+3)<<10)|(cull<<15))});
    }
    if(pressure){
        // Fill the private output queue while preceding triangles rasterize,
        // then wrap the full producer pointer. A final draw reads the last
        // upload, checking both ordering and data after the stalled copies.
        auto publish=[&](){
            unsigned limit=10000000;
            while(RING_SIZE-4-((ring_wrptr-mmio_read(REG_RING_RDPTR))&ring_mask)
                  < pending_stream.size()*4+128){
                if(!limit--){check_fail("half_life_geometry_pressure","upload timeout");std::abort();}
                tick();
            }
            gpu_kick();
        };
        publish();
        for(unsigned batch=0;batch<24;batch++){
            raw[0]^=0xf81f0000u;
            submit(0x5d,raw);
            publish();
        }
        p.z_mode=0;
        submit(0x4a,encode_set_tri_state_wire(p,0,320,0,240));
        submit(0x5b,{uint32_t(0|(1<<5)|(2<<10))});
    }
    // Eight overlapping full-screen quads need a larger raster budget than
    // the small original geometry case, particularly with external caches.
    if(!submit_and_wait(guard==1?32000000:4000000))check_fail("half_life_geometry","timeout");
    #ifdef HLP_RTL_CPU_RING
    if(pressure && (tb->dbg_hlp_geometry_peak_used<505 || !tb->dbg_hlp_geometry_wraps))
        check_fail("half_life_geometry_pressure","did not fill and wrap the output queue");
    #endif
    char label[112];snprintf(label,sizeof label,"half_life_geometry_%d_guard_%d_wide_%d_far_%d_pressure_%d_fetch_%d_bones_%d",cull,guard,wide,distant,pressure,fetch,bones);
    compare_fb_region(label,expected,FB_BASE_BYTE,640,0,0,640,240);
    snprintf(label,sizeof label,"half_life_geometry_depth_%d_guard_%d_wide_%d_far_%d",cull,guard,wide,distant);
    compare_fb_region(label,expected,zb,640,0,0,640,240);gpu_destroy(model);
}
#endif
int main(int argc,char **argv)
{
    #ifdef HLP_RTL_CPU_RING
    cpu_transport=true;
    #endif
    Verilated::commandArgs(argc,argv);tb=new Vtb_gpu;trace=nullptr;hard_reset();
    for(int i=0;i<32;i++)triangle_case(i);
    color_clear_case();
    #ifdef HLP_RTL_GEOMETRY
    for(int i=0;i<3;i++)for(int guard=0;guard<4;guard++)geometry_case(i,guard);
    #ifdef HLP_RTL_WIDE
    for(int i=0;i<3;i++)for(int guard=0;guard<4;guard++)geometry_case(i,guard,true);
    for(int i=0;i<3;i++)for(int guard=0;guard<2;guard++)geometry_case(i,guard,true,true);
    geometry_case(0,0,true,false,true);
    #ifdef HLP_RTL_FETCH
    for(int i=0;i<3;i++)geometry_case(i,0,true,false,false,false,0,true);
    for(int i=0;i<3;i++)for(int guard=0;guard<4;guard++)geometry_case(i,guard,true,false,false,false,true);
    for(int i=0;i<3;i++)geometry_case(i,0,true,true,false,false,true);
    for(int i=0;i<3;i++)for(int guard=0;guard<4;guard++)geometry_case(i,guard,true,false,false,false,2);
    for(int i=0;i<3;i++)geometry_case(i,0,true,true,false,false,2);
    #endif
    #endif
    #endif
    #ifdef HLP_RTL_FRAGMENTS
    for(int i=0;i<120;i++)triangle_case(i&15,i);
    #endif
    #ifdef HLP_RTL_POLYGON_OFFSET
    for(int factor : {-4,-2,-1,0,1,2,4})for(int variant : {0,8,20}){
        // Always-pass depth plus fog and blend exercises depth independently
        // of texture coordinates/fog's unbiased depth, including both clamps.
        for(int32_t units : {int32_t(32768),int32_t(-65536),INT32_MAX,INT32_MIN})
            triangle_case(variant,35,-1,false,factor,units);
    }
    for(int guard=0;guard<4;guard++)geometry_case(0,guard,true,false,false,true);
    geometry_case(0,0,true,false,true,true);
    triangle_case(0,35); // gpu_init must clear slope mode after an offset draw
    #endif
    #ifdef HLP_RTL_SHADER
    shader_cases();
    #endif
    #ifdef HLP_RTL_ALPHA
    for(int fn=0;fn<9;fn++)for(int blend=0;blend<3;blend++){
        triangle_case(0,15+blend,fn); // all alpha tests, blending and z writes
        triangle_case(20,15+blend+80,fn); // clamp, fog EXP2, opaque with alpha test
    }
    // Zero alpha must retain depth writes when testing is disabled; full
    // alpha must still sample the plane and reject masked depth correctly.
    for(int fn=0;fn<9;fn++){
        triangle_case(0,15,16+fn);
        triangle_case(0,15,32+fn);
    }
    #ifdef HLP_RTL_CPU_RING
    for(int fn=0;fn<9;fn++)for(int blend=0;blend<3;blend++){
        triangle_case(0,15+blend,fn,true);
        triangle_case(20,95+blend,fn,true);
    }
    // Finish on the ordinary SDRAM path as well.
    triangle_case(0,15,8,false);
    #endif
    #endif
    printf("HALFLIFE_TRIANGLE_RTL passed=%d failed=%d\n",pass_count,fail_count);
    delete tb;return fail_count?1:0;
}
