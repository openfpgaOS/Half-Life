/* SPDX-License-Identifier: GPL-3.0-or-later
 * Functional OS30 RGB565 vertex-triangle extension for the isolated qsim.
 * Included in gpu.c, after exec_set_tri_state. This is NOT a timing model.
 * Coverage and derive rounding follow gpu_edge_walker.v / os30/gpu_core.v.
 * The existing qsim perspective span stepper and cache model remain in use.
 */
#include "pocket_fragment.h"
#ifdef HLP_QSIM_GC_TEX_UPLOAD_CMD
#ifndef HLP_GC_UPLOAD_BYTE
/* Benches whose fast texture memory mirrors SDRAM. The frame model overrides
 * this with its fast-texture image. */
#define HLP_GC_UPLOAD_BYTE(g,a,v) mem_wr(g,ADDR26(a),v)
#endif
#endif
static int32_t hlp_sat32(int64_t v)
{ return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v; }

static void hlp_derive(const int16_t xy[3][2], const int32_t value[3],
                       int subpix, int32_t out[3])
{
    unsigned i[3]={0,1,2}, tmp;
    if(xy[i[1]][1]<xy[i[0]][1]) {tmp=i[0];i[0]=i[1];i[1]=tmp;}
    if(xy[i[2]][1]<xy[i[1]][1]) {tmp=i[1];i[1]=i[2];i[2]=tmp;}
    if(xy[i[1]][1]<xy[i[0]][1]) {tmp=i[0];i[0]=i[1];i[1]=tmp;}
    int64_t dx1=xy[i[1]][0]-xy[i[0]][0], dx2=xy[i[2]][0]-xy[i[0]][0];
    int64_t dy1=xy[i[1]][1]-xy[i[0]][1], dy2=xy[i[2]][1]-xy[i[0]][1];
    int64_t det=dx1*dy2-dx2*dy1;
    uint64_t mag=det<0?-det:det;
    int shift=subpix && mag<=8192?31:44;
    if(!mag) mag=1;
    uint64_t recip=(((uint64_t)1<<shift)+(mag>>1))/mag;
    if(recip>0x7fffffff) recip=0x7fffffff;
    int64_t da=hlp_sat32((int64_t)value[i[1]]-value[i[0]]);
    int64_t db=hlp_sat32((int64_t)value[i[2]]-value[i[0]]);
    __int128 a=((__int128)(16*(da*dy2-db*dy1))*recip)>>shift;
    __int128 b=((__int128)((subpix?16:1)*(db*dx1-da*dx2))*recip)>>shift;
    if(det<0) {a=-a;b=-b;}
    int32_t du=a>INT32_MAX?INT32_MAX:a<INT32_MIN?INT32_MIN:(int32_t)a;
    int32_t dv=b>INT32_MAX?INT32_MAX:b<INT32_MIN?INT32_MIN:(int32_t)b;
    out[0]=(uint32_t)((int64_t)value[i[0]]-(((int64_t)du*xy[i[0]][0])>>4)
                     -(((int64_t)dv*xy[i[0]][1])>>(subpix?4:0))+(du>>1)+(dv>>1));
    out[1]=du; out[2]=dv;
}
static int32_t hlp_eval(const int32_t p[3],int x,int y)
{return (uint32_t)p[0]+(uint32_t)p[1]*x+(uint32_t)p[2]*y;}
static uint16_t hlp_zpack(uint32_t z)
{
    if(!z)return 0;
    unsigned e=31-__builtin_clz(z);
    return (e<<11)|((e>=11?z>>(e-11):z<<(11-e))&2047);
}
static uint16_t hlp_read16(gpu_t *g,uint32_t addr,int texture)
{
    return texture ? cache_rd(g,ADDR26(addr)) | cache_rd(g,ADDR26(addr+1))<<8
                   : mem_rd(g,ADDR26(addr)) | mem_rd(g,ADDR26(addr+1))<<8;
}
static void hlp_write16(gpu_t *g,uint32_t addr,uint16_t v)
{mem_wr(g,ADDR26(addr),v);mem_wr(g,ADDR26(addr+1),v>>8);}

static void hlp_os30_fragment(gpu_t *g,const span_ctx_t *c,const pix_state_t *ps,int32_t s,int32_t t)
{
    const uint32_t *st=g->hlp_tri;
    uint32_t offset=ADDR26(ps->fb-g->sp_fb_base);
    int y=offset/(int32_t)st[1],x=(offset%(int32_t)st[1])/(int32_t)st[2];
    int sx=(int16_t)(s>>16),sy=(int16_t)(t>>16);
    const int usx=sx,usy=sy; /* unwrapped, unclamped: the lightmap unit's input */
    if(c->clamp_en0) {if(sx<c->cmin0)sx=c->cmin0; if(sx>c->cmax0)sx=c->cmax0;}
    if(c->clamp_en1) {if(sy<c->cmin1)sy=c->cmin1; if(sy>c->cmax1)sy=c->cmax1;}
    sx=mirror_idx(sx,c->w_mask,c->w_oct,c->mirror_s);
    sy=mirror_idx(sy,c->h_mask,c->h_oct,c->mirror_t);
    uint16_t tex=hlp_read16(g,c->tex_base+2*(sy*c->tex_width+sx),1);
    g->st.pixels++;g->st.texels_fetched++;
#ifdef HLP_QSIM_OS30_SHADER
    const uint32_t *sw=g->sh_words;
    const unsigned sh_on=(sw[0]>>21)&1,sh_src=(sw[0]>>16)&3,sh_kill=sh_on&&(sw[0]>>20&1),sh_raw=sh_on&&(sw[0]>>19&1);
    const unsigned sh_shift=(sw[0]>>22&1)?2:(sw[0]>>18&1);
    if(((st[6]&4)||sh_kill)&&!tex) {g->st.skip_zero_discards++;return;}
#else
    if((st[6]&4)&&!tex) {g->st.skip_zero_discards++;return;}
#endif
    uint32_t depth=(uint32_t)hlp_eval(g->hlp_plane[3],x,y);
    if((int32_t)depth<0)depth=0;
    uint16_t fog_z=hlp_zpack(depth);
    if(g->hlp_pixel[0]&HLP_FRAGMENT_ENABLE){
        int32_t bias=g->hlp_depth_bias;
#ifdef HLP_QSIM_GC_NO_DEPTH_BIAS
        bias=0; /* GC_NO_DEPTH_BIAS: 0x62 only switches polygon offset off */
#endif
#ifdef HLP_QSIM_POLYGON_OFFSET
        if(g->hlp_offset_enabled)bias=g->hlp_offset_result;
#endif
        int64_t biased=(int64_t)depth+bias;
        depth=biased<1?1:biased>2147483520?2147483520:(uint32_t)biased;
    }
    uint16_t z=hlp_zpack(depth);
    uint32_t za=ADDR26(st[11]+y*st[12]+x*st[13]);
    unsigned zm=(st[6]>>24)&15;
    unsigned control=g->hlp_pixel[0],extended=control&HLP_FRAGMENT_ENABLE;
    unsigned blend_mode=control&7,blend_alpha=(control>>8)&255;
#ifdef HLP_QSIM_ALPHA
    if(extended){
        unsigned ctl=g->hlp_alpha[1],product=blend_alpha*255;
        if(ctl&(1u<<20)){
            product=blend_alpha*cache_rd(g,ADDR26(g->hlp_alpha[0]+sy*c->tex_width+sx));
            if(!blend_mode)blend_mode=5;
        }
#ifdef HLP_QSIM_GC_ALPHA_GT_ONLY
        /* GC_ALPHA_GT_ONLY: every alpha function is GREATER */
        if((ctl&(1u<<19))&&!hlp_fragment_alpha_test(4,product,ctl&65535))return;
#else
        if((ctl&(1u<<19))&&!hlp_fragment_alpha_test((ctl>>16)&7,product,ctl&65535))return;
#endif
        blend_alpha=(product+127)/255;
    }
#endif
    if(zm&2) {
        g->st.z_tests++;
        if(!hlp_fragment_depth(extended?(control>>3)&7:3,z,hlp_read16(g,za,0))) {g->st.z_test_fail++;return;}
    }
    if(zm&1) {hlp_write16(g,za,z);g->st.z_writes++;}
    int rgb[3],sh[3],max[3]={31,63,31},bits[3]={5,6,5};
    int tc[3]={tex>>11,(tex>>5)&63,tex&31};
    for(int k=0;k<3;k++) {
        sh[k]=sext24(hlp_eval(g->hlp_plane[k],x,y))>>16;
        if(sh[k]<0)sh[k]=0;if(sh[k]>max[k])sh[k]=max[k];
        rgb[k]=(tc[k]*(sh[k]+1))>>bits[k];
#ifdef HLP_QSIM_OS30_SHADER
        if(sh_raw)rgb[k]=tc[k];
#endif
    }
#ifdef HLP_QSIM_OS30_SHADER
    /* OS30_SHADER (pocket_shader.vh): one multiplier source, x1/x2/x4, add,
     * then a LERP toward the target by a constant weight or the fog curve,
     * with an optional post-fog tint folded in as a visibility scale and a
     * signed bias. The lightmap needs flag bit 0 on this core. */
    {
        int use_lm=extended&&(g->gc_lm[2]&0x80)&&!(g->hlp_alpha[1]&(1u<<20))&&(st[6]&1)&&(!sh_on||sh_src==2);
        unsigned factor=0xffff,scale=sh_on?sh_shift:(unsigned)use_lm;
        if(use_lm){
            unsigned shift=(g->gc_lm[2]>>4)&7,pitch=g->gc_lm[2]&15;
            int ls=(int16_t)(usx+(int16_t)g->gc_lm[1])>>shift;
            int lt=(int16_t)(usy+(int16_t)(g->gc_lm[1]>>16))>>shift;
            uint32_t index=((((uint32_t)lt&0xfffu)<<pitch)|((uint32_t)ls&0xfffu))&0x1ffffffu;
            factor=hlp_read16(g,((g->gc_lm[0]&0x3fffffeu)+2*index)&0x3ffffffu,1);
        } else if(sh_on&&sh_src==1) factor=sw[0]&0xffff;
        unsigned vis=256;
        if(sh_on&&(sw[2]>>9&1)){
            if(g->hlp_fog_loaded==65535){vis=hlp_fragment_fog_factor(g->hlp_fog_lut,z);if(vis>256)vis=256;} /* the Z-test depth */
        } else if(sh_on) vis=256-((sw[2]>>8&1)?256:(sw[2]&255));
        unsigned post=!sh_on||(sw[3]>>24&1)?256:((sw[3]>>16)&511); /* reset and disabled: 256 */
        vis=(vis*post+128)>>8;
        const int fs[3]={11,5,0};
        const int bias[3]={(int16_t)sw[3],(int16_t)sw[4],(int16_t)(sw[4]>>16)};
        for(int k=0;k<3;k++){
            unsigned f=(factor>>fs[k])&max[k],a=sh_on?((sw[1]>>fs[k])&max[k]):0;
            unsigned v=(unsigned)rgb[k]*f<<scale;
            v=(v+max[k]/2)/max[k]+a;if(v>(unsigned)max[k])v=max[k];
            int t=(int)((sw[1]>>(16+fs[k]))&max[k]);
            int mix=((int)v-t)*(int)vis+t*256+128+(sh_on?bias[k]:0);
            mix>>=8;rgb[k]=mix<0?0:mix>max[k]?max[k]:mix;
        }
    }
#elif defined(HLP_QSIM_GC_LIGHTMAP_UNIT)
    /* 0x66 lightmap unit: the luxel address follows from the unwrapped texel
     * coordinate; the textured colour is multiplied with blend 4's arithmetic
     * before depth-independent blending. Not combined with an alpha plane. */
    if(extended&&(g->gc_lm[2]&0x80)&&!(g->hlp_alpha[1]&(1u<<20))){
        unsigned shift=(g->gc_lm[2]>>4)&7,pitch=g->gc_lm[2]&15;
        int ls=(int16_t)(usx+(int16_t)g->gc_lm[1])>>shift;
        int lt=(int16_t)(usy+(int16_t)(g->gc_lm[1]>>16))>>shift;
        uint32_t index=((((uint32_t)lt&0xfffu)<<pitch)|((uint32_t)ls&0xfffu))&0x1ffffffu;
        uint16_t lm=hlp_read16(g,((g->gc_lm[0]&0x3fffffeu)+2*index)&0x3ffffffu,1);
        int lc[3]={lm>>11,(lm>>5)&63,lm&31};
        for(int k=0;k<3;k++)rgb[k]=hlp_fragment_blend(lc[k],rgb[k],max[k],4,255);
    }
#endif
#if defined(HLP_QSIM_GC_NO_FOG)||defined(HLP_QSIM_OS30_SHADER)
    if(0){ /* GC_NO_FOG: the fog bit is ignored; OS30_SHADER fogs above */
#else
    if(extended&&(control&HLP_FRAGMENT_FOG)&&g->hlp_fog_loaded==65535){
#endif
        unsigned factor=hlp_fragment_fog_factor(g->hlp_fog_lut,fog_z);
        unsigned fog[3]={g->hlp_pixel[1]&65535,g->hlp_pixel[1]>>16,g->hlp_pixel[2]&65535};
        if(factor>256)factor=256;
        for(int k=0;k<3;k++)rgb[k]=((unsigned)rgb[k]*256*factor+fog[k]*(256-factor)+32768)>>16;
    }
    if(st[6]&2) {
        static const unsigned dm[4][4]={{0,6,1,7},{4,2,5,3},{3,5,2,4},{7,1,6,0}};
        uint16_t dst=hlp_read16(g,ps->fb,0);
        int dc[3]={dst>>11,(dst>>5)&63,dst&31};
        unsigned a=st[16]==255?64:((st[16]&255)>>2);
        unsigned d=dm[(ps->fb>>7)&3][(ps->fb>>1)&3]*8+4;
        for(int k=0;k<3;k++)rgb[k]=extended&&blend_mode
            ? hlp_fragment_blend(rgb[k],dc[k],max[k],blend_mode,blend_alpha)
            : (rgb[k]*a+dc[k]*(64-a)+d)>>6;
        g->st.transluc_blends++;
    }
    hlp_write16(g,ps->fb,(rgb[0]<<11)|(rgb[1]<<5)|rgb[2]);
    g->st.pixels_written++;
}

static void hlp_os30_triangle(gpu_t *g,const uint32_t *p,int normalize)
{
    int16_t xy[3][2];int32_t a[3],pl[3];
    int32_t attributes[3][3];
    int subpix=!!(g->hlp_tri[6]>>31);
    for(int k=0;k<3;k++){xy[k][0]=p[k];xy[k][1]=p[k]>>16;}
    for(int k=0;k<3;k++)for(int v=0;v<3;v++)
        attributes[k][v]=k==2?(int32_t)p[9+v]:(int32_t)(((int64_t)(int32_t)p[3+3*k+v]*(int32_t)p[9+v])>>16);
    /* The indexed/transform path normalizes all three perspective planes
     * together after forming s*zi/t*zi. Screen-space 0x4E does not. */
    if(normalize)for(int shift=0;shift<16;shift++){
        int ready=0;
        for(int k=0;k<3;k++)for(int v=0;v<3;v++)
            ready|=attributes[k][v]>=268435456||attributes[k][v]<-268435456;
        if(ready)break;
        for(int k=0;k<3;k++)for(int v=0;v<3;v++)attributes[k][v]=(uint32_t)attributes[k][v]<<1;
    }
    for(int k=0;k<3;k++) {
        hlp_derive(xy,attributes[k],subpix,pl);
        g->pl_origin[k+1]=pl[0];g->pl_du[k+1]=pl[1];g->pl_dv[k+1]=pl[2];
    }
    g->attr2_du=g->pl_du[3];g->attr2_dv=g->pl_dv[3];
    uint16_t col[3]={p[12],p[12]>>16,p[13]};
    for(int k=0;k<4;k++) {
        for(int v=0;v<3;v++)a[v]=k==3?(int32_t)p[14+v]:
            (k==0?col[v]>>11:k==1?(col[v]>>5)&63:col[v]&31)<<16;
        hlp_derive(xy,a,subpix,g->hlp_plane[k]);
    }
#ifdef HLP_QSIM_POLYGON_OFFSET
    if(g->hlp_offset_enabled){
        int64_t dx=g->hlp_plane[3][1],dy=g->hlp_plane[3][2];
        if(dx<0)dx=-dx;if(dy<0)dy=-dy;
        int64_t slope=dx>dy?dx:dy;
        int factor=g->hlp_offset_factor,mag=factor<0?-factor:factor;
        int64_t scaled=mag==1?slope>>1:mag==2?slope:mag==4?slope<<1:0;
        g->hlp_offset_result=hlp_sat32((factor<0?-scaled:scaled)+g->hlp_offset_units);
    }
#endif
    /* Exact edge walker coverage. The independent RTL test checks this model. */
    int x[3]={xy[0][0],xy[1][0],xy[2][0]},y[3]={xy[0][1],xy[1][1],xy[2][1]};
    #define SWAP(a,b) do{int t=x[a];x[a]=x[b];x[b]=t;t=y[a];y[a]=y[b];y[b]=t;}while(0)
    if(y[1]<y[0])SWAP(0,1);if(y[2]<y[1])SWAP(1,2);if(y[1]<y[0])SWAP(0,1);
    #undef SWAP
    int64_t det=(int64_t)(x[1]-x[0])*(y[2]-y[0])-(int64_t)(x[2]-x[0])*(y[1]-y[0]);
    if(!det)return;
    int ll=det>0;
    int64_t slope[3];int ia[3]={0,0,1},ib[3]={2,1,2};
    for(int k=0;k<3;k++){
        int dx=x[ib[k]]-x[ia[k]],dy=y[ib[k]]-y[ia[k]];
        slope[k]=dy?((int64_t)abs(dx)<<(subpix?16:12))/abs(dy):0;
        if((dx<0)^(dy<0))slope[k]=-slope[k];
    }
    int cx0=(int16_t)g->hlp_tri[14],cx1=(int16_t)(g->hlp_tri[14]>>16);
    int cy0=(int16_t)g->hlp_tri[15],cy1=(int16_t)(g->hlp_tri[15]>>16);
    int ys=subpix?(y[0]+7)>>4:y[0],ym=subpix?(y[1]+7)>>4:y[1],ye=subpix?(y[2]+7)>>4:y[2];
    if(ys<cy0)ys=cy0;if(ye>cy1)ye=cy1;
    int bottom=ys>=ym;
    int64_t dy=subpix?(int64_t)ys*16+8-y[0]:ys-y[0];
    int64_t xl=(int64_t)x[0]*4096+((slope[0]*dy)>>(subpix?4:0));
    dy=subpix?(int64_t)ys*16+8-y[bottom?1:0]:ys-y[bottom?1:0];
    int64_t xr=(int64_t)x[bottom?1:0]*4096+((slope[bottom?2:1]*dy)>>(subpix?4:0));
    if(!ll){int64_t t=xl;xl=xr;xr=t;}
    int64_t mid=subpix?(slope[2]*((int64_t)ym*16+8-y[1]))>>4:0;
    g->cnt_valid=1;g->hlp_drawing=1;
    for(int yy=ys;yy<ye;yy++){
        int u0=(xl+(subpix?32767:65535))>>16,u1=(xr+(subpix?32767:65535))>>16;
        if(u0<cx0)u0=cx0;if(u1>cx1)u1=cx1;
        if(u1>u0){g->lane_u[0]=u0;g->lane_v[0]=yy;g->lane_count[0]=u1-u0;draw_record(g,0,0x4e);}
        if(!bottom&&yy+1>=ym){bottom=1;if(ll){xl+=slope[0];xr=(int64_t)x[1]*4096+mid;}else{xr+=slope[0];xl=(int64_t)x[1]*4096+mid;}}
        else if(ll){xl+=slope[0];xr+=slope[bottom?2:1];}else{xr+=slope[0];xl+=slope[bottom?2:1];}
    }
    g->hlp_drawing=0;
}

static int hlp_os30_command(gpu_t *g,unsigned op,const uint32_t *p,unsigned n)
{
#ifdef HLP_QSIM_INDEXED_FETCH
    if(op==0x65&&n==2){
        unsigned address=p[0],count=p[1];
        if(!count||count>1024||(address&3)||address>0x03ffefffu)return 1;
        uint32_t words[1024];
        for(unsigned i=0;i<count;i++){
            uint32_t word=0;
            for(unsigned k=0;k<4;k++)word|=(uint32_t)mem_rd(g,address+i*4+k)<<(k*8);
            words[i]=word;
        }
        g->st.indexed_fetches++;g->st.indexed_fetch_words+=count;
        for(unsigned i=0;i<count;){
            unsigned header=words[i++],length=header&8191,opcode=header>>24;
            if(length>count-i)break;
            /* The downstream worker does not recursively decode DMA. */
            if(opcode!=0x65&&opcode!=0x5f)hlp_os30_command(g,opcode,words+i,length);
            i+=length;
        }
        return 1;
    }
#endif
#ifdef HLP_QSIM_FETCH
    if(op==0x5f&&n==2){
        unsigned count=p[1]&63,cull=(p[1]>>6)&3,address=p[0];
        if(count<3||count>32||(p[1]&~255u)||(address&3)||address>0x03fffcffu)return 1;
        uint32_t vertices[192];
        for(unsigned i=0;i<count*6;i++){
            uint32_t word=0;
            for(unsigned k=0;k<4;k++)word|=(uint32_t)mem_rd(g,address+i*4+k)<<(k*8);
            vertices[i]=word;
        }
        g->st.geometry_fetches++;g->st.geometry_fetch_words+=count*6;
        hlp_os30_command(g,0x5d,vertices,count*6);
        for(unsigned i=1;i+1<count;i++){
            uint32_t triangle=(cull<<15)|(i<<5)|((i+1)<<10);
            hlp_os30_command(g,0x5b,&triangle,1);
        }
        return 1;
    }
#endif
#ifdef HLP_QSIM_ALPHA
    if(op==0x63&&n==2){g->hlp_alpha[0]=p[0]&0x3ffffff;g->hlp_alpha[1]=p[1]&0x1fffff;return 1;}
#endif
#ifdef HLP_QSIM_FRAGMENT
    if(op==0x62&&n==1){
        g->hlp_depth_bias=(int32_t)p[0];
#ifdef HLP_QSIM_POLYGON_OFFSET
        g->hlp_offset_enabled=0;
#endif
        return 1;
    }
#ifdef HLP_QSIM_POLYGON_OFFSET
    if(op==0x64&&n==2){
        g->hlp_offset_factor=(int32_t)(p[0]<<28)>>28;
        g->hlp_offset_units=(int32_t)p[1];g->hlp_offset_enabled=1;return 1;
    }
#endif
    if(op==HLP_FRAGMENT_STATE&&n==3){memcpy(g->hlp_pixel,p,12);return 1;}
    if(op==HLP_FRAGMENT_TABLE&&n==33){
        unsigned base=p[0]&480;
        for(unsigned i=0;i<32;i++)g->hlp_fog_lut[base+i]=p[i+1]&0x3ffff;
        g->hlp_fog_loaded|=1u<<(base>>5);return 1;
    }
#endif
#ifdef HLP_QSIM_GC_LIGHTMAP_UNIT
    if(op==0x66&&n==3){g->gc_lm[0]=p[0];g->gc_lm[1]=p[1];g->gc_lm[2]=p[2]&255;return 1;}
    if(op==0x66&&n==1){g->gc_lm[1]=p[0];return 1;}
#endif
#ifdef HLP_QSIM_OS30_SHADER
    if(op==0x69&&(n==3||n==5)){
        g->sh_words[0]=p[0];g->sh_words[1]=p[1];g->sh_words[2]=p[2];
        g->sh_words[3]=n==5?p[3]:1u<<24;g->sh_words[4]=n==5?p[4]:0;
        if(!(p[0]>>21&1))memset(g->sh_words,0,sizeof g->sh_words),g->sh_words[3]=1u<<24;
        return 1;
    }
#endif
#ifdef HLP_QSIM_GC_TEX_UPLOAD_CMD
    /* 0x67 (gc co-design): texture upload in the stream. Word 0 = flush[31] |
     * byte address[23:0] in texture memory; words 1..n are stored at consecutive
     * word addresses in stream order. flush drops the texture cache afterwards. */
    if(op==0x67&&n>=2){
        uint32_t a=p[0]&0x00fffffcu;
        for(unsigned i=1;i<n;i++,a=(a+4)&0x00ffffffu)
            for(unsigned k=0;k<4;k++)HLP_GC_UPLOAD_BYTE(g,a+k,(uint8_t)(p[i]>>(8*k)));
        if(p[0]>>31)cache_flush(g);
        return 1;
    }
#endif
    if(op==0x50&&n==26){memcpy(g->hlp_object,p,26*sizeof(*p));return 1;}
    int wide=0;
#ifdef HLP_QSIM_WIDE
    wide=op==0x5d&&n>=6&&n<=192&&n%6==0;
#endif
    if(wide||(op==0x59&&n>=5&&n<=160&&n%5==0)||(op==0x56&&n==8)){
        const uint32_t *o=g->hlp_object;
        int raw=wide||op==0x59;
        for(unsigned i=0;i<n;i+=wide?6:op==0x59?5:8){
            const uint32_t *v=p+i;int32_t cam[3];uint32_t depth,zi;
            if(raw){
                int32_t xyz[3]={(int16_t)v[1],(int16_t)(v[1]>>16),(int16_t)v[2]};
                if(wide)for(int k=0;k<3;k++)xyz[k]=v[k+1];
                for(int r=0;r<3;r++){
                    uint64_t sum=0;for(int k=0;k<3;k++)sum+=(uint64_t)((int64_t)(int32_t)o[r*4+k]*xyz[k]);
                    cam[r]=(uint32_t)((int64_t)sum>>(wide?22:16))+o[r*4+3];
                }
            }else for(int k=0;k<3;k++)cam[k]=v[1+k];
            int32_t cw=cam[2]<(int32_t)o[24]?(int32_t)o[24]:cam[2];
            if(cw<1)cw=1;
            depth=raw?((UINT64_C(1)<<38)/(uint32_t)cw):v[7];
            zi=raw?depth>>6:((UINT64_C(1)<<32)/(uint32_t)cw);
            uint32_t projection=wide?depth:zi;
            int32_t rx=((int64_t)cam[0]*projection)>>(wide?22:16),ry=((int64_t)cam[1]*projection)>>(wide?22:16);
            int64_t sx=(int64_t)(int32_t)o[20]*16+(((int64_t)(int32_t)o[22]*rx)>>12);
            int64_t sy=(int32_t)o[21]-(((int64_t)(int32_t)o[23]*ry)>>16);
            if(sx<-32768)sx=-32768;if(sx>32767)sx=32767;
            if(sy<-32768)sy=-32768;if(sy>32767)sy=32767;
            uint32_t *out=g->hlp_vertices[v[0]&31];
            out[0]=(uint16_t)sx|((uint32_t)(uint16_t)sy<<16);
            out[1]=zi;out[2]=v[wide?4:op==0x59?3:4];out[3]=v[wide?5:op==0x59?4:5];
            out[4]=wide?v[0]>>16:op==0x59?v[2]>>16:v[6];out[5]=depth;
        }
        return 1;
    }
    if((op==0x54||op==0x5b)&&n==1&&g->hlp_valid){
        const uint32_t *v[3]={g->hlp_vertices[p[0]&31],g->hlp_vertices[(p[0]>>5)&31],g->hlp_vertices[(p[0]>>10)&31]};
        int64_t dx1=(int16_t)v[1][0]-(int16_t)v[0][0],dx2=(int16_t)v[2][0]-(int16_t)v[0][0];
        int64_t dy1=(int16_t)(v[1][0]>>16)-(int16_t)(v[0][0]>>16),dy2=(int16_t)(v[2][0]>>16)-(int16_t)(v[0][0]>>16);
        int64_t det=dx1*dy2-dx2*dy1;
        if(!det||((p[0]&(1u<<15))&&det<0)||((p[0]&(1u<<16))&&det>=0))return 1;
        uint32_t words[17];
        for(int k=0;k<3;k++){
            words[k]=v[k][0];words[3+k]=v[k][2];words[6+k]=v[k][3];words[9+k]=v[k][1];words[14+k]=v[k][5];
        }
        words[12]=v[0][4]|v[1][4]<<16;words[13]=v[2][4];
        hlp_os30_triangle(g,words,1);return 1;
    }
    if(op==0x4a && (n==16||n==17)){
        memcpy(g->hlp_tri,p,n*sizeof(*p));if(n==16)g->hlp_tri[16]=255;
        exec_set_tri_state(g,p,n);
        g->sp_w_mask=p[5];g->sp_h_mask=p[5]>>16;
        g->hlp_valid=1;return 1;
    }
    /* gpu_core.v invalidates the sticky 0x4A state on the raw opcode/size
     * ranges a full core decodes, so a lean core that drains the draw still
     * honours the staging contract. */
    if((op==0x48&&n>=11)||(op==0x4c&&n>=9&&n<=24)||(op==0x49&&n==36))g->hlp_valid=0;
    /* GC_TRUECOLOR_ONLY: sp_truecolor is tied 1, so 0x4E draws RGB565
     * whatever the surface's truecolor flag (0x4A word 6 bit 7). */
    if(op==0x4e && n==17 && g->hlp_valid && ((g->hlp_tri[6]&128)||g->cfg.truecolor_only)){
        hlp_os30_triangle(g,p,0);return 1;
    }
    return 0;
}
