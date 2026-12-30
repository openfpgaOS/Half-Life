/* SPDX-License-Identifier: GPL-3.0-or-later
 * Single-pass lightmaps with the GPU's lightmap unit (command 0x66,
 * HLP_GPU_CAP_LIGHTMAP). Included by of_gl1.c in front of OFGL_DrawWorldPolys.
 *
 * Two passes draw a lit face as: texture (depth LEQUAL, write), then its
 * lightmap page under glColor 128/192 with blend DST_COLOR/SRC_COLOR and depth
 * EQUAL. The unit does the multiply in the first pass. It finds the luxel from
 * the fragment's own integer texel coordinate (s, t):
 *     ls = (s + s_add) >> shift,  lt = (t + t_add) >> shift,
 *     luxel at base + 2 * ((lt << pitch_log2) | ls)
 * and multiplies with blend 4's arithmetic. No second pass, no destination
 * read.
 *
 * Atlas. One reservation in fast texture memory, 512 luxels wide (pitch_log2
 * 9) and always 4,096 rows: every address the unit can form (HLP_LM_WARM_ROWS
 * below), all of it written before the first lit face. Its luxels are PREMULTIPLIED by
 * the pass colour exactly as the GPU's vertex-colour stage does
 * ((c * (m + 1)) >> bits), so the unit's product equals the second pass's bit
 * for bit. The two-pass path keeps sampling the lightmap page's ordinary
 * texture: nothing changes for faces that stay two-pass.
 *
 *  - Pages (shift 4). On a brush face the lightmap coordinate is the texture
 *    coordinate shifted and divided by sixteen (gl_rsurf.c R_LightmapCoord):
 *    luxel = (s_tex - texturemins + 8 + 16 * light_s) / 16. When the texture
 *    is stored at its own size, the sent texel coordinate IS s_tex minus a
 *    whole-texture rebase, so the page itself is the lookup table: page i of
 *    the map sits at column i mod 4, row i / 4 of the atlas, and
 *    s_add = 8 + 16 * light_s - texturemins_s + 2048 * column + rebase.
 *    Both paths pick the same luxel except where the two interpolations round
 *    differently right at a luxel boundary.
 *
 *  - Blocks (shift 2, 3 or 4). Half of the lit pixels of the test scenes
 *    belong to textures the engine resampled to a power of two (48 -> 64,
 *    240 -> 256, 80 -> 64 ...). There the stored texel coordinate is
 *    s_tex * 64 / 48: no shift maps it to a luxel. Such a face gets a private
 *    block in the atlas rows below the pages, one cell per 4 x 4 stored
 *    texels (shift 2), each cell holding the page luxel under the cell's
 *    centre. Along an axis whose scale is a power of two the cells line up
 *    with the luxels and the result is that of the page path; along a
 *    resampled axis a luxel boundary lands on the nearest cell boundary, at
 *    most two stored texels away. Every pixel still gets the luxel the second
 *    pass would use or its neighbour.
 *    gl_pocket_lightmaps 3 keeps those faces two-pass instead; 4 allows the
 *    fine blocks but not the coarse ones described below.
 *    Blocks are built when a face is first drawn (a budget of cells per frame;
 *    the rest of that frame's new faces stay two-pass) and rebuilt when the
 *    face's light style values change. A face whose style changes every few frames
 *    would pay a fine block per change, more than its second pass costs: while
 *    it flickers it uses a coarse block instead (cells of 16 x 16 stored
 *    texels, 8 x 8 for a reduced texture; boundaries within half a cell), and
 *    returns to the fine one when the style has been quiet for a while. The
 *    allocator only grows: when the rows run out, all blocks are dropped at
 *    the next batch boundary and rebuilt as their faces are drawn (at most
 *    once in HLP_LM_RESET_FRAMES frames; two passes meanwhile).
 *
 *    Smooth light (gl_pocket_lmsmooth 1, while the texture filter is on): the
 *    second pass would blend neighbouring luxels, the unit cannot. So every
 *    face gets a block, whatever its texture's size, and a cell holds the
 *    blend of the four luxels around its centre: a luxel of an ordinary
 *    texture becomes 4 x 4 cells (2 x 2 in a coarse block).
 *
 * Constants travel as the short-form 0x66 in front of each face's fan (or of
 * each CPU-clipped triangle, whose own rebase is added there).
 *
 * Updates. A page changes through glTexSubImage2D (a light style rewrites one
 * face's rectangle). The changed rectangles are converted and sent with 0x67,
 * flush flag on the last command, in front of the next lit batch: the luxels
 * are in the stream before the faces that read them.
 *
 * Fallback (the face is drawn in two passes, as before): no unit, no 0x67,
 * gl_pocket_lightmaps 2, any blend/alpha-test/depth state other than the
 * opaque world pass or a masked entity's (hlp_lm_masked), a clamped base
 * texture or one that is not in the fast tier yet (its first draw), a page that
 * is not 128 x 128, no room in the fast tier for the whole atlas, the atlas not
 * initialised yet (the first frames of a level), a face that recedes too steeply
 * (HLP_LM_GRAZE). The engine hook (pocket_world_chain.inc) adds: decals on the
 * face or within reach of it, dynamic lights, special surfaces, faces seen
 * edge-on, entities that are neither kRenderNormal nor masked, no overbright.
 * gl_pocket_lightmaps: 1 single pass, 2 two passes, 3 page faces only, 4 no
 * coarse blocks, 5 no decal-reach rule (of_world.h HLP_GL_LightmapMode), 6 wider
 * grazing limit for block faces, 7 (default) no grazing limit (HLP_LM_GRAZE
 * below), decals after the lighting and masked entities (fences, grates,
 * ladders) in a single pass, 8 as 7 with the decals before the lightmap pass, 9
 * as 7 with masked entities in two passes.
 */
#if defined(__has_include)
#if __has_include("hlp_lm_cells.h")
#include "hlp_lm_cells.h"
#define HLP_LM_CELLS 1
#endif
#endif
#define HLP_LM_PAGE 128u
#define HLP_LM_PITCH_LOG2 9u           /* atlas width: 512 luxels, four pages */
#define HLP_LM_PITCH (1u<<HLP_LM_PITCH_LOG2)
#define HLP_LM_MAX_PAGES 128u          /* 32 page rows of 128 luxel rows */
#define HLP_LM_ROWS 4096u
#define HLP_LM_RECTS 12u
#define HLP_LM_BLOCK_SHIFT 2u          /* a fine block cell covers 4 x 4 stored texels */
#define HLP_LM_BLOCKS 4096u            /* faces with a block at a time (72 bytes each, static) */
#ifndef HLP_LM_FRAME_CELLS
#define HLP_LM_FRAME_CELLS 16384u      /* cells built per frame (the first block of a frame always fits) */
#endif
#define HLP_LM_QUIET_FRAMES (hlp_lm_smooth?12u:4u) /* a style that changes again sooner than this is flickering; smooth cells cost more to fill */
#define HLP_LM_VOLATILE_FRAMES 32u     /* frames without a change before the fine block returns */
/* Every address the unit can form must hold a luxel. The unit masks ls and lt
 * to 12 bits and forms (lt << pitch) | ls: with pitch 9 that is 4,096 rows of
 * 512 luxels and nothing else, whatever the fragment's texel coordinate. So
 * the reservation is always those 4,096 rows (4 MB), and all of it is written
 * before the first lit face: HLP_LM_WARM_ROWS rows of a neutral luxel per
 * frame, two passes meanwhile. A fragment whose texel coordinate lies outside
 * its face (the GPU's interpolation at a grazing sliver runs several pixels'
 * worth of texels past an edge) then reads a luxel of another face, or the
 * neutral one, as the lightmap pass reads another face's luxel in its page:
 * never memory of another texture. */
#define HLP_LM_WARM_ROWS 128u
#define HLP_LM_NEUTRAL 0x4208u         /* quarter intensity, already premultiplied */
#ifndef HLP_LM_RESET_FRAMES
#define HLP_LM_RESET_FRAMES 90u        /* at least this many frames between two block-row resets */
#endif
/* A fragment near an edge of a face that recedes steeply gets a texel
 * coordinate outside the face: the GPU's interpolation is off by a pixel or
 * two's worth of texels there, and one pixel is many texels (the lightmap pass
 * has the same error in its own coordinate and reads another face's luxel in
 * the page). The measure
 *     Q = D^3 k / (focal h^2)
 * (D: distance of the face's farthest point, h: the eye's distance to the
 * face's plane, k: stored texels per world unit; texels per pixel along the
 * face times D / h) follows that overshoot.
 * A block's border (half a luxel and one cell) absorbs 12 texels: in the frame
 * model's runs no fragment left its block below Q = 16, and 0.2 % of those
 * that did had Q below 48. A block face with Q above HLP_LM_GRAZE keeps two
 * passes. A page face reads the neighbouring luxel of its page instead, as
 * the lightmap pass does when its own coordinate overshoots; above
 * HLP_LM_GRAZE_PAGE it is often more than one luxel off and keeps two passes
 * too. gl_pocket_lightmaps 6 uses the wider limit for block faces (more faces
 * single pass; a few fragments per thousand frames then read a neighbouring
 * block), 7 no limit at all. The limits were set with the frame model's
 * address checker (gc_impl/qsim gpu.c gc_lmck). */
#ifndef HLP_LM_GRAZE
#define HLP_LM_GRAZE 16.0f
#endif
#define HLP_LM_GRAZE_WIDE 48.0f
#ifndef HLP_LM_GRAZE_PAGE
#define HLP_LM_GRAZE_PAGE 96.0f
#endif
/* Diagnostic builds (a private hlp_lm_cells.h next to this file): every lit face is announced to the frame model
 * with the atlas cell it was given, every upload with the block it is for (gc_impl/qsim gpu.c gc_lmck). The
 * header may also shrink the block rows and the per-frame budget (HLP_LM_ARENA_ROWS, HLP_LM_FRAME_CELLS). */
#ifdef HLP_LM_CELLS
typedef struct {int cs,ct;uint8_t on,kind;uint16_t x0,y0,w,h,id;uint32_t tpp;} hlp_lm_rec;
#else
typedef struct {int cs,ct;uint8_t on;} hlp_lm_rec; /* on: 0 ordinary, else the unit's shift (4: page or coarse block) */
#endif
/* in `on`: the face came by the short way (pocket_gl_quick.inc) and cs holds its
 * ready constants */
#define HLP_LM_QUICK 8u
typedef struct {
    uint16_t ax,ay,w,h;                /* cells; ay counts from the atlas top */
    int u0,v0;                         /* stored-texel coordinate of cell (0,0) */
    uint16_t bw,bh;                    /* stored size of the base texture it was laid out for */
    uint8_t shift,placed;
} hlp_lm_grid;
#define HLP_LM_CHANGES 128u              /* in `built`: the face's own light has changed since it has this block */
typedef struct {
    const void *key;
    hlp_lm_grid grid[2];               /* fine, coarse */
    uint32_t changed;                  /* hlp_texture_frame stamp */
    uint32_t fine_sig;                 /* light_sig of the luxels in grid[0] */
    uint32_t page_gen;                 /* whole-page uploads seen when built */
    uint32_t light_sig;                /* the face's light-style values when last seen */
    uint8_t built,moving;              /* bit g: grid[g] is filled (grid[1] with light_sig), HLP_LM_CHANGES; last seen under a moving light */
    uint16_t volatile_until;           /* hlp_texture_frame, low half */
} hlp_lm_block;
static struct {
    uint32_t epoch,base;               /* fast-tier epoch of the reservation, byte offset */
    uint16_t pages,page_rows,arena_rows;
    uint8_t failed;
    uint16_t tex[HLP_LM_MAX_PAGES];    /* GL texture homed in each page (0: none) */
    uint16_t dirty[HLP_LM_MAX_PAGES];unsigned dirty_n; /* pages with luxels to send */
    /* Changed rectangles of each page (a light style rewrites one face's
     * block). More than HLP_LM_RECTS of them fold into their bounding box. */
    uint8_t rects[HLP_LM_MAX_PAGES];   /* 0: page is not in dirty[] */
    struct {uint8_t x0,y0,x1,y1;} rect[HLP_LM_MAX_PAGES][HLP_LM_RECTS]; /* x1, y1 inclusive */
    uint16_t shelf_y,shelf_h,shelf_x;  /* block allocator: shelves of rows */
    uint8_t flush;                     /* blocks were sent since the last cache flush */
    uint8_t want_reset;                /* the block rows ran out: start them again at the next batch boundary */
    uint8_t x1,rescale;                /* luxels premultiplied for gl_overbright 0; that changed: resend all at the next batch boundary */
    uint16_t warm;                     /* atlas rows initialised so far (HLP_LM_ROWS: the atlas may be used) */
    uint32_t warm_frame;
    uint32_t serial;                   /* names this reservation and block generation (per-face caches) */
    uint32_t reset_frame;              /* hlp_texture_frame of the last block-row reset */
    uint32_t frame,frame_cells;        /* budget of the current frame */
    unsigned blocks;
} hlp_lm;
static hlp_lm_block hlp_lm_block_table[HLP_LM_BLOCKS];
#include "pocket_light_levels.inc"
/* Picture-changing experiments (default off): atlas warm-up rows per frame,
 * the edge-on rule (gl_pocket_lmedge 0 drops it). */
static cvar_t *hlp_lmwarm_cv,*hlp_lmedge_cv,*hlp_lmsmooth_cv;
static int hlp_lm_smooth;              /* cells blend luxels (hlp_lm_smooth_look) */
/* A face seen (nearly) edge-on covers a sliver of pixels whose interpolated
 * texture coordinates run far outside the face: hundreds of texels. The
 * lightmap pass tolerates that (its own coordinate wraps inside the page); the
 * unit would turn the stray texel coordinate into a luxel address far from the
 * face's luxels, or into memory nobody wrote. Such a face has next to no
 * pixels: it keeps two passes. Test: the eye's height over the face's plane
 * against its distance to the nearest point of the face's bounds. */
#define HLP_LM_EDGE_ON 0.08f
/* State, bound texture and mode are fixed while a world batch is open (every
 * GL state change flushes it): they are checked for its first face only.
 * hlp_lm_checked: the batch they were checked for; hlp_lm_check: 0 or why not. */
static unsigned hlp_lm_checked;
static int hlp_lm_check,hlp_lm_cvar;
static const ofgl_tex_t *hlp_lm_base;
static hlp_lm_rec hlp_world_lit[128];
static unsigned hlp_world_lit_n;
static const hlp_lm_rec *hlp_world_lit_draw;
static uint16_t hlp_lm_rows[HLP_LM_PITCH]; /* one converted row: one 0x67 command */

static int hlp_lm_usable(void)
{
    return ofgl_supports(HLP_GPU_CAP_LIGHTMAP)&&hlp_upload_cmd()&&hlp_fragment_enabled()&&
        hlp_light_cv&&hlp_light_cv->value!=2.0f;
}
/* The colour R_BlendLightmaps sets for the overbright pass, as this renderer
 * turns glColor into a vertex colour (ofgl_world_material_state). */
static inline uint16_t hlp_lm_pass_colour(void)
{
    /* gl_overbright 0 (material shader, LIGHTMAP x1): R_BlendLightmaps sets
     * no colour, the luxels multiply as they are. */
    if(hlp_lm_x1)return 0xffffu;
    uint32_t c=(uint32_t)((128.0f/192.0f)*255.0f)&255u;
    return ofgl_rgba_to_565(c|(c<<8)|(c<<16));
}
/* m: 32nds of red and blue, g: 64ths of green. The pass colour is a grey, so
 * red and blue share a factor, and five bits by a factor of at most 32 do not
 * reach the red bits. */
static inline uint16_t hlp_lm_premultiply(unsigned c,unsigned m,unsigned g)
{
    return (uint16_t)((((c&0xf81fu)*m>>5)&0xf81fu)|(((c&0x07e0u)*g>>6)&0x07e0u));
}
static void hlp_lm_touch(ofgl_tex_t *t,unsigned x0,unsigned y0,unsigned x1,unsigned y1)
{
    unsigned page=t->lm_slot-1u;
    if(page>=hlp_lm.pages||hlp_lm.epoch!=OFQ2_FastEpoch()||hlp_lm.tex[page]!=(uint16_t)(t-ofgl_tex)){t->lm_slot=0;return;}
    if(x1>HLP_LM_PAGE)x1=HLP_LM_PAGE;
    if(y1>HLP_LM_PAGE)y1=HLP_LM_PAGE;
    if(x1<=x0||y1<=y0)return;
    x0&=~1u;x1=(x1+1u)&~1u; /* whole words */
    unsigned n=hlp_lm.rects[page];
    if(!n)hlp_lm.dirty[hlp_lm.dirty_n++]=(uint16_t)page;
    if(n==HLP_LM_RECTS){
        /* fold everything into one box */
        for(unsigned i=0;i<n;i++){
            if(hlp_lm.rect[page][i].x0<x0)x0=hlp_lm.rect[page][i].x0;
            if(hlp_lm.rect[page][i].y0<y0)y0=hlp_lm.rect[page][i].y0;
            if(hlp_lm.rect[page][i].x1+1u>x1)x1=hlp_lm.rect[page][i].x1+1u;
            if(hlp_lm.rect[page][i].y1+1u>y1)y1=hlp_lm.rect[page][i].y1+1u;
        }
        n=0;
    }
    hlp_lm.rect[page][n].x0=(uint8_t)x0;hlp_lm.rect[page][n].y0=(uint8_t)y0;
    hlp_lm.rect[page][n].x1=(uint8_t)(x1-1u);hlp_lm.rect[page][n].y1=(uint8_t)(y1-1u);
    hlp_lm.rects[page]=(uint8_t)(n+1u);
}
static uint32_t hlp_lm_serial_next;
static uint32_t hlp_lm_neutral[254];
/* Reserve the atlas for this level: all 4,096 rows the unit can address. The
 * first rows hold the level's `pages` lightmap pages, the rest are block rows.
 * Then initialise it, a slice per frame; 0 until that is done. */
static __attribute__((noinline)) int hlp_lm_reserve_slow(unsigned pages)
{
    uint32_t epoch=OFQ2_FastEpoch();
    if(hlp_lm.epoch!=epoch){
        memset(&hlp_lm,0,sizeof hlp_lm);hlp_lm.epoch=epoch;
        memset(hlp_lm_block_table,0,sizeof hlp_lm_block_table);
    }
    if(hlp_lm.failed)return 0;
    if(!hlp_lm.pages){
        if(!pages||pages>HLP_LM_MAX_PAGES){hlp_lm.failed=1;return 0;}
        unsigned page_rows=((pages+3u)>>2)*HLP_LM_PAGE,arena=HLP_LM_ROWS-page_rows;
        /* All of the unit's range or nothing: a shorter atlas would leave
         * addresses that belong to other textures. */
        uint32_t base=OFQ2_FastAlloc(HLP_LM_ROWS*HLP_LM_PITCH*2u);
        if(base==~0u){hlp_lm.failed=1;return 0;}
#ifdef HLP_LM_ARENA_ROWS
        if(arena>HLP_LM_ARENA_ROWS)arena=HLP_LM_ARENA_ROWS; /* diagnostic builds: fewer block rows in use */
#endif
        hlp_lm.base=base;hlp_lm.pages=(uint16_t)(page_rows/HLP_LM_PAGE*4u);
        hlp_lm.page_rows=(uint16_t)page_rows;hlp_lm.arena_rows=(uint16_t)arena;
        hlp_lm.serial=++hlp_lm_serial_next;hlp_lm.reset_frame=hlp_texture_frame;
        hlp_lm.warm_frame=hlp_texture_frame-1u;hlp_lm.x1=(uint8_t)hlp_lm_x1;
        /* No console line here: it would show as notify text over the first frames
         * of the level. The frame model reads the layout from hlp_gc_info. */
        hlp_gc_info[0]=base;hlp_gc_info[1]=page_rows;hlp_gc_info[2]=HLP_LM_ROWS-page_rows;hlp_gc_info[3]=pages;hlp_gc_info[4]=0;
        hlp_gc_info[5]++; /* reservations */
        hlp_gc_info[6]=0;
#ifdef HLP_LM_CELLS
        HLP_GPU_LightmapTag(0xdc000000u|(page_rows/HLP_LM_PAGE)|((HLP_LM_ROWS-page_rows)<<6));
        HLP_GPU_LightmapTag(0xdf800000u|0x1ffeu);
#endif
    }
    if(hlp_lm.warm<HLP_LM_ROWS){
        if(hlp_lm.warm_frame==hlp_texture_frame)return 0;
        hlp_lm.warm_frame=hlp_texture_frame;
        if(!hlp_lm_neutral[0])for(unsigned i=0;i<254u;i++)hlp_lm_neutral[i]=HLP_LM_NEUTRAL*0x10001u;
        uint32_t off=hlp_lm.base+(uint32_t)hlp_lm.warm*HLP_LM_PITCH*2u;
        unsigned rows=HLP_LM_ROWS-hlp_lm.warm;
        /* gl_pocket_lmwarm (experiment): rows a frame instead of HLP_LM_WARM_ROWS */
        const unsigned warm_rows=hlp_lmwarm_cv&&hlp_lmwarm_cv->value>0?(unsigned)hlp_lmwarm_cv->value:HLP_LM_WARM_ROWS;
        if(rows>warm_rows)rows=warm_rows;
        const int last=hlp_lm.warm+rows==HLP_LM_ROWS;
        for(uint32_t left=rows*HLP_LM_PITCH*2u;left;){
            uint32_t n=left>sizeof hlp_lm_neutral?(uint32_t)sizeof hlp_lm_neutral:left;
            HLP_GPU_FastUpload(off,hlp_lm_neutral,n,last&&n==left);
            off+=n;left-=n;
        }
        hlp_lm.warm=(uint16_t)(hlp_lm.warm+rows);hlp_gc_info[6]=hlp_lm.warm;ofgl_gpu_pending=1;
        if(!last)return 0;
    }
    return pages<=hlp_lm.pages;
}
/* The usual answer, without a call: the atlas of this level exists and is initialised. */
static inline int hlp_lm_reserve(unsigned pages)
{
    if(hlp_lm.warm==HLP_LM_ROWS&&hlp_lm.epoch==OFQ2_FastEpoch())return pages<=hlp_lm.pages;
    return hlp_lm_reserve_slow(pages);
}
/* Start the block rows again (they ran out): every block is forgotten and is
 * rebuilt when its face is next drawn. Only between batches: a pending batch
 * holds constants of the old blocks, and their fans must be in the stream
 * before the uploads that reuse the rows. Draws already in the stream are not
 * affected: the GPU executes in order. */
static __attribute__((noinline)) void hlp_lm_reset_blocks(void)
{
    hlp_lm.want_reset=0;
    if(hlp_texture_frame-hlp_lm.reset_frame<HLP_LM_RESET_FRAMES)return;
    memset(hlp_lm_block_table,0,sizeof hlp_lm_block_table);
    hlp_lm.shelf_x=hlp_lm.shelf_y=hlp_lm.shelf_h=0;hlp_lm.blocks=0;
    hlp_lm.serial=++hlp_lm_serial_next;hlp_lm.reset_frame=hlp_texture_frame;
    hlp_gc_info[4]=0;hlp_gc_info[7]++;
}
/* gl_overbright changed the premultiplication (hlp_lm_pass_colour): every
 * homed page is sent again and every block rebuilt. Only between batches, as
 * hlp_lm_reset_blocks; single pass waits for it (HLP_GL_WorldLit). */
static __attribute__((noinline)) void hlp_lm_rescale(void)
{
    hlp_lm.rescale=0;hlp_lm.x1=(uint8_t)hlp_lm_x1;
    for(unsigned page=0;page<hlp_lm.pages;page++)
        if(hlp_lm.tex[page])hlp_lm_touch(&ofgl_tex[hlp_lm.tex[page]],0,0,HLP_LM_PAGE,HLP_LM_PAGE);
    memset(hlp_lm_block_table,0,sizeof hlp_lm_block_table);
    hlp_lm.shelf_x=hlp_lm.shelf_y=hlp_lm.shelf_h=0;hlp_lm.blocks=0;hlp_lm.want_reset=0;
    hlp_lm.serial=++hlp_lm_serial_next;hlp_lm.reset_frame=hlp_texture_frame;
    hlp_gc_info[4]=0;hlp_gc_info[7]++;
}
/* Engine side, per entity and frame (pocket_world_chain.inc): can lit faces
 * of this gl_overbright setting be drawn in one pass? Overbright doubles the
 * luxel (the unit's legacy product); without it the material shader's
 * LIGHTMAP x1 is needed. */
int HLP_GL_LightmapScale(int overbright,const float *fog)
{
    hlp_fog_single=fog;
    int x1=!overbright;
    if(x1&&!(hlp_fragment_enabled()&&hlp_shader_on()))return 0;
    if(x1!=hlp_lm_x1){hlp_lm_x1=x1;if(hlp_lm.pages)hlp_lm.rescale=1;}
    return 1;
}
/* Send the changed rectangles of every dirty page, premultiplied, in stream
 * order; flush the texture cache with the last command (or alone, after new
 * blocks). */
static __attribute__((noinline)) void hlp_lm_sync(void)
{
    if(!hlp_lm.dirty_n&&!hlp_lm.flush)return;
    const uint16_t pass=hlp_lm_pass_colour();
    const unsigned mr=(pass>>11)+1u,mg=((pass>>5)&63u)+1u;
    unsigned left=0;
    int flushed=0;
#ifdef HLP_LM_CELLS
    if(hlp_lm.dirty_n)HLP_GPU_LightmapTag(0xdf800000u|0x1fffu);
#endif
    for(unsigned i=0;i<hlp_lm.dirty_n;i++){
        unsigned page=hlp_lm.dirty[i];
        ofgl_tex_t *t=&ofgl_tex[hlp_lm.tex[page]];
        if(!(t->lm_slot==page+1u&&t->texels&&t->w==HLP_LM_PAGE&&t->h==HLP_LM_PAGE)){hlp_lm.rects[page]=0;continue;}
        for(unsigned k=0;k<hlp_lm.rects[page];k++)left+=hlp_lm.rect[page][k].y1-hlp_lm.rect[page][k].y0+1u;
    }
    for(unsigned i=0;i<hlp_lm.dirty_n;i++){
        unsigned page=hlp_lm.dirty[i];
        ofgl_tex_t *t=&ofgl_tex[hlp_lm.tex[page]];
        uint32_t origin=hlp_lm.base+2u*(((page>>2)*HLP_LM_PAGE)*HLP_LM_PITCH+(page&3u)*HLP_LM_PAGE);
        for(unsigned k=0;k<hlp_lm.rects[page];k++){
            const unsigned x0=hlp_lm.rect[page][k].x0,w=hlp_lm.rect[page][k].x1-x0+1u;
            for(unsigned y=hlp_lm.rect[page][k].y0;y<=hlp_lm.rect[page][k].y1;y++){
                const uint16_t *src=t->texels+(size_t)y*HLP_LM_PAGE+x0;
                for(unsigned c=0;c<w;c++)hlp_lm_rows[c]=hlp_lm_premultiply(src[c],mr,mg);
                const int last=--left==0;
                HLP_GPU_FastUpload(origin+2u*(y*HLP_LM_PITCH+x0),hlp_lm_rows,w*2u,last);
                flushed|=last;
                hlp_gc_stat[18]+=w/2u;
            }
        }
        hlp_lm.rects[page]=0;
    }
    if(!flushed&&hlp_lm.flush){
        /* Only blocks were sent: a flush-only command (hlp_upload_finish). */
        if(!hlp_upload_finish()){OFQ2_TextureCacheFlush();hlp_gc_stat[2]++;}
    }
    hlp_lm.dirty_n=0;hlp_lm.flush=0;ofgl_gpu_pending=1;
}
/* The luxels [x0, x1) x [y0, y1) of a page changed for one of its faces. They
 * go into the stream now, in front of the pending batch: a face reads its own
 * rectangle only. Pages with rectangles still to be sent add this one. */
static void hlp_lm_luxels(ofgl_tex_t *t,unsigned x0,unsigned y0,unsigned x1,unsigned y1)
{
    const unsigned page=t->lm_slot-1u;
    if(page>=hlp_lm.pages||hlp_lm.epoch!=OFQ2_FastEpoch()||hlp_lm.tex[page]!=(uint16_t)(t-ofgl_tex)||
       hlp_lm.rects[page]||hlp_lm.rescale||t->w!=HLP_LM_PAGE||t->h!=HLP_LM_PAGE){hlp_lm_touch(t,x0,y0,x1,y1);return;}
    const uint16_t pass=hlp_lm_pass_colour();
    const unsigned m=(pass>>11)+1u,g=((pass>>5)&63u)+1u;
    x0&=~1u;x1=(x1+1u)&~1u; /* whole words */
    uint32_t to=hlp_lm.base+2u*(((page>>2)*HLP_LM_PAGE+y0)*HLP_LM_PITCH+(page&3u)*HLP_LM_PAGE+x0);
    for(;y0<y1;y0++,to+=2u*HLP_LM_PITCH){
        const uint16_t *src=t->texels+(size_t)y0*HLP_LM_PAGE+x0;
        for(unsigned c=0;c<x1-x0;c++)hlp_lm_rows[c]=hlp_lm_premultiply(src[c],m,g);
        HLP_GPU_FastUpload(to,hlp_lm_rows,(x1-x0)*2u,0);
        hlp_gc_stat[18]+=(x1-x0)/2u;
    }
    hlp_lm.flush=1;ofgl_gpu_pending=1;
}
/* The lightmap page texture of a face, or NULL. */
static ofgl_tex_t *hlp_lm_page_texture(int texnum)
{
    if(texnum<=0||texnum>=OFGL_MAX_TEX)return NULL;
    ofgl_tex_t *t=&ofgl_tex[texnum];
    return t->texels&&t->w==HLP_LM_PAGE&&t->h==HLP_LM_PAGE&&!t->degraded?t:NULL;
}
/* Home a lightmap page in the atlas (first page-path face that uses it). */
static __attribute__((noinline)) int hlp_lm_home(int texnum,unsigned page)
{
    ofgl_tex_t *t=hlp_lm_page_texture(texnum);
    if(!t||page>=hlp_lm.pages)return 0;
    if(hlp_lm.tex[page]==(uint16_t)texnum&&t->lm_slot==page+1u)return 1;
    if(t->lm_slot&&t->lm_slot!=page+1u)return 0; /* one page, one texture */
    if(hlp_lm.tex[page]&&hlp_lm.tex[page]!=(uint16_t)texnum){
        ofgl_tex_t *old=&ofgl_tex[hlp_lm.tex[page]];
        /* The page's previous texture was replaced: drop its claim. */
        if(old->lm_slot==page+1u){old->lm_slot=0;if(old->quick)hlp_quick_serial++;}
    }
    hlp_lm.tex[page]=(uint16_t)texnum;t->lm_slot=(uint8_t)(page+1u);
    hlp_lm_touch(t,0,0,HLP_LM_PAGE,HLP_LM_PAGE);
    return 1;
}
#ifdef HLP_LM_CELLS
static unsigned hlp_lm_grid_id(const hlp_lm_grid *g)
{
    unsigned slot=(unsigned)(((const char *)g-(const char *)hlp_lm_block_table)/sizeof(hlp_lm_block));
    return slot*2u+(unsigned)(g-hlp_lm_block_table[slot].grid);
}
/* The cell of a lit face, for the record that travels with it. */
static __attribute__((noinline)) void hlp_lm_cell(hlp_lm_rec *r,const hlp_lm_face *f,int own_size)
{
    r->kind=0;r->w=r->h=0;
    if(own_size){
        r->kind=1;r->id=0x1fffu;
        r->x0=(uint16_t)(((unsigned)f->page&3u)*HLP_LM_PAGE+(unsigned)f->light_s);
        r->y0=(uint16_t)(((unsigned)f->page>>2)*HLP_LM_PAGE+(unsigned)f->light_t);
        r->w=(uint16_t)(f->ext_s/16+1);r->h=(uint16_t)(f->ext_t/16+1);
        return;
    }
    unsigned slot=(unsigned)((((uintptr_t)f->key>>3)*2654435761u)>>20)&(HLP_LM_BLOCKS-1u);
    for(unsigned n=0;n<16;n++,slot=(slot+1u)&(HLP_LM_BLOCKS-1u)){
        const hlp_lm_block *b=&hlp_lm_block_table[slot];
        if(b->key!=f->key)continue;
        for(unsigned k=0;k<2;k++){
            const hlp_lm_grid *g=&b->grid[k];
            /* the grid the constants were worked out for, and only if it is the one that was filled */
            if(!g->placed||g->shift!=r->on||(int)((unsigned)g->ax<<g->shift)-g->u0!=r->cs||
               (int)((unsigned)g->ay<<g->shift)-g->v0!=r->ct||!(b->built&(1u<<k)))continue;
            r->kind=2;r->id=(uint16_t)(slot*2u+k);r->x0=g->ax;r->y0=g->ay;r->w=g->w;r->h=g->h;
            return;
        }
    }
}
/* Announce the cell of the lit face whose constants follow. */
static __attribute__((noinline)) void hlp_lm_cell_label(const hlp_lm_rec *r)
{
    HLP_GPU_LightmapTag(0xdd000000u|r->x0|((uint32_t)r->y0<<9)|((uint32_t)r->kind<<21));
    HLP_GPU_LightmapTag(0xdf000000u|r->id);
    HLP_GPU_LightmapTag(0xde000000u|(r->w&&r->h?0x800000u|(uint32_t)(r->w-1u)|((uint32_t)(r->h-1u)<<9):0u));
}
#endif
/* Smooth light: the luxels on both sides of a place (0.5: the middle of the first
 * of n), with the second one's part in eighths. */
static inline void hlp_lm_between(float at,int n,uint8_t *first,uint8_t *part)
{
    int e=(int)floorf((at-0.5f)*8.0f+0.5f);
    if(e<0)e=0;
    if(e>(n-1)*8)e=(n-1)*8;
    *first=(uint8_t)(e>>3);*part=(uint8_t)(e&7);
}
/* The light is smooth while the texture filter is on: every block is made anew
 * when that changes (hlp_lm_rescale). */
static void hlp_lm_smooth_look(int filter)
{
    const int on=filter&&!(hlp_lmsmooth_cv&&hlp_lmsmooth_cv->value==0.0f);
    if(on==hlp_lm_smooth)return;
    hlp_lm_smooth=on;
    if(hlp_lm.pages)hlp_lm.rescale=1;
}
/* Fill and send one grid of a face's block. Cell (i, j) covers the stored
 * texels [u0 + c i, u0 + c i + c) x [v0 + c j, v0 + c j + c), c = 1 << shift,
 * and holds the page luxel under its centre, clamped to the face's own luxels. */
static __attribute__((noinline)) void hlp_lm_block_fill(const hlp_lm_grid *b,const hlp_lm_face *f,
    const ofgl_tex_t *base,const ofgl_tex_t *page,int changes)
{
    const uint16_t pass=hlp_lm_pass_colour();
    const unsigned words=b->w/2u; /* a row holds whole words */
    uint32_t to=hlp_lm.base+2u*((unsigned)b->ay*HLP_LM_PITCH+b->ax);
#ifdef HLP_LM_CELLS
    HLP_GPU_LightmapTag(0xdf800000u|hlp_lm_grid_id(b));
#endif
    hlp_gc_stat[21]+=words*b->h;
    hlp_lm.flush=1;ofgl_gpu_pending=1;
    /* The cells follow from the face, the stored size its grid was laid out
     * for, the cell size and the light. A moving light never comes back, and a
     * light that stays the same needs no second filling. */
    int known=0;
    const uint32_t id[HLP_LEVEL_ID]={(uint32_t)(uintptr_t)f->key,page->lm_gen,f->light_sig,(uint32_t)b->bw<<16|b->bh,b->shift,pass,1u+(unsigned)hlp_lm_smooth};
    uint32_t *keep=f->moving||!changes||!hlp_short(4)?NULL:hlp_level_find(id,words*b->h,&known);
    if(known){
        for(unsigned j=0;j<b->h;j++,to+=2u*HLP_LM_PITCH,keep+=words)HLP_GPU_FastUpload(to,keep,b->w*2u,0);
        hlp_gc_stat[29]++;
#ifndef HLP_CHECK_WORK
        return;
#else
        keep-=words*b->h;to-=2u*HLP_LM_PITCH*b->h;
#endif
    }
    const unsigned m=(pass>>11)+1u,g=((pass>>5)&63u)+1u;
    const float sx=(float)f->tex_w/(float)base->w,sy=(float)f->tex_h/(float)base->h;
    const float half=(float)(1u<<b->shift)*0.5f;
    const int smax=f->ext_s/16+1,tmax=f->ext_t/16+1;
    uint8_t col[HLP_LM_PITCH],part[HLP_LM_PITCH]; /* smooth: the luxel in front of the cell, and how many eighths of the next one */
    uint32_t mix[HLP_LM_PAGE+1u][2];   /* smooth: a row between two rows of luxels; red and blue, green */
    uint16_t lux[HLP_LM_PAGE];         /* the luxels of one row, premultiplied */
    int row=-1;
    for(unsigned i=0;i<b->w;i++){
        const float at=(((float)(b->u0+(int)(i<<b->shift))+half)*sx-(float)f->mins_s+8.0f)*(1.0f/16.0f);
        if(hlp_lm_smooth){hlp_lm_between(at,smax,&col[i],&part[i]);continue;}
        int l=(int)floorf(at);
        if(l<0)l=0;
        if(l>=smax)l=smax-1;
        col[i]=(uint8_t)((unsigned)(f->light_s+l)&(HLP_LM_PAGE-1u));
    }
    const unsigned first=col[0],last=col[b->w-1u]; /* they only grow */
    uint16_t *cells=hlp_lm_rows;
    for(unsigned j=0;j<b->h;j++){
        const float at=(((float)(b->v0+(int)(j<<b->shift))+half)*sy-(float)f->mins_t+8.0f)*(1.0f/16.0f);
        if(hlp_lm_smooth){
            uint8_t y,ty;
            hlp_lm_between(at,tmax,&y,&ty);
            if(row!=(y<<3|ty)){
                row=y<<3|ty;
                const uint16_t *src=page->texels+(size_t)((unsigned)(f->light_t+y)&(HLP_LM_PAGE-1u))*HLP_LM_PAGE+f->light_s;
                const uint16_t *next=ty?src+HLP_LM_PAGE:src;
                for(int x=first;x<=(int)last+1&&x<smax;x++){
                    /* blended after the scaling, so that even light has the
                     * same value as in the plain cells; in eighths */
                    const uint32_t p=hlp_lm_premultiply(src[x],m,g),q=ty?hlp_lm_premultiply(next[x],m,g):p;
                    mix[x][0]=((p&0xf800u)<<5|(p&31u))*(8u-ty)+((q&0xf800u)<<5|(q&31u))*ty;
                    mix[x][1]=(p>>5&63u)*(8u-ty)+(q>>5&63u)*ty;
                }
                mix[smax][0]=mix[smax-1][0];mix[smax][1]=mix[smax-1][1]; /* read with part 0 */
                for(unsigned i=0;i<b->w;i++){
                    const uint32_t *p=mix[col[i]],u=part[i];
                    /* the borrows of the packed difference cancel in the sum */
                    const uint32_t rb=p[0]*8u+(p[2]-p[0])*u+0x00200020u,gg=p[1]*8u+(p[3]-p[1])*u+32u;
                    hlp_lm_rows[i]=(uint16_t)((rb>>11&0xf800u)|(gg>>1&0x07e0u)|(rb>>6&31u));
                }
            }
        }else{
            int l=(int)floorf(at);
            if(l<0)l=0;
            if(l>=tmax)l=tmax-1;
            if(l!=row){
                unsigned y=(unsigned)(f->light_t+l);
                if(y>=HLP_LM_PAGE)y=HLP_LM_PAGE-1u;
                const uint16_t *src=page->texels+(size_t)y*HLP_LM_PAGE;
                for(unsigned x=first;x<=last;x++)lux[x]=hlp_lm_premultiply(src[x],m,g);
                for(unsigned i=0;i<b->w;i++)hlp_lm_rows[i]=lux[col[i]];
                row=l;
            }
        }
#ifdef HLP_CHECK_WORK
        if(known){
            if(memcmp(keep+j*words,cells,b->w*2u))gEngfuncs.Con_Printf("HLP_WORK the cells of a block differ\n");
            continue;
        }
#endif
        if(keep)memcpy(keep+j*words,cells,b->w*2u);
        HLP_GPU_FastUpload(to+2u*j*HLP_LM_PITCH,cells,b->w*2u,0);
    }
}
/* Place a grid of the face in the block rows (once per face and grid). */
static int hlp_lm_grid_place(hlp_lm_grid *g,unsigned shift,const hlp_lm_face *f,const ofgl_tex_t *base)
{
    /* The grid covers what the face's luxels cover in the page: half a luxel
     * (8 texture units) around the face on every side, so a fragment whose
     * coordinate overshoots an edge (steep faces: several texels) still finds
     * the face's own luxel, as the lightmap pass does. It starts on the first
     * luxel boundary (texturemins - 8), which makes cells and luxels line up
     * wherever the scale allows it; one more cell of border on every side. */
    const float rx=(float)base->w/(float)f->tex_w,ry=(float)base->h/(float)f->tex_h;
    const int c=1<<shift;
    int u0=(int)floorf((float)(f->mins_s-8)*rx)-c,u1=(int)ceilf((float)(f->mins_s+f->ext_s+8)*rx);
    int v0=(int)floorf((float)(f->mins_t-8)*ry)-c,v1=(int)ceilf((float)(f->mins_t+f->ext_t+8)*ry);
    unsigned w=(unsigned)(u1-u0+2*c-1)>>shift,h=(unsigned)(v1-v0+2*c-1)>>shift;
    w=(w+1u)&~1u; /* whole words per row */
    if(w>HLP_LM_PITCH||h>hlp_lm.arena_rows)return 0;
    if(hlp_lm.shelf_x+w>HLP_LM_PITCH){hlp_lm.shelf_y=(uint16_t)(hlp_lm.shelf_y+hlp_lm.shelf_h);hlp_lm.shelf_x=hlp_lm.shelf_h=0;}
    if(hlp_lm.shelf_y+h>hlp_lm.arena_rows){hlp_lm.want_reset=1;return 0;} /* rows used up: two passes until the rows start again */
    g->ax=hlp_lm.shelf_x;g->ay=(uint16_t)(hlp_lm.page_rows+hlp_lm.shelf_y);
    g->w=(uint16_t)w;g->h=(uint16_t)h;g->u0=u0;g->v0=v0;g->shift=(uint8_t)shift;g->placed=1;
    g->bw=(uint16_t)base->w;g->bh=(uint16_t)base->h;
    hlp_lm.shelf_x=(uint16_t)(hlp_lm.shelf_x+w);if(h>hlp_lm.shelf_h)hlp_lm.shelf_h=(uint16_t)h;
    hlp_gc_info[4]=(uint32_t)hlp_lm.shelf_y+hlp_lm.shelf_h; /* block rows in use */
    return 1;
}
/* The grid that holds a resampled face's luxels, built or refreshed as needed.
 * NULL: the face stays two-pass this frame. */
/* *until: the frame at which the answer has to be asked for again even if the
 * face's luxels do not change (a flickering face returning to its fine grid). */
static __attribute__((noinline)) const hlp_lm_grid *hlp_lm_block_get(const hlp_lm_face *f,const ofgl_tex_t *base,const ofgl_tex_t *page,uint32_t *until)
{
    hlp_lm_refused=5;
    if(!hlp_lm.arena_rows||(hlp_light_cv&&hlp_light_cv->value==3.0f))return NULL;
    hlp_lm_refused=9;
    if(hlp_lm.frame!=hlp_texture_frame){hlp_lm.frame=hlp_texture_frame;hlp_lm.frame_cells=0;}
    unsigned slot=(unsigned)((((uintptr_t)f->key>>3)*2654435761u)>>20)&(HLP_LM_BLOCKS-1u);
    hlp_lm_block *b=NULL;
    for(unsigned n=0;n<16;n++,slot=(slot+1u)&(HLP_LM_BLOCKS-1u)){
        if(hlp_lm_block_table[slot].key==f->key||!hlp_lm_block_table[slot].key){b=&hlp_lm_block_table[slot];break;}
    }
    if(!b){hlp_lm.want_reset=1;return NULL;} /* table full around this slot: start again, as when the rows run out */
    const uint32_t now=hlp_texture_frame;
    if(!b->key){
        b->key=f->key;b->changed=now-HLP_LM_QUIET_FRAMES;b->volatile_until=(uint16_t)now;b->light_sig=f->light_sig;
        hlp_lm.blocks++;
    }
    /* The luxels were rebuilt since the block was filled, whichever path drew
     * the face meanwhile: the signature says so. */
    const int changed=b->light_sig!=f->light_sig;
    if(changed){
        /* A moving light says nothing about the face's own light: when it is
         * gone the fine grid, which it never touched, is good again. */
        if(!f->moving&&!b->moving){
            if(now-b->changed<HLP_LM_QUIET_FRAMES)b->volatile_until=(uint16_t)(now+HLP_LM_VOLATILE_FRAMES);
            b->changed=now;b->built|=HLP_LM_CHANGES;
        }
        b->light_sig=f->light_sig;b->built&=1u|HLP_LM_CHANGES;
    }
    b->moving=(uint8_t)f->moving;
    if(b->page_gen!=page->lm_gen){b->built&=HLP_LM_CHANGES;b->page_gen=page->lm_gen;}
    /* A style that changes every few frames costs a rebuild and an upload
     * each time: the coarse grid makes that cheaper than the second pass. */
    const unsigned flicker=(int16_t)((uint16_t)now-b->volatile_until)<0;
    const unsigned want=flicker||f->moving;
    if(f->moving)*until=now+1u;
    else if(flicker)*until=now+(uint16_t)(b->volatile_until-(uint16_t)now);
    if(want&&hlp_light_cv&&hlp_light_cv->value==4.0f)return NULL;
    hlp_lm_grid *g=&b->grid[want];
    /* An animation frame stored at another size would need another grid: the
     * one that exists maps the texels of the size it was laid out for. */
    if(g->placed&&(g->bw!=base->w||g->bh!=base->h)){
#ifdef HLP_LM_CELLS
        hlp_gc_stat[25]++; /* diagnostic builds: how often it happens */
#endif
        return NULL;
    }
    if((b->built&(1u<<want))&&(want||b->fine_sig==f->light_sig))return g;
    if(!g->placed){
        /* Coarse cells must stay narrower than a luxel: 16 stored texels of an
         * enlarged texture, 8 of a reduced one. Smooth light needs two to a
         * luxel, and takes no more than that when the rows are running out. */
        const int reduced=base->w<f->tex_w||base->h<f->tex_h;
        if(!hlp_lm_grid_place(g,want?(reduced||hlp_lm_smooth?3u:4u):hlp_lm_smooth&&hlp_lm.shelf_y>hlp_lm.arena_rows*5u/8u?3u:HLP_LM_BLOCK_SHIFT,f,base))return NULL;
    }
    if(hlp_lm.frame_cells&&hlp_lm.frame_cells+(unsigned)g->w*g->h>HLP_LM_FRAME_CELLS)return NULL;
    hlp_lm_block_fill(g,f,base,page,b->built&HLP_LM_CHANGES);
    hlp_lm.frame_cells+=(unsigned)g->w*g->h;
    b->built|=(uint8_t)(1u<<want);if(!want)b->fine_sig=f->light_sig;hlp_gc_stat[20]++;
    return g;
}
/* Arm the surface state and the unit for lit faces (on: the unit's shift) or
 * ordinary faces (0). `was` is the mode armed so far. */
static __attribute__((noinline)) void hlp_lm_mode(int on,int was,const ofq2_texture_t *tex)
{
    hlp_lm_draw=on!=0;
    HLP_GPU_LightmapIntent(hlp_lm.base,HLP_LM_PITCH_LOG2,(unsigned)on);
    /* The port-B flag of the surface state changes only between lit and
     * ordinary faces, and that state (OFQ2_SetTriState) switches the unit.
     * Between page and block faces only the unit's shift changes. */
    if(!on||!was){ofgl_setup_tri_state(tex,255);ofgl_batch_alpha=255;}
    else HLP_GPU_LightmapUnit(hlp_lm.base,HLP_LM_PITCH_LOG2,(unsigned)on,1);
    if(on)hlp_gc_stat[17]++;
}
