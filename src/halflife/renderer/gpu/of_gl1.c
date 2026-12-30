/*
 * Pocket mini-GL for Xash ref_gl, adapted from the Quake II Pocket port.
 * The framebuffer is RGB565: 320x240, 512x480 or 640x480 (HLP_GL_SetMode). of_emit_q2.c owns the SDK command ring.
 * Capability and rendered-pixel probes gate hardware paths: indexed batches
 * use the geometry worker for transform, projection and triangle setup;
 * clipped or otherwise ineligible geometry uses CPU projection plus native
 * RGB triangle rasterization. Supported HUD and menu draws use the GPU too.
 *
 * Texture uploads convert to RGB565 with a separate alpha plane when needed.
 * Cached static light products render in one pass. Other lightmaps use a GPU
 * scratch pass and CPU colour multiplication, since this GPU has no texture
 * multitexturing or destination-colour multiply. Unsupported raster states
 * have ordered CPU fallbacks sharing the hardware colour and depth buffers.
 *
 * Frame presentation is asynchronous. Texture replacement retains old
 * storage until its fence completes; CPU access to GPU-written surfaces
 * waits and transfers cache ownership explicitly.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>		/* sinf/cosf/sqrtf (routed to hw by of_mathf.h) */

#include "pocket_gl.h"		/* GL types/constants + gladLoadGLES1Loader */

/* Xash imports are supplied by pocket_gl.h. */		/* Com_Printf, qboolean, true/false */
#include "of_video.h"		/* of_video_flip, of_video_surface, palette */
#include "of_timer.h"		/* of_time_ms -- drives the auto-bisect phases */
#include "of_cache.h"		/* of_uncached -- display scans DRAM, not the D-cache */
#include "of_caps.h"
#include "of_emit_q2.h"	/* OFQ2 triangle GPU (3D world, Stage 4) */
#include "of_world.h"
#include "pocket_early_flip.h"
#include "of_fastram.h"	/* OF_FASTTEXT: hottest renderer kernels in app BRAM */

/* Share the engine's reusable page arena. Reserving a second independent
 * libc texture heap strands the free pages inside the 32 MiB zone region. */
extern void *hlp_zone_pool_malloc(size_t, const char *);
extern void hlp_zone_free(void *);
extern int hlp_zone_reserve_save(void);
/* Set by GL_LoadTexture while it uploads a picture that stays for the whole
 * session (decals, HUD, menu); see "Pocket GPU keep" in the zone allocator. */
int hlp_texture_persistent;
#define malloc(n) hlp_zone_pool_malloc((n), hlp_texture_persistent ? "Pocket GPU keep" : "Pocket GPU")
#define free(p) hlp_zone_free(p)

/* GL_ResampleTexture scratch: allocated per resample and released after the
 * upload, from the renderer pool (with its pressure reclaim and borrowing).
 * NULL, never Sys_Error: the caller then uploads at a lower resolution. */
void *HLP_ResampleScratch(size_t bytes) { return hlp_zone_pool_malloc(bytes, "Render Zone"); }
void HLP_ResampleRelease(void *memory) { hlp_zone_free(memory); }
unsigned hlp_textures_degraded;
void HLP_TextureDegraded(const char *name, int width, int height)
{
	if (hlp_textures_degraded++ < 16)
		gEngfuncs.Con_Printf("HLP_TEXTURE_DEGRADED %s -> %dx%d (no memory to resample)\n", name, width, height);
}
/* An optional renderer allocation failed and was skipped (logged a few times). */
unsigned hlp_renderer_memory_short;
void HLP_RendererMemoryShort(const char *what, unsigned amount)
{
	if (hlp_renderer_memory_short++ < 16)
		gEngfuncs.Con_Printf("HLP_RENDER_MEMORY_SHORT %s (%u)\n", what, amount);
}

/* gl1_image.c's master 256-color palette (RGBA, byte order R,G,B,A). */
extern unsigned d_8to24table[256];

/* gl1_main.c reads this (gl1_sdl.c normally owns it); no high-DPI on the
 * Pocket framebuffer, so it stays false. */
qboolean IsHighDPIaware = false;

/* Active framebuffer mode (set in RI_InitContext, reported by RI_GetDrawableSize). */
static int ofgl_fb_width = 320;
static int ofgl_fb_height = 240;
static int ofgl_fb_stride = 320;
/* 512x480 fills the same 4:3 screen as 640x480 with pixels 5/4 as wide. The game
 * sees 640x480, so the view, the menus and the text keep their proportions.
 * Places across the screen become framebuffer columns in ofgl_Viewport,
 * hlp_gl_Scissor, hlp_gl_ReadPixels and ofgl_blit_rect and nowhere else. */
static int ofgl_fb_wide;
int hlp_read_half;	/* glReadPixels takes every second pixel and row (pictures of saves) */
static int hlp_depth_cpu;	/* the CPU has used the depth buffer: it must really be cleared */
static inline int hlp_column(int x) { return ofgl_fb_wide ? (x * 4 + 2) / 5 : x; }
static int hlp_first_present;
/* World chains defer only until an ordered draw/state boundary. The small
 * inline guard costs nothing while immediate/model/UI draws are active. */
static unsigned hlp_world_count;
static void hlp_world_flush_pending(void);
/* Deferred 2D quads (pocket_gl_api.inc): console/menu/HUD characters drawn
 * as single glBegin(GL_QUADS) pics share one batch until any state or draw
 * boundary, which emits them first, in order, under the unchanged state. */
static unsigned hlp_quad_n;
static void hlp_quad_flush(void);
static inline void hlp_world_flush(void)
{
	if(hlp_world_count)hlp_world_flush_pending();
	if(hlp_quad_n)hlp_quad_flush();
}
/* For setters the character loop repeats with unchanged values (render mode,
 * colour): deferred quads are emitted only when the value really changes. */
static inline void hlp_state_flush(int changed)
{
	if(hlp_world_count)hlp_world_flush_pending();
	if(hlp_quad_n&&changed)hlp_quad_flush();
}
/* Whoever changes something of the GL state that a batch is set up from raises
 * the flag: pocket_gl_same_state.inc then looks at the state again. What seldom
 * changes (viewport, the core's capabilities, the depth buffer) also makes it
 * forget the states it has prepared. */
static int hlp_state_new=1;
static inline void hlp_state_changed(void){hlp_state_new=1;}
static void hlp_state_forget(void);
/* A check build can turn the short ways off one by one (gl_pocket_short), so the
 * words one program sends to the GPU can be compared with and without them.
 * 1: prepared states, 2: sprites, 4: light levels, 8: faces, 16: draw them, 32:
 * lines about the work, 64: keyed copies, 128: several textures in a batch,
 * 256: triangles close to the eye, 512: late decals. */
#ifdef HLP_CHECK_WORK
static cvar_t *hlp_short_cv;
static inline int hlp_short(int which){return !hlp_short_cv||((int)hlp_short_cv->value&which);}
#else
#define hlp_short(which) 1
#endif

/* ---- 3D (Stage 4) state: GL matrix stack + OFQ2 GPU. Declared up here so the
 * 2D blit can drain the GPU before compositing the HUD. ---- */
typedef float ofgl_mat4[16];		/* column-major (OpenGL order) */

/* BOTH matrix modes need a real stack. gl1 push/pops the PROJECTION around the
 * view model to give it its own r_gunfov, and if the pop is a no-op the world
 * projection is never restored -- everything drawn after the weapon (particles,
 * alpha surfaces) then projects through the gun's frustum. */
static ofgl_mat4 ofgl_proj_stack[4];
static int ofgl_proj_sp = 0;
static int ofgl_proj_over;		/* pushes past the stack, so pops stay paired */
static ofgl_mat4 ofgl_mv_stack[16];
static int ofgl_mv_sp = 0;
static int ofgl_mv_over;
static GLenum ofgl_mat_mode = GL_MODELVIEW;
#define OFGL_MV   (ofgl_mv_stack[ofgl_mv_sp])
#define ofgl_proj (ofgl_proj_stack[ofgl_proj_sp])

static int ofgl_vp_x = 0, ofgl_vp_y = 0, ofgl_vp_w = 320, ofgl_vp_h = 240;

static int ofgl_gpu_ok = 0;		/* OFQ2 up + a truecolor 3D path present */
/* Hardware capabilities are immutable between context initialization and
 * shutdown. Refresh after the rendered-pixel probe can disable a feature. */
static uint32_t ofgl_gpu_caps;
static inline int ofgl_supports(uint32_t mask)
{
	return (ofgl_gpu_caps & mask) == mask;
}
static int ofgl_obj_dirty = 1;		/* projection constants must be rebuilt */
static unsigned ofgl_world_epoch = 1;
static float ofgl_draw_center[3], ofgl_draw_extent[3];
static int ofgl_draw_bounds_valid, ofgl_batch_inside;
static int ofgl_world_draw_valid, ofgl_batch_world;
static int ofgl_world_projection_enabled(void);
static int ofgl_draw_bounds_inside(void);
static cvar_t *ofgl_world_cv, *ofgl_geometry_cv,*hlp_fetch_cv,*hlp_indexed_cv,*hlp_skin_cv;
static int ofgl_gpu_pending = 0;	/* GPU 3D queued; drain before any CPU 2D blit */
static int hlp_draw_index=-1,hlp_flip_index=-1,hlp_flip_outstanding;
static uint32_t hlp_flip_fence;
extern void (*hlp_poll_flip)(void);
static hlp_flip_cache hlp_early;
static int hlp_fixed_refresh;

static unsigned hlp_async_flips,hlp_texture_copies,hlp_retire_stalls;
#define HLP_MODEL_FRAME hlp_async_flips
static void hlp_gl_acquire(void);
static void hlp_retire_collect(void);
static uint8_t *ofgl_zbuf = NULL;	/* uncached z-buffer alias */
static uint8_t *ofgl_zraw;		/* allocation to release on vid_restart */
#define OFGL_Z_BYTES 2			/* GPU stores compressed 16-bit inverse depth */
static uint32_t ofgl_z_base = 0;
static int ofgl_z_major = 0;
/* CPU-projection constants (vert-tri path), recomputed on matrix change. */
static float ofgl_pc_xc, ofgl_pc_yc, ofgl_pc_xs, ofgl_pc_ys, ofgl_pc_near = 4.0f;

/* ---- GL raster state the 3D path actually consumes ---- */
static int ofgl_depth_test = 1;
static int hlp_paint;	/* far to near: depth is written without a test (HLP_GL_WorldPaint) */
static int ofgl_depth_mask = 1;		/* glDepthMask: 0 = test only, no z write */
static int ofgl_blend_on = 0;		/* glEnable(GL_BLEND) */
static int ofgl_cull_on = 0;		/* glEnable(GL_CULL_FACE) */
static GLenum ofgl_cull_face = GL_FRONT;	/* gl1's R_SetupGL default */
static GLenum ofgl_front_face = GL_CCW;		/* GL default; gl1 never changes it */
static float ofgl_depth_scale = 1.0f;		/* glDepthRange view-model hack */
static float ofgl_view_scale = 1.0f;		/* camera space enlarged by this (view model) */
#define OFGL_WEAPON_SCALE 32.0f
static cvar_t *hlp_weapon_cv;
static void ofgl_scale_view(float factor);
static void hlp_raw_flush(void);
static void hlp_model_flush(void);
static int hlp_fog_on;
/* The face whose luxels are uploaded next reads a block of its own, not the
 * atlas copy of its page (of_world.h). */
static int hlp_lm_unread,hlp_lm_aside;
void HLP_GL_LightmapUnread(int unread,int aside){hlp_lm_unread=unread;hlp_lm_aside=aside;}

/* Per-triangle perspective scale for the hardware plane derive (0x4B/0x4E).
 *
 * The GPU derives szi = (s*zi)>>16, tzi = (t*zi)>>16 and zi from the RAW
 * per-vertex values, and the derived gradient carries a FIXED 1/65536 ULP —
 * so the number of SIGNIFICANT gradient bits scales with the MAGNITUDE of the
 * derived attributes.  Handing it the natural zi = 1/z leaves 1/z at ~16..655
 * in Q16.16 over Quake2's 4..4096 unit depth range, i.e. ~7 significant bits,
 * and the interpolation error works out to (span_px/65536)*z texels: several
 * texels of swim on any surface past arm's reach.  That is the "textures are
 * wrong" artifact, and it gets worse with distance.
 *
 * The scale CANCELS in texel = interp(s*zi)/interp(zi), so it is free to vary
 * per triangle: pick K so the largest of |1/z|, |s/z|, |t/z| lands at
 * OFGL_ZI_TARGET.  8192 keeps the raw Q16.16 near 2^29 — inside the derive's
 * 33-bit difference saturation (which needs values under 16384) with a bit of
 * headroom.  Same construction SM64's gfx_gpu.c uses (ZI_DERIVE_TARGET). */
#define OFGL_ZI_TARGET   8192.0f
#define OFGL_ZI_FALLBACK 64.0f		/* degenerate (zero-magnitude) triangles */

static ofq2_texture_t ofgl_flat_tex;	/* tiny solid-gray tex for untextured (a) */
static int ofgl_flat_ready = 0;

/* ------------------------------------------------------------------------ *
 *  truecolor: RGB565 packing + blending (the 8-bit palette path is gone)
 * ------------------------------------------------------------------------ */

/* RGB components 0..255 -> RGB565. Quake/gl1 RGBA byte order is R,G,B,A. */
static inline uint16_t
ofgl_rgba_to_565(uint32_t rgba)
{
	uint32_t r = rgba & 0xff, g = (rgba >> 8) & 0xff, b = (rgba >> 16) & 0xff;
	return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* src over dst, a = 0..256 (256 = fully opaque). */
static inline uint16_t
ofgl_blend565(uint16_t s, uint16_t d, int a)
{
	int sr = (s >> 11) & 31, sg = (s >> 5) & 63, sb = s & 31;
	int dr = (d >> 11) & 31, dg = (d >> 5) & 63, db = d & 31;
	int r = (sr * a + dr * (256 - a)) >> 8;
	int g = (sg * a + dg * (256 - a)) >> 8;
	int b = (sb * a + db * (256 - a)) >> 8;
	return (uint16_t)((r << 11) | (g << 5) | b);
}

/* 0x0000 (black) is the transparent key (matches OF_GPU_SPAN_SKIP_ZERO); an
 * opaque black texel is nudged to this so it still draws. */
#define OFGL_TEX_TRANSPARENT 0x0000u
#define OFGL_TEX_BLACK       0x0008u

/* ------------------------------------------------------------------------ *
 *  2D renderer state
 * ------------------------------------------------------------------------ */

#define OFGL_MAX_TEX 8192

/* Lightmaps have a separate CPU-side store for per-vertex sampling; keep
 * their reserved texnum range out of the ordinary GPU texture allocator. */
#define OFGL_TEXNUM_LIGHTMAPS 1024
#define OFGL_TEXNUM_SCRAPS    1408

static inline int
ofgl_tex_skip(int texnum)
{
	(void)texnum; return 0; /* Xash allocates ordinary texture IDs for lightmaps. */
}

/* ---- lightmaps -----------------------------------------------------------
 *
 * gl1 lights the world by MULTITEXTURING: unit 0 samples the wall texture,
 * unit 1 samples a 128x128 RGBA lightmap page, and the two are multiplied.
 * The GPU samples one texture per triangle, so we can't do that per pixel --
 * but the lightmap is low-frequency, so sampling it once PER VERTEX on the CPU
 * and handing the result to the GPU as the per-vertex modulation colour gives
 * Gouraud-interpolated lighting for the cost of one lookup per vertex.
 *
 * Without this the world renders fullbright. That is not just "a bit flat":
 * world textures are pre-scaled UP by r_intensity at upload (gl1's
 * R_LightScaleTexture) precisely because the lightmap is expected to scale them
 * back down, so an unlit world comes out uniformly BLAZING -- and correctly-lit
 * alias models then look nearly black next to it.
 *
 * Pages are kept in RGB565 at full resolution: per-vertex sampling lands on the
 * texel centres that gl1's own texcoords aim at (its +8 half-texel inset), and
 * halving the resolution would blend neighbouring surfaces packed into the same
 * page and seam their edges. Only pages the map actually uses get allocated. */
#define OFGL_LM_BLOCKS  128		/* MAX_LIGHTMAPS */
#define OFGL_LM_DIM     128		/* BLOCK_WIDTH / BLOCK_HEIGHT */
#define OFGL_LM_BUDGET  (640u * 1024u)

static uint16_t *ofgl_lm[OFGL_LM_BLOCKS];
static uint32_t ofgl_lm_version[OFGL_LM_BLOCKS], ofgl_lm_serial;
static uint32_t ofgl_lm_bytes;
static int ofgl_lm_dropped;

/* Lightmap page index for a bound texnum, or -1. gl1_lightmapcopies keeps
 * MAX_LIGHTMAPS-sized copies of the whole set to avoid updating a page that is
 * still in flight; every copy holds the same data, so they fold onto one. */
static inline int
ofgl_lm_index(int texnum)
{
	(void)texnum; return -1;
}

static uint16_t *
ofgl_lm_page(int block)
{
	if (block < 0 || block >= OFGL_LM_BLOCKS)
	{
		return NULL;
	}
	if (!ofgl_lm[block])
	{
		uint32_t bytes = OFGL_LM_DIM * OFGL_LM_DIM * 2;

		if (ofgl_lm_bytes + bytes > OFGL_LM_BUDGET)
		{
			if (!ofgl_lm_dropped)
			{
				Com_Printf("of_gl1: lightmap budget %u KB exhausted at page "
					"%d; remaining pages render fullbright\n",
					(unsigned)(OFGL_LM_BUDGET >> 10), block);
			}
			ofgl_lm_dropped++;
			return NULL;	/* over budget: that page stays fullbright */
		}
		ofgl_lm[block] = (uint16_t *)malloc(bytes);
		if (!ofgl_lm[block])
		{
			ofgl_lm_dropped++;
			return NULL;
		}
		memset(ofgl_lm[block], 0xFF, bytes);
		ofgl_lm_bytes += bytes;
		Com_Printf("of_gl1: lightmap page %d (%u KB resident)\n",
			block, (unsigned)(ofgl_lm_bytes >> 10));
	}
	return ofgl_lm[block];
}

/* Copy an RGBA8888 sub-rect of a lightmap page in as RGB565. Used for both the
 * full upload and gl1's per-frame dynamic-light sub-updates. */
static void
ofgl_lm_store_stride(int block, int x0, int y0, int w, int h,
	const uint32_t *src, int source_stride)
{
	uint16_t *page = ofgl_lm_page(block);

	if (!page || !src)
	{
		return;
	}

	ofgl_lm_version[block] = ++ofgl_lm_serial;
	/* Clip once, retaining the original source row stride. Test disjoint
	 * rectangles before negating an origin, including INT_MIN origins. */
	if (w <= 0 || h <= 0 || source_stride < w ||
		x0 >= OFGL_LM_DIM || y0 >= OFGL_LM_DIM ||
		x0 <= -w || y0 <= -h)
	{
		return;
	}
	int first_col = x0 < 0 ? -x0 : 0;
	int first_row = y0 < 0 ? -y0 : 0;
	int dx = x0 + first_col, dy = y0 + first_row;
	int columns = w - first_col, rows = h - first_row;
	if (columns > OFGL_LM_DIM - dx) columns = OFGL_LM_DIM - dx;
	if (rows > OFGL_LM_DIM - dy) rows = OFGL_LM_DIM - dy;
	for (int row = 0; row < rows; row++)
	{
		const uint32_t *in = src + (size_t)(first_row + row) * source_stride + first_col;
		uint16_t *out = page + (dy + row) * OFGL_LM_DIM + dx;
		for (int col = 0; col < columns; col++)
		{
			/* Black is a valid modulation colour, not a transparent key. */
			out[col] = ofgl_rgba_to_565(in[col]);
		}
	}
}

static void
ofgl_lm_store(int block, int x0, int y0, int w, int h, const uint32_t *src)
{
	ofgl_lm_store_stride(block, x0, y0, w, h, src, w);
}

void
OFGL_UpdateLightmapRect(int texnum, int x, int y, int w, int h,
	const uint32_t *src, int source_stride)
{
	int block = ofgl_lm_index(texnum);
	if (block >= 0)
		ofgl_lm_store_stride(block, x, y, w, h, src, source_stride);
}

void
OFGL_UpdateLightmapSamples(int texnum, const uint32_t *rgba_page,
	const uint16_t *indices, int count)
{
	int block = ofgl_lm_index(texnum);
	if (block < 0 || !rgba_page || !indices || count <= 0) return;
	uint16_t *page = ofgl_lm_page(block);
	if (!page) return;
	ofgl_lm_version[block] = ++ofgl_lm_serial;
	for (int k = 0; k < count; k++)
	{
		unsigned index = indices[k];
		if (index < OFGL_LM_DIM * OFGL_LM_DIM)
			page[index] = ofgl_rgba_to_565(rgba_page[index]);
	}
}

static inline uint16_t
ofgl_lm_sample(const uint16_t *page, float ls, float lt)
{
	int x = (int)(ls * (float)OFGL_LM_DIM);
	int y = (int)(lt * (float)OFGL_LM_DIM);

	if (x < 0) x = 0; else if (x >= OFGL_LM_DIM) x = OFGL_LM_DIM - 1;
	if (y < 0) y = 0; else if (y >= OFGL_LM_DIM) y = OFGL_LM_DIM - 1;
	return page[y * OFGL_LM_DIM + x];
}

typedef struct
{
	uint16_t *texels;	/* Native RGB565; optional separate alpha for fallbacks. */
	void *allocation; /* keep GPU-read cache lines separate from heap metadata */
	uint8_t *alpha;
	uint8_t partial_alpha, has_alpha;
	uint8_t allocated, dynamic;
	GLenum wrap_s, wrap_t;
	uint16_t w, h;
	ofq2_texture_t gtex;	/* GPU handle (truecolor 3D sampler); lazy-built */
	int gtex_valid;
	uint32_t heap_bytes;	/* SDRAM heap bytes charged to the 3D-texture budget */
	uint32_t version;
	/* Exact alpha bookkeeping for sub-image updates: number of texels whose
	 * alpha is not 255 / is neither 0 nor 255 (has_alpha/partial_alpha). */
	uint32_t alpha_not_opaque, alpha_partial;
	uint32_t flush_epoch;	/* == hlp_texture_flush_epoch: uploaded since the last texture-cache flush */
	uint32_t used_frame;	/* hlp_texture_frame of the last GPU draw that sampled it */
	/* Fast-tier copy of a dynamic texture (valid while fast_epoch matches). */
	uint32_t fast_off, fast_alpha_off, fast_epoch;
	uint16_t dirty_y0, dirty_y1;	/* rows changed since the copy was written */
	uint8_t fast_valid, fast_has_alpha, fast_dirty;
	uint8_t degraded;	/* stored at a reduced size for lack of memory */
	/* Lightmap page homed in the lightmap unit's atlas (pocket_gl_lmunit.inc):
	 * page number + 1; the changed rectangles are kept there. */
	uint8_t lm_slot;
	uint8_t alpha_dirty;	/* the copy's alpha plane is out of date (opaque pages never are) */
	uint8_t quick;	/* a record of pocket_gl_quick.inc names it */
	uint8_t keyed;	/* place of its keyed copy (pocket_gl_keyed.inc), 0: none */
	uint32_t lm_gen;	/* version at the last whole upload: per-face blocks built before it are stale */
} ofgl_tex_t;
static uint32_t hlp_texture_version;
/* Texture-cache coherency without a GPU drain per upload. An upload marks the
 * texture with the current epoch; the first GPU draw that samples a marked
 * texture drains the GPU and flushes the texture cache once (GPU_TEX_FLUSH is
 * immediate MMIO and must not run under a draw), which also covers every other
 * texture uploaded since. Draws that sample only unmarked textures cannot see
 * stale lines of an updated texture. */
static uint32_t hlp_texture_flush_epoch=1,hlp_texture_frame=1,hlp_texture_barriers;
static inline void hlp_texture_sample(ofgl_tex_t *t);
/* Dynamic textures (lightmap pages and other glTexSubImage2D targets) keep a
 * fast-tier copy when there is room, so drawing them never switches the GPU's
 * texture fetch domain (each switch is a GPU drain). Changed rows reach the copy
 * at the texture barrier that already runs before the next draw sampling the
 * texture: after the drain, before the texture-cache flush. */
#define HLP_FAST_DIRTY_MAX 256
static unsigned short hlp_fast_dirty_list[HLP_FAST_DIRTY_MAX];
static unsigned hlp_fast_dirty_count;
static cvar_t *hlp_dynfast_cv;
static int hlp_dynamic_fast_bind(ofgl_tex_t *t);
/* With command 0x67 (HLP_GPU_CAP_UPLOAD_CMD) those rows and the cache flush
 * travel in the command stream instead: no drain, no MMIO upload, no MMIO
 * flush. gl_pocket_dynfast 2 keeps the drain path on a core that has the
 * command. (An existing variable on purpose: registering a new one moves
 * every later zone allocation, and the occlusion slots of pocket_detail.c
 * are hashed by entity address, so the set of tiny models drawn would
 * differ from the previous build's.) */
static int hlp_upload_cmd_on;
static inline int hlp_upload_cmd(void){return hlp_upload_cmd_on;}
/* Lightmap unit (pocket_gl_lmunit.inc): the surface state being armed is for
 * single-pass lit faces; CPU-clipped triangles of a lit face follow, with the
 * face's constants. {t_add,s_add} = constants + the rebase of the sent s/t. */
static int hlp_lm_draw,hlp_lm_tri,hlp_lm_cs,hlp_lm_ct;
/* The records of pocket_gl_quick.inc made under another number do not hold. */
static uint32_t hlp_quick_serial=1;
/* A world batch that starts with a lit face asks ofgl_begin3d to arm the lit
 * state (unit shift, atlas base). begin3d applies it only after the draws it
 * may issue itself (deferred 2D quads, the deferred colour clear), which must
 * stay ordinary draws. */
static unsigned hlp_lm_begin_shift;
static uint32_t hlp_lm_begin_base;
/* Why the last HLP_GL_WorldLit returned 0 (diagnostic builds label the second
 * pass with it): 1 no unit, 3 seen edge-on, 4 GL state, 5 resampled base
 * texture with blocks off, or a clamped one, 6 atlas or page (or the atlas is
 * still being initialised), 9 block refused this frame, 11 a face that
 * recedes too steeply. */
int hlp_lm_refused;
static int hlp_upload_finish(void);
static inline uint32_t hlp_lm_adds(int cs,int ct,int base_s,int base_t)
{
    return ((uint32_t)(uint16_t)(ct+base_t)<<16)|(uint16_t)(cs+base_s);
}
static void hlp_upload_cmd_refresh(void)
{
    int on=hlp_dynfast_cv&&hlp_dynfast_cv->value!=2.0f&&ofgl_supports(HLP_GPU_CAP_UPLOAD_CMD);
    if(on!=hlp_upload_cmd_on){hlp_upload_cmd_on=on;HLP_GPU_UploadStream(on);}
}
/* Alpha planes own complete cache lines, just like RGB565 uploads. Keep the
 * allocation owner and paired GPU address in a CPU-only prefix. */
static uint8_t *hlp_alpha_alloc(size_t bytes)
{
    void *owner=malloc(bytes+2*sizeof(uintptr_t)+126);
    if(!owner)return NULL;
    uint8_t *p=(uint8_t *)(((uintptr_t)owner+2*sizeof(uintptr_t)+63)&~(uintptr_t)63);
    ((uintptr_t *)p)[-2]=(uintptr_t)owner;((uintptr_t *)p)[-1]=0;
    return p;
}
static void *hlp_alpha_owner(void *p){return p?(void *)((uintptr_t *)p)[-2]:NULL;}
static uint32_t hlp_alpha_address(const uint8_t *p){return p?(uint32_t)((const uintptr_t *)p)[-1]:0;}
static void hlp_lit_reset(void);
static void hlp_decal_drop(unsigned texnum); /* pocket_gl_decal.inc */
static uint16_t *hlp_texture_pixels(size_t bytes,void **allocation)
{
    *allocation=malloc(bytes+127);
    return *allocation?(uint16_t *)(((uintptr_t)*allocation+63)&~(uintptr_t)63):NULL;
}

/* 3D textures (world+skins) live in the app heap when CRAM is off. Cap their
 * total so map load can't OOM; over-budget textures render flat white. */
static uint32_t ofgl_3d_tex_bytes = 0;
#define OFGL_3D_TEX_BUDGET (768u * 1024u)	/* bounded SDRAM texture pool */

static ofgl_tex_t ofgl_tex[OFGL_MAX_TEX];
static GLuint ofgl_gen_next = 1;

/* Per-texture-unit state. gl1 runs with multitexturing ENABLED on this build
 * (rf_opengles10 makes R_GetProcAddress hand back non-NULL glActiveTexture
 * stubs, so gl_config.multitexture ends up true), and it drives TMU1 with the
 * lightmap and TMU0 with the diffuse texture.
 *
 * Collapsing both units onto one binding was silently wrong: R_MBind returns
 * EARLY when the unit already holds the requested texnum, so a batch whose
 * diffuse texture matched the previous batch's never re-issued glBindTexture --
 * leaving the shared binding pointing at the LIGHTMAP that TMU1 had just bound.
 * Lightmap texnums are in the skipped range, so those surfaces fell back to the
 * flat white texture. Same story for glEnable/glDisable(GL_TEXTURE_2D), which
 * R_EnableMultitexture toggles while TMU1 is selected.
 *
 * Everything the renderer draws comes from unit 0; unit 1 is tracked so it
 * cannot corrupt unit 0 (and so lightmap coords are there when we want them). */
#define OFGL_NTMU 2
static int ofgl_tex_bound[OFGL_NTMU];
static int ofgl_active_tmu = 0;		/* glActiveTexture */
static int ofgl_client_tmu = 0;		/* glClientActiveTexture */
#define ofgl_cur_tex (ofgl_tex_bound[0])

/* Set by gl1's R_LoadPic to the imagetype being uploaded:
 *   0 = don't store, 1 = it_pic (2D HUD/menu, CPU-blitted, exact dims),
 *   2 = it_wall, 3 = it_skin, 4 = it_sky, 5 = it_sprite.
 * Everything >= 2 is sampled by the GPU, so it gets a power-of-two resample
 * and an of_texture handle. The scrap atlas (2D pics) is always kept
 * regardless, since it isn't uploaded through a typed R_LoadPic. */
int ofgl_store_texture = 1;

static inline int
ofgl_tex_is3d(int store)
{
	return store >= 2;
}

typedef struct
{
	const uint8_t *ptr;
	int size;
	int stride;		/* bytes; 0 = tightly packed */
	int enabled;
} ofgl_array_t;

static ofgl_array_t ofgl_va_vertex;
static ofgl_array_t ofgl_va_texcoord_tmu[OFGL_NTMU];
static ofgl_array_t ofgl_va_color;

/* Unit 0 is the one that gets rasterised (see the per-TMU note above). */
#define ofgl_va_texcoord (ofgl_va_texcoord_tmu[0])

/* Unit 1 starts DISABLED: gl1's R_SetDefaultState enables GL_TEXTURE_2D with
 * unit 0 selected, and only R_EnableMultitexture turns unit 1 on. */
static int ofgl_tex2d_on[OFGL_NTMU] = {1, 0};
#define ofgl_tex2d_enabled (ofgl_tex2d_on[0])

/* glTexEnvi(GL_TEXTURE_ENV_MODE): GL_REPLACE = texel only, GL_MODULATE /
 * GL_COMBINE = texel * vertex colour. gl1 leaves unit 0 on GL_REPLACE for the
 * world and switches to GL_MODULATE for alias models, particles and the
 * translucent/turb passes -- so this is what decides whether a surface is
 * tinted by the colour array at all. */
static GLint ofgl_texenv[OFGL_NTMU] = {GL_REPLACE, GL_REPLACE};

static inline GLint
ofgl_texenv_mode(int tmu)
{
	return ofgl_texenv[tmu];
}
static float ofgl_cur_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
static uint8_t hlp_cur_color_bytes[4] __attribute__((aligned(4))) = {255,255,255,255};
static uint16_t ofgl_clear565 = 0;
static uint8_t *ofgl_framebuffer;
static GLbitfield hlp_deferred_clear;
/* The next scene draws the world over the whole picture from an eye in open
 * space; gl_pocket_clear 1 fills the colour buffer regardless. */
static int hlp_world_covers;
static cvar_t *hlp_clear_cv;
void HLP_GL_WorldFrame(int covers){hlp_world_covers=covers&&!(hlp_clear_cv&&hlp_clear_cv->value);}
static uint16_t hlp_deferred_color;

/* Only a byte-uniform GPU clear can establish this state. The pointer is
 * invalidated by every framebuffer rebind and CPU/GPU colour drawing path.
 * Keep the eager post-flip clear: it overlaps client work and serves 2D-only
 * frames. This merely avoids clearing its untouched result again in R_Clear. */
static struct
{
	uint16_t *fb;
	int width, height, stride;
	uint16_t color;
} ofgl_fb_clear;

static void
ofgl_refresh_fb(void)
{
	/* The draw buffer changes only at our flips. Resolve it once per frame,
	 * avoiding a kernel service call for every surface and HUD glyph. */
	uint8_t *fb = of_video_surface();
	ofgl_fb_clear.fb = NULL;
	ofgl_framebuffer = fb ? (uint8_t *)of_uncached(fb) : NULL;
}

static inline uint8_t *
ofgl_fb(void)
{
	if(!ofgl_framebuffer && hlp_flip_fence) hlp_gl_acquire();
	return ofgl_framebuffer;
}

/* 16-bit (RGB565) view of the current draw buffer. */
static inline uint16_t *
ofgl_fb16(void)
{
	return (uint16_t *)ofgl_fb();
}

/* framebuffer stride in pixels (ofgl_fb_stride is bytes; RGB565 = 2 B/px). */
static inline int
ofgl_fb_stride_px(void)
{
	return ofgl_fb_stride >> 1;
}

/* DIAGNOSTIC test gradient: drives RGB565 directly so we can see whether the
 * panel displays 16-bit output at all + the stride is right. Set to 1 to fill
 * a red(x)/green(y) ramp instead of the real clear color. Remove once 2D is
 * confirmed on the truecolor scanout. */
#define OFGL_DBG_GRADIENT 0

/* Clear the current draw buffer to ofgl_clear565.
 *
 * The GPU's CLEAR_RECT is a DMA fill, so this costs the CPU a 4-word ring
 * command instead of 150 KB of UNCACHED stores -- and the equivalent z-buffer
 * clear costs another 150 KB. Those two memsets were the largest fixed cost in
 * the frame. CLEAR_RECT replicates one BYTE across the fill word, so it can
 * only express byte-uniform RGB565; black (and white) qualify, and gl1 only
 * ever asks for a coloured clear under r_clear, which is off by default. */
static void
ofgl_clear_fb565(void)
{
	uint16_t *fb16 = ofgl_fb16();
	int spx = ofgl_fb_stride_px();
	size_t n, k;

	if (!fb16)
	{
		return;
	}

	if (ofgl_gpu_ok && (ofgl_clear565 & 0xFF) == (ofgl_clear565 >> 8))
	{
		if (ofgl_fb_clear.fb == fb16 &&
			ofgl_fb_clear.color == ofgl_clear565 &&
			ofgl_fb_clear.width == ofgl_fb_width &&
			ofgl_fb_clear.height == ofgl_fb_height &&
			ofgl_fb_clear.stride == ofgl_fb_stride)
		{
			/* The earlier clear may still be queued: preserve pending state. */
			return;
		}
		OFQ2_ClearRect((uint8_t *)fb16, ofgl_fb_stride, ofgl_fb_width * 2,
			ofgl_fb_height, (uint8_t)(ofgl_clear565 & 0xFF));
		ofgl_gpu_pending = 1;
		ofgl_fb_clear.fb = fb16;
		ofgl_fb_clear.color = ofgl_clear565;
		ofgl_fb_clear.width = ofgl_fb_width;
		ofgl_fb_clear.height = ofgl_fb_height;
		ofgl_fb_clear.stride = ofgl_fb_stride;
		return;
	}

	/* CPU fallback/diagnostic fills do not establish reusable GPU state. */
	ofgl_fb_clear.fb = NULL;
	if(ofgl_gpu_ok&&HLP_GPU_Clear565((uint8_t *)fb16,ofgl_fb_stride,ofgl_fb_width,ofgl_fb_height,ofgl_clear565)){
		ofgl_gpu_pending=1;return;
	}
	if(ofgl_gpu_pending){OFQ2_Finish();ofgl_gpu_pending=0;}
#if OFGL_DBG_GRADIENT
	{
		int x, y;

		for (y = 0; y < ofgl_fb_height; y++)
		{
			uint16_t *row = fb16 + (size_t)y * spx;
			int g = (y * 63 / ofgl_fb_height) & 63;

			for (x = 0; x < ofgl_fb_width; x++)
			{
				int r = (x * 31 / ofgl_fb_width) & 31;
				row[x] = (uint16_t)((r << 11) | (g << 5));
			}
		}
		return;
	}
#endif

	if (ofgl_clear565 == 0)
	{
		memset(fb16, 0, (size_t)ofgl_fb_stride * (size_t)ofgl_fb_height);
		return;
	}
	n = (size_t)spx * (size_t)ofgl_fb_height;
	for (k = 0; k < n; k++)
	{
		fb16[k] = ofgl_clear565;
	}
}

static inline int
ofgl_iround(float v)
{
	return (int)(v + (v >= 0.0f ? 0.5f : -0.5f));
}

/* Read screen pos + texcoord of array element `i`. */
static void
ofgl_vertex(int i, float *x, float *y, float *s, float *t)
{
	int vstride = ofgl_va_vertex.stride ? ofgl_va_vertex.stride
		: ofgl_va_vertex.size * (int)sizeof(float);
	const float *v = (const float *)(ofgl_va_vertex.ptr + (size_t)i * vstride);

	*x = v[0];
	*y = v[1];

	if (ofgl_va_texcoord.enabled && ofgl_va_texcoord.ptr)
	{
		int tstride = ofgl_va_texcoord.stride ? ofgl_va_texcoord.stride
			: ofgl_va_texcoord.size * (int)sizeof(float);
		const float *tc = (const float *)(ofgl_va_texcoord.ptr + (size_t)i * tstride);
		*s = tc[0];
		*t = tc[1];
	}
	else
	{
		*s = 0.0f;
		*t = 0.0f;
	}
}

/* Blit one axis-aligned quad. ul = corner v0 (min x,y), dr = corner v2. */
static void
ofgl_blit_rect(float ulx, float uly, float drx, float dry,
	float uls, float ult, float drs, float drt)
{
	uint8_t *fb;
	int x0, y0;

	/* The 2D HUD writes the framebuffer with the CPU; drain any GPU 3D first
	 * (once per frame) so it can't race or get half-overwritten. */
	(void)ofgl_fb();
	if (ofgl_gpu_pending)
	{
		OFQ2_Finish();
		ofgl_gpu_pending = 0;
	}

	uint16_t *fb16;
	int spx;

	fb16 = ofgl_fb16();
	spx = ofgl_fb_stride_px();
	if (ofgl_fb_wide)
	{
		ulx *= 0.8f;
		drx *= 0.8f;
	}
	x0 = ofgl_iround(ulx); y0 = ofgl_iround(uly);
	int x1 = ofgl_iround(drx), y1 = ofgl_iround(dry);
	int textured;
	int alpha = (int)(ofgl_cur_color[3] * 256.0f);	/* 0..256 */
	const ofgl_tex_t *tex = (ofgl_cur_tex > 0 && ofgl_cur_tex < OFGL_MAX_TEX)
		? &ofgl_tex[ofgl_cur_tex] : NULL;
	int cx0, cy0, cx1, cy1, py;
	float sstep, tstep, s_at_cx0, t_at_cy0;

	(void)fb;
	if (!fb16 || x1 <= x0 || y1 <= y0)
	{
		return;
	}
	if (alpha > 256) alpha = 256; else if (alpha < 0) alpha = 0;

	textured = ofgl_tex2d_enabled && ofgl_va_texcoord.enabled &&
		tex && tex->texels && tex->w && tex->h;

	/* per-pixel texcoord deltas computed on the UNCLIPPED rect */
	sstep = (drs - uls) / (float)(x1 - x0);
	tstep = (drt - ult) / (float)(y1 - y0);

	/* clip to the framebuffer */
	cx0 = x0 < 0 ? 0 : x0;
	cy0 = y0 < 0 ? 0 : y0;
	cx1 = x1 > ofgl_fb_width ? ofgl_fb_width : x1;
	cy1 = y1 > ofgl_fb_height ? ofgl_fb_height : y1;
	if (cx1 <= cx0 || cy1 <= cy0)
	{
		return;
	}

	/* Both solid/alpha fills and textured HUD blits write colour here. */
	ofgl_fb_clear.fb = NULL;
	if (!textured)
	{
		/* solid fill. Real alpha blend now (truecolor) -- this restores the
		 * RDraw_FadeScreen menu dim that the 8-bit path used to drop. */
		uint16_t color = ofgl_rgba_to_565(
			((uint32_t)(ofgl_cur_color[0] * 255.0f) & 0xff) |
			(((uint32_t)(ofgl_cur_color[1] * 255.0f) & 0xff) << 8) |
			(((uint32_t)(ofgl_cur_color[2] * 255.0f) & 0xff) << 16));
		int px;

		for (py = cy0; py < cy1; py++)
		{
			uint16_t *dstrow = fb16 + (size_t)py * spx;

			if (alpha >= 256)
			{
				for (px = cx0; px < cx1; px++) dstrow[px] = color;
			}
			else
			{
				for (px = cx0; px < cx1; px++)
					dstrow[px] = ofgl_blend565(color, dstrow[px], alpha);
			}
		}
		return;
	}

	s_at_cx0 = uls + (cx0 - x0 + 0.5f) * sstep;
	t_at_cy0 = ult + (cy0 - y0 + 0.5f) * tstep;

	/* For an opaque unit-texel walk, every horizontal sample is exact.
	 * A power-of-two width makes the normalized step a binary power;
	 * half-texel start plus in-range indices below 32768 needs at most
	 * 17 significant bits, so every original float add/multiply is exact.
	 * Vertical sampling is unchanged and may still be scaled or clipped. */
	float first_texel = s_at_cx0 * tex->w;
	if (alpha >= 256 && tex->w <= 32768 && !(tex->w & (tex->w - 1)) &&
		sstep * tex->w == 1.0f && first_texel >= 0.5f &&
		first_texel <= (float)tex->w - 0.5f)
	{
		int first = (int)first_texel;
		if (first_texel == (float)first + 0.5f && cx1 - cx0 <= tex->w - first)
		{
			for (py = cy0; py < cy1; py++)
			{
				float tcur = t_at_cy0 + (py - cy0) * tstep;
				int ty = (int)(tcur * tex->h);
				if (ty < 0) ty = 0; else if (ty >= tex->h) ty = tex->h - 1;
				const uint16_t *src = tex->texels + (size_t)ty * tex->w + first;
				uint16_t *dst = fb16 + (size_t)py * spx + cx0;
				for (int px = 0; px < cx1 - cx0; px++)
				{
					uint16_t texel = src[px];
					if (texel != OFGL_TEX_TRANSPARENT) dst[px] = texel;
				}
			}
			return;
		}
	}

	for (py = cy0; py < cy1; py++)
	{
		float tcur = t_at_cy0 + (py - cy0) * tstep;
		int ty = (int)(tcur * tex->h);
		const uint16_t *texrow;
		uint16_t *dstrow = fb16 + (size_t)py * spx;
		float scur = s_at_cx0;
		int px;

		if (ty < 0) ty = 0; else if (ty >= tex->h) ty = tex->h - 1;
		texrow = tex->texels + (size_t)ty * tex->w;

		for (px = cx0; px < cx1; px++)
		{
			int tx = (int)(scur * tex->w);
			uint16_t texel;

			if (tx < 0) tx = 0; else if (tx >= tex->w) tx = tex->w - 1;
			texel = texrow[tx];
			if (texel != OFGL_TEX_TRANSPARENT)
			{
				dstrow[px] = (alpha >= 256) ? texel
					: ofgl_blend565(texel, dstrow[px], alpha);
			}
			scur += sstep;
		}
	}
}

/* ======================================================================== *
 *  3D world on the OFQ2 triangle GPU (Stage 4, milestone (a): flat geometry)
 *
 *  gl1 hands us world-space vertices (glVertexPointer size 3) plus a GL matrix
 *  stack. OFQ2_DrawXformTri takes RAW world verts + a sticky object-state
 *  (camera matrix + projection consts) and does transform + perspective +
 *  z-raster on the GPU. We track the GL matrices, convert modelview+projection
 *  into ofq2_object_state_t, and stream triangles. Everything gates on
 *  OFQ2_CAP_XFORM_TRI: absent -> 3D stays skipped, the 2D HUD is unaffected.
 *  (State globals are declared near the top of this file.)
 * ======================================================================== */

/* Finite test by IEEE-754 bit pattern.
 *
 * The build is -ffast-math, so isfinite()/isnan() fold to constants and plain
 * `<`/`>` clamps let a NaN pass straight through (both comparisons are false).
 * A NaN vertex is not hypothetical in this port -- one reaching the soft
 * renderer's edge scan was the old always-crash-on-new-game -- so test the
 * exponent field directly and drop the triangle rather than hand the GPU a
 * garbage screen coordinate. */
static inline int
ofgl_finite(float v)
{
	/* Same predicate as testing the exponent field (not all ones), without
	 * moving the value through memory: RV32F classifies it in a register. */
	return __builtin_isfinite(v);
}

static GLfloat *
ofgl_top_matrix(void)
{
	return (ofgl_mat_mode == GL_PROJECTION) ? ofgl_proj : OFGL_MV;
}

static void
ofgl_mat4_identity(ofgl_mat4 m)
{
	int i;

	for (i = 0; i < 16; i++)
	{
		m[i] = 0.0f;
	}
	m[0] = m[5] = m[10] = m[15] = 1.0f;
}

/* out = a * b, column-major (OpenGL convention) */
static void
ofgl_mat4_mul(ofgl_mat4 out, const ofgl_mat4 a, const ofgl_mat4 b)
{
	ofgl_mat4 r;
	int c, row, k;

	for (c = 0; c < 4; c++)
	{
		for (row = 0; row < 4; row++)
		{
			float s = 0.0f;

			for (k = 0; k < 4; k++)
			{
				s += a[k * 4 + row] * b[c * 4 + k];
			}
			r[c * 4 + row] = s;
		}
	}
	memcpy(out, r, sizeof(r));
}

/* top = top * m */
static void
ofgl_mat_postmul(const ofgl_mat4 m)
{
	hlp_world_flush();
	GLfloat *top = ofgl_top_matrix();

	ofgl_mat4_mul(top, top, m);
	ofgl_obj_dirty = 1;
}

/* ---- matrix-stack gl* (replace the no-op defaults) ---- */

static void
ofgl_MatrixMode(GLenum mode)
{
	ofgl_mat_mode = mode;
}

static void
ofgl_LoadIdentity(void)
{
	hlp_world_flush();
	ofgl_mat4_identity(ofgl_top_matrix());
	ofgl_obj_dirty = 1;
}

static void
ofgl_LoadMatrixf(const GLfloat *m)
{
	hlp_world_flush();
	if (m)
	{
		memcpy(__builtin_assume_aligned(ofgl_top_matrix(), 4),
			__builtin_assume_aligned(m, 4), 16 * sizeof(GLfloat));
		ofgl_obj_dirty = 1;
		if (ofgl_view_scale != 1.0f && ofgl_mat_mode == GL_MODELVIEW)
		{
			ofgl_scale_view(ofgl_view_scale);
		}
	}
}

static void
ofgl_MultMatrixf(const GLfloat *m)
{
	if (m)
	{
		ofgl_mat_postmul((const float *)m);
	}
}

static void
ofgl_PushMatrix(void)
{
	if (ofgl_mat_mode == GL_PROJECTION)
	{
		if (ofgl_proj_sp + 1 < (int)(sizeof(ofgl_proj_stack) / sizeof(ofgl_mat4)))
		{
			memcpy(ofgl_proj_stack[ofgl_proj_sp + 1],
				ofgl_proj_stack[ofgl_proj_sp], sizeof(ofgl_mat4));
			ofgl_proj_sp++;
		}
		else
		{
			ofgl_proj_over++;	/* count it so the matching pop is absorbed */
		}
		return;
	}
	if (ofgl_mv_sp + 1 < (int)(sizeof(ofgl_mv_stack) / sizeof(ofgl_mat4)))
	{
		memcpy(ofgl_mv_stack[ofgl_mv_sp + 1], ofgl_mv_stack[ofgl_mv_sp],
			sizeof(ofgl_mat4));
		ofgl_mv_sp++;
	}
	else
	{
		ofgl_mv_over++;
	}
}

static void
ofgl_PopMatrix(void)
{
	hlp_world_flush();
	if (ofgl_mat_mode == GL_PROJECTION)
	{
		if (ofgl_proj_over)
		{
			ofgl_proj_over--;
		}
		else if (ofgl_proj_sp > 0)
		{
			ofgl_proj_sp--;
			ofgl_obj_dirty = 1;
		}
		return;
	}
	if (ofgl_mv_over)
	{
		ofgl_mv_over--;
	}
	else if (ofgl_mv_sp > 0)
	{
		ofgl_mv_sp--;
		ofgl_obj_dirty = 1;
	}
}

/* R_SetGL2D installs an ortho projection; without this it stayed the identity
 * matrix left by the preceding glLoadIdentity. */
static int
ofgl_ortho_matrix(ofgl_mat4 m, GLdouble l, GLdouble r, GLdouble b, GLdouble t,
	GLdouble n, GLdouble f)
{

	ofgl_mat4_identity(m);
	if (r == l || t == b || f == n)
	{
		return 0;
	}
	m[0]  = (float)(2.0 / (r - l));
	m[5]  = (float)(2.0 / (t - b));
	m[10] = (float)(-2.0 / (f - n));
	m[12] = (float)(-(r + l) / (r - l));
	m[13] = (float)(-(t + b) / (t - b));
	m[14] = (float)(-(f + n) / (f - n));
	return 1;
}

static void
ofgl_frustum_matrix(ofgl_mat4 m, GLdouble l, GLdouble r, GLdouble b, GLdouble t,
	GLdouble n, GLdouble f)
{

	ofgl_mat4_identity(m);
	m[0]  = (float)(2.0 * n / (r - l));
	m[5]  = (float)(2.0 * n / (t - b));
	m[8]  = (float)((r + l) / (r - l));
	m[9]  = (float)((t + b) / (t - b));
	m[10] = (float)(-(f + n) / (f - n));
	m[11] = -1.0f;
	m[14] = (float)(-2.0 * f * n / (f - n));
	m[15] = 0.0f;
}

static void
ofgl_Ortho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
	ofgl_mat4 m;
	if (ofgl_ortho_matrix(m, l, r, b, t, n, f)) ofgl_mat_postmul(m);
}

static void
ofgl_Frustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
	ofgl_mat4 m;
	ofgl_frustum_matrix(m, l, r, b, t, n, f);
	ofgl_mat_postmul(m);
}

typedef struct {
	GLfloat args[6];
	ofgl_mat4 matrix;
	int valid;
} ofgl_projection_cache_t;

/* GLES1 SPELLS THESE DIFFERENTLY. gl1's local.h redefines glFrustum ->
 * glFrustumf, glOrtho -> glOrthof and glDepthRange -> glDepthRangef under
 * YQ2_GL1_GLES, and GLAD asks the loader for those exact names -- so matching
 * only the desktop spelling handed back the no-op stub and the PROJECTION
 * MATRIX WAS NEVER BUILT. It stayed the identity left by glLoadIdentity, which
 * happens to give a roughly-plausible horizontal scale (160 vs 162) and a
 * badly wrong vertical one (120 vs 162), i.e. a ~106-degree vertical FOV
 * instead of 73. Both spellings are accepted now. */
static void
ofgl_Frustumf(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f)
{
	/* The world and weapon repeatedly alternate between two projections.
	 * Keep the original double-precision construction on a cache miss. */
	static ofgl_projection_cache_t cache[2];
	static unsigned next;
	GLfloat args[6] = {l, r, b, t, n, f};
	for (unsigned i = 0; i < 2; i++)
		if (cache[i].valid && !memcmp(args, cache[i].args, sizeof(args)))
		{
			ofgl_mat_postmul(cache[i].matrix);
			return;
		}
	ofgl_projection_cache_t *entry = &cache[next];
	next ^= 1;
	ofgl_frustum_matrix(entry->matrix, l, r, b, t, n, f);
	memcpy(entry->args, args, sizeof(args));
	entry->valid = 1;
	ofgl_mat_postmul(entry->matrix);
}

static void
ofgl_Orthof(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f)
{
	static ofgl_projection_cache_t cache;
	GLfloat args[6] = {l, r, b, t, n, f};
	if (!cache.valid || memcmp(args, cache.args, sizeof(args)))
	{
		if (!ofgl_ortho_matrix(cache.matrix, l, r, b, t, n, f))
		{
			cache.valid = 0;
			return;
		}
		memcpy(cache.args, args, sizeof(args));
		cache.valid = 1;
	}
	ofgl_mat_postmul(cache.matrix);
}

/* glDepthRange is gl1's view-model hack: it squeezes the weapon into the
 * nearest 30% of the depth buffer so the gun can't poke through walls. Our
 * depth is 1/z (larger = nearer) rather than a window-z, so reserve the near
 * field by scaling the weapon's depth up -- uniform, so the gun keeps its own
 * internal ordering while always beating world geometry. */
/* The depth cleared for the view model, and whether the model being drawn has
 * announced its place (HLP_GL_StudioRigBegin). */
static int hlp_view_cleared[4], hlp_view_rect_known;
static unsigned hlp_view_clear_pixels;
static void
ofgl_DepthRangef(GLfloat n, GLfloat f)
{
	hlp_world_flush();
	float span = f - n;

	if (span < 0.0f)
	{
		span = -span;
	}
	int weapon = span < 0.9f;
	if (ofgl_view_scale != 1.0f)
	{
		ofgl_scale_view(1.0f / ofgl_view_scale);
		ofgl_view_scale = 1.0f;
	}
	ofgl_depth_scale = 1.0f;
	if (!weapon)
	{
		return;
	}
	if (ofgl_gpu_ok && ofgl_zbuf && hlp_weapon_cv && hlp_weapon_cv->value &&
		ofgl_geometry_cv && ofgl_geometry_cv->value && ofgl_supports(OFQ2_CAP_GEOMETRY) &&
		!hlp_fog_on && ofgl_mat_mode == GL_MODELVIEW)
	{
		/* The weapon is the last thing drawn with depth, so it gets a cleared
		 * depth buffer instead of a depth range of its own. And camera space
		 * is enlarged around the eye: the picture is the same, but a model a
		 * few units away lands where the GPU's fixed-point transform is
		 * accurate. Every GPU path then takes the weapon like any other
		 * model; with a depth scale, the CPU projected it triangle by
		 * triangle (10 ms per frame). The near plane moves with it
		 * (ofgl_prepare_projection). Fog would use the enlarged distance. */
		hlp_raw_flush();
		hlp_model_flush();
		if (ofgl_fb())
		{
			/* Cleared where the model can be, once that is known. */
			hlp_view_cleared[2] = hlp_view_cleared[3] = 0;
			ofgl_view_scale = OFGL_WEAPON_SCALE;
			ofgl_scale_view(ofgl_view_scale);
			return;
		}
	}
	ofgl_depth_scale = 16.0f;
}

/* Enlarge (or shrink back) camera space around the eye. Powers of two only:
 * the round trip is exact. */
static void
ofgl_scale_view(float factor)
{
	float *mv = OFGL_MV;
	for (int c = 0; c < 4; c++)
	{
		for (int r = 0; r < 3; r++)
		{
			mv[c * 4 + r] *= factor;
		}
	}
	ofgl_obj_dirty = 1;
}

static void
ofgl_Rotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z)
{
	/* Upright entities usually have zero pitch and roll. Multiplying by
	 * their identity rotations only repeats the matrix and clip-plane work. */
	if (angle == 0.0f)
	{
		return;
	}
	float rad = angle * (3.14159265358979f / 180.0f);
	float c = cosf(rad), s = sinf(rad);
	float len = sqrtf(x * x + y * y + z * z);
	ofgl_mat4 m;

	if (len < 1e-8f)
	{
		return;
	}
	x /= len; y /= len; z /= len;
	ofgl_mat4_identity(m);
	m[0] = x * x * (1 - c) + c;     m[1] = y * x * (1 - c) + z * s; m[2]  = x * z * (1 - c) - y * s;
	m[4] = x * y * (1 - c) - z * s; m[5] = y * y * (1 - c) + c;     m[6]  = y * z * (1 - c) + x * s;
	m[8] = x * z * (1 - c) + y * s; m[9] = y * z * (1 - c) - x * s; m[10] = z * z * (1 - c) + c;
	ofgl_mat_postmul(m);
}

static void
ofgl_Translatef(GLfloat x, GLfloat y, GLfloat z)
{
	ofgl_mat4 m;

	ofgl_mat4_identity(m);
	m[12] = x; m[13] = y; m[14] = z;
	ofgl_mat_postmul(m);
}

static void
ofgl_Scalef(GLfloat x, GLfloat y, GLfloat z)
{
	ofgl_mat4 m;

	ofgl_mat4_identity(m);
	m[0] = x; m[5] = y; m[10] = z;
	ofgl_mat_postmul(m);
}

static void
ofgl_Viewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
	hlp_world_flush();
	const int old_x = ofgl_vp_x, old_y = ofgl_vp_y, old_w = ofgl_vp_w, old_h = ofgl_vp_h;
	w = hlp_column(x + w); x = hlp_column(x); w -= x;
	ofgl_vp_x = x; ofgl_vp_w = w; ofgl_vp_h = h;
	/* GL measures the viewport from the BOTTOM of the window; our framebuffer
	 * addresses rows from the top, and both the projection centre and the GPU
	 * clip rect are in framebuffer rows. Quake2 centres the 3D view vertically,
	 * which makes the two agree by accident -- flip explicitly so an
	 * off-centre view (letterboxed cinematic, split-screen stereo) doesn't
	 * silently render at the wrong height with a mismatched clip rect. */
	ofgl_vp_y = ofgl_fb_height - (y + h);
	if (ofgl_vp_y < 0)
	{
		ofgl_vp_y = 0;
	}
	if (old_x != ofgl_vp_x || old_y != ofgl_vp_y || old_w != w || old_h != h) hlp_state_forget();
	ofgl_obj_dirty = 1;
}

/* NOTE (0x50/0x52 transform front-end): os30 does implement the GPU transform
 * path, but its projection registers are INTEGER PIXELS -- screen.x =
 * (xcenter<<4) + ((xscale * ratio_x) >>> 12) in gpu_core.v -- while the port's
 * earlier object-state builder handed them Q16.16, which saturates every vertex
 * to the guard band. It also derives zi (and hence the plane precision) itself
 * from the raw camera z, so it cannot use the per-triangle attribute scale the
 * screen-space path below relies on; Quake2's absolute surface texel coords
 * make that scale the difference between sharp and swimming textures. The CPU
 * projection + 0x4E path is the one SM64 validated on this bitstream, so it is
 * the only path here. */

/* 8x8 white RGB565 texture for untextured 3D tris (the GPU always samples a
 * texture; white passes through the per-vertex-color modulation unchanged). */
static void
ofgl_ensure_flat_tex(void)
{
	/* GPU-only lines must not share mutable world-cache metadata. */
	static uint16_t white[8 * 8] __attribute__((aligned(64)));
	int i;

	if (ofgl_flat_ready)
	{
		return;
	}
	for (i = 0; i < 8 * 8; i++)
	{
		white[i] = 0xFFFF;
	}
	OFQ2_TexCreate(&ofgl_flat_tex, white, 8, 8, sizeof(white));
	ofgl_flat_ready = 1;
}

/* A vertex already in OFQ2 camera space: +X right, +Y DOWN, +Z forward (the
 * GL-camera basis flip diag(1,-1,-1) is folded into the transform below), with
 * raw texel coords and the resolved per-vertex modulation colour. */
typedef struct
{
	float x, y, z;
	float s, t;
	float iw, sx, sy;	/* projected once per surviving shared vertex */
	int32_t depth;
	int16_t px, py;
	uint16_t rgb;
	uint8_t a;
	uint8_t clipcode;	/* bit i set = outside ofgl_cplane[i] */
	uint8_t viewcode;	/* conservative viewport rejection, before clipping */
	uint8_t attrs_valid;
	uint8_t projected_valid;	/* 1 = ready, 2 = nonfinite projection */
} ofgl_cvert_t;

/* Camera-space clip planes: keep d(v) = a*x + b*y + c*z + e >= 0.
 *
 * Plane 0 is the near plane. Planes 1-4 are a GUARD BAND around the viewport,
 * expressed in camera space by multiplying the screen test through by z (valid
 * because everything reaching them is already in front of near):
 *   screen_x = xc + xs*(x/z) >= GX0   <=>   xs*x + (xc - GX0)*z >= 0
 *
 * The guard band is what stops a clipped vertex from projecting to infinity.
 * Near-plane clipping puts new vertices exactly ON the near plane, and their
 * x/y can be enormous -- a wall edge running off to the side. Projecting those
 * gives screen coordinates in the tens of thousands, and merely CLAMPING them
 * into int16 range moves the vertex sideways, which re-routes the triangle's
 * edges and smears it across the display. Clipping (rather than clamping) keeps
 * the shape exact and bounds the coordinates by construction. */
typedef struct { float a, b, c, e; } ofgl_plane_t;

#define OFGL_NPLANE 5
/* The precision left for an edge falls with the area of the guard band:
 * (w + 2x)(h + 2y) stays under 2^20. Set with the video mode. */
static float ofgl_guard_x = 512.0f;
#define OFGL_GUARD_X ofgl_guard_x
/* The edge divider of OS30 cores without the wide vertex command stores |dy|
 * in 13 bits, including four fractional bits for subpixel Y. A 512-pixel vertical guard allowed edges taller than
 * 511 15/16 pixels: their divisor wrapped and the edges crossed the screen.
 * At 240 lines, this guard bounds every edge to 496 pixels (7936 subpixels).
 * Cores that show 480 lines keep 16 bits. */
#define OFGL_GUARD_Y 128.0f
/* How far beyond the viewport a face or a model may reach that the GPU places
 * (ofgl_box_bounds). Cores with the wide vertex command keep all 16 bits of the
 * divisor above, take positions up to 2,047 pixels and lose no time on lines
 * outside the clip rectangle. What remains is the precision of the reciprocal
 * of a triangle's area: the depth of a face stays within one step of the
 * depth buffer up to 262,144 square pixels per unit of its nearest distance.
 * A band of 515 + 22.8 z pixels, at most 1,700, keeps that from z = 16 on.
 * 480 lines have more of the area on the screen: 380 + 22.8 z, at most 1,400
 * (640 + 1,400 is still a position the command takes).
 * gl_pocket_band 0: the clipping planes' own band, as on older cores. */
#define OFGL_BAND_NEAR (ofgl_fb_height > 240 ? 380.0f : 515.0f)
#define OFGL_BAND_SLOPE 22.8f
#define OFGL_BAND_FAR (ofgl_fb_height > 240 ? 1400.0f : 1700.0f)
static float ofgl_band_far; /* 0: the narrow band */
static cvar_t *hlp_band_cv;
static cvar_t *hlp_order_cv; /* gl_pocket_order 0: never, 1: by hlp_order_look, 2: always */
#define OFGL_CLIP_MAX 10	/* 3 verts + one new vertex per plane, plus slack */

static ofgl_plane_t ofgl_cplane[OFGL_NPLANE];
static float ofgl_view_left, ofgl_view_right, ofgl_view_top, ofgl_view_bottom;

static void
ofgl_project_cvert(ofgl_cvert_t *v)
{
	v->iw = 1.0f / v->z;
	v->sx = ofgl_pc_xc + ofgl_pc_xs * v->x * v->iw;
	v->sy = ofgl_pc_yc + ofgl_pc_ys * v->y * v->iw;
	/* Shared fan/strip vertices only need these checks once. Use bit tests:
	 * -ffast-math makes the standard isfinite() unsuitable here. */
	v->projected_valid = 2;
	if (!ofgl_finite(v->sx) || !ofgl_finite(v->sy) || !ofgl_finite(v->iw))
	{
		return;
	}
	/* The finite guard above makes hardware min/max equivalent here,
	 * including signed zero, without per-coordinate clamp branches. */
	v->sx = fmaxf(-2047.0f, fminf(v->sx, 2047.0f));
	v->sy = fmaxf(-2047.0f, fminf(v->sy, 2047.0f));
	v->px = (int16_t)lrintf(v->sx * 16.0f);
	v->py = (int16_t)lrintf(v->sy * 16.0f);
	float depth = v->iw * (1073741824.0f * ofgl_depth_scale);
	/* Depth scale is always 1 or 16. Finite iw can overflow this
	 * positive product to infinity but cannot make it NaN. */
	depth = fmaxf(1.0f, fminf(depth, 2147483520.0f));
	v->depth = (int32_t)lrintf(depth);
	v->projected_valid = 1;
}

static void
ofgl_build_clip_planes(void)
{
	float gx0 = ofgl_vp_x - OFGL_GUARD_X;
	float gx1 = ofgl_vp_x + ofgl_vp_w + OFGL_GUARD_X;
	float gy0 = ofgl_vp_y - OFGL_GUARD_Y;
	float gy1 = ofgl_vp_y + ofgl_vp_h + OFGL_GUARD_Y;
	/* The view model is split by its bones as soon as it leaves the narrow
	 * band: each part then has its own range of distances (pocket_studio_skin.inc). */
	ofgl_band_far = hlp_band_cv && hlp_band_cv->value && ofgl_view_scale == 1.0f &&
		ofgl_supports(HLP_GPU_CAP_WIDE) ? OFGL_BAND_FAR : 0.0f;

	ofgl_view_left = ofgl_pc_xc - ofgl_vp_x;
	ofgl_view_right = ofgl_vp_x + ofgl_vp_w - ofgl_pc_xc;
	ofgl_view_top = ofgl_pc_yc - ofgl_vp_y;
	ofgl_view_bottom = ofgl_vp_y + ofgl_vp_h - ofgl_pc_yc;

	ofgl_cplane[0].a = 0.0f;          ofgl_cplane[0].b = 0.0f;
	ofgl_cplane[0].c = 1.0f;          ofgl_cplane[0].e = -ofgl_pc_near;
	ofgl_cplane[1].a = ofgl_pc_xs;    ofgl_cplane[1].b = 0.0f;
	ofgl_cplane[1].c = ofgl_pc_xc - gx0; ofgl_cplane[1].e = 0.0f;
	ofgl_cplane[2].a = -ofgl_pc_xs;   ofgl_cplane[2].b = 0.0f;
	ofgl_cplane[2].c = gx1 - ofgl_pc_xc; ofgl_cplane[2].e = 0.0f;
	ofgl_cplane[3].a = 0.0f;          ofgl_cplane[3].b = ofgl_pc_ys;
	ofgl_cplane[3].c = ofgl_pc_yc - gy0; ofgl_cplane[3].e = 0.0f;
	ofgl_cplane[4].a = 0.0f;          ofgl_cplane[4].b = -ofgl_pc_ys;
	ofgl_cplane[4].c = gy1 - ofgl_pc_yc; ofgl_cplane[4].e = 0.0f;
}

static inline float
ofgl_plane_dist(const ofgl_plane_t *p, const ofgl_cvert_t *v)
{
	return p->a * v->x + p->b * v->y + p->c * v->z + p->e;
}

/* gl1 submits the world through ONE indexed draw per texture batch, and its
 * fan/strip expansion reuses each vertex ~3x. Memoise the modelview transform
 * on a small direct-mapped cache keyed by array index: fan/strip locality makes
 * the hit rate near-total, so we pay ~1.1 transforms per triangle instead of 3.
 * Tagged per draw call, so a new batch (or a matrix change) costs nothing to
 * invalidate. */
#define OFGL_VMEMO_N 256
/* Resolved once per batch by ofgl_begin3d: the lightmap page unit 1 is bound
 * to, or NULL when this batch isn't a lightmapped world pass. */
static const uint16_t *ofgl_lm_cur;
static int ofgl_lm_active;
static int ofgl_dbg_big;	/* screen-covering-triangle reports emitted */
static uint32_t ofgl_gpu_slots_valid;
static int ofgl_gpu_slots[32];
static int ofgl_indexed_geometry;
static int ofgl_geometry_state_ready;
static unsigned hlp_geometry_triangles,hlp_geometry_builds;
static unsigned hlp_world_cpu_reason[9];
static int ofgl_geometry_tri(int i0, int i1, int i2,
	ofgl_cvert_t *a, ofgl_cvert_t *b, ofgl_cvert_t *c, float tw, float th);
static const ofq2_texture_t *ofgl_batch_tex;
static int ofgl_batch_alpha;
static float ofgl_inv_tw, ofgl_inv_th;

/* ---- `ofgl_draw` bisect switch --------------------------------------------
 *
 * Set from the Quake2 console to isolate which class of 3D submission is
 * producing an artifact, without a rebuild. Bitmask, default 15 = everything:
 *
 *   1  indexed draws  (glDrawElements: the world and alias models)
 *   2  array draws    (glDrawArrays: sky, particles, beams, null model,
 *                      the R_PolyBlend screen wash)
 *   4  clipped tris   (off = DROP triangles that need near/guard clipping
 *                      instead of clipping them -- the pre-clipper behaviour)
 *   8  lightmaps      (off = fullbright world)
 *
 * e.g. `ofgl_draw 1` leaves only the world+models, `ofgl_draw 11` keeps
 * everything but the clipper. */
#define OFGL_DRAW_INDEXED  1
#define OFGL_DRAW_ARRAYS   2
#define OFGL_DRAW_CLIPPED  4
#define OFGL_DRAW_LIGHTMAP 8
static cvar_t *ofgl_draw_cv;
static int ofgl_draw_mask = 15;		/* effective mask for this frame */

static inline int
ofgl_draw_enabled(int bit)
{
	return ofgl_draw_mask & bit;
}

/* AUTO-BISECT. The Pocket has no keyboard, so there is no console to type
 * `ofgl_draw` into. Instead walk the interesting masks on a timer and announce
 * each one with Com_Printf -- Quake2 echoes recent console lines as notify
 * text at the top of the screen (con_notifytime, 3s), so the current mode is
 * readable in-game with nothing but the display. Disabled during normal play;
 * set ofgl_bisect 1 in config.cfg to enable this diagnostic sequence. */
static cvar_t *ofgl_bisect_cv;
static const struct
{
	int mask;
	const char *what;
} ofgl_bisect_seq[] = {
	{ 15, "1/5 ALL ON" },
	{ 11, "2/5 CLIPPER OFF" },
	{  1, "3/5 WORLD+MODELS ONLY" },
	{  2, "4/5 SKY+FX ONLY" },
	{  7, "5/5 LIGHTMAPS OFF" },
};
#define OFGL_BISECT_N   (int)(sizeof(ofgl_bisect_seq) / sizeof(ofgl_bisect_seq[0]))
#define OFGL_BISECT_MS  6000u		/* per phase */
#define OFGL_BISECT_REP 2000u		/* re-announce, so the label never fades */

static void
ofgl_bisect_tick(void)
{
	static unsigned phase_t0, last_say;
	static int phase = -1;
	unsigned now;

	if (!ofgl_bisect_cv || !ofgl_bisect_cv->value)
	{
		ofgl_draw_mask = ofgl_draw_cv ? (int)ofgl_draw_cv->value : 15;
		phase = -1;
		return;
	}

	now = of_time_ms();
	if (phase < 0 || (now - phase_t0) >= OFGL_BISECT_MS)
	{
		phase = (phase < 0) ? 0 : (phase + 1) % OFGL_BISECT_N;
		phase_t0 = now;
		last_say = now - OFGL_BISECT_REP;	/* announce immediately */
	}
	if ((now - last_say) >= OFGL_BISECT_REP)
	{
		last_say = now;
		Com_Printf("ofgl bisect: %s\n", ofgl_bisect_seq[phase].what);
	}
	ofgl_draw_mask = ofgl_bisect_seq[phase].mask;
}

static ofgl_cvert_t ofgl_vmemo[OFGL_VMEMO_N];
static int32_t ofgl_vmemo_idx[OFGL_VMEMO_N];	/* full index: glDrawArrays can
						 * exceed 16 bits, and a truncated
						 * key would alias two vertices */
static uint8_t ofgl_vmemo_tag[OFGL_VMEMO_N];
static uint32_t ofgl_alias_keytag;
static uint8_t ofgl_vmemo_cur;		/* 0 = "no batch yet", never reused */

static void
ofgl_vmemo_new_batch(void)
{
	if (++ofgl_vmemo_cur == 0)
	{
		memset(ofgl_vmemo_tag, 0, sizeof(ofgl_vmemo_tag));
		memset(ofgl_vmemo_idx, 0, sizeof(ofgl_vmemo_idx));
		ofgl_vmemo_cur = 1;
	}
	ofgl_alias_keytag = 0x80000000u | ((uint32_t)ofgl_vmemo_cur << 23);
}

static int ofgl_world_project_original(const float xyz[3], ofgl_cvert_t *v);

void
OFGL_SetWorldDraw(int enabled)
{
	ofgl_world_draw_valid = enabled != 0;
}

/* Read array element `i` and transform it into camera space. */
static inline __attribute__((always_inline)) const float *
ofgl_fetch_position(int i, ofgl_cvert_t *out)
{
	const float *mv = OFGL_MV;
	int vstride = ofgl_va_vertex.stride ? ofgl_va_vertex.stride
		: ofgl_va_vertex.size * (int)sizeof(float);
	const float *v = (const float *)(ofgl_va_vertex.ptr + (size_t)i * vstride);
	float wx = v[0], wy = v[1], wz = v[2];

	out->attrs_valid = 0;
	out->projected_valid = 0;

	out->x =   mv[0] * wx + mv[4] * wy + mv[8]  * wz + mv[12];
	out->y = -(mv[1] * wx + mv[5] * wy + mv[9]  * wz + mv[13]);
	out->z = -(mv[2] * wx + mv[6] * wy + mv[10] * wz + mv[14]);
	return v;
}

static inline __attribute__((always_inline)) void
ofgl_classify_cvert(ofgl_cvert_t *out)
{
	float px = ofgl_pc_xs * out->x;
	float py = ofgl_pc_ys * out->y;
	float left = px + ofgl_view_left * out->z;
	float right = -px + ofgl_view_right * out->z;
	float top = py + ofgl_view_top * out->z;
	float bottom = -py + ofgl_view_bottom * out->z;
	float guard_x = OFGL_GUARD_X * out->z;
	float guard_y = OFGL_GUARD_Y * out->z;
	out->clipcode = (out->z < ofgl_pc_near ? 1 : 0) |
		(left + guard_x < 0.0f ? 2 : 0) | (right + guard_x < 0.0f ? 4 : 0) |
		(top + guard_y < 0.0f ? 8 : 0) | (bottom + guard_y < 0.0f ? 16 : 0);
	/* A one-pixel margin keeps this rejection conservative at raster edges. */
	out->viewcode = (left + out->z < 0.0f ? 1 : 0) |
		(right + out->z < 0.0f ? 2 : 0) | (top + out->z < 0.0f ? 4 : 0) |
		(bottom + out->z < 0.0f ? 8 : 0);
}

static inline __attribute__((always_inline)) void
ofgl_fetch_cvert(int i, ofgl_cvert_t *out)
{
	const float *v = ofgl_fetch_position(i, out);
	if (ofgl_batch_world) ofgl_world_project_original(v, out);
	ofgl_classify_cvert(out);
}

/* Attribute reads are deferred until a triangle survives coarse rejection.
 * The position cache is also the attribute cache for shared fan/strip verts. */
enum
{
	OFGL_ATTR_FIXED,
	OFGL_ATTR_RGB,
	OFGL_ATTR_RGBA,
	OFGL_ATTR_LIGHTMAP,
	OFGL_ATTR_CONSTANT_PENDING
};

static struct
{
	const uint8_t *uv_ptr, *color_ptr;
	int uv_stride, color_stride;
	unsigned mode;
	uint16_t rgb;
	uint8_t alpha;
} ofgl_attrs;

/* Array formats and material priority are invariant during a GL draw.
 * Resolve only their views here: reads still wait for a surviving triangle.
 * Do not snapshot the position view: raw world surfaces replace it inside
 * one begin3d/end3d batch. */
static void
ofgl_prepare_attrs(void)
{
	/* Untextured draws may leave a dangling client texcoord array enabled. */
	ofgl_attrs.uv_ptr = (ofgl_tex2d_enabled && ofgl_va_texcoord.enabled)
		? ofgl_va_texcoord.ptr : NULL;
	ofgl_attrs.uv_stride = ofgl_va_texcoord.stride ? ofgl_va_texcoord.stride
		: ofgl_va_texcoord.size * (int)sizeof(float);

	if (ofgl_lm_active && ofgl_lm_cur)
	{
		const ofgl_array_t *lmc = &ofgl_va_texcoord_tmu[1];
		ofgl_attrs.mode = OFGL_ATTR_LIGHTMAP;
		ofgl_attrs.color_ptr = lmc->ptr;
		ofgl_attrs.color_stride = lmc->stride ? lmc->stride
			: lmc->size * (int)sizeof(float);
	}
	else if (ofgl_tex2d_enabled && ofgl_texenv_mode(0) == GL_REPLACE)
	{
		ofgl_attrs.mode = OFGL_ATTR_FIXED;
		ofgl_attrs.rgb = 0xffff;
		ofgl_attrs.alpha = 255;
	}
	else if (ofgl_va_color.enabled && ofgl_va_color.ptr)
	{
		ofgl_attrs.mode = ofgl_va_color.size >= 4 ? OFGL_ATTR_RGBA : OFGL_ATTR_RGB;
		ofgl_attrs.color_ptr = ofgl_va_color.ptr;
		ofgl_attrs.color_stride = ofgl_va_color.stride ? ofgl_va_color.stride
			: ofgl_va_color.size;
	}
	else
	{
		/* Convert constant color at most once, but not for rejected batches. */
		ofgl_attrs.mode = OFGL_ATTR_CONSTANT_PENDING;
	}
}

static void
ofgl_fetch_attrs(int i, float tw, float th, ofgl_cvert_t *out)
{
	if (ofgl_attrs.uv_ptr)
	{
		const float *tc = (const float *)(ofgl_attrs.uv_ptr +
			(size_t)i * ofgl_attrs.uv_stride);
		out->s = tc[0] * tw;
		out->t = tc[1] * th;
	}
	else
	{
		out->s = out->t = 0.0f;
	}

	if (ofgl_attrs.mode == OFGL_ATTR_LIGHTMAP)
	{
		const float *lc = (const float *)(ofgl_attrs.color_ptr +
			(size_t)i * ofgl_attrs.color_stride);
		out->rgb = ofgl_lm_sample(ofgl_lm_cur, lc[0], lc[1]);
		out->a = 255;
	}
	else if (ofgl_attrs.mode == OFGL_ATTR_RGB || ofgl_attrs.mode == OFGL_ATTR_RGBA)
	{
		const uint8_t *c = ofgl_attrs.color_ptr +
			(size_t)i * ofgl_attrs.color_stride;
		out->rgb = (uint16_t)(((c[0] & 0xF8) << 8) | ((c[1] & 0xFC) << 3) |
			(c[2] >> 3));
		out->a = ofgl_attrs.mode == OFGL_ATTR_RGBA ? c[3] : 255;
	}
	else
	{
		if (ofgl_attrs.mode == OFGL_ATTR_CONSTANT_PENDING)
		{
			ofgl_attrs.rgb = ofgl_rgba_to_565(
				((uint32_t)(ofgl_cur_color[0] * 255.0f) & 0xff) |
				(((uint32_t)(ofgl_cur_color[1] * 255.0f) & 0xff) << 8) |
				(((uint32_t)(ofgl_cur_color[2] * 255.0f) & 0xff) << 16));
			ofgl_attrs.alpha = (uint8_t)(ofgl_cur_color[3] * 255.0f + 0.5f);
			ofgl_attrs.mode = OFGL_ATTR_FIXED;
		}
		out->rgb = ofgl_attrs.rgb;
		out->a = ofgl_attrs.alpha;
	}
	out->attrs_valid = 1;
}

/* ofgl_fetch_attrs for vertices 0..n-1, with the array/material dispatch
 * resolved once. Per-vertex values are computed by the same expressions. */
static void
ofgl_fetch_attrs_n(unsigned n, float tw, float th, ofgl_cvert_t *out)
{
	if (!n) return;
	ofgl_fetch_attrs(0, tw, th, out); /* resolves a pending constant colour */
	const uint8_t *uv = ofgl_attrs.uv_ptr;
	const int uvs = ofgl_attrs.uv_stride;
	for (unsigned i = 1; i < n; i++)
	{
		if (uv)
		{
			const float *tc = (const float *)(uv + (size_t)i * uvs);
			out[i].s = tc[0] * tw;
			out[i].t = tc[1] * th;
		}
		else out[i].s = out[i].t = 0.0f;
	}
	switch (ofgl_attrs.mode)
	{
	case OFGL_ATTR_LIGHTMAP:
		for (unsigned i = 1; i < n; i++)
		{
			const float *lc = (const float *)(ofgl_attrs.color_ptr +
				(size_t)i * ofgl_attrs.color_stride);
			out[i].rgb = ofgl_lm_sample(ofgl_lm_cur, lc[0], lc[1]);
			out[i].a = 255;
		}
		break;
	case OFGL_ATTR_RGB:
	case OFGL_ATTR_RGBA:
	{
		const uint8_t *cp = ofgl_attrs.color_ptr;
		const int cs = ofgl_attrs.color_stride, rgba = ofgl_attrs.mode == OFGL_ATTR_RGBA;
		for (unsigned i = 1; i < n; i++)
		{
			const uint8_t *c = cp + (size_t)i * cs;
			out[i].rgb = (uint16_t)(((c[0] & 0xF8) << 8) | ((c[1] & 0xFC) << 3) |
				(c[2] >> 3));
			out[i].a = rgba ? c[3] : 255;
		}
		break;
	}
	default:
	{
		const uint16_t rgb = ofgl_attrs.rgb;
		const uint8_t a = ofgl_attrs.alpha;
		for (unsigned i = 1; i < n; i++) { out[i].rgb = rgb; out[i].a = a; }
		break;
	}
	}
	for (unsigned i = 1; i < n; i++) out[i].attrs_valid = 1;
}

/* Bounds apply only to the next submitted batch. Callers bracket an alias
 * draw and clear the hint even if no geometry was submitted. */
void
OFGL_SetDrawBounds(const float mins[3], const float maxs[3])
{
	ofgl_draw_bounds_valid = 0;
	ofgl_batch_inside = 0;
	if (!mins || !maxs) return;
	for (int i = 0; i < 3; i++)
	{
		if (!ofgl_finite(mins[i]) || !ofgl_finite(maxs[i]) || mins[i] > maxs[i]) return;
		ofgl_draw_center[i] = (mins[i] + maxs[i]) * 0.5f;
		ofgl_draw_extent[i] = (maxs[i] - mins[i]) * 0.5f;
		if (!ofgl_finite(ofgl_draw_center[i]) || !ofgl_finite(ofgl_draw_extent[i])) return;
		/* Cover center/extent conversion and transformed-plane rounding. */
		ofgl_draw_extent[i] += 0.125f + fabsf(ofgl_draw_center[i]) * 0.00001f;
	}
	ofgl_draw_bounds_valid = 1;
}

static ofgl_cvert_t *
ofgl_cvert(int i)
{
	int slot = i & (OFGL_VMEMO_N - 1);

	if (ofgl_vmemo_tag[slot] == ofgl_vmemo_cur && ofgl_vmemo_idx[slot] == i)
	{
		return &ofgl_vmemo[slot];
	}
	const float *v = ofgl_fetch_position(i, &ofgl_vmemo[slot]);
	if (ofgl_batch_world) ofgl_world_project_original(v, &ofgl_vmemo[slot]);
	if (ofgl_batch_inside)
		ofgl_vmemo[slot].clipcode = ofgl_vmemo[slot].viewcode = 0;
	else
		ofgl_classify_cvert(&ofgl_vmemo[slot]);
	ofgl_vmemo_idx[slot] = i;
	ofgl_vmemo_tag[slot] = ofgl_vmemo_cur;
	return &ofgl_vmemo[slot];
}

/* Alias position identity is independent of its UV seam identity. Reuse
 * the existing position/projection memo; this small tag identifies which seam
 * owns the optional cached attributes. It is read only after a current-batch
 * geometry hit, so no extra clear or generation counter is needed. */
static uint16_t ofgl_alias_attridx[OFGL_VMEMO_N];

/* An MD2 source XYZ is validated below MAX_VERTS (2048). Pack its identity
 * with the batch generation; the high bit separates alias keys from every
 * legal nonnegative full-width generic array index. Generic draws retain
 * their original tag+index check. Generation wrap clears both arrays. */
/* Keep transform/classification outside the frequent cache-hit path. */
static ofgl_cvert_t * __attribute__((noinline))
ofgl_alias_cvert_miss(int i, int xyz, int slot)
{
	ofgl_fetch_position(xyz, &ofgl_vmemo[slot]);
	if (ofgl_batch_inside)
		ofgl_vmemo[slot].clipcode = ofgl_vmemo[slot].viewcode = 0;
	else
		ofgl_classify_cvert(&ofgl_vmemo[slot]);
	ofgl_vmemo_idx[slot] = (int32_t)(ofgl_alias_keytag | (uint32_t)xyz);
	ofgl_alias_attridx[slot] = i;
	return &ofgl_vmemo[slot];
}

static inline __attribute__((always_inline)) ofgl_cvert_t *
ofgl_alias_cvert(int i, int xyz)
{
	int slot = xyz & (OFGL_VMEMO_N - 1);
	if ((uint32_t)ofgl_vmemo_idx[slot] == (ofgl_alias_keytag | (uint32_t)xyz))
	{
		if (ofgl_alias_attridx[slot] != i)
		{
			ofgl_vmemo[slot].attrs_valid = 0;
			ofgl_alias_attridx[slot] = i;
		}
		return &ofgl_vmemo[slot];
	}
	return ofgl_alias_cvert_miss(i, xyz, slot);
}

/* ofgl_plane_dist, spelled out as the instructions it compiles to (b*y,
 * then two fused multiply-adds, then +e), so the distances clip_poly caches
 * are bit-identical to the ones it used to recompute per vertex. */
static inline __attribute__((always_inline)) float
ofgl_clip_dist(const ofgl_plane_t *p, const ofgl_cvert_t *v)
{
	float t = p->b * v->y;
	t = __builtin_fmaf(p->a, v->x, t);
	t = __builtin_fmaf(p->c, v->z, t);
	return t + p->e;
}

/* Sutherland-Hodgman against one plane. s/t/colour interpolate linearly in
 * camera space (they are affine in position on the source surface), so a
 * clipped vertex gets exact texcoords. Returns the new vertex count.
 * Polygons are lists of vertex pointers: a surviving vertex is passed on
 * without copying it, and only a new intersection takes a slot of the pool.
 * dist[] holds each input vertex's distance to the plane. */
static int
ofgl_clip_plane(const ofgl_cvert_t *const *in, const float *dist, int n,
	const ofgl_cvert_t **out, ofgl_cvert_t **pool)
{
	int m = 0, i;
	const ofgl_cvert_t *a = in[n - 1];
	float da = dist[n - 1];

	for (i = 0; i < n; i++)
	{
		const ofgl_cvert_t *b = in[i];
		float db = dist[i];

		if (da >= 0.0f)
		{
			if (m < OFGL_CLIP_MAX)
			{
				out[m++] = a;
			}
		}
		if ((da >= 0.0f) != (db >= 0.0f) && m < OFGL_CLIP_MAX)
		{
			float d = da - db;
			float f = (d != 0.0f) ? (da / d) : 0.0f;
			/* Read both ends before the first store: the compiler cannot
			 * prove the new vertex does not alias them. */
			float ax = a->x, ay = a->y, az = a->z, as = a->s, at = a->t;
			float bx = b->x, by = b->y, bz = b->z, bs = b->s, bt = b->t;
			unsigned argb = a->rgb, brgb = b->rgb, aa = a->a, ba = b->a;
			float x = ax + (bx - ax) * f;
			float y = ay + (by - ay) * f;
			float z = az + (bz - az) * f;
			float s = as + (bs - as) * f;
			float t = at + (bt - at) * f;
			/* Lighting and alpha follow the same edge interpolation as UVs.
			 * Taking the outside endpoint's colour made clipped models flash. */
			int ar = (argb >> 11) & 31, br = (brgb >> 11) & 31;
			int ag = (argb >> 5) & 63, bg = (brgb >> 5) & 63;
			int ab = argb & 31, bb = brgb & 31;
			uint16_t rgb = (uint16_t)(((int)(ar + (br - ar) * f + 0.5f) << 11) |
				((int)(ag + (bg - ag) * f + 0.5f) << 5) |
				(int)(ab + (bb - ab) * f + 0.5f));
			uint8_t alpha = (uint8_t)((int)aa + ((int)ba - (int)aa) * f + 0.5f);
			ofgl_cvert_t *o = (*pool)++;
			o->x = x; o->y = y; o->z = z; o->s = s; o->t = t;
			o->rgb = rgb;
			o->a = alpha;
			o->clipcode = 0;
			/* A later plane can discard this intersection. Project only the
			 * surviving polygon, retaining the same final float operations. */
			o->projected_valid = 0;
			out[m++] = o;
		}
		a = b;
		da = db;
	}
	return m;
}

/* Clip a triangle against the near plane and the guard band. Returns the
 * polygon vertex count (0 = fully rejected); the caller fans it. The result
 * is left in poly[0] or poly[1]; *result points at that list. pool needs
 * room for OFGL_NPLANE * OFGL_CLIP_MAX intersections.
 *
 * Before this existed the code DROPPED any triangle with a vertex nearer than
 * the near plane -- Quake2's world polygons are large, so standing next to a
 * wall deleted the whole surface and you could see through it. */
static int
ofgl_clip_poly(const ofgl_cvert_t *poly[2][OFGL_CLIP_MAX], int n,
	ofgl_cvert_t *pool, const ofgl_cvert_t *const **result)
{
	int i, cur = 0;
	float dist[OFGL_CLIP_MAX];

	for (i = 0; i < OFGL_NPLANE && n >= 3; i++)
	{
		const ofgl_plane_t *p = &ofgl_cplane[i];
		const ofgl_cvert_t *const *in = poly[cur];
		int outside = 0, k;

		/* skip the plane entirely when every vertex is already inside.
		 * Two vertices per step: independent chains overlap their FPU
		 * latencies on the in-order core. */
		for (k = 0; k + 1 < n; k += 2)
		{
			float d0 = ofgl_clip_dist(p, in[k]);
			float d1 = ofgl_clip_dist(p, in[k + 1]);
			dist[k] = d0;
			dist[k + 1] = d1;
			outside += (d0 < 0.0f) + (d1 < 0.0f);
		}
		if (k < n)
		{
			float d0 = ofgl_clip_dist(p, in[k]);
			dist[k] = d0;
			outside += d0 < 0.0f;
		}
		if (outside == 0)
		{
			continue;
		}
		if (outside == n)
		{
			return 0;	/* wholly outside this plane */
		}
		n = ofgl_clip_plane(in, dist, n, poly[cur ^ 1], &pool);
		cur ^= 1;
	}
	*result = poly[cur];
	return (n >= 3) ? n : 0;
}

static void ofgl_setup_tri_state(const ofq2_texture_t *tex, int alpha);

static int
ofgl_front_visible(const ofgl_cvert_t *a, const ofgl_cvert_t *b,
	const ofgl_cvert_t *c)
{
	if ((a->projected_valid | b->projected_valid | c->projected_valid) != 1)
	{
		return 0;
	}
	float area = (b->sx - a->sx) * (c->sy - a->sy) -
		(c->sx - a->sx) * (b->sy - a->sy);
	/* GL window Y points up, while our screen Y points down. GL_FRONT with
	 * CCW winding therefore keeps positive area here. */
	if (ofgl_cull_on)
	{
		int cull_ccw = (ofgl_cull_face == GL_FRONT) ==
			(ofgl_front_face == GL_CCW);
		return cull_ccw ? area > 0.0f : area < 0.0f;
	}
	return area != 0.0f;
}

/* Keep optional reporting and its screen-coordinate temporaries off the
 * normal triangle path. The caller retains the original diagnostic guard. */
static void __attribute__((noinline, cold))
ofgl_report_big_tri(const ofgl_cvert_t *v0, const ofgl_cvert_t *v1,
	const ofgl_cvert_t *v2, float tw, float th)
{
	const ofgl_cvert_t *v[3] = {v0, v1, v2};
	float fx[3], fy[3];
	int k;
	for (k = 0; k < 3; k++)
	{
		fx[k] = v[k]->sx;
		fy[k] = v[k]->sy;
	}
	float bx0 = fx[0], bx1 = fx[0], by0 = fy[0], by1 = fy[0];

	for (k = 1; k < 3; k++)
	{
		if (fx[k] < bx0) bx0 = fx[k];
		if (fx[k] > bx1) bx1 = fx[k];
		if (fy[k] < by0) by0 = fy[k];
		if (fy[k] > by1) by1 = fy[k];
	}
	if ((bx1 - bx0) >= (float)ofgl_vp_w && (by1 - by0) >= (float)ofgl_vp_h)
	{
		ofgl_dbg_big++;
		Com_Printf("of_gl1: big tri x[%.0f..%.0f] y[%.0f..%.0f] "
			"z %.1f/%.1f/%.1f tex %dx%d lm%d tex%d clr%d blend%d zm%d\n",
			bx0, bx1, by0, by1, v[0]->z, v[1]->z, v[2]->z,
			(int)tw, (int)th, ofgl_lm_active, ofgl_tex2d_enabled,
			(ofgl_va_color.enabled && ofgl_va_color.ptr) ? 1 : 0,
			ofgl_blend_on,
			ofgl_depth_test ? (ofgl_depth_mask ? 3 : 2) : 0);
	}
}

/* Floor the texture-rebase quotient with the F extension. Values below
 * 2^23 fit exactly in both conversion directions; explicit round-down avoids
 * depending on the current floating-point rounding mode. Signed zero is
 * unchanged; floats at least 2^23 are already integral. The bundled RV32
 * floorf also returns infinity/NaN input bits unchanged, so those paths need
 * no call or floating-point operation. Keep the library on other hosts. */
static inline float
ofgl_uv_floor(float v)
{
#if defined(__riscv) && defined(__riscv_flen) && __riscv_flen >= 32
	uint32_t bits;
	memcpy(&bits, &v, sizeof(bits));
	uint32_t magnitude = bits & 0x7fffffffu;
	if (magnitude != 0 && magnitude < 0x4b000000u)
	{
		int32_t integral;
		__asm__("fcvt.w.s %0, %1, rdn" : "=r"(integral) : "f"(v));
		return (float)integral;
	}
	return v;
#else
	return floorf(v);
#endif
}

#include "pocket_gl_fallback.inc"

#ifdef HLP_CHECK_WORK
/* The commands of both ways to draw a face close to the eye (pocket_gl_near.inc):
 * 0 from ofgl_emit_ctri, which then sends nothing, 1 from the short way. */
#define HLP_NEAR_NOTES 192u
static uint32_t hlp_near_notes[2][HLP_NEAR_NOTES][18];
static unsigned hlp_near_noted[2];
static int hlp_near_noting;
static void hlp_near_note(int way,const uint32_t *words,uint32_t adds)
{
	const unsigned n=hlp_near_noted[way]++;
	if(n>=HLP_NEAR_NOTES)return;
	memcpy(hlp_near_notes[way][n],words,17*sizeof(uint32_t));
	hlp_near_notes[way][n][17]=adds;
}
#endif

/* Emit a finite, visible triangle. Returns 1 if it reached the GPU. */
static int
ofgl_emit_ctri(const ofgl_cvert_t *v0, const ofgl_cvert_t *v1,
	const ofgl_cvert_t *v2, float tw, float th)
{
	const ofgl_cvert_t *v[3];
	float iw[3], rebased_s[3], rebased_t[3];
	/* The submit owner accepts the final wire layout directly: XY, S, T,
	 * ZI, packed RGB565, then independent depth. */
	uint32_t words[17];
	int32_t offset_depth[3];
	float base_s, base_t, mag = 0.0f, zscale;
	int k;
	int alpha = (ofgl_blend_on||hlp_alpha_test) ? (v0->a + v1->a + v2->a + 1) / 3 : 255;

	if (hlp_alpha_discard(v0,v1,v2)) return 0;
	if (hlp_cpu_required(v0, v1, v2)) return hlp_cpu_triangle(v0, v1, v2);
	int gpu_offset=hlp_fragment_enabled()&&hlp_gpu_offset_supported();
	if(!gpu_offset)hlp_offset_depth(v0,v1,v2,offset_depth);
	if(hlp_light_active){
		int x0=v0->px,x1=x0,y0=v0->py,y1=y0;
		const ofgl_cvert_t *vs[2]={v1,v2};
		for(int i=0;i<2;i++){if(vs[i]->px<x0)x0=vs[i]->px;if(vs[i]->px>x1)x1=vs[i]->px;if(vs[i]->py<y0)y0=vs[i]->py;if(vs[i]->py>y1)y1=vs[i]->py;}
		hlp_light_damage((x0>>4)-1,(y0>>4)-1,(x1>>4)+2,(y1>>4)+2);
	}
	/* Particle batches carry a different alpha for each triangle. A fully
	 * faded particle must not become an opaque, depth-writing triangle. */
	if (ofgl_blend_on && alpha == 0 && !hlp_alpha_enabled())
	{
		if(ofgl_depth_test&&ofgl_depth_mask)return hlp_cpu_triangle(v0,v1,v2);
		return 0;
	}

	v[0] = v0; v[1] = v1; v[2] = v2;

	for (k = 0; k < 3; k++)
	{
		iw[k] = v[k]->iw;
	}

	/* Texcoord rebase. The sampler wraps modulo the (power-of-two) texture
	 * size, so subtracting a whole multiple of it leaves every sampled texel
	 * identical -- while removing the arbitrary, potentially huge texinfo
	 * offset a Quake2 surface carries. That keeps the derived s*zi / t*zi
	 * planes inside the hardware's 33-bit difference saturation, and lets the
	 * per-triangle scale below spend its range on precision instead of
	 * absorbing an offset nobody can see. */
	base_s = v0->s;
	base_t = v0->t;
	for (k = 1; k < 3; k++)
	{
		if (v[k]->s < base_s) base_s = v[k]->s;
		if (v[k]->t < base_t) base_t = v[k]->t;
	}
	base_s = ofgl_uv_floor(base_s * ofgl_inv_tw) * tw;
	base_t = ofgl_uv_floor(base_t * ofgl_inv_th) * th;
	ofgl_tex_t *image=hlp_bound_image();
	if(image&&(image->wrap_s==GL_CLAMP||image->wrap_s==GL_CLAMP_TO_EDGE))base_s=0;
	if(image&&(image->wrap_t==GL_CLAMP||image->wrap_t==GL_CLAMP_TO_EDGE))base_t=0;

	for (k = 0; k < 3; k++)
	{
		float a;

		/* Bound the three derived attribute planes: szi = (s-base)*iw,
		 * tzi = (t-base)*iw, zi = iw. */
		a = fabsf(iw[k]);
		if (a > mag) mag = a;
		rebased_s[k] = v[k]->s - base_s;
		a = fabsf(rebased_s[k] * iw[k]);
		if (a > mag) mag = a;
		rebased_t[k] = v[k]->t - base_t;
		a = fabsf(rebased_t[k] * iw[k]);
		if (a > mag) mag = a;
	}

	if (!ofgl_finite(mag) || !ofgl_finite(base_s) || !ofgl_finite(base_t))
	{
		return 0;
	}

	/* zi = iw*zscale and szi/tzi = (s-base)*iw*zscale are all <= mag*zscale =
	 * OFGL_ZI_TARGET by construction, so the emitted Q16.16 tops out at 2^29 --
	 * inside the derive's 33-bit difference saturation. The upper clamp only
	 * exists so a pathological near-zero magnitude can't overflow the float
	 * 65536*zscale product on the way there. */
	if (ofgl_bisect_cv && ofgl_bisect_cv->value && ofgl_dbg_big < 20)
	{
		ofgl_report_big_tri(v0, v1, v2, tw, th);
	}

	zscale = (mag > 0.0f) ? (OFGL_ZI_TARGET / mag) : OFGL_ZI_FALLBACK;
	if (zscale < 1.0f)
	{
		zscale = 1.0f;		/* never shrink below 1:1 */
	}
	else if (zscale > 1.0e12f)
	{
		zscale = 1.0e12f;
	}

	for (k = 0; k < 3; k++)
	{
		int32_t z;

		words[k] = ((uint32_t)(uint16_t)v[k]->py << 16) | (uint16_t)v[k]->px;
		words[3 + k] = (uint32_t)(int32_t)lrintf(rebased_s[k] * 65536.0f);
		words[6 + k] = (uint32_t)(int32_t)lrintf(rebased_t[k] * 65536.0f);

		z = (int32_t)lrintf(iw[k] * (65536.0f * zscale));
		words[9 + k] = (uint32_t)((z < 1) ? 1 : z);

		/* Depth is decoupled from zi (0x4E words 14-16): a fixed 1/z * 2^30
		 * that the GPU float-compresses, so the per-triangle zi scale above
		 * can't perturb z ordering between triangles. */
		words[14 + k] = (uint32_t)(hlp_fragment_enabled()?v[k]->depth:offset_depth[k]);
	}
	words[12] = ((uint32_t)v1->rgb << 16) | v0->rgb;
	words[13] = v2->rgb;

#ifdef HLP_CHECK_WORK
	if(hlp_near_noting){hlp_near_note(0,words,hlp_lm_tri?hlp_lm_adds(hlp_lm_cs,hlp_lm_ct,(int)base_s,(int)base_t):0);return 1;}
#endif
	if (alpha != ofgl_batch_alpha)
	{
		ofgl_setup_tri_state(ofgl_batch_tex, alpha);
		ofgl_batch_alpha = alpha;
	}
	if(gpu_offset)hlp_gpu_offset_setup();
	else HLP_GPU_SetDepthBias(hlp_fragment_enabled()?offset_depth[0]-v0->depth:0);
	/* Lit face: this triangle's own rebase joins the face constants. */
	if(hlp_lm_tri){
		HLP_GPU_LightmapFace(hlp_lm_adds(hlp_lm_cs,hlp_lm_ct,(int)base_s,(int)base_t));
		hlp_gc_stat[19]++;
	}
	int submitted=OFQ2_DrawVertTriRGBPacked(words);
	if(submitted){hlp_gpu_triangles++;ofgl_gpu_pending=1;}
	return submitted;
}

#include "pocket_gl_same_state.inc"
static void ofgl_setup_tri_state_long(const ofq2_texture_t *tex, int alpha);
OF_FASTTEXT static void
ofgl_setup_tri_state(const ofq2_texture_t *tex, int alpha)
{
	if (!hlp_same_state(tex, alpha)) ofgl_setup_tri_state_long(tex, alpha);
}
static void __attribute__((noinline))
ofgl_setup_tri_state_long(const ofq2_texture_t *tex, int alpha)
{
	/* Reserved/unsupported fields stay zero. Initialize every changing field
	 * below, without clearing the same full descriptor for every surface. */
	static ofq2_tri_state_t st;
	st.clamp_max[0]=st.clamp_max[1]=0;st.const_alpha=0;
	st.fb_base = (uint32_t)(uintptr_t)ofgl_fb();
	if(hlp_light_active)st.fb_base=(uint32_t)(uintptr_t)of_uncached(hlp_light_pixels);
	st.fb_major_step = ofgl_fb_stride;	/* bytes/scanline (RGB565 = width*2) */
	st.fb_minor_step = 2;			/* RGB565: 2 bytes/pixel */
	/* begin3d selects either this binding's handle or the flat texture.
	 * Keep the pre-sample barrier, without decoding the handle's array index. */
	ofgl_tex_t *image=hlp_bound_image();
	if (image && tex == &image->gtex) hlp_texture_sample(image);
	st.tex_addr = tex->addr;
	st.tex_width = tex->width;
	/* Power-of-two by construction (ofgl_TexImage2D resamples every GPU
	 * texture), so the sampler's bitmask wrap is a true modulo. */
	st.tex_w_mask = (uint16_t)(tex->width - 1);
	st.tex_h_mask = (uint16_t)(tex->height - 1);
	/* TRUECOLOR: sample RGB565 texels + write RGB565 to the framebuffer.
	 * SKIP_ZERO: 0x0000 texels are the transparent key (masked surfaces).
	 * PERSP: perspective-correct s/t (else affine warping on angled surfaces). */
	st.flags = OFQ2_EMIT_TRUECOLOR | OFQ2_EMIT_PERSP;
	/* Fixed for the call: evaluated once here, reused by hlp_fragment_setup. */
	int frag=hlp_fragment_enabled();
	int alpha_key=-1,alpha_plane=0;
	if(frag&&ofgl_supports(HLP_GPU_CAP_ALPHA_PLANE)&&image&&image->has_alpha&&(ofgl_blend_on||hlp_alpha_test))
	{
		alpha_key=hlp_alpha_key(image,alpha);
		alpha_plane=!alpha_key;
		if(alpha_key==2)st.tex_addr=hlp_keyed_find(image)->addr;
	}
	if(alpha_plane||hlp_lm_draw)st.flags|=OFQ2_EMIT_COLORMAP; /* port B fetches the alpha, or the luxel */
	if(!alpha_plane&&(hlp_alpha_test||(ofgl_blend_on&&!hlp_light_active)) && image && image->has_alpha) st.flags |= OFQ2_EMIT_SKIP_ZERO;
	if(image && (image->wrap_s==GL_CLAMP||image->wrap_s==GL_CLAMP_TO_EDGE))st.clamp_max[0]=(image->w-1)<<16;
	if(image && (image->wrap_t==GL_CLAMP||image->wrap_t==GL_CLAMP_TO_EDGE))st.clamp_max[1]=(image->h-1)<<16;
	st.colormap_id = 0;

	/* Hardware src-over blend: gl1 arms glEnable(GL_BLEND) + a glColor4f alpha
	 * for translucent water/glass, sky, particles and the dynamic-light flash.
	 * Only genuinely translucent surfaces blend -- a fully opaque alpha would
	 * cost the read-modify-write for nothing, and alpha 0 would erase the
	 * surface, which several gl1 paths reach transiently. */
	if (ofgl_blend_on && ((alpha < 255) || alpha_plane ||
	    (frag && hlp_fragment_blend_mode())))
	{
		st.flags |= OFQ2_EMIT_BLEND;
		st.const_alpha = (uint8_t)alpha;
	}

	if (!ofgl_depth_test)
	{
		st.z_mode = OFQ2_PARAM_Z_NONE;
	}
	else
	{
		st.z_mode = !ofgl_depth_mask ? OFQ2_PARAM_Z_TEST_ZI :
			hlp_paint ? OFQ2_PARAM_Z_WRITE_ZI : OFQ2_PARAM_Z_TEST_WRITE;
	}
	st.z_base = ofgl_z_base;
	st.z_major_step = ofgl_z_major;
	st.z_minor_step = OFGL_Z_BYTES;
	st.clip_x0 = (int16_t)ofgl_vp_x;
	st.clip_x1 = (int16_t)(ofgl_vp_x + ofgl_vp_w);
	st.clip_y0 = ofgl_fb_height-ofgl_vp_y-ofgl_vp_h;
	st.clip_y1 = ofgl_fb_height-ofgl_vp_y;
	if(hlp_scissor_on){
		int sy=ofgl_fb_height-hlp_scissor[1]-hlp_scissor[3];
		if(st.clip_x0<hlp_scissor[0])st.clip_x0=hlp_scissor[0];
		if(st.clip_x1>hlp_scissor[0]+hlp_scissor[2])st.clip_x1=hlp_scissor[0]+hlp_scissor[2];
		if(st.clip_y0<sy)st.clip_y0=sy;
		if(st.clip_y1>sy+hlp_scissor[3])st.clip_y1=sy+hlp_scissor[3];
	}
	st.attr_q29 = 0;
	/* Vertex y is Q12.4 (control bit 31): 1/16-scanline edge precision instead
	 * of snapping every vertex to a whole scanline. Every triangle this file
	 * emits goes through the same path, so there is no mixed-quantization seam. */
	st.subpix_y = 1;
	OFQ2_SetTriState(&st);
	hlp_fragment_setup(alpha,frag,image,alpha_key);
	hlp_same_state_keep(alpha,image);
}

/* Arm the GPU for a 3D batch: resolve the texture, refresh the projection
 * constants, emit the sticky surface state. Returns 0 if 3D can't run. */
static void
ofgl_prepare_projection(void)
{
	if (ofgl_obj_dirty)
	{
		/* CPU-projection constants for the vert-tri path. */
		ofgl_pc_xs = 0.5f * ofgl_vp_w * ofgl_proj[0];
		ofgl_pc_ys = 0.5f * ofgl_vp_h * ofgl_proj[5];
		ofgl_pc_xc = ofgl_vp_x + 0.5f * ofgl_vp_w - 0.5f;
		ofgl_pc_yc = ofgl_vp_y + 0.5f * ofgl_vp_h - 0.5f;
		ofgl_pc_near = (ofgl_proj[10] != 1.0f)
			? ofgl_proj[14] / (ofgl_proj[10] - 1.0f) : 4.0f;
		if (!(ofgl_pc_near > 0.1f))
		{
			ofgl_pc_near = 4.0f;
		}
		ofgl_pc_near *= ofgl_view_scale;
		ofgl_build_clip_planes();
		ofgl_world_epoch++;
		ofgl_obj_dirty = 0;
	}
}

/* Depth for the view model is cleared behind it, not over the whole screen
 * (3.8 ms of GPU time, more than both clears at the start of the frame). What
 * is cleared so far is one rectangle: growing it clears only what is new, so
 * parts that were drawn already keep their depth. r: x0,y0,x1,y1 in pixels;
 * NULL: everything, for draws whose place is not known. */
static void
hlp_view_clear(const float *r)
{
	int *c = hlp_view_cleared, n[4] = {0, 0, ofgl_fb_width, ofgl_fb_height};

	if (r)
	{
		/* Two pixels of slack; whole 32-byte steps across. */
		n[0] = r[0] < 2 ? 0 : r[0] > n[2] ? n[2] : ((int)r[0] - 2) & ~15;
		n[1] = r[1] < 2 ? 0 : r[1] > n[3] ? n[3] : (int)r[1] - 2;
		n[2] = r[2] > n[2] - 3 ? n[2] : r[2] < 0 ? 0 : ((int)r[2] + 3 + 15) & ~15;
		n[3] = r[3] > n[3] - 3 ? n[3] : r[3] < 0 ? 0 : (int)r[3] + 3;
		if (n[2] > ofgl_fb_width) n[2] = ofgl_fb_width;
		if (n[0] >= n[2] || n[1] >= n[3])
		{
			return;
		}
	}
	if (c[2] > c[0] && c[3] > c[1])
	{
		if (n[0] >= c[0] && n[1] >= c[1] && n[2] <= c[2] && n[3] <= c[3])
		{
			return;
		}
		for (int k = 0; k < 2; k++)
		{
			if (c[k] < n[k]) n[k] = c[k];
			if (c[2 + k] > n[2 + k]) n[2 + k] = c[2 + k];
		}
	}
	else
	{
		c[0] = c[2] = n[0];
		c[1] = c[3] = n[1];
	}
	hlp_raw_flush();
	hlp_model_flush();
	/* Above, below, left and right of what is cleared. */
	const int part[4][4] = {{n[0], n[1], n[2], c[1]}, {n[0], c[3], n[2], n[3]},
		{n[0], c[1], c[0], c[3]}, {c[2], c[1], n[2], c[3]}};
	for (int i = 0; i < 4; i++)
	{
		int w = part[i][2] - part[i][0], h = part[i][3] - part[i][1];
		if (w > 0 && h > 0)
		{
			OFQ2_ClearRect((uint8_t *)ofgl_zbuf + part[i][1] * ofgl_z_major + part[i][0] * OFGL_Z_BYTES,
				ofgl_z_major, w * OFGL_Z_BYTES, h, 0);
			hlp_view_clear_pixels += w * h;
		}
	}
	ofgl_gpu_pending = 1;
	memcpy(c, n, sizeof(n));
}

static int
ofgl_begin3d(const ofq2_texture_t **out_tex, float *out_tw, float *out_th, int client_arrays)
{
	const ofq2_texture_t *tex;
	float tw, th;
	if (hlp_quad_n)
	{
		/* Deferred 2D quads draw first; keep this caller's batch flags. */
		int saved_bounds = ofgl_draw_bounds_valid, saved_world = ofgl_world_draw_valid;
		ofgl_draw_bounds_valid = ofgl_world_draw_valid = 0;
		uint32_t saved_material = hlp_mat_flags; /* 2D quads are never shaded */
		hlp_mat_flags = 0;
		hlp_quad_flush();
		hlp_mat_flags = saved_material;
		ofgl_draw_bounds_valid = saved_bounds;
		ofgl_world_draw_valid = saved_world;
	}
	int bounds = ofgl_draw_bounds_valid;
	int world = ofgl_world_draw_valid;
	ofgl_draw_bounds_valid = ofgl_world_draw_valid = 0;
	ofgl_batch_inside = ofgl_batch_world = 0;

	if (!ofgl_gpu_ok || !ofgl_va_vertex.ptr)
	{
		return 0;
	}

	/* The projection MUST be a perspective frustum: the whole path below
	 * divides by view-space z. A perspective matrix has proj[11] == -1 (and
	 * proj[15] == 0); ortho has proj[11] == 0. R_SetGL2D installs an ortho
	 * projection for the HUD, and any 3D draw issued under it -- or under a
	 * bare glLoadIdentity, mid-way through gl1 rebuilding the matrix -- would
	 * push world coordinates through a meaningless transform and land
	 * arbitrarily large triangles on screen. Refuse instead of guessing. */
	/* Orthographic batches use the same triangle stream via pocket_gl_api. */

	/* Every CPU-prepared, indexed and raw-world GPU draw enters here. */
	/* Acquiring a frame runs the deferred colour clear. A non-byte-uniform
	 * RGB565 clear uses a white SDRAM texture and changes the GPU fetch bank.
	 * Finish that setup BEFORE selecting this draw's texture domain/state;
	 * acquiring inside setup_tri_state would silently undo a fast-memory bind. */
	(void)ofgl_fb();
	ofgl_fb_clear.fb = NULL;
	if (ofgl_view_scale != 1.0f && !hlp_view_rect_known)
	{
		hlp_view_clear(NULL);
	}
	ofgl_ensure_flat_tex();
	if (hlp_lm_begin_shift)
	{
		/* This batch's own surface state is the lit one (pocket_gl_lmunit.inc). */
		hlp_lm_draw = 1;
		HLP_GPU_LightmapIntent(hlp_lm_begin_base, 9u, hlp_lm_begin_shift);
		hlp_lm_begin_shift = 0;
	}

	/* Is this a lightmapped world batch? R_EnableMultitexture is what arms
	 * unit 1 (and it declines when r_fullbright is set), so unit 1's
	 * GL_TEXTURE_2D enable is the honest signal -- gl1 leaves unit 1's client
	 * texcoord array enabled after an mtex batch, so that flag alone isn't. */
	ofgl_lm_cur = NULL;
	ofgl_lm_active = 0;
	if (ofgl_draw_enabled(OFGL_DRAW_LIGHTMAP) &&
		ofgl_tex2d_on[1] && ofgl_va_texcoord_tmu[1].enabled &&
		ofgl_va_texcoord_tmu[1].ptr)
	{
		int block = ofgl_lm_index(ofgl_tex_bound[1]);

		if (block >= 0 && ofgl_lm[block])
		{
			ofgl_lm_cur = ofgl_lm[block];
			ofgl_lm_active = 1;
		}
	}

	/* Bind the currently-bound texture's GPU handle (world surface / skin);
	 * fall back to the flat white texture for untextured draws. The GPU handle
	 * is built lazily on first 3D use, so 2D-only pics never consume fast
	 * texture memory. */
	/* glDisable(GL_TEXTURE_2D) means "vertex colour only": gl1 arms it for
	 * powerup shells, dynamic-light flashes and shadow volumes. The GPU always
	 * samples SOMETHING, so point it at the flat white texture -- modulating
	 * white by the vertex colour reproduces the untextured result. Sampling
	 * the stale bound texture instead painted those effects with whatever
	 * skin happened to be bound. */
	tex = &ofgl_flat_tex;
	ofgl_tex_t *image = hlp_bound_image();
	if (image)
	{
		ofgl_tex_t *ct = image;
		hlp_texture_sample(ct);

		if (!ct->gtex_valid && ct->texels)
		{
			/* fallback lazy build (world textures are built eagerly at upload) */
			if(ct->dynamic){
				if(!hlp_dynamic_fast_bind(ct)){
					uint32_t alpha=HLP_GPU_TexCreateDynamic(&ct->gtex,ct->texels,ct->alpha,ct->w,ct->h);
					if(ct->alpha)((uintptr_t *)ct->alpha)[-1]=alpha;
				}
			}else if(ct->alpha&&OFQ2_Supports(HLP_GPU_CAP_ALPHA_PLANE))
				((uintptr_t *)ct->alpha)[-1]=HLP_GPU_TexCreateAlphaPair(&ct->gtex,ct->texels,ct->alpha,ct->w,ct->h);
			else OFQ2_TexCreate(&ct->gtex, ct->texels, ct->w, ct->h,
				(uint32_t)((size_t)ct->w * (size_t)ct->h * 2));
			ct->gtex_valid = 1;
		}
		if (ct->gtex_valid)
		{
			tex = &ct->gtex;
		}
	}
	/* The size as floats and the reciprocals depend only on the size; keep
	 * them across batches. */
	{
		static unsigned inv_w = ~0u, inv_h = ~0u;
		static float size_w, size_h;
		if (tex->width != inv_w) { inv_w = tex->width; size_w = (float)tex->width; ofgl_inv_tw = 1.0f / size_w; }
		if (tex->height != inv_h) { inv_h = tex->height; size_h = (float)tex->height; ofgl_inv_th = 1.0f / size_h; }
		tw = size_w; th = size_h;
	}

	OFQ2_TexBindDomain(tex);
	ofgl_prepare_projection();
	ofgl_batch_inside = bounds && ofgl_draw_bounds_inside();
	ofgl_batch_world = world && ofgl_world_projection_enabled();
	/* Alpha is resolved from the actual triangle, including nonzero first /
	 * index offsets and independently fading particles within a single draw. */
	ofgl_batch_tex = tex;
	ofgl_batch_alpha = -1;
	if(ofgl_depth_test&&ofgl_depth_mask&&hlp_alpha_test&&image&&image->has_alpha)hlp_frame_has_alpha=1;
	hlp_light_begin();
	hlp_batch_cpu_reason=hlp_cpu_state_of(image);
	if ((!ofgl_blend_on&&!hlp_alpha_test) || hlp_light_active)
	{
		ofgl_setup_tri_state(tex, 255);
		ofgl_batch_alpha = 255;
	}
	/* World fans and studio packets already supply every attribute, even
	 * on their clipped CPU paths. Generic arrays need a fresh vertex cache. */
	if (client_arrays)
	{
		ofgl_prepare_attrs();
		ofgl_vmemo_new_batch();
	}
	ofgl_gpu_slots_valid = 0;
	/* The object matrix survives texture/state changes and CPU triangles.
	 * Its shadow is invalidated by matrix rebuilds and raw model batches. */
	/* ofgl_geometry currently offloads persistent BSP world surfaces only.
	 * Generic/alias indexed vertices must first share an exact projection
	 * convention with their CPU-clipped neighbours before enabling 0x56. */
	ofgl_indexed_geometry = 0;

	*out_tex = tex;
	*out_tw = tw;
	*out_th = th;
	return 1;
}

/* Keep the polygon scratch buffer off the common, unclipped triangle path. */
static void __attribute__((noinline))
ofgl_clipped_tri(const ofgl_cvert_t *a, const ofgl_cvert_t *b,
	const ofgl_cvert_t *c, float tw, float th)
{
	const ofgl_cvert_t *lists[2][OFGL_CLIP_MAX];
	const ofgl_cvert_t *const *poly;
	ofgl_cvert_t pool[OFGL_NPLANE * OFGL_CLIP_MAX + OFGL_CLIP_MAX];
	ofgl_cvert_t *spare = pool + OFGL_NPLANE * OFGL_CLIP_MAX;
	const ofgl_cvert_t *v[OFGL_CLIP_MAX];
	lists[0][0] = a; lists[0][1] = b; lists[0][2] = c;
	int np = ofgl_clip_poly(lists, 3, pool, &poly);
	/* The shared vertex cache keeps its own state: a surviving original that
	 * still needs a projection is projected in a private copy. */
	for (int k = 0; k < np; k++)
	{
		v[k] = poly[k];
		if (!v[k]->projected_valid)
		{
			ofgl_cvert_t *p = (ofgl_cvert_t *)v[k];
			if (p != a && p != b && p != c) ofgl_project_cvert(p);
			else { *spare = *p; ofgl_project_cvert(spare); v[k] = spare++; }
		}
	}
	for (int k = 2; k < np; k++)
	{
		if (ofgl_front_visible(v[0], v[k - 1], v[k]))
		{
			ofgl_emit_ctri(v[0], v[k - 1], v[k], tw, th);
		}
	}
}

static void
ofgl_cached_tri(int i0, int i1, int i2, ofgl_cvert_t *a,
	ofgl_cvert_t *b, ofgl_cvert_t *c, float tw, float th)
{
	/* Wholly offscreen primitives can spill colour into the viewport on
	 * OS30. Reject them here as well as avoiding their attribute/setup work. */
	if ((a->viewcode & b->viewcode & c->viewcode) ||
		(a->clipcode & b->clipcode & c->clipcode))
	{
		return;
	}
	if (ofgl_indexed_geometry &&
		!(a->clipcode | b->clipcode | c->clipcode | a->viewcode | b->viewcode | c->viewcode) &&
		ofgl_geometry_tri(i0, i1, i2, a, b, c, tw, th)) return;
	int clipped = a->clipcode | b->clipcode | c->clipcode;
	/* Inside originals can survive several adjacent triangles: retain their
	 * projection in the shared vertex cache. Outside originals are removed. */
	if (!a->projected_valid && !a->clipcode) ofgl_project_cvert(a);
	if (!b->projected_valid && !b->clipcode) ofgl_project_cvert(b);
	if (!c->projected_valid && !c->clipcode) ofgl_project_cvert(c);
	/* Reject backfaces before fetching UVs, lightmaps and colours. Clipped
	 * triangles need their final screen positions before the winding test. */
	if (!clipped && !ofgl_front_visible(a, b, c))
	{
		return;
	}
	if (!a->attrs_valid) ofgl_fetch_attrs(i0, tw, th, a);
	if (!b->attrs_valid) ofgl_fetch_attrs(i1, tw, th, b);
	if (!c->attrs_valid) ofgl_fetch_attrs(i2, tw, th, c);
	if (!clipped)
	{
		ofgl_emit_ctri(a, b, c, tw, th);
	}
	else if (ofgl_draw_enabled(OFGL_DRAW_CLIPPED))
	{
		ofgl_clipped_tri(a, b, c, tw, th);
	}
}

/* A large batch may put two different indices in the same memo slot. Copy
 * before the next lookup in that case; the usual fan/strip uses cache entries
 * directly, without copying three complete vertices for every triangle. */
static void __attribute__((noinline))
ofgl_colliding_tri(int i0, int i1, int i2, float tw, float th)
{
	ofgl_cvert_t a = *ofgl_cvert(i0);
	ofgl_cvert_t b = *ofgl_cvert(i1);
	ofgl_cvert_t c = *ofgl_cvert(i2);
	ofgl_cached_tri(i0, i1, i2, &a, &b, &c, tw, th);
}

static void
ofgl_tri3d(int i0, int i1, int i2, float tw, float th)
{
	if (!((i0 ^ i1) & (OFGL_VMEMO_N - 1)) ||
		!((i1 ^ i2) & (OFGL_VMEMO_N - 1)) ||
		!((i0 ^ i2) & (OFGL_VMEMO_N - 1)))
	{
		ofgl_colliding_tri(i0, i1, i2, tw, th);
		return;
	}
	ofgl_cvert_t *a = ofgl_cvert(i0);
	ofgl_cvert_t *b = ofgl_cvert(i1);
	ofgl_cvert_t *c = ofgl_cvert(i2);
	ofgl_cached_tri(i0, i1, i2, a, b, c, tw, th);
}

static void __attribute__((noinline))
ofgl_alias_colliding_tri(int i0, int i1, int i2, int x0, int x1, int x2,
	float tw, float th)
{
	ofgl_cvert_t a = *ofgl_alias_cvert(i0, x0);
	ofgl_cvert_t b = *ofgl_alias_cvert(i1, x1);
	ofgl_cvert_t c = *ofgl_alias_cvert(i2, x2);
	ofgl_cached_tri(i0, i1, i2, &a, &b, &c, tw, th);
}

static void
ofgl_alias_tri(int i0, int i1, int i2, const byte *map, int stride,
	float tw, float th)
{
	int x0 = *(const int *)(map + (size_t)i0 * stride);
	int x1 = *(const int *)(map + (size_t)i1 * stride);
	int x2 = *(const int *)(map + (size_t)i2 * stride);
	if (!((x0 ^ x1) & (OFGL_VMEMO_N - 1)) ||
		!((x1 ^ x2) & (OFGL_VMEMO_N - 1)) ||
		!((x0 ^ x2) & (OFGL_VMEMO_N - 1)))
	{
		ofgl_alias_colliding_tri(i0, i1, i2, x0, x1, x2, tw, th);
		return;
	}
	ofgl_cvert_t *a = ofgl_alias_cvert(i0, x0);
	ofgl_cvert_t *b = ofgl_alias_cvert(i1, x1);
	ofgl_cvert_t *c = ofgl_alias_cvert(i2, x2);
	ofgl_cached_tri(i0, i1, i2, a, b, c, tw, th);
}

static void
ofgl_end3d(void)
{
	/* Publish this batch so the GPU rasterises it while the CPU builds the
	 * next one; without a kick the ring only drains when it fills. */
	OFQ2_Kick();
	hlp_mat_flags = 0; /* a material (pocket_gl_fragment.inc) lasts one batch */
}

/* A BSP polygon owns this cache for its whole model lifetime. The immutable
 * positions/UVs stay in the model hunk; only material-sized UVs and sampled
 * light colours need refreshing after a texture or lightmap change. */
#define OFGL_WORLD_VERTS 32
struct ofgl_world_poly_s
{
    /* The header is 64-byte aligned and exactly two cache lines. The first is
     * all that a face needs which is as it was (pocket_gl_quick.inc): its
     * bounds, its words, the lightmap unit's constants for them (q_adds,
     * q_kind: the unit's shift, 0 no record), the light they were made with,
     * the view it was last looked at from and the answer (q_view), and when the
     * GPU last read the words on that way (q_epoch, hlp_epoch16). */
	float center[3], extent[3];
	uint32_t *words; /* follows the header; light indices follow the words */
	float max_st;
	uint32_t q_serial,q_view,q_adds;
	const void *q_plane; /* the face's mplane_t */
	uint16_t q_light[4];
	uint8_t q_styles[4],count,q_kind;
	uint16_t q_epoch;
    /* Second line: what the ordinary way reads as well: the bounds in the view
     * bounds_epoch, what the words were made for, and the lightmap unit's
     * constants as last worked out (HLP_GL_WorldLit), reused while everything
     * they depend on is unchanged. Of lm_cs, lm_ct, base_s and base_t only the
     * sums modulo 65536 count (hlp_lm_adds). */
	unsigned bounds_epoch;
	float bounds_min_z,bounds_max_z;
	uint32_t light_version;
    uint32_t lm_sig,lm_gen,lm_until;
	const float *verts;
    int16_t tex_w,tex_h; /* (int)tw, (int)th of the stored UVs; 0: none */
    uint16_t lm_cs,lm_ct;
    uint16_t base_s,base_t; /* whole-texture rebase subtracted from the stored s/t (texels) */
    uint16_t lm_texnum,spare,lm_bw,lm_bh; /* page, stored size of the texture */
    uint16_t lm_epoch; /* hlp_lm.serial */
    uint16_t fetch_used; /* hlp_epoch16 of the last fetch on the ordinary way, 0: none */
    uint8_t raw_ok,xyz_ok,word_stride,lm_shift;
    int8_t bounds_inside; /* -1 or OFGL_BOUNDS_* bits */
    int8_t lm_block; /* -2 or -1 (ofgl_lm_index) */
    uint8_t fetch; /* OFGL_WORLD_FETCH_* */
    uint8_t offset; /* bytes from the allocation to this header */
};
#define OFGL_WORLD_FETCH_PUBLISHED 1u
#define OFGL_WORLD_FETCH_DISABLED 2u
_Static_assert(sizeof(struct ofgl_world_poly_s)==128,"world poly header: two cache lines");
#define OFGL_WORLD_LIGHT_INDEX(p) ((uint16_t *)((p)->words+(p)->count*6))

/* The allocation a world polygon was built in (OFGL_BuildWorldPoly). */
void *
OFGL_WorldPolyStorage(ofgl_world_poly_t *p)
{
	return p ? (uint8_t *)p - p->offset : NULL;
}

size_t
OFGL_WorldPolyBytes(int count)
{
	return count >= 3 && count <= OFGL_WORLD_VERTS ?
		63 + sizeof(ofgl_world_poly_t) + ((count * (6 * sizeof(uint32_t)+sizeof(uint16_t))+63)&~63u) : 0;
}

ofgl_world_poly_t *
OFGL_BuildWorldPoly(void *storage, const float *verts, int count)
{
	size_t bytes = OFGL_WorldPolyBytes(count);
	if (!storage || !verts || !bytes) return NULL;
	ofgl_world_poly_t *p = (ofgl_world_poly_t *)(((uintptr_t)storage+63u)&~(uintptr_t)63u);
	const unsigned offset = (unsigned)((uint8_t *)p - (uint8_t *)storage);
	memset(p, 0, bytes - offset);
	p->offset = (uint8_t)offset;
    p->words=(uint32_t *)(p+1);
	p->verts = verts;
	p->count = count;
	int wide=ofgl_supports(HLP_GPU_CAP_WIDE);
	p->word_stride=wide?6:5;
	p->raw_ok = 1;
	p->lm_block = -2;
	float lo[3] = {verts[0], verts[1], verts[2]};
	float hi[3] = {verts[0], verts[1], verts[2]};
	for (int i = 0; i < count; i++)
	{
		const float *v = verts + 7 * i;
		int32_t xyz[3] = {0, 0, 0};
		for (int j = 0; j < 3; j++)
		{
			if (v[j] < lo[j]) lo[j] = v[j];
			if (v[j] > hi[j]) hi[j] = v[j];
			/* Legacy cores require exact quarter units. The wide worker uses
			 * a global 1/256-unit grid, shared with CPU-clipped neighbours,
			 * so a BSP seam has one coordinate convention in both paths. */
			float q = v[j] * (wide?256.0f:4.0f);
			if (!ofgl_finite(q) || q < (wide?-2147483520.0f:-32768.0f) || q > (wide?2147483520.0f:32767.0f))
				p->raw_ok = 0;
			else
			{
				xyz[j] = (int32_t)lrintf(q);
				if (!wide && (float)xyz[j] != q) p->raw_ok = 0;
			}
		}
		uint32_t *w=p->words+i*p->word_stride;
		w[0]=i;
		if(wide){w[1]=xyz[0];w[2]=xyz[1];w[3]=xyz[2];}
		else{w[1]=(uint16_t)xyz[0]|((uint32_t)(uint16_t)xyz[1]<<16);w[2]=(uint16_t)xyz[2];}
		int x = (int)(v[5] * OFGL_LM_DIM), y = (int)(v[6] * OFGL_LM_DIM);
		if (x < 0) x = 0; else if (x >= OFGL_LM_DIM) x = OFGL_LM_DIM - 1;
		if (y < 0) y = 0; else if (y >= OFGL_LM_DIM) y = OFGL_LM_DIM - 1;
		OFGL_WORLD_LIGHT_INDEX(p)[i] = y * OFGL_LM_DIM + x;
	}
	for (int j = 0; j < 3; j++)
	{
		p->center[j] = (lo[j] + hi[j]) * 0.5f;
		/* Inflate bounds to cover both float and GPU matrix rounding. */
		p->extent[j] = (hi[j] - lo[j]) * 0.5f + 0.125f + fabsf(p->center[j]) * 0.00001f;
	}
	p->xyz_ok=p->raw_ok;
	return p;
}

int
OFGL_WorldPolysEnabled(void)
{
	return ofgl_world_cv && ofgl_world_cv->value != 0;
}

static ofgl_plane_t ofgl_world_planes[5];
static float ofgl_world_abs[5][3];
static unsigned ofgl_world_prepared;
static ofq2_object_state_t ofgl_world_object;
static int ofgl_world_raw_matrix;
#include "pocket_view_cache.h"
static hlp_view_cache hlp_world_views;
static unsigned hlp_world_bounds_serial;

/* The epoch test is inlined into every caller (once per world surface);
 * only a new projection or modelview takes the call. */
static void __attribute__((noinline)) ofgl_world_prepare_slow(void);
static inline __attribute__((always_inline)) void
ofgl_world_prepare(void)
{
	if (ofgl_world_prepared != ofgl_world_epoch) ofgl_world_prepare_slow();
}

static void __attribute__((noinline))
ofgl_world_prepare_slow(void)
{
	ofgl_world_prepared = ofgl_world_epoch;
	ofgl_geometry_state_ready = 0;
	const float *mv = OFGL_MV;
	for (int i = 0; i < 5; i++)
	{
		ofgl_plane_t p = ofgl_cplane[i];
		/* The viewport planes reject invisible surfaces. Guard-band bounds
		 * below also admit crossing surfaces that the GPU can safely clip. */
		if (i > 0) p.c -= (i < 3 ? OFGL_GUARD_X : OFGL_GUARD_Y) - 1.0f;
		ofgl_plane_t *out = &ofgl_world_planes[i];
		out->a = p.a * mv[0] - p.b * mv[1] - p.c * mv[2];
		out->b = p.a * mv[4] - p.b * mv[5] - p.c * mv[6];
		out->c = p.a * mv[8] - p.b * mv[9] - p.c * mv[10];
		out->e = p.a * mv[12] - p.b * mv[13] - p.c * mv[14] + p.e;
		ofgl_world_abs[i][0] = fabsf(out->a);
		ofgl_world_abs[i][1] = fabsf(out->b);
		ofgl_world_abs[i][2] = fabsf(out->c);
	}
	hlp_world_bounds_serial=HLP_ViewSerial(&hlp_world_views,(const float *)ofgl_world_planes,ofgl_pc_near);

	/* The raw worker divides 2^38 by cw for depth, requiring cw = z*256
	 * for the same independent 2^30/z depth used by CPU triangles. Position
	 * words are world*4, so coefficients are camera*2^22, translations *256.
	 * Fold the fractional viewport scales and half-pixel centres into the
	 * matrix. A 1/32-pixel bias makes the worker's floor approximate the
	 * CPU's nearest Q12.4 rounding. Y's final subtraction rounds upwards. */
	memset(&ofgl_world_object, 0, sizeof(ofgl_world_object));
	ofgl_world_object.xscale = 128;
	ofgl_world_object.yscale = 2048;
	ofgl_world_object.xcenter = (int)floorf(ofgl_pc_xc);
	ofgl_world_object.ycenter = (int)lrintf(ofgl_pc_yc * 16.0f);
	ofgl_world_object.near_clip = (int)ceilf(ofgl_pc_near * 256.0f);
	ofgl_world_object.rows = 3;
	float xb = (ofgl_pc_xc - ofgl_world_object.xcenter + 0.03125f) / 128.0f;
	float yb = (ofgl_world_object.ycenter / 16.0f - ofgl_pc_yc + 0.03125f) / 128.0f;
	ofgl_world_raw_matrix = 1;
	for (int j = 0; j < 4; j++)
	{
		float scale = j == 3 ? 256.0f : 4194304.0f;
		float x = (mv[j * 4] * (ofgl_pc_xs / 128.0f) - mv[j * 4 + 2] * xb) * scale;
		float y = (mv[j * 4 + 1] * (ofgl_pc_ys / 128.0f) - mv[j * 4 + 2] * yb) * scale;
		float z = -mv[j * 4 + 2] * scale;
		if (!ofgl_finite(x) || !ofgl_finite(y) || !ofgl_finite(z) ||
			fabsf(x) > 2147483520.0f || fabsf(y) > 2147483520.0f || fabsf(z) > 2147483520.0f)
		{
			ofgl_world_raw_matrix = 0;
			break;
		}
		ofgl_world_object.matrix[0][j] = (int32_t)lrintf(x);
		ofgl_world_object.matrix[1][j] = (int32_t)lrintf(y);
		ofgl_world_object.matrix[2][j] = (int32_t)lrintf(z);
	}
}

/* The convention also covers generic buffered world draws: flowing,
 * translucent, unlightmapped and oversized BSP polygons can share an edge with
 * a raw GPU surface. Attributes and CPU-generated clip intersections stay live. */
static int
ofgl_world_projection_enabled(void)
{
	if (!ofgl_geometry_cv || !ofgl_geometry_cv->value ||
		!ofgl_supports(OFQ2_CAP_GEOMETRY) || ofgl_depth_scale != 1.0f) return 0;
	ofgl_world_prepare();
	return ofgl_world_raw_matrix;
}

static int
ofgl_geometry_tri(int i0, int i1, int i2, ofgl_cvert_t *a,
	ofgl_cvert_t *b, ofgl_cvert_t *c, float tw, float th)
{
	int indices[3] = {i0, i1, i2};
	ofgl_cvert_t *verts[3] = {a, b, c};
	/* Reject backfaces before uploading their attributes. With positive Z,
	 * this homogeneous determinant has the screen-space winding sign but
	 * needs no perspective divides or viewport projections. */
	if (ofgl_cull_on)
	{
		float bx = b->x * a->z - a->x * b->z;
		float by = b->y * a->z - a->y * b->z;
		float cx = c->x * a->z - a->x * c->z;
		float cy = c->y * a->z - a->y * c->z;
		float area = (bx * cy - cx * by) * (ofgl_pc_xs * ofgl_pc_ys);
		int positive = (ofgl_cull_face == GL_FRONT) == (ofgl_front_face == GL_CCW);
		if (positive ? area <= 0.0f : area >= 0.0f) return 1;
	}
	if (!((i0 ^ i1) & 31) || !((i1 ^ i2) & 31) || !((i0 ^ i2) & 31)) return 0;
	ofgl_world_prepare();
	uint32_t uploads[3 * 8];
	unsigned count = 0;
	float xb = (ofgl_pc_xc - ofgl_world_object.xcenter + 0.03125f) / 128.0f;
	float yb = (ofgl_world_object.ycenter / 16.0f - ofgl_pc_yc + 0.03125f) / 128.0f;
	for (int k = 0; k < 3; k++)
	{
		unsigned slot = indices[k] & 31;
		if ((ofgl_gpu_slots_valid & (1u << slot)) && ofgl_gpu_slots[slot] == indices[k]) continue;
		ofgl_cvert_t *v = verts[k];
		if (!v->attrs_valid) ofgl_fetch_attrs(indices[k], tw, th, v);
		/* zi=256/z is fixed in this cache. The separate depth remains exact,
		 * including the weapon depth-range hack. Limit all derived attributes
		 * to the same magnitude allowed by the CPU's per-triangle scaling. */
		float maxst = fmaxf(1.0f, fmaxf(fabsf(v->s), fabsf(v->t)));
		if (!ofgl_finite(maxst) || !ofgl_finite(v->z) ||
			v->z < 16.0f || v->z < maxst / 32.0f || v->z > 4096.0f || maxst > 32767.0f) return 0;
		float x = (v->x * (ofgl_pc_xs / 128.0f) + v->z * xb) * 256.0f;
		float y = (-v->y * (ofgl_pc_ys / 128.0f) + v->z * yb) * 256.0f;
		if (!ofgl_finite(x) || !ofgl_finite(y) ||
			fabsf(x) > 2147483520.0f || fabsf(y) > 2147483520.0f) return 0;
		float depth = (1.0f / v->z) * (1073741824.0f * ofgl_depth_scale);
		if (depth < 1.0f) depth = 1.0f;
		else if (depth > 2147483520.0f) depth = 2147483520.0f;
		uint32_t *w = uploads + count++ * 8;
		w[0] = slot;
		w[1] = (uint32_t)(int32_t)lrintf(x);
		w[2] = (uint32_t)(int32_t)lrintf(y);
		w[3] = (uint32_t)(int32_t)lrintf(v->z * 256.0f);
		w[4] = (uint32_t)(int32_t)lrintf(v->s * 65536.0f);
		w[5] = (uint32_t)(int32_t)lrintf(v->t * 65536.0f);
		w[6] = v->rgb;
		w[7] = (uint32_t)(int32_t)lrintf(depth);
	}
	unsigned cull = ofgl_cull_on ?
		((ofgl_cull_face == GL_FRONT) == (ofgl_front_face == GL_CCW) ? 1u : 2u) : 0u;
	uint32_t triangle = (i0 & 31) | ((i1 & 31) << 5) | ((i2 & 31) << 10) | (cull << 15);
	if (!ofgl_geometry_state_ready)
	{
		if (!OFQ2_SetObjectState(&ofgl_world_object)) return 0;
		ofgl_geometry_state_ready = 1;
	}
	if (!OFQ2_DrawClipIndexed(uploads, count, triangle)) return 0;
	for (int k = 0; k < 3; k++)
	{
		unsigned slot = indices[k] & 31;
		ofgl_gpu_slots_valid |= 1u << slot;
		ofgl_gpu_slots[slot] = indices[k];
	}
	return 1;
}

/* -1 = wholly outside; otherwise bits describe safe containment. A face
 * crossing the viewport can still be transformed entirely by the GPU when
 * its projected bounds fit the walker's guard band (not just int16 x/y):
 * ofgl_band_far says which of the two, see OFGL_BAND_NEAR. */
#define OFGL_BOUNDS_VIEW 1
#define OFGL_BOUNDS_GUARD 2
/* Also inside the narrow band. A face drawn in two passes (texture, then
 * light where the depth is equal) must take the same way both times, or the
 * light misses pixels. How far a texture may stretch decides the way as well
 * (ofgl_world_precision) and differs between the passes; only a face that
 * reaches into the wide band comes near enough for that to matter. */
#define OFGL_BOUNDS_NARROW 4
/* Keep the compiler from fusing a product into a later addition: the result
 * must round exactly as the separate multiply and add always did. */
#define OFGL_OPAQUE_F(x) __asm__("" : "+f"(x))
static int
ofgl_box_bounds(const float center[3], const float extent[3], float *min_z, float *max_z)
{
	/* The five plane distances are independent. All of them, and every test,
	 * are evaluated before the single decision, without branches, so the
	 * in-order FPU overlaps the chains (before, each plane's test waited for
	 * its whole chain). Each value uses the operations the original source
	 * compiled to -- b*y, then fused a*x and c*z, then +e; the radius fused the
	 * same way -- spelled out, so every result and decision is unchanged. A
	 * rejected box leaves min_z/max_z untouched when plane 0 rejects it, as
	 * before. */
	const float cx = center[0], cy = center[1], cz = center[2];
	const float ex = extent[0], ey = extent[1], ez = extent[2];
	float dpr[5], dmr[5];
	for (int i = 0; i < 5; i++)
	{
		const ofgl_plane_t *p = &ofgl_world_planes[i];
		float d = p->b * cy;
		OFGL_OPAQUE_F(d);
		d = __builtin_fmaf(p->a, cx, d);
		d = __builtin_fmaf(p->c, cz, d);
		d = d + p->e;
		float r = ofgl_world_abs[i][1] * ey;
		OFGL_OPAQUE_F(r);
		r = __builtin_fmaf(ofgl_world_abs[i][0], ex, r);
		r = __builtin_fmaf(ofgl_world_abs[i][2], ez, r);
		dpr[i] = d + r;
		dmr[i] = d - r;
	}
	const float near_z = dmr[0] + ofgl_pc_near;
	const float far_z = dpr[0] + ofgl_pc_near;
	const float band = __builtin_fminf(__builtin_fmaf(near_z, OFGL_BAND_SLOPE, OFGL_BAND_NEAR), ofgl_band_far);
	const float nx = (OFGL_GUARD_X - 2) * near_z, ny = (OFGL_GUARD_Y - 2) * near_z;
	float gx = __builtin_fmaxf(band, OFGL_GUARD_X - 2) * near_z;
	float gy = __builtin_fmaxf(band, OFGL_GUARD_Y - 2) * near_z;
	OFGL_OPAQUE_F(gx);
	OFGL_OPAQUE_F(gy);
	int out = (dpr[1] < 0.0f) | (dpr[2] < 0.0f) | (dpr[3] < 0.0f) | (dpr[4] < 0.0f);
	int view = (dmr[1] < 0.0f) | (dmr[2] < 0.0f) | (dmr[3] < 0.0f) | (dmr[4] < 0.0f);
	int guard = (dmr[1] + gx < 0.0f) | (dmr[2] + gx < 0.0f) |
		(dmr[3] + gy < 0.0f) | (dmr[4] + gy < 0.0f);
	int wide = (dmr[1] + nx < 0.0f) | (dmr[2] + nx < 0.0f) |
		(dmr[3] + ny < 0.0f) | (dmr[4] + ny < 0.0f);
	if (dpr[0] < 0.0f) return -1;
	*min_z = near_z;
	*max_z = far_z;
	if (out) return -1;
	if (dmr[0] < 0.0f) return 0;
	return (view ? 0 : OFGL_BOUNDS_VIEW) | (guard ? 0 : OFGL_BOUNDS_GUARD) | (wide ? 0 : OFGL_BOUNDS_NARROW);
}

static int
ofgl_world_bounds(ofgl_world_poly_t *poly, float *min_z, float *max_z)
{
	if(!hlp_world_bounds_serial||poly->bounds_epoch!=hlp_world_bounds_serial){
		poly->bounds_min_z=poly->bounds_max_z=0;
		poly->bounds_inside=ofgl_box_bounds(poly->center,poly->extent,
			&poly->bounds_min_z,&poly->bounds_max_z);
		poly->bounds_epoch=hlp_world_bounds_serial;
	}
	*min_z=poly->bounds_min_z;*max_z=poly->bounds_max_z;
	return poly->bounds_inside;
}

int HLP_GL_CullBrushBounds(const float mins[3],const float maxs[3])
{
	/* Xash only applies its world-space frustum to static brush entities.
	 * Cull moving brushes in their current model space before texture chains,
	 * lightmap passes and GPU-cache lookup are built for invisible faces. */
	ofgl_prepare_projection();
	ofgl_world_prepare();
	float center[3],extent[3],minz,maxz;
	for(int k=0;k<3;k++){
		center[k]=(mins[k]+maxs[k])*0.5f;
		extent[k]=(maxs[k]-mins[k])*0.5f+0.25f+fabsf(center[k])*0.00002f;
	}
	return ofgl_box_bounds(center,extent,&minz,&maxz)<0;
}

static int
ofgl_draw_bounds_inside(void)
{
	float min_z, max_z;
	ofgl_world_prepare();
	int bounds=ofgl_box_bounds(ofgl_draw_center, ofgl_draw_extent, &min_z, &max_z);
	return bounds>=0 && (bounds&OFGL_BOUNDS_VIEW);
}

/* cw is the bounded positive 24.8 depth accepted by the raw worker. Start
 * with the hardware floating-point divider, then correct to the exact integer
 * quotient. This avoids the RV32 software 64-bit division without changing a
 * bit of the worker's depth or screen-coordinate convention. */
static uint32_t
ofgl_world_depth(uint32_t cw)
{
	const uint64_t numerator = UINT64_C(1) << 38;
	uint32_t q = (uint32_t)(0x1p38f / (float)cw);
	uint64_t product = (uint64_t)q * cw;
	while (product > numerator)
	{
		--q;
		product -= cw;
	}
	while (numerator - product >= cw)
	{
		++q;
		product += cw;
	}
	return q;
}

/* Original BSP vertices on a GPU/CPU shared edge need identical screen
 * coordinates and independent depth. Match the worker's fixed matrix and
 * reciprocal here, while retaining float camera coordinates for CPU clipping.
 * A fully contained raw polygon's shared edge cannot itself be clipped; newly
 * generated intersections remain on the established CPU clip/projection path.
 * Test each vertex independently. The wide worker retains all reciprocal bits
 * for screen projection and also handles fractional/distant BSP positions. */
static int
ofgl_world_project_original(const float xyz[3], ofgl_cvert_t *v)
{
	int32_t q[3], cam[3];
	int wide=ofgl_supports(HLP_GPU_CAP_WIDE);
	if (!(v->z >= 16.0f && v->z <= (wide?16384.0f:4096.0f))) return 0;
	for (int j = 0; j < 3; j++)
	{
		float f = xyz[j] * (wide?256.0f:4.0f);
		if (!ofgl_finite(f) || f < (wide?-2147483520.0f:-32768.0f) || f > (wide?2147483520.0f:32767.0f)) return 0;
		q[j] = wide?(int32_t)lrintf(f):(int32_t)f;
		if (!wide && (float)q[j] != f) return 0;
	}
	for (int row = 0; row < 3; row++)
	{
		uint64_t sum = 0;
		for (int j = 0; j < 3; j++)
			sum += (int64_t)ofgl_world_object.matrix[row][j] * q[j];
		/* Unsigned addition reproduces RTL wrapping without C overflow. */
		cam[row] = (int32_t)((uint32_t)((int64_t)sum >> (wide?22:16)) +
			(uint32_t)ofgl_world_object.matrix[row][3]);
	}
	if (cam[2] < 4096 || cam[2] > (wide?4194304:1048576) ||
		cam[2] < ofgl_world_object.near_clip) return 0;
	uint32_t depth = ofgl_world_depth((uint32_t)cam[2]);
	uint32_t zi = wide?depth:depth>>6;
	int32_t rx = (int32_t)(((int64_t)cam[0] * zi) >> (wide?22:16));
	int32_t ry = (int32_t)(((int64_t)cam[1] * zi) >> (wide?22:16));
	int64_t px = (int64_t)ofgl_world_object.xcenter * 16 +
		(((int64_t)ofgl_world_object.xscale * rx) >> 12);
	int64_t py = (int64_t)ofgl_world_object.ycenter -
		(((int64_t)ofgl_world_object.yscale * ry) >> 16);
	/* Preserve the CPU clipper outside the representable screen coordinates. */
	if (px < -32752 || px > 32752 || py < -32752 || py > 32752) return 0;
	v->px = (int16_t)px;
	v->py = (int16_t)py;
	v->sx = (float)px * (1.0f / 16.0f);
	v->sy = (float)py * (1.0f / 16.0f);
	v->iw = 1.0f / v->z;
	v->depth = (int32_t)depth;
	v->projected_valid = 1;
	return 1;
}

/* HLP_GPU_ReadEpoch for the 16-bit fields of a polygon, never 0. After 65,535
 * epochs a number comes back: one wait too many then. */
static inline uint16_t hlp_epoch16(void)
{
    const uint16_t epoch=(uint16_t)HLP_GPU_ReadEpoch();
    return epoch?epoch:1u;
}
static void hlp_world_write_barrier(ofgl_world_poly_t *p)
{
    p->q_kind=0;
    if(p->fetch_used){
        const uint16_t epoch=hlp_epoch16();
        if(p->fetch_used==epoch||p->q_epoch==epoch)OFQ2_Finish();
        p->fetch_used=0;
        /* Changing atlas/material records retain inline commands after their
         * first mutation, avoiding repeated DMA lifetime barriers. */
        p->fetch|=OFGL_WORLD_FETCH_DISABLED;
    }
    p->fetch&=~OFGL_WORLD_FETCH_PUBLISHED;
}

/* Out of line: OFGL_DrawWorldPolys lives in the small fast-text region. */
static __attribute__((noinline)) void hlp_world_submit_fans_lit(const hlp_wide_fan_t *fans,const uint32_t *adds,
    ofgl_world_poly_t *const *polys,unsigned count,unsigned cull)
{
    if(!HLP_GPU_DrawWideFansLit(fans,adds,count,cull))__builtin_trap();
    const uint16_t epoch=hlp_epoch16();
    for(unsigned i=0;i<count;i++)if(fans[i].fetch==1)polys[i]->fetch_used=epoch; /* 2: q_epoch says it */
}
static void hlp_world_submit_fans(const hlp_wide_fan_t *fans,
    ofgl_world_poly_t *const *polys,unsigned count,unsigned cull)
{
    if(!HLP_GPU_DrawWideFans(fans,count,cull))__builtin_trap();
    const uint16_t epoch=hlp_epoch16();
    /* Tag after emission: another source's write barrier may have drained
     * prior GPU work while this local CPU batch was still being collected. */
    for(unsigned i=0;i<count;i++)if(fans[i].fetch)polys[i]->fetch_used=epoch;
}

/* Material state is constant for a whole OFGL_DrawWorldPolys batch: the
 * texture size and the lightmap block/colour version are resolved once per
 * batch, and a face only pays when its cached words are stale. */
static void __attribute__((noinline))
ofgl_world_material_uv(ofgl_world_poly_t *p, float tw, float th)
{
        hlp_world_write_barrier(p);
		p->raw_ok=p->xyz_ok;
		/* (int)tw, (int)th as 16 bits: a size that does not fit never matches again, which only repeats this */
		p->tex_w = (int16_t)(int)tw; p->tex_h = (int16_t)(int)th;
		float bs = p->verts[3], bt = p->verts[4];
		for (int i = 1; i < p->count; i++)
		{
			if (p->verts[i * 7 + 3] < bs) bs = p->verts[i * 7 + 3];
			if (p->verts[i * 7 + 4] < bt) bt = p->verts[i * 7 + 4];
		}
		bs = floorf(bs) * tw; bt = floorf(bt) * th;
		p->base_s = (uint16_t)(int)bs; p->base_t = (uint16_t)(int)bt;
		p->max_st = 1.0f;
		for (int i = 0; i < p->count; i++)
		{
			float s = p->verts[i * 7 + 3] * tw - bs;
			float t = p->verts[i * 7 + 4] * th - bt;
			if (!ofgl_finite(s) || !ofgl_finite(t) || s < 0 || t < 0 || s > 32767 || t > 32767)
			{
				p->raw_ok = 0;
				continue;
			}
			p->words[(i+1)*p->word_stride-2] = (uint32_t)(int32_t)lrintf(s * 65536.0f);
			p->words[(i+1)*p->word_stride-1] = (uint32_t)(int32_t)lrintf(t * 65536.0f);
			if (s > p->max_st) p->max_st = s;
			if (t > p->max_st) p->max_st = t;
		}
}

static void __attribute__((noinline))
ofgl_world_material_light(ofgl_world_poly_t *p, int block, uint32_t version, uint16_t colour)
{
        hlp_world_write_barrier(p);
		p->lm_block = block; p->light_version = version;
		for (int i = 0; i < p->count; i++)
		{
			uint16_t rgb = block >= 0 ? ofgl_lm_cur[OFGL_WORLD_LIGHT_INDEX(p)[i]] : colour;
			unsigned k=i*p->word_stride+(p->word_stride==6?0:2);
			p->words[k] = (p->words[k] & 65535u) | ((uint32_t)rgb << 16);
		}
}

typedef struct { int tw, th, block; uint32_t version; uint16_t colour; } ofgl_world_material_t;
static inline void
ofgl_world_material_state(ofgl_world_material_t *m, float tw, float th)
{
	m->tw = (int)tw; m->th = (int)th;
	m->block = ofgl_lm_active ? ofgl_lm_index(ofgl_tex_bound[1]) : -1;
	m->colour = 0xffff;
	if (m->block < 0 && !(ofgl_tex2d_enabled && ofgl_texenv_mode(0) == GL_REPLACE))
	{
		m->colour = ofgl_rgba_to_565(((uint32_t)(ofgl_cur_color[0] * 255.0f) & 255) |
			(((uint32_t)(ofgl_cur_color[1] * 255.0f) & 255) << 8) |
			(((uint32_t)(ofgl_cur_color[2] * 255.0f) & 255) << 16));
	}
	m->version = m->block >= 0 ? ofgl_lm_version[m->block] : m->colour;
}

static inline void
ofgl_world_material(ofgl_world_poly_t *p, float tw, float th, const ofgl_world_material_t *m)
{
	if (p->tex_w != m->tw || p->tex_h != m->th) ofgl_world_material_uv(p, tw, th);
	if (p->lm_block != m->block || p->light_version != m->version)
		ofgl_world_material_light(p, m->block, m->version, m->colour);
}

/* The worker's fixed reciprocal must retain enough UV precision before its
 * common attribute normalization and plane setup. Large texture spans or
 * steep depth ratios keep the adaptive CPU attribute path. */
static int
ofgl_world_precision(float max_st, float min_z, float max_z)
{
	float span = max_st + 1.0f;
	return span * span * max_z <= 262144.0f * min_z;
}

#include "pocket_gl_lmunit.inc"
#include "pocket_gl_near.inc"

/* A face that the geometry worker cannot take, triangle by triangle, in any
 * GL state. Out of line: OFGL_DrawWorldPolys lives in the small fast-text
 * region, and nearly all of these faces go the way of pocket_gl_near.inc. */
static __attribute__((noinline)) void
hlp_world_cpu_face(ofgl_world_poly_t *p,int inside,float tw,float th,int lit,int cs,int ct)
{
	ofgl_array_t saved = ofgl_va_vertex;
	ofgl_va_vertex.ptr = (const uint8_t *)p->verts;
	ofgl_va_vertex.size = 3; ofgl_va_vertex.stride = 7 * sizeof(float);
	ofgl_cvert_t verts[OFGL_WORLD_VERTS];
	for (int i = 0; i < p->count; i++)
	{
		const float *v = ofgl_fetch_position(i, &verts[i]);
		if (ofgl_batch_world) ofgl_world_project_original(v, &verts[i]);
		/* The inflated surface bounds already prove every vertex lies
		 * inside all clip planes. Reuse that result on CPU-only cores. */
		if (inside&OFGL_BOUNDS_VIEW) verts[i].clipcode = verts[i].viewcode = 0;
		else ofgl_classify_cvert(&verts[i]);
		verts[i].s = p->verts[i * 7 + 3] * tw;
		verts[i].t = p->verts[i * 7 + 4] * th;
		verts[i].rgb = p->words[i * p->word_stride + (p->word_stride==6?0:2)] >> 16;
		verts[i].a = (ofgl_lm_active ||
			(ofgl_tex2d_enabled && ofgl_texenv_mode(0) == GL_REPLACE)) ? 255 :
			(uint8_t)(ofgl_cur_color[3] * 255.0f + 0.5f);
		verts[i].attrs_valid = 1;
	}
	/* CPU-clipped triangles rebase their coordinates one by one:
	 * ofgl_emit_ctri adds each triangle's base to these face constants. */
	if(lit){hlp_lm_tri=1;hlp_lm_cs=cs;hlp_lm_ct=ct;}
	for (int i = 1; i + 1 < p->count; i++)
		ofgl_cached_tri(0, i, i + 1, &verts[0], &verts[i], &verts[i + 1], tw, th);
	hlp_lm_tri=0;
	ofgl_va_vertex = saved;
}

OF_FASTTEXT void
OFGL_DrawWorldPolys(ofgl_world_poly_t *const *polys, int count)
{
	/* Per-face lightmap constants of this batch (hlp_world_flush_pending), or
	 * NULL. Consumed here: nested flushes below draw ordinary batches. */
	const hlp_lm_rec *lit=hlp_world_lit_draw;
	hlp_world_lit_draw=NULL;
	hlp_world_flush();
	const ofq2_texture_t *tex;
	float tw, th;
	if (count < 1 || !ofgl_draw_enabled(OFGL_DRAW_INDEXED)) return;
	/* Texture chains contain many faces outside the viewport. Reject a
	 * cached single face before preparing texture, fragment and array state.
	 * A changed camera must first refresh its projection in begin3d. */
	float first_min_z=0,first_max_z=0;
	/* (one that came by the short way was looked at in this view) */
	int first_inside=0,first_bounds_valid=count==1&&!ofgl_obj_dirty&&!(lit&&(lit[0].on&HLP_LM_QUICK));
	if(first_bounds_valid){
		ofgl_world_prepare();
		first_inside=ofgl_world_bounds(polys[0],&first_min_z,&first_max_z);
		if(first_inside<0)return;
	}
	OFGL_SetWorldDraw(1);
	/* begin3d arms the surface state: for lit faces when the batch starts with one. */
	int lit_now=lit?lit[0].on&7:0;
	hlp_lm_begin_shift=(unsigned)lit_now;hlp_lm_begin_base=hlp_lm.base;
	if (!ofgl_begin3d(&tex, &tw, &th, 0)) {hlp_lm_begin_shift=0;hlp_lm_draw=0;HLP_GPU_LightmapIntent(0,0,0);return;}
	if(lit)hlp_lm_sync(); /* changed luxels first, in stream order */
	if(lit_now)hlp_gc_stat[17]++;
	ofgl_world_prepare();
	ofgl_indexed_geometry = 0;
	ofgl_cvert_t opaque={.rgb=65535,.a=(ofgl_lm_active ||
		(ofgl_tex2d_enabled&&ofgl_texenv_mode(0)==GL_REPLACE))?255:(uint8_t)(ofgl_cur_color[3]*255.0f+0.5f)};
	if(hlp_alpha_discard(&opaque,&opaque,&opaque)){hlp_lm_draw=0;HLP_GPU_LightmapIntent(0,0,0);ofgl_end3d();return;}
	unsigned multiply=hlp_fragment_enabled()&&hlp_fragment_blend_mode()>=3;
	ofgl_world_material_t material;
	ofgl_world_material_state(&material, tw, th);
	/* A constant glColor (kRenderTransColor and other render-colour brush
	 * entities) changes every vertex word of a face drawn in another colour
	 * as well, which ends its SDRAM fetch and can drain the GPU. The material
	 * shader tints instead: the words stay white. Not for the lightmap pass
	 * (multiply: its words never change) or the CPU rasterizer. */
	if(material.block<0&&material.colour!=0xffff&&!multiply&&!hlp_light_active&&
	   !hlp_batch_cpu_reason&&hlp_fragment_enabled()&&hlp_shader_on()){
		hlp_mat_flags=HLP_SHADER_TINT;hlp_mat_tint=material.colour;
		material.colour=0xffff;material.version=0xffff;
		ofgl_batch_alpha=-1; /* the next surface state carries the program */
	}
	int geometry = ofgl_batch_world && hlp_gpu_offset_supported() && !hlp_cpu_required(&opaque,&opaque,&opaque) &&
		(!ofgl_blend_on||hlp_light_active||multiply||hlp_alpha_enabled());
	if(geometry){
		int alpha=(ofgl_blend_on||hlp_alpha_test)?opaque.a:255;
		if(alpha!=ofgl_batch_alpha){
			ofgl_setup_tri_state(tex,alpha);
			ofgl_batch_alpha=alpha;
		}
	}
	unsigned cull = ofgl_cull_on ?
		((ofgl_cull_face == GL_FRONT) == (ofgl_front_face == GL_CCW) ? 1u : 2u) : 0u;
	const unsigned fetch_ok = ofgl_supports(HLP_GPU_CAP_FETCH) && hlp_fetch_cv->value;
	/* Bias/offset state changes only on CPU triangles: re-arm after those. */
	int offset_ready = 0;
	int near=-1; /* hlp_near_plain, asked at the first face that needs it */
	hlp_wide_fan_t fans[8];ofgl_world_poly_t *fan_polys[8];unsigned fan_count=0;
	uint32_t fan_adds[8];
	/* Is the batch what the records of pocket_gl_quick.inc suppose? Then
	 * nothing has to be asked of a face that came that way. */
	int quick=geometry&&fetch_ok&&!hlp_light_active&&material.block==-1&&material.version==0xffffu;
	for (int n = 0; n < count; n++)
	{
		ofgl_world_poly_t *p = polys[n];
		float min_z = first_min_z, max_z = first_max_z;
		const int on=lit?lit[n].on:0,want_lit=on&7,straight=quick&&(on&HLP_LM_QUICK);
		int inside=0;
		if(!straight){
		inside = first_bounds_valid ? first_inside : ofgl_world_bounds(p, &min_z, &max_z);
		if (inside < 0) continue;
		ofgl_world_material(p, tw, th, &material);
		}
		if(want_lit!=lit_now){
			/* Lit and ordinary faces differ in the surface state (port-B
			 * flag) and in the unit's enable, page and block faces in the
			 * unit's shift: end the run, re-arm. */
			if(fan_count){
				if(lit_now)hlp_world_submit_fans_lit(fans,fan_adds,fan_polys,fan_count,cull);
				else hlp_world_submit_fans(fans,fan_polys,fan_count,cull);
				fan_count=0;
			}
			hlp_lm_mode(want_lit,lit_now,tex);lit_now=want_lit;offset_ready=0;
		}
		if(straight){
			if(!offset_ready){hlp_gpu_offset_setup();offset_ready=1;}
			if(!ofgl_geometry_state_ready&&!OFQ2_SetObjectState(&ofgl_world_object)){quick=0;n--;continue;}
			ofgl_geometry_state_ready=1;ofgl_gpu_pending=1;hlp_geometry_triangles+=p->count-2;
			fan_polys[fan_count]=p;fan_adds[fan_count]=(uint32_t)lit[n].cs;
			fans[fan_count++]=(hlp_wide_fan_t){p->words,p->count,2};
			if(fan_count==8){hlp_world_submit_fans_lit(fans,fan_adds,fan_polys,fan_count,cull);fan_count=0;}
			continue;
		}
		/* the face's own constants, before the rebase */
		const int lit_cs=!lit?0:(on&HLP_LM_QUICK)?p->lm_cs:lit[n].cs,lit_ct=!lit?0:(on&HLP_LM_QUICK)?p->lm_ct:lit[n].ct;
		/* The raw path has fixed zi=256/z. Bound s*zi and t*zi below the
		 * derive saturation threshold. Near/guard-crossing faces retain CPU
		 * clipping; ordinary viewport crossings stay on the geometry worker. */
		unsigned reason = !geometry ? 1 : !(inside&(want_lit?OFGL_BOUNDS_GUARD:OFGL_BOUNDS_NARROW)) ? 2 :
			!p->xyz_ok ? 3 : !p->raw_ok ? 4 : min_z < 16.0f ? 5 : max_z > (p->word_stride==6?16384.0f:4096.0f) ? 6 :
			min_z < p->max_st / 32.0f ? 7 : !ofgl_world_precision(p->max_st, min_z, max_z) ? 8 : 0;
		/* A clipped/unsupported triangle may have restored constant bias. */
		if(!reason&&!offset_ready){hlp_gpu_offset_setup();offset_ready=1;}
		if(!reason&&p->word_stride==6&&
		   (ofgl_geometry_state_ready||OFQ2_SetObjectState(&ofgl_world_object))){
            unsigned fetch=fetch_ok&&!(p->fetch&OFGL_WORLD_FETCH_DISABLED);
            if(fetch){
                if(!(p->fetch&OFGL_WORLD_FETCH_PUBLISHED)){OFQ2_CacheClean(p->words,p->count*24);p->fetch|=OFGL_WORLD_FETCH_PUBLISHED;}
            }
#ifdef HLP_LM_CELLS
			if(lit_now){ /* one fan per submission, its cell label in front */
				if(fan_count){hlp_world_submit_fans_lit(fans,fan_adds,fan_polys,fan_count,cull);fan_count=0;}
				hlp_lm_cell_label(&lit[n]);HLP_GPU_LightmapTag(0xda000000u|lit[n].tpp);
			}
#endif
            fan_polys[fan_count]=p;
			if(lit_now)fan_adds[fan_count]=hlp_lm_adds(lit_cs,lit_ct,p->base_s,p->base_t);
			fans[fan_count++]=(hlp_wide_fan_t){p->words,p->count,fetch};
			ofgl_geometry_state_ready=1;ofgl_gpu_pending=1;hlp_geometry_triangles+=p->count-2;
			if(hlp_light_active)hlp_light_damage_bounds(p->center,p->extent,min_z,max_z);
			if(fan_count==8){
				if(lit_now)hlp_world_submit_fans_lit(fans,fan_adds,fan_polys,fan_count,cull);
				else hlp_world_submit_fans(fans,fan_polys,fan_count,cull);
				fan_count=0;
			}
			continue;
		}
		if(fan_count){
			if(lit_now)hlp_world_submit_fans_lit(fans,fan_adds,fan_polys,fan_count,cull);
			else hlp_world_submit_fans(fans,fan_polys,fan_count,cull);
			fan_count=0;
		}
#ifdef HLP_LM_CELLS
		if(lit_now){hlp_lm_cell_label(&lit[n]);HLP_GPU_LightmapTag(0xda000000u|((reason?8u|reason:15u)<<20)|lit[n].tpp);}
#endif
		/* A lit face's own fan: its constants directly in front of it. */
		if(!reason&&lit_now)HLP_GPU_LightmapFace(hlp_lm_adds(lit_cs,lit_ct,p->base_s,p->base_t));
		if (!reason &&
			(ofgl_geometry_state_ready || OFQ2_SetObjectState(&ofgl_world_object)) &&
			(p->word_stride==6?HLP_GPU_DrawWideFan(p->words,p->count,cull):OFQ2_DrawGeometryFan(p->words,p->count,cull)))
		{
			/* Matrix state survives both fan and CPU triangle commands.
			 * All surfaces in this batch share it; compare/arm only once. */
			ofgl_geometry_state_ready = 1;
			ofgl_gpu_pending=1;hlp_geometry_triangles+=p->count-2;
			if(hlp_light_active)hlp_light_damage_bounds(p->center,p->extent,min_z,max_z);
			continue;
		}
		hlp_world_cpu_reason[reason]++;
		if(near<0)near=geometry&&hlp_near_plain(tw,th,opaque.a);
		if(near&&p->word_stride==6&&p->xyz_ok){
#ifdef HLP_CHECK_WORK
			hlp_near_noted[0]=hlp_near_noted[1]=0;hlp_near_noting=1;
			hlp_world_cpu_face(p,inside,tw,th,lit_now,lit_cs,lit_ct);
			hlp_near_noting=0;
			hlp_near_face(p,inside&OFGL_BOUNDS_VIEW,lit_now,lit_cs,lit_ct);
			hlp_near_compare("face",p->count);
			continue;
#endif
			/* (leaves the offset as the worker's faces have it) */
			hlp_near_face(p,inside&OFGL_BOUNDS_VIEW,lit_now,lit_cs,lit_ct);
			continue;
		}
		offset_ready=0;
		hlp_world_cpu_face(p,inside,tw,th,lit_now,lit_cs,lit_ct);
	}
	if(fan_count){
		if(lit_now)hlp_world_submit_fans_lit(fans,fan_adds,fan_polys,fan_count,cull);
		else hlp_world_submit_fans(fans,fan_polys,fan_count,cull);
	}
	/* The unit stays armed for the next lit batch; the first surface state
	 * without the port-B flag switches it off (OFQ2_SetTriState). */
	hlp_lm_draw=0;HLP_GPU_LightmapIntent(0,0,0);
	ofgl_end3d();
}

/* Stream 3D triangles (vtx size 3). idx==NULL => sequential (glDrawArrays). */
static int hlp_gl_array_geometry(const GLushort *idx,int count,float tw,float th);
static void
ofgl_draw_tris_3d(const GLushort *idx, int count)
{
	const ofq2_texture_t *tex;
	float tw, th;
	int g;

	if (count < 3 || !ofgl_draw_enabled(OFGL_DRAW_INDEXED) ||
		!ofgl_begin3d(&tex, &tw, &th, 1))
	{
		return;
	}
	if(hlp_gl_array_geometry(idx,count,tw,th)){ofgl_end3d();return;}
	for (g = 0; g + 3 <= count; g += 3)
	{
		ofgl_tri3d(idx ? idx[g + 0] : g + 0, idx ? idx[g + 1] : g + 1,
			idx ? idx[g + 2] : g + 2, tw, th);
	}
	ofgl_end3d();
}

/* Optional geometry-engine requests keep their original staged source ABI.
 * The setting cannot change between buffer construction and immediate apply. */
int
OFGL_AliasPositionsEnabled(void)
{
	/* Aliases retain CPU projection until indexed hardware and CPU fallback
	 * share one convention; raw world offload does not require seam copies. */
	return 1;
}

void
OFGL_DrawAliasElements(const int *source_indices, int index_stride,
	const float *positions, const unsigned short *indices, int count)
{
	const ofq2_texture_t *tex;
	float tw, th;
	if (!source_indices || !positions || !indices || count < 3 ||
		!ofgl_draw_enabled(OFGL_DRAW_INDEXED)) return;
	ofgl_array_t saved = ofgl_va_vertex;
	ofgl_va_vertex.ptr = (const byte *)positions;
	ofgl_va_vertex.size = 3;
	ofgl_va_vertex.stride = 4 * sizeof(float);
	if (ofgl_begin3d(&tex, &tw, &th, 1))
	{
		for (int g = 0; g + 3 <= count; g += 3)
			ofgl_alias_tri(indices[g], indices[g + 1], indices[g + 2],
				(const byte *)source_indices, index_stride, tw, th);
		ofgl_end3d();
	}
	ofgl_va_vertex = saved;
}

int
OFGL_DrawParticleBillboards(const float *origins, const int *colours,
	const float *alphas, size_t stride, int count, const float up[3],
	const float right[3], const float view_origin[3], const float forward[3],
	const uint32_t palette[256], const uint8_t gamma[256])
{
	if (!origins || !colours || !alphas || !up || !right ||
		!view_origin || !forward || !palette || !gamma || count < 1 ||
		!ofgl_draw_enabled(OFGL_DRAW_ARRAYS) || !ofgl_tex2d_enabled ||
		ofgl_tex2d_on[1] || ofgl_texenv_mode(0) != GL_MODULATE) return 0;
	ofgl_array_t saved = ofgl_va_vertex;
	float positions[3][3];
	ofgl_va_vertex.ptr = (const byte *)positions;
	ofgl_va_vertex.size = 3;
	ofgl_va_vertex.stride = sizeof(positions[0]);
	const ofq2_texture_t *tex;
	float tw, th;
	if (!ofgl_begin3d(&tex, &tw, &th, 1))
	{
		ofgl_va_vertex = saved;
		return 0;
	}
	const float s[3] = {0.0625f * tw, 1.0625f * tw, 0.0625f * tw};
	const float t[3] = {0.0625f * th, 0.0625f * th, 1.0625f * th};
	for (int i = 0; i < count; ++i)
	{
		const float *origin = (const float *)((const byte *)origins + (size_t)i * stride);
		int colour = *(const int *)((const byte *)colours + (size_t)i * stride);
		float alpha = *(const float *)((const byte *)alphas + (size_t)i * stride);
		float scale = (origin[0] - view_origin[0]) * forward[0] +
			(origin[1] - view_origin[1]) * forward[1] +
			(origin[2] - view_origin[2]) * forward[2];
		scale = scale < 20.0f ? 1.0f : 1.0f + scale * 0.004f;
		for (int k = 0; k < 3; ++k)
		{
			positions[0][k] = origin[k];
			positions[1][k] = origin[k] + up[k] * scale;
			positions[2][k] = origin[k] + right[k] * scale;
		}
		uint32_t c = palette[colour];
		uint16_t rgb = ofgl_rgba_to_565(gamma[c & 255u] |
			((uint32_t)gamma[(c >> 8) & 255u] << 8) |
			((uint32_t)gamma[(c >> 16) & 255u] << 16));
		uint8_t a = (uint8_t)(alpha * 255.0f);
		ofgl_cvert_t vertices[3];
		for (int k = 0; k < 3; ++k)
		{
			ofgl_fetch_position(k, &vertices[k]);
			ofgl_classify_cvert(&vertices[k]);
			vertices[k].s = s[k]; vertices[k].t = t[k];
			vertices[k].rgb = rgb; vertices[k].a = a;
			vertices[k].attrs_valid = 1;
		}
		ofgl_cached_tri(0, 1, 2, vertices, vertices + 1, vertices + 2, tw, th);
	}
	ofgl_va_vertex = saved;
	ofgl_end3d();
	return 1;
}

/* Non-indexed 3D draw (glDrawArrays with a 3-component vertex array): sky box
 * faces, particles, beams and the null-model box all arrive this way. The old
 * code required size == 2 and silently dropped every one of them. */
static void
ofgl_draw_arrays_3d(GLenum mode, int first, int count)
{
	const ofq2_texture_t *tex;
	float tw, th;
	int i;

	if (count < 3 || !ofgl_draw_enabled(OFGL_DRAW_ARRAYS) ||
		!ofgl_begin3d(&tex, &tw, &th, 1))
	{
		return;
	}

	switch (mode)
	{
		case GL_TRIANGLES:
			for (i = 0; i + 3 <= count; i += 3)
			{
				ofgl_tri3d(first + i, first + i + 1, first + i + 2, tw, th);
			}
			break;
		case GL_TRIANGLE_FAN:
			for (i = 1; i + 1 < count; i++)
			{
				ofgl_tri3d(first, first + i, first + i + 1, tw, th);
			}
			break;
		case GL_TRIANGLE_STRIP:
			for (i = 0; i + 2 < count; i++)
			{
				/* swap every other triangle so the winding stays consistent
				 * for the backface test */
				if (i & 1)
				{
					ofgl_tri3d(first + i + 1, first + i, first + i + 2, tw, th);
				}
				else
				{
					ofgl_tri3d(first + i, first + i + 1, first + i + 2, tw, th);
				}
			}
			break;
		default:
			break;		/* GL_POINTS / GL_LINES: no rasteriser for these */
	}
	ofgl_end3d();
}

/* ------------------------------------------------------------------------ *
 *  mini-GL: value-returning queries gl1's init relies on
 * ------------------------------------------------------------------------ */

static const GLubyte *
ofgl_GetString(GLenum name)
{
	switch (name)
	{
		case GL_VENDOR:		return (const GLubyte *)"ThinkElastic";
		case GL_RENDERER:	return (const GLubyte *)"OFQ2 GPU (openfpgaOS)";
		case GL_VERSION:	return (const GLubyte *)"1.1";
		/* Xash uses its GL 1.1 paths; optional desktop extensions are absent. */
		case GL_EXTENSIONS:	return (const GLubyte *)"";
		default:		return (const GLubyte *)"";
	}
}

static GLenum
ofgl_GetError(void)
{
	return GL_NO_ERROR;
}

static void
ofgl_GetFloatv(GLenum pname, GLfloat *params)
{
	int i;

	if (!params)
	{
		return;
	}

	switch (pname)
	{
#ifdef GL_MODELVIEW_MATRIX
		case GL_MODELVIEW_MATRIX:
			/* gl1 reads this into r_world_matrix for entity culling. */
			memcpy(params, OFGL_MV, 16 * sizeof(GLfloat));
			break;
#endif
#ifdef GL_PROJECTION_MATRIX
		case GL_PROJECTION_MATRIX:
			memcpy(params, ofgl_proj, 16 * sizeof(GLfloat));
			break;
#endif
#ifdef GL_TEXTURE_MATRIX
		case GL_TEXTURE_MATRIX:
			for (i = 0; i < 16; i++)
			{
				params[i] = (i % 5 == 0) ? 1.0f : 0.0f;
			}
			break;
#endif
		default:
			params[0] = 0.0f;
			break;
	}
}

static void
ofgl_GetIntegerv(GLenum pname, GLint *params)
{
	if (!params)
	{
		return;
	}

	switch (pname)
	{
		case GL_MAX_TEXTURE_SIZE:
			params[0] = 2048;
			break;
#ifdef GL_MAX_TEXTURE_UNITS
		case GL_MAX_TEXTURE_UNITS:
			params[0] = OFGL_NTMU;	/* unit 1 is tracked, unit 0 is drawn */
			break;
#endif
		default:
			params[0] = 0;
			break;
	}
}

/* ------------------------------------------------------------------------ *
 *  mini-GL: state
 * ------------------------------------------------------------------------ */

static int *
hlp_cap_state(GLenum cap)
{
	switch (cap)
	{
		case GL_TEXTURE_1D: case GL_TEXTURE_2D:	return &ofgl_tex2d_on[ofgl_active_tmu];
		case GL_BLEND:		return &ofgl_blend_on;
		case GL_CULL_FACE:	return &ofgl_cull_on;
		case GL_DEPTH_TEST:	return &ofgl_depth_test;
		case GL_ALPHA_TEST:	return &hlp_alpha_test;
		case GL_FOG:		return &hlp_fog_on;
		case GL_SCISSOR_TEST:	return &hlp_scissor_on;
		case GL_POLYGON_OFFSET_FILL: return &hlp_offset_on;
		default:		return NULL;
	}
}

static void
ofgl_Enable(GLenum cap)
{
	const int *state=hlp_cap_state(cap);
	hlp_state_flush(state&&*state!=1);
	if(state&&*state!=1)hlp_state_changed();
	switch (cap)
	{
		case GL_TEXTURE_1D: case GL_TEXTURE_2D:	ofgl_tex2d_on[ofgl_active_tmu] = 1; break;
		case GL_BLEND:		ofgl_blend_on = 1; break;
		case GL_CULL_FACE:	ofgl_cull_on = 1; break;
		case GL_DEPTH_TEST:	ofgl_depth_test = 1; break;
		case GL_ALPHA_TEST: hlp_alpha_test=1; break;
		case GL_FOG: hlp_fog_on=1; break;
		case GL_SCISSOR_TEST: hlp_scissor_on=1; break;
		case GL_POLYGON_OFFSET_FILL: hlp_offset_on=1; break;
		default: break;
	}
}

static void
ofgl_Disable(GLenum cap)
{
	const int *state=hlp_cap_state(cap);
	hlp_state_flush(state&&*state!=0);
	if(state&&*state!=0)hlp_state_changed();
	if(cap==GL_BLEND){hlp_light_finish();hlp_light_blocked=0;}
	switch (cap)
	{
		case GL_TEXTURE_1D: case GL_TEXTURE_2D:	ofgl_tex2d_on[ofgl_active_tmu] = 0; break;
		case GL_BLEND:		ofgl_blend_on = 0; break;
		case GL_CULL_FACE:	ofgl_cull_on = 0; break;
		case GL_DEPTH_TEST:	ofgl_depth_test = 0; break;
		case GL_ALPHA_TEST: hlp_alpha_test=0; break;
		case GL_FOG: hlp_fog_on=0; break;
		case GL_SCISSOR_TEST: hlp_scissor_on=0; break;
		case GL_POLYGON_OFFSET_FILL: hlp_offset_on=0; break;
		default: break;
	}
}

static void
ofgl_TexEnvi(GLenum target, GLenum pname, GLint param)
{
	hlp_state_flush(target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE &&
		ofgl_texenv[ofgl_active_tmu] != param);
	if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE)
	{
		ofgl_texenv[ofgl_active_tmu] = param;
	}
	/* GL_RGB_SCALE (overbright) has no equivalent in the RGB565 fragment
	 * path -- the texel is already the final colour -- so it is ignored. */
}

static void
ofgl_DepthMask(GLboolean flag)
{
	hlp_state_flush(ofgl_depth_mask != (flag ? 1 : 0));
	if (ofgl_depth_mask != (flag ? 1 : 0)) hlp_state_changed();
	ofgl_depth_mask = flag ? 1 : 0;
}

static void
ofgl_CullFace(GLenum mode)
{
	hlp_world_flush();
	ofgl_cull_face = mode;
}

static void
ofgl_FrontFace(GLenum mode)
{
	hlp_world_flush();
	ofgl_front_face = mode;
}

/* Set by ofgl_Color4f, cleared by every other writer of the current colour:
 * while set, hlp_cur_color_bytes is the conversion of ofgl_cur_color. */
static int hlp_color4f_valid;
static void
ofgl_Color4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
	hlp_state_flush(0);	/* deferred quads carry per-vertex colour */
	{
		/* Bit-identical input repeats the previous conversion exactly. */
		uint32_t in[4],cur[4];const float f[4]={r,g,b,a};
		memcpy(in,f,sizeof in);memcpy(cur,ofgl_cur_color,sizeof cur);
		if(hlp_color4f_valid&&!((in[0]^cur[0])|(in[1]^cur[1])|(in[2]^cur[2])|(in[3]^cur[3])))return;
	}
	hlp_color4f_valid = 1;
	ofgl_cur_color[0] = r;
	ofgl_cur_color[1] = g;
	ofgl_cur_color[2] = b;
	ofgl_cur_color[3] = a;
	for(int k=0;k<4;k++){
		float v=ofgl_cur_color[k];
		hlp_cur_color_bytes[k]=!(v>0)?0:v>=1?255:(uint8_t)(v*255.0f+0.5f);
	}
}

/* R_DrawBeam sets its colour through the ubyte entry point; without it the
 * beam took whatever colour the previous batch left in ofgl_cur_color. */
static void
ofgl_Color4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a)
{
	hlp_state_flush(0);	/* deferred quads carry per-vertex colour */
	hlp_color4f_valid = 0;
	hlp_cur_color_bytes[0]=r;hlp_cur_color_bytes[1]=g;
	hlp_cur_color_bytes[2]=b;hlp_cur_color_bytes[3]=a;
	ofgl_cur_color[0] = r * (1.0f / 255.0f);
	ofgl_cur_color[1] = g * (1.0f / 255.0f);
	ofgl_cur_color[2] = b * (1.0f / 255.0f);
	ofgl_cur_color[3] = a * (1.0f / 255.0f);
}

static void
ofgl_ClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
	(void)a;
	ofgl_clear565 = ofgl_rgba_to_565(
		((uint32_t)(r * 255.0f) & 0xff) |
		(((uint32_t)(g * 255.0f) & 0xff) << 8) |
		(((uint32_t)(b * 255.0f) & 0xff) << 16));
}

static void
ofgl_Clear(GLbitfield mask)
{
	hlp_world_flush();
	hlp_light_finish();
	if(mask&GL_DEPTH_BUFFER_BIT){hlp_frame_has_alpha=0;hlp_light_blocked=0;}
	if(ofgl_gpu_ok&&!ofgl_framebuffer&&hlp_flip_fence){
		/* No draw has touched the next frame yet. Postpone acquisition and
		 * its clear until the first draw/read, so view/PVS preparation can
		 * overlap the preceding GPU frame as well as game logic and audio. */
		if(!hlp_deferred_clear||(mask&GL_COLOR_BUFFER_BIT))hlp_deferred_color=ofgl_clear565;
		hlp_deferred_clear|=mask;
		ofgl_obj_dirty=1;
		return;
	}
	/* gl1 calls glClear at the start of every 3D frame (R_Clear). Use it as the
	 * frame-start hook: bind the GPU to this frame's draw buffer, re-arm the
	 * sticky object state, and force a matrix rebuild. */
	if (ofgl_gpu_ok)
	{
		OFQ2_BindFramebuffer(ofgl_fb(), ofgl_fb_stride);
		ofgl_obj_dirty = 1;
		/* Do NOT clear ofgl_gpu_pending here: RI_EndFrame queues the next
		 * buffer's colour fill on the GPU, so work really can still be in
		 * flight at frame start, and the flag is what makes the first CPU 2D
		 * blit drain before it writes the same pixels. */
	}

	if ((mask & GL_DEPTH_BUFFER_BIT) && ofgl_zbuf)
	{
		if (ofgl_gpu_ok)
		{
			/* Clear the packed 16-bit depth buffer. Zero means
			 * "infinitely far" for the 1/z depth convention, which is what the
			 * TEST_WRITE mode wants. */
			OFQ2_ClearDepth(ofgl_zbuf, ofgl_z_major, ofgl_fb_height, hlp_depth_cpu);
			ofgl_gpu_pending = 1;
		}
		else
		{
			memset(ofgl_zbuf, 0,
				(size_t)ofgl_z_major * (size_t)ofgl_fb_height);
		}
	}

	if (mask & GL_COLOR_BUFFER_BIT)
	{
		ofgl_clear_fb565();
	}
}

static void
ofgl_EnableClientState(GLenum array)
{
	hlp_world_flush();
	switch (array)
	{
		case GL_VERTEX_ARRAY:		ofgl_va_vertex.enabled = 1; break;
		case GL_TEXTURE_COORD_ARRAY:
			ofgl_va_texcoord_tmu[ofgl_client_tmu].enabled = 1; break;
		case GL_COLOR_ARRAY:		ofgl_va_color.enabled = 1; break;
		default: break;
	}
}

static void
ofgl_DisableClientState(GLenum array)
{
	hlp_world_flush();
	switch (array)
	{
		case GL_VERTEX_ARRAY:		ofgl_va_vertex.enabled = 0; break;
		case GL_TEXTURE_COORD_ARRAY:
			ofgl_va_texcoord_tmu[ofgl_client_tmu].enabled = 0; break;
		case GL_COLOR_ARRAY:		ofgl_va_color.enabled = 0; break;
		default: break;
	}
}

static void
ofgl_VertexPointer(GLint size, GLenum type, GLsizei stride, const void *ptr)
{
	hlp_world_flush();
	(void)type;
	ofgl_va_vertex.ptr = (const uint8_t *)ptr;
	ofgl_va_vertex.size = size;
	ofgl_va_vertex.stride = stride;
}

static void
ofgl_TexCoordPointer(GLint size, GLenum type, GLsizei stride, const void *ptr)
{
	hlp_world_flush();
	(void)type;
	ofgl_va_texcoord_tmu[ofgl_client_tmu].ptr = (const uint8_t *)ptr;
	ofgl_va_texcoord_tmu[ofgl_client_tmu].size = size;
	ofgl_va_texcoord_tmu[ofgl_client_tmu].stride = stride;
}

static void
ofgl_ColorPointer(GLint size, GLenum type, GLsizei stride, const void *ptr)
{
	hlp_world_flush();
	(void)type;
	ofgl_va_color.ptr = (const uint8_t *)ptr;
	ofgl_va_color.size = size;
	ofgl_va_color.stride = stride;
}

/* ------------------------------------------------------------------------ *
 *  mini-GL: textures
 * ------------------------------------------------------------------------ */

static void
ofgl_BindTexture(GLenum target, GLuint texture)
{
	if(ofgl_tex_bound[ofgl_active_tmu]!=(int)texture)hlp_world_flush();
	(void)target;
	if(texture>0&&texture<OFGL_MAX_TEX)ofgl_tex[texture].allocated=1;
	ofgl_tex_bound[ofgl_active_tmu] = (int)texture;
}

static void
ofgl_ActiveTexture(GLenum unit)
{
	hlp_world_flush();
	int u = (int)unit - GL_TEXTURE0;

	ofgl_active_tmu = (u > 0 && u < OFGL_NTMU) ? u : 0;
}

static void
ofgl_ClientActiveTexture(GLenum unit)
{
	int u = (int)unit - GL_TEXTURE0;

	ofgl_client_tmu = (u > 0 && u < OFGL_NTMU) ? u : 0;
}

static void
ofgl_GenTextures(GLsizei n, GLuint *textures)
{
	GLsizei i;

	if (!textures)
	{
		return;
	}
	for (i = 0; i < n; i++)
	{
		unsigned scanned=0;
		while(ofgl_tex[ofgl_gen_next].allocated || (ofgl_gen_next>=5800&&ofgl_gen_next<=5806)){
			if(++ofgl_gen_next==OFGL_MAX_TEX)ofgl_gen_next=1;
			if(++scanned>=OFGL_MAX_TEX)gEngfuncs.Host_Error("Pocket GL: texture handle table exhausted");
		}
		textures[i]=ofgl_gen_next;
		ofgl_tex[ofgl_gen_next].allocated=1;
		if(++ofgl_gen_next==OFGL_MAX_TEX)ofgl_gen_next=1;
	}
}

static struct { void *pixels,*alpha; size_t bytes; } hlp_retired[256];
static unsigned hlp_retired_count;
static size_t hlp_retired_bytes;
static void hlp_retire_collect(void)
{
    for(unsigned i=0;i<hlp_retired_count;i++){
        free(hlp_retired[i].pixels);free(hlp_retired[i].alpha);
    }
    hlp_retired_count=0;hlp_retired_bytes=0;
}
static void hlp_retire(void *pixels,void *alpha,size_t bytes)
{
    alpha=hlp_alpha_owner(alpha);
    if(!pixels&&!alpha)return;
    if(!ofgl_gpu_pending){free(pixels);free(alpha);return;}
    if(hlp_retired_count==256||hlp_retired_bytes+bytes>2*1024*1024){
        OFQ2_Finish();ofgl_gpu_pending=0;hlp_retire_collect();hlp_retire_stalls++;
        free(pixels);free(alpha);return;
    }
    hlp_retired[hlp_retired_count].pixels=pixels;
    hlp_retired[hlp_retired_count].alpha=alpha;
    hlp_retired[hlp_retired_count++].bytes=bytes;
    hlp_retired_bytes+=bytes;
}
static void
ofgl_release_tex(ofgl_tex_t *tex)
{
    if(tex->quick)hlp_quick_serial++;
    if(tex->alpha)hlp_decal_drop((unsigned)(tex-ofgl_tex)); /* lit copies of a decal share its alpha plane */
    /* Submitted draws keep their immutable upload alive until retirement. */
    hlp_retire(tex->allocation?tex->allocation:tex->texels,tex->alpha,(size_t)tex->w*tex->h*(tex->alpha?3:2));
	ofgl_3d_tex_bytes -= tex->heap_bytes;
	memset(tex, 0, sizeof(*tex));
}

static void
ofgl_DeleteTextures(GLsizei n, const GLuint *textures)
{
	hlp_world_flush();
	GLsizei i;
	if(n>0)hlp_lit_reset(); /* free optional caches before the next map loads */

	if (!textures)
	{
		return;
	}
	for (i = 0; i < n; i++)
	{
		GLuint t = textures[i];

		if (t > 0 && t < OFGL_MAX_TEX)
		{
			ofgl_release_tex(&ofgl_tex[t]);
		}
	}
}

/* One RGBA8888 source texel -> RGB565 + transparent key. */
static inline uint16_t
ofgl_texel565(uint32_t c)
{
	uint16_t px;

	if (((c >> 24) & 0xff) < 0x80)
	{
		return OFGL_TEX_TRANSPARENT;
	}
	px = ofgl_rgba_to_565(c);
	return (px == OFGL_TEX_TRANSPARENT) ? OFGL_TEX_BLACK : px;
}

/* Nearest power of two (geometric mean split), clamped to [1, 2048]. The GPU
 * wraps texture coordinates with a plain bitmask -- `s & (w-1)` -- so a
 * non-power-of-two width drops address bits instead of wrapping and the image
 * collapses into a garbled band. Every texture the GPU samples must therefore
 * be power-of-two; we resample here rather than let gl1's own soft path do it,
 * because gl1 always rounds UP (more memory) and we want the nearest size. */
static int
ofgl_pow2_near(int v)
{
	int lo = 1;

	if (v < 1)
	{
		return 1;
	}
	while (lo * 2 <= v && lo < 2048)
	{
		lo *= 2;
	}
	if (lo >= 2048 || lo == v)
	{
		return lo;
	}
	/* round to whichever neighbour is nearer in log space: v*v vs lo*(2*lo) */
	return (v * v >= lo * lo * 2) ? lo * 2 : lo;
}

/* Box-filter (or point-sample, when magnifying) an RGBA8888 image into an
 * RGB565 buffer of arbitrary destination dims. Load-time only. The per-row and
 * per-column source spans are computed with one divide each, not one per
 * texel, so a full map's worth of odd-sized skins stays cheap. */
static void
ofgl_resample_565(uint16_t *dst, int dw, int dh,
	const uint32_t *src, int sw, int sh)
{
	static uint16_t xlo[2049], xhi[2049];
	int x, y;

	for (x = 0; x < dw; x++)
	{
		int a = (x * sw) / dw;
		int b = ((x + 1) * sw) / dw;

		if (b <= a)
		{
			b = a + 1;
		}
		if (b > sw)
		{
			b = sw;
		}
		xlo[x] = (uint16_t)a;
		xhi[x] = (uint16_t)b;
	}

	for (y = 0; y < dh; y++)
	{
		int y0 = (y * sh) / dh;
		int y1 = ((y + 1) * sh) / dh;
		uint16_t *drow = dst + (size_t)y * dw;

		if (y1 <= y0)
		{
			y1 = y0 + 1;
		}
		if (y1 > sh)
		{
			y1 = sh;
		}

		for (x = 0; x < dw; x++)
		{
			unsigned sa = 0, sr = 0, sg = 0, sb = 0, n = 0;
			int sx, sy;

			for (sy = y0; sy < y1; sy++)
			{
				const uint32_t *p = src + (size_t)sy * sw;

				for (sx = xlo[x]; sx < xhi[x]; sx++)
				{
					uint32_t c = p[sx];

					sr += c & 0xff;
					sg += (c >> 8) & 0xff;
					sb += (c >> 16) & 0xff;
					sa += (c >> 24) & 0xff;
					n++;
				}
			}
			if (!n)
			{
				drow[x] = OFGL_TEX_TRANSPARENT;
				continue;
			}
			drow[x] = ofgl_texel565(((sr / n) & 0xff) |
				(((sg / n) & 0xff) << 8) | (((sb / n) & 0xff) << 16) |
				(((sa / n) & 0xff) << 24));
		}
	}
}

/* Uploads keep all native-resolution samples. The engine handles POT sizing;
 * there are no Quake2 texture-ID reservations or silent budget drops. */
static int ofgl_unpack_alignment = 4;
static int ofgl_pixel_bytes(GLenum format)
{
    switch(format) {
    case GL_RGBA: case GL_BGRA: return 4;
    case GL_RGB: case GL_BGR: return 3;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_LUMINANCE: case GL_ALPHA: return 1;
    default: return 0;
    }
}
static void ofgl_unpack_pixel(const uint8_t *p,GLenum f,uint8_t c[4])
{
    c[0]=c[1]=c[2]=255;c[3]=255;
    if(f==GL_ALPHA) c[3]=p[0];
    else if(f==GL_LUMINANCE||f==GL_LUMINANCE_ALPHA) {
        c[0]=c[1]=c[2]=p[0];if(f==GL_LUMINANCE_ALPHA)c[3]=p[1];
    } else {
        int bgr=f==GL_BGR||f==GL_BGRA;
        c[0]=p[bgr?2:0];c[1]=p[1];c[2]=p[bgr?0:2];
        if(f==GL_RGBA||f==GL_BGRA)c[3]=p[3];
    }
}
/* 0x67 uploads of one update batch. The flush flag belongs on the last
 * command only, so a segment is emitted when the next one arrives and the
 * final one is emitted by hlp_upload_finish with the flag. The words are
 * copied into the command stream here: the source may change afterwards. */
static struct {uint32_t off,bytes;const void *src;int valid;} hlp_upload_last;
static void hlp_upload_segment(uint32_t off,const void *src,uint32_t bytes)
{
    if(!bytes)return;
    if(hlp_upload_last.valid)
        HLP_GPU_FastUpload(hlp_upload_last.off,hlp_upload_last.src,hlp_upload_last.bytes,0);
    hlp_upload_last.off=off;hlp_upload_last.src=src;hlp_upload_last.bytes=bytes;hlp_upload_last.valid=1;
}
/* A word of fast memory owned by nothing: the payload of a flush-only 0x67. */
static uint32_t hlp_flush_pad_off,hlp_flush_pad_epoch;
static int hlp_upload_finish(void)
{
    if(hlp_upload_last.valid){
        HLP_GPU_FastUpload(hlp_upload_last.off,hlp_upload_last.src,hlp_upload_last.bytes,1);
        hlp_upload_last.valid=0;ofgl_gpu_pending=1;
        return 1;
    }
    if(hlp_flush_pad_epoch!=OFQ2_FastEpoch()){
        hlp_flush_pad_off=OFQ2_FastAlloc(16);hlp_flush_pad_epoch=OFQ2_FastEpoch();
    }
    if(hlp_flush_pad_off==~0u)return 0;
    static const uint32_t zero;
    HLP_GPU_FastUpload(hlp_flush_pad_off,&zero,4,1);hlp_gc_stat[1]++;ofgl_gpu_pending=1;
    return 1;
}
/* A moving light changes a few small faces of a lightmap page. Their rectangles
 * (x in pairs of texels) are kept for a handful of pages, so that the copy is
 * not rewritten over all rows between them. Without an entry, or when one is
 * full, the rows dirty_y0..dirty_y1 are written whole. */
#define HLP_DIRTY_PAGES 8u
#define HLP_DIRTY_RECTS 16u
static struct {unsigned short tex,count;struct {uint8_t x0,x1,y0,y1;} r[HLP_DIRTY_RECTS];} hlp_dirty_page[HLP_DIRTY_PAGES];
/* first: the copy was up to date until now. */
static void hlp_dirty_rect(const ofgl_tex_t *t,int first,int x,int y,int w,int h)
{
    const unsigned id=(unsigned)(t-ofgl_tex);unsigned at=HLP_DIRTY_PAGES;
    for(unsigned i=0;i<HLP_DIRTY_PAGES;i++){
        if(hlp_dirty_page[i].tex==id){at=i;break;}
        if(first&&!hlp_dirty_page[i].tex)at=i;
    }
    if(at==HLP_DIRTY_PAGES)return;
    if(first){hlp_dirty_page[at].tex=(unsigned short)id;hlp_dirty_page[at].count=0;}
    unsigned n=hlp_dirty_page[at].count;
    if(n==HLP_DIRTY_RECTS||t->w>255||t->h>255||(t->w&1)||t->alpha_dirty){hlp_dirty_page[at].tex=0;return;}
    hlp_dirty_page[at].r[n].x0=(uint8_t)(x>>1);hlp_dirty_page[at].r[n].x1=(uint8_t)((x+w+1)>>1);
    hlp_dirty_page[at].r[n].y0=(uint8_t)y;hlp_dirty_page[at].r[n].y1=(uint8_t)(y+h);
    hlp_dirty_page[at].count=(unsigned short)(n+1);
}
static int hlp_fast_write_rects(ofgl_tex_t *t,int cmd)
{
    const unsigned id=(unsigned)(t-ofgl_tex);
    for(unsigned i=0;i<HLP_DIRTY_PAGES;i++)if(hlp_dirty_page[i].tex==id){
        hlp_dirty_page[i].tex=0;
        if(!cmd||(t->fast_has_alpha&&t->alpha_dirty))return 0;
        unsigned words=0;
        for(unsigned k=0;k<hlp_dirty_page[i].count;k++)
            words+=(hlp_dirty_page[i].r[k].y1-hlp_dirty_page[i].r[k].y0)*(hlp_dirty_page[i].r[k].x1-hlp_dirty_page[i].r[k].x0+2u);
        if(words>=(unsigned)(t->dirty_y1-t->dirty_y0)*(t->w/2u))return 0;
        for(unsigned k=0;k<hlp_dirty_page[i].count;k++)
            for(unsigned y=hlp_dirty_page[i].r[k].y0;y<hlp_dirty_page[i].r[k].y1;y++){
                const uint32_t a=((uint32_t)y*t->w+2u*hlp_dirty_page[i].r[k].x0)*2u;
                hlp_upload_segment(t->fast_off+a,(const uint8_t *)t->texels+a,4u*(hlp_dirty_page[i].r[k].x1-hlp_dirty_page[i].r[k].x0));
            }
        t->dirty_y0=t->dirty_y1=0;
        return 1;
    }
    return 0;
}
static void hlp_fast_write_rows(ofgl_tex_t *t,int cmd)
{
    uint32_t y0=t->dirty_y0,y1=t->dirty_y1;
    if(y1<=y0||hlp_fast_write_rects(t,cmd))return;
    uint32_t a=(uint32_t)y0*t->w*2,b=(uint32_t)y1*t->w*2;
    a&=~3u;b=(b+3u)&~3u;
    if(cmd)hlp_upload_segment(t->fast_off+a,(const uint8_t *)t->texels+a,b-a);
    else OFQ2_FastWrite(t->fast_off+a,(const uint8_t *)t->texels+a,b-a);
    if(t->fast_has_alpha&&t->alpha&&t->alpha_dirty){
        a=(uint32_t)y0*t->w;b=(uint32_t)y1*t->w;a&=~3u;b=(b+3u)&~3u;
        if(cmd)hlp_upload_segment(t->fast_alpha_off+a,t->alpha+a,b-a);
        else OFQ2_FastWrite(t->fast_alpha_off+a,t->alpha+a,b-a);
    }
    t->dirty_y0=t->dirty_y1=0;t->alpha_dirty=0;
}
/* Bring the fast-tier copy of t up to date, and those of other changed textures
 * that were drawn in this frame or the last. A changed lightmap page whose
 * faces are all drawn by the lightmap unit is sampled by nothing: it stays
 * dirty, and is written if a draw ever needs it. */
static void hlp_texture_barrier(const ofgl_tex_t *t)
{
    const int cmd=hlp_upload_cmd();
    if(hlp_fast_dirty_count){
        if(!cmd)OFQ2_Finish();
        uint32_t epoch=OFQ2_FastEpoch();
        unsigned kept=0;
        for(unsigned i=0;i<hlp_fast_dirty_count;i++){
            ofgl_tex_t *d=&ofgl_tex[hlp_fast_dirty_list[i]];
            if(d->fast_dirty&&d->fast_valid&&d->fast_epoch==epoch&&d!=t&&hlp_texture_frame-d->used_frame>1u){
                hlp_fast_dirty_list[kept++]=hlp_fast_dirty_list[i];
                continue;
            }
            if(d->fast_dirty&&d->fast_valid&&d->fast_epoch==epoch)hlp_fast_write_rows(d,cmd);
            d->fast_dirty=0;
        }
        hlp_fast_dirty_count=kept;
    }
    /* In the stream the flush is ordered after every earlier draw and before
     * the draw that is about to sample: the GPU keeps working. */
    if(cmd&&hlp_upload_finish())hlp_gc_stat[0]++;
    else{OFQ2_TextureCacheFlush();hlp_gc_stat[2]++;}
    if(++hlp_texture_flush_epoch==0)hlp_texture_flush_epoch=1;
    hlp_texture_barriers++;
}
/* Called before a GPU draw samples t (and records that it did this frame). */
static inline void hlp_texture_sample(ofgl_tex_t *t)
{
    if(!t)return;
    if(t->flush_epoch==hlp_texture_flush_epoch||t->fast_dirty)hlp_texture_barrier(t);
    t->used_frame=hlp_texture_frame;
}
static inline void hlp_alpha_count(ofgl_tex_t *t,uint8_t a,int sign)
{
    if(a!=255){t->alpha_not_opaque+=sign;if(a!=0)t->alpha_partial+=sign;}
}
/* whole: the texel/alpha storage was (re)written outside the rectangle too
 * (new allocation or a copy), so every line must be committed. */
/* The texels of this rectangle changed: so must the fast-tier copy. alpha: so
 * may the alpha plane have. */
static void ofgl_dirty_copy(ofgl_tex_t *t,int x,int y,int w,int h,int whole,int alpha)
{
    if(t->fast_valid&&t->fast_epoch==OFQ2_FastEpoch()){
        if(t->alpha&&!t->fast_has_alpha)t->fast_valid=0; /* new alpha plane: rebuild the copy */
        else{
            uint16_t y0=(uint16_t)y,y1=(uint16_t)(y+h);
            if(whole){y0=0;y1=t->h;}
            if(t->alpha&&alpha)t->alpha_dirty=1;
            const int first=t->dirty_y1<=t->dirty_y0;
            if(first){t->dirty_y0=y0;t->dirty_y1=y1;}
            else{if(y0<t->dirty_y0)t->dirty_y0=y0;if(y1>t->dirty_y1)t->dirty_y1=y1;}
            if(whole)hlp_dirty_rect(t,first,0,0,t->w,t->h);
            else hlp_dirty_rect(t,first,x,y,w,h);
            if(!t->fast_dirty){
                if(hlp_fast_dirty_count==HLP_FAST_DIRTY_MAX)t->fast_valid=0; /* fall back to SDRAM */
                else{hlp_fast_dirty_list[hlp_fast_dirty_count++]=(unsigned short)(t-ofgl_tex);t->fast_dirty=1;}
            }
        }
    }
}
void HLP_GL_LightmapTouch(int texnum,int x,int y,int w,int h)
{
    if(texnum<=0||texnum>=OFGL_MAX_TEX||!ofgl_tex[texnum].texels)return;
    ofgl_tex_t *t=&ofgl_tex[texnum];
    ofgl_dirty_copy(t,x,y,w,h,0,t->alpha_not_opaque!=0);
    t->flush_epoch=hlp_texture_flush_epoch;
    t->gtex_valid=0;
    t->version=++hlp_texture_version;
}
/* One row of four-byte texels to RGB565 as if all were opaque (black becomes 1,
 * because 0 is the colour key). Returns the AND of the source texels: its top
 * byte is 255 only if every alpha byte is. */
static uint32_t hlp_row_to_565(uint16_t *d,const uint32_t *s,int w,int bgra)
{
    uint32_t all=~0u;
    if(bgra)for(int i=0;i<w;i++){
        uint32_t p=s[i],c=((p>>8)&0xf800)|((p>>5)&0x7e0)|((p>>3)&0x1f);
        all&=p;d[i]=c+(c==0);
    } else for(int i=0;i<w;i++){
        uint32_t p=s[i],c=((p&0xf8)<<8)|((p>>5)&0x7e0)|((p>>19)&0x1f);
        all&=p;d[i]=c+(c==0);
    }
    return all;
}
static void ofgl_upload_pixels(ofgl_tex_t *t,int x,int y,int w,int h,GLenum format,const void *pixels,int whole)
{
    const uint32_t was_not_opaque=t->alpha_not_opaque;
    int bytes=ofgl_pixel_bytes(format);
    size_t row=((size_t)w*bytes+ofgl_unpack_alignment-1)&~(size_t)(ofgl_unpack_alignment-1);
    if(!bytes) gEngfuncs.Host_Error("Pocket GL: unsupported upload format %x",format);
    if(pixels&&(format==GL_RGBA||format==GL_BGRA||format==GL_RGB||format==GL_BGR)){
        /* Byte-colour formats (every engine image): the same conversion as the
         * generic loop below, without the per-texel unpack call. */
        const uint8_t *src=pixels;
        const int ri=(format==GL_BGRA||format==GL_BGR)?2:0,bi=2-ri,has_a=bytes==4;
        if(!t->alpha&&has_a&&!(((uintptr_t)src|row)&3)){
            /* Opaque pictures, most of them, are done after this. A row with
             * other alpha stops it, and the code below writes every row again. */
            int j=0;
            while(j<h&&hlp_row_to_565(t->texels+(size_t)(y+j)*t->w+x,(const uint32_t *)(src+j*row),w,ri)>>24==255)j++;
            if(j==h)goto converted;
        }
        if(!t->alpha&&has_a){
            int found=0;
            for(int j=0;j<h&&!found;j++){
                const uint8_t *s=src+j*row+3;
                for(int i=0;i<w;i++)if(s[i*4]!=255){found=1;break;}
            }
            if(found){
                /* Without memory for the alpha plane, texels keep the colour
                 * key (alpha 0 -> transparent), losing only partial alpha. */
                t->alpha=hlp_alpha_alloc((size_t)t->w*t->h);
                if(!t->alpha)HLP_RendererMemoryShort("texture alpha plane",(unsigned)(t->w*t->h));
                else{
                    memset(t->alpha,255,(size_t)t->w*t->h);
                    t->alpha_not_opaque=t->alpha_partial=0;
                    whole=1;
                }
            }
        }
        for(int j=0;j<h;j++){
            const uint8_t *s=src+j*row;
            uint16_t *d=t->texels+(size_t)(y+j)*t->w+x;
            uint8_t *ad=t->alpha?t->alpha+(size_t)(y+j)*t->w+x:NULL;
            if(!ad&&has_a)for(int i=0;i<w;i++,s+=4){
                uint16_t color=((s[ri]&248)<<8)|((s[1]&252)<<3)|(s[bi]>>3);
                d[i]=s[3]? (color?color:1):0;
            } else if(!ad)for(int i=0;i<w;i++,s+=bytes){
                uint16_t color=((s[ri]&248)<<8)|((s[1]&252)<<3)|(s[bi]>>3);
                d[i]=color?color:1;
            } else{
                int not_opaque=0,partial=0;
                for(int i=0;i<w;i++,s+=bytes){
                    unsigned a=has_a?s[3]:255,old=ad[i];
                    if(a){
                        uint16_t color=((s[ri]&248)<<8)|((s[1]&252)<<3)|(s[bi]>>3);
                        d[i]=color?color:1;
                    }else d[i]=0;
                    if(a!=old){
                        not_opaque+=(a!=255)-(old!=255);
                        partial+=(a-1u<254u)-(old-1u<254u);
                        ad[i]=a;
                    }
                }
                t->alpha_not_opaque+=not_opaque;t->alpha_partial+=partial;
            }
        }
        goto converted;
    }
    /* Inspect alpha first so opaque world/lightmap images only cost RGB565. */
    int alpha=t->alpha!=NULL;
    if(pixels&&!alpha)for(int j=0;j<h&&!alpha;j++)for(int i=0;i<w;i++){
        uint8_t c[4];ofgl_unpack_pixel((const uint8_t *)pixels+j*row+i*bytes,format,c);
        if(c[3]!=255){alpha=1;break;}
    }
    if(alpha&&!t->alpha){
        t->alpha=hlp_alpha_alloc((size_t)t->w*t->h);
        if(!t->alpha)HLP_RendererMemoryShort("texture alpha plane",(unsigned)(t->w*t->h));
        else{
            memset(t->alpha,255,(size_t)t->w*t->h);
            t->alpha_not_opaque=t->alpha_partial=0;
            whole=1;
        }
    }
    for(int j=0;j<h;j++)for(int i=0;i<w;i++) {
        uint8_t c[4]={0,0,0,0};
        if(pixels)ofgl_unpack_pixel((const uint8_t *)pixels+j*row+i*bytes,format,c);
        size_t at=(size_t)(y+j)*t->w+x+i;
        uint16_t color=((c[0]&248)<<8)|((c[1]&252)<<3)|(c[2]>>3);
        /* Binary alpha can use the hardware zero key. Preserve opaque black. */
        t->texels[at]=c[3]? (color?color:1):0;
        if(t->alpha){hlp_alpha_count(t,t->alpha[at],-1);t->alpha[at]=c[3];hlp_alpha_count(t,c[3],1);}
    }
converted:
    /* Same flags as a scan of the whole alpha plane, from exact counts. */
    t->has_alpha=t->alpha&&t->alpha_not_opaque!=0;
    t->partial_alpha=t->alpha&&t->alpha_partial!=0;
    if(whole){
        OFQ2_CacheClean(t->texels,(uint32_t)t->w*t->h*2);
        if(t->alpha)OFQ2_CacheClean(t->alpha,(uint32_t)t->w*t->h);
    } else if(h>0&&w>0) {
        /* Only these rows changed; the rest of the storage was committed by
         * the upload that wrote it and has not been written since. */
        OFQ2_CacheClean(t->texels+(size_t)y*t->w,(uint32_t)((size_t)h*t->w*2));
        if(t->alpha)OFQ2_CacheClean(t->alpha+(size_t)y*t->w,(uint32_t)((size_t)h*t->w));
    }
    /* Luxels of a moving light on a face that the lightmap unit draws: no draw
     * samples them from the copy, which keeps the face's own light. If the face
     * is drawn in two passes after all, HLP_GL_LightmapTouch brings them over. */
    const int aside=hlp_lm_aside&&!whole&&t->fast_valid&&t->fast_epoch==OFQ2_FastEpoch();
    if(!aside)ofgl_dirty_copy(t,x,y,w,h,whole,whole||was_not_opaque||t->alpha_not_opaque);
    /* A page homed in the lightmap unit's atlas: these rows go there too. */
    if(t->lm_slot&&!(hlp_lm_unread&&!whole)){
        if(whole)hlp_lm_touch(t,0,0,t->w,t->h);
        else hlp_lm_touch(t,(unsigned)x,(unsigned)y,(unsigned)(x+w),(unsigned)(y+h));
    }
    if(aside)return;
    t->flush_epoch=hlp_texture_flush_epoch;
    t->gtex_valid=0;
    t->version=++hlp_texture_version;
    if(whole){t->lm_gen=t->version;if(t->quick)hlp_quick_serial++;}
}
#include "pocket_gl_stylelight.inc"
/* Bind a dynamic texture to its fast-tier copy, creating it when needed.
 * Returns 0 when the fast tier is unavailable or full (SDRAM path). */
static int hlp_dynamic_fast_bind(ofgl_tex_t *t)
{
    if(!hlp_dynfast_cv||hlp_dynfast_cv->value==0.0f||!OFQ2_HasFastTexMem())return 0;
    uint32_t epoch=OFQ2_FastEpoch();
    if(t->fast_valid&&t->fast_epoch==epoch&&(!t->alpha||t->fast_has_alpha)){
        if(t->fast_dirty||t->dirty_y1>t->dirty_y0)return 0; /* the barrier must run first */
    } else {
        uint32_t tb=(uint32_t)t->w*t->h*2,ab=t->alpha?(uint32_t)t->w*t->h:0u;
        uint32_t off=OFQ2_FastAlloc(tb),aoff=0;
        if(off==~0u)return 0;
        if(ab&&(aoff=OFQ2_FastAlloc(ab))==~0u)return 0;
        if(hlp_upload_cmd()){
            /* Queued here, flushed by the barrier below with its last command. */
            hlp_upload_segment(off,t->texels,tb);
            if(ab)hlp_upload_segment(aoff,t->alpha,ab);
            hlp_gc_stat[4]++;
        }else{
            OFQ2_Finish(); /* upload port: GPU idle */
            OFQ2_FastWrite(off,t->texels,tb);
            if(ab)OFQ2_FastWrite(aoff,t->alpha,ab);
        }
        t->fast_off=off;t->fast_alpha_off=aoff;t->fast_epoch=epoch;
        t->fast_valid=1;t->fast_has_alpha=ab!=0;t->dirty_y0=t->dirty_y1=0;t->alpha_dirty=0;
        if(t->fast_dirty){t->fast_dirty=0;} /* list entry is skipped once clean */
        hlp_texture_barrier(t); /* fresh offsets may alias lines cached before a reset */
    }
    OFQ2_TexSetFast(&t->gtex,t->fast_off,t->w,t->h);
    if(t->alpha)((uintptr_t *)t->alpha)[-1]=t->fast_alpha_off;
    return 1;
}
static void
ofgl_TexImage2D(GLenum target, GLint level, GLint internalformat,
    GLsizei width, GLsizei height, GLint border, GLenum format,
    GLenum type, const void *pixels)
{
	hlp_world_flush();
    (void)internalformat;
    if(level)return;
    if(target!=GL_TEXTURE_2D||type!=GL_UNSIGNED_BYTE||border||width<1||height<1||width>2048||height>2048)
        gEngfuncs.Host_Error("Pocket GL: unsupported texture upload %dx%d",width,height);
    int id=ofgl_tex_bound[ofgl_active_tmu];
    if(id<=0||id>=OFGL_MAX_TEX)gEngfuncs.Host_Error("Pocket GL: texture ID %d exceeds table",id);
    ofgl_tex_t *t=&ofgl_tex[id];
    GLenum ws=t->wrap_s,wt=t->wrap_t;
    int dynamic=t->dynamic||t->gtex_valid;
    ofgl_release_tex(t);
    t->allocated=1;
    t->dynamic=dynamic;
    t->wrap_s=ws?ws:GL_REPEAT;t->wrap_t=wt?wt:GL_REPEAT;
    t->w=width;t->h=height;
    t->texels=hlp_texture_pixels((size_t)width*height*2,&t->allocation);
    if(!t->texels){
        /* No memory for this size: keep a point-sampled copy at a reduced size
         * (texture coordinates are normalised) instead of ending the game. */
        int step=1,dw=width,dh=height;
        while(!t->texels&&(dw>1||dh>1)){
            step*=2;dw=(width+step-1)/step;dh=(height+step-1)/step;
            t->texels=hlp_texture_pixels((size_t)dw*dh*2,&t->allocation);
        }
        HLP_RendererMemoryShort("texture upload",(unsigned)(width*height));
        if(!t->texels){memset(t,0,sizeof *t);t->degraded=1;return;}
        t->w=dw;t->h=dh;t->degraded=1;
        int bytes=ofgl_pixel_bytes(format);
        size_t row=((size_t)width*bytes+ofgl_unpack_alignment-1)&~(size_t)(ofgl_unpack_alignment-1);
        uint8_t *small=pixels&&bytes?hlp_zone_pool_malloc((size_t)dw*dh*bytes,"Pocket GPU cache"):NULL;
        if(small)for(int j=0;j<dh;j++)for(int i=0;i<dw;i++)
            memcpy(small+((size_t)j*dw+i)*bytes,(const uint8_t *)pixels+(size_t)j*step*row+(size_t)i*step*bytes,bytes);
        int alignment=ofgl_unpack_alignment;ofgl_unpack_alignment=1;
        ofgl_upload_pixels(t,0,0,dw,dh,format,small,1);
        ofgl_unpack_alignment=alignment;
        free(small);
        return;
    }
    ofgl_upload_pixels(t,0,0,width,height,format,pixels,1);
}
static void
ofgl_TexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset,
    GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels)
{
	hlp_world_flush();
    if(level)return;
    int id=ofgl_tex_bound[ofgl_active_tmu];
    if(target!=GL_TEXTURE_2D||type!=GL_UNSIGNED_BYTE||id<=0||id>=OFGL_MAX_TEX)return;
    ofgl_tex_t *t=&ofgl_tex[id];
    if(t->degraded)return; /* stored reduced (or not at all) for lack of memory */
    if(!t->texels||!pixels||xoffset<0||yoffset<0||width<0||height<0||xoffset+width>t->w||yoffset+height>t->h)
        gEngfuncs.Host_Error("Pocket GL: invalid texture subimage");
    t->dynamic=1;
    int whole=0;
    /* Draws of earlier frames retired at acquire (the flip fence orders after
     * every prior raster command); only a draw queued this frame can still
     * read the current storage. */
    if(ofgl_gpu_pending&&t->gtex_valid&&t->used_frame==hlp_texture_frame&&
       !(t->fast_valid&&t->fast_epoch==OFQ2_FastEpoch())){
        size_t bytes=(size_t)t->w*t->h*2;
        void *allocation;
        uint16_t *copy=hlp_texture_pixels(bytes,&allocation);
        uint8_t *alpha=t->alpha?hlp_alpha_alloc(bytes/2):NULL;
        if(copy&&(!t->alpha||alpha)){
            memcpy(copy,t->texels,bytes);if(alpha)memcpy(alpha,t->alpha,bytes/2);
            hlp_retire(t->allocation,t->alpha,bytes+(alpha?bytes/2:0));
            t->texels=copy;t->allocation=allocation;t->alpha=alpha;hlp_texture_copies++;whole=1;
        } else {
            free(allocation);free(hlp_alpha_owner(alpha));OFQ2_Finish();ofgl_gpu_pending=0;
            hlp_retire_collect();hlp_retire_stalls++;
        }
    }
    ofgl_upload_pixels(t,xoffset,yoffset,width,height,format,pixels,whole);
}

/* ------------------------------------------------------------------------ *
 *  mini-GL: draw
 * ------------------------------------------------------------------------ */

static void
ofgl_DrawArrays(GLenum mode, GLint first, GLsizei count)
{
	hlp_world_flush();
	float x0, y0, s0, t0, x2, y2, s2, t2, tmp;

	if (!ofgl_va_vertex.enabled || !ofgl_va_vertex.ptr)
	{
		return;
	}
	if (ofgl_va_vertex.size == 3)
	{
		ofgl_draw_arrays_3d(mode, first, count);	/* sky, particles, beams */
		return;
	}
	if (count < 4 || ofgl_va_vertex.size != 2)
	{
		return;
	}

	/* Every 2D primitive is a 4-vertex quad (GL_TRIANGLE_FAN): v0 = ul,
	 * v2 = dr. */
	ofgl_vertex(first + 0, &x0, &y0, &s0, &t0);
	ofgl_vertex(first + 2, &x2, &y2, &s2, &t2);

	if (x2 < x0) { tmp = x0; x0 = x2; x2 = tmp; tmp = s0; s0 = s2; s2 = tmp; }
	if (y2 < y0) { tmp = y0; y0 = y2; y2 = tmp; tmp = t0; t0 = t2; t2 = tmp; }

	ofgl_blit_rect(x0, y0, x2, y2, s0, t0, s2, t2);
}

static void
ofgl_DrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
	hlp_world_flush();
	const GLushort *idx = (const GLushort *)indices;
	int g;

	(void)mode;
	if (!ofgl_va_vertex.enabled || !ofgl_va_vertex.ptr ||
		type != GL_UNSIGNED_SHORT || !idx)
	{
		return;
	}
	if (ofgl_va_vertex.size == 3)
	{
		ofgl_draw_tris_3d(idx, count);		/* 3D world (Stage 4) */
		return;
	}
	if (ofgl_va_vertex.size != 2)
	{
		return;
	}

	/* The 2D buffer emits quads as two triangles: idx[g..g+5] =
	 * v, v+1, v+2, v, v+2, v+3 with v0 = ul and v2 = dr. */
	for (g = 0; g + 6 <= count; g += 6)
	{
		float x0, y0, s0, t0, x2, y2, s2, t2, tmp;

		ofgl_vertex(idx[g + 0], &x0, &y0, &s0, &t0);
		ofgl_vertex(idx[g + 2], &x2, &y2, &s2, &t2);

		if (x2 < x0) { tmp = x0; x0 = x2; x2 = tmp; tmp = s0; s0 = s2; s2 = tmp; }
		if (y2 < y0) { tmp = y0; y0 = y2; y2 = tmp; tmp = t0; t0 = t2; t2 = tmp; }

		ofgl_blit_rect(x0, y0, x2, y2, s0, t0, s2, t2);
	}
}

/* ------------------------------------------------------------------------ *
 *  the GLAD loader seam -- gl1 resolves every gl* through here
 * ------------------------------------------------------------------------ */

/* Expensive detailed counters are opt-in; the ordinary overlay remains on. */
static cvar_t *hlp_profile_cv;
#define HLP_DETAIL (hlp_profile_cv && hlp_profile_cv->value >= 2)

static void
ofgl_noop(void)
{
}

#include "pocket_gl_decal.inc"
#include "pocket_gl_api.inc"
#include "pocket_gl_core.inc"
#include "pocket_gl_litcache.inc"
#include "pocket_gl_world.inc"
#include "pocket_gl_quick.inc"
#include "pocket_gl_performance.inc"

static void hlp_poll_completed_flip(void)
{
    if (!hlp_flip_fence || hlp_early.fence) return;
    int measure = hlp_pacing_enabled() && hlp_profile_mode == 3;
    uint32_t start = measure ? of_time_us() : 0;
    hlp_try_acquire(&hlp_early, hlp_flip_index, hlp_flip_fence);
    if (measure && hlp_early.fence) {
        uint32_t elapsed = of_time_us() - start;
        hlp_window.pace.acquire += elapsed;
        hlp_window.pace.early++;
        hlp_profile_present_wait += elapsed;
    }
}

void *
HLP_GL_GetProcAddress(const char *proc)
{
	if (!proc)
	{
		return NULL;
	}
	void *extra = hlp_gl_extra_proc(proc);
	if (extra) return extra;

	/* Quake2 probes all three spellings before choosing GL_POINTS. We render
	 * its textured-triangle particle fallback; claiming point support silently
	 * dropped every particle because DrawArrays has no point rasterizer. */
	if (!strncmp(proc, "glPointParameter", 16))
	{
		return NULL;
	}

	/* queries */
	if (!strcmp(proc, "glGetString"))		return (void *)ofgl_GetString;
	if (!strcmp(proc, "glGetError"))		return (void *)ofgl_GetError;
	if (!strcmp(proc, "glGetFloatv"))		return (void *)ofgl_GetFloatv;
	if (!strcmp(proc, "glGetIntegerv"))		return (void *)ofgl_GetIntegerv;

	/* state */
	if (!strcmp(proc, "glEnable"))			return (void *)ofgl_Enable;
	if (!strcmp(proc, "glDisable"))			return (void *)ofgl_Disable;
	if (!strcmp(proc, "glDepthMask"))		return (void *)ofgl_DepthMask;
	if (!strcmp(proc, "glTexEnvi"))			return (void *)ofgl_TexEnvi;
	if (!strcmp(proc, "glCullFace"))		return (void *)ofgl_CullFace;
	if (!strcmp(proc, "glFrontFace"))		return (void *)ofgl_FrontFace;
	if (!strcmp(proc, "glColor4f"))			return (void *)ofgl_Color4f;
	if (!strcmp(proc, "glColor4ub"))		return (void *)ofgl_Color4ub;
	if (!strcmp(proc, "glClearColor"))		return (void *)ofgl_ClearColor;
	if (!strcmp(proc, "glClear"))			return (void *)ofgl_Clear;
	if (!strcmp(proc, "glEnableClientState"))	return (void *)ofgl_EnableClientState;
	if (!strcmp(proc, "glDisableClientState"))	return (void *)ofgl_DisableClientState;
	if (!strcmp(proc, "glVertexPointer"))		return (void *)ofgl_VertexPointer;
	if (!strcmp(proc, "glTexCoordPointer"))		return (void *)ofgl_TexCoordPointer;
	if (!strcmp(proc, "glColorPointer"))		return (void *)ofgl_ColorPointer;

	/* 3D matrix stack + viewport (Stage 4) */
	if (!strcmp(proc, "glMatrixMode"))		return (void *)ofgl_MatrixMode;
	if (!strcmp(proc, "glLoadIdentity"))		return (void *)ofgl_LoadIdentity;
	if (!strcmp(proc, "glLoadMatrixf"))		return (void *)ofgl_LoadMatrixf;
	if (!strcmp(proc, "glMultMatrixf"))		return (void *)ofgl_MultMatrixf;
	if (!strcmp(proc, "glPushMatrix"))		return (void *)ofgl_PushMatrix;
	if (!strcmp(proc, "glPopMatrix"))		return (void *)ofgl_PopMatrix;
	/* GLES1 spellings FIRST -- these are the ones GLAD actually asks for on
	 * this build; the desktop names are kept so the seam works either way. */
	if (!strcmp(proc, "glFrustumf"))		return (void *)ofgl_Frustumf;
	if (!strcmp(proc, "glOrthof"))			return (void *)ofgl_Orthof;
	if (!strcmp(proc, "glDepthRangef"))		return (void *)ofgl_DepthRangef;
	if (!strcmp(proc, "glFrustum"))			return (void *)ofgl_Frustum;
	if (!strcmp(proc, "glOrtho"))			return (void *)ofgl_Ortho;
	if (!strcmp(proc, "glRotatef"))			return (void *)ofgl_Rotatef;
	if (!strcmp(proc, "glTranslatef"))		return (void *)ofgl_Translatef;
	if (!strcmp(proc, "glScalef"))			return (void *)ofgl_Scalef;
	if (!strcmp(proc, "glViewport"))		return (void *)ofgl_Viewport;

	/* textures */
	if (!strcmp(proc, "glBindTexture"))		return (void *)ofgl_BindTexture;
	/* gl1 resolves these to decide gl_config.multitexture; returning real
	 * per-unit setters (not the generic no-op) is what keeps TMU1's lightmap
	 * binds from clobbering TMU0's diffuse texture. */
	if (!strcmp(proc, "glActiveTexture") ||
		!strcmp(proc, "glActiveTextureARB"))	return (void *)ofgl_ActiveTexture;
	if (!strcmp(proc, "glClientActiveTexture") ||
		!strcmp(proc, "glClientActiveTextureARB"))
							return (void *)ofgl_ClientActiveTexture;
	if (!strcmp(proc, "glGenTextures"))		return (void *)ofgl_GenTextures;
	if (!strcmp(proc, "glDeleteTextures"))		return (void *)ofgl_DeleteTextures;
	if (!strcmp(proc, "glTexImage2D"))		return (void *)ofgl_TexImage2D;
	if (!strcmp(proc, "glTexSubImage2D"))		return (void *)ofgl_TexSubImage2D;

	/* draw */
	if (!strcmp(proc, "glDrawArrays"))		return (void *)ofgl_DrawArrays;
	if (!strcmp(proc, "glDrawElements"))		return (void *)ofgl_DrawElements;

	/* Never advertise optional extension entry points as no-op functions. */
	return hlp_gl_core_stub(proc);
}

/* ------------------------------------------------------------------------ *
 *  RI_* window/context glue (replaces gl1_sdl.c's SDL_GL implementation)
 * ------------------------------------------------------------------------ */

int
RI_PrepareForWindow(void)
{
	/* No GL window attributes to request -- the of_video framebuffer is
	 * already up (created by GLimp_InitGraphics). Return 0 = no extra flags. */
	return 0;
}

#include "pocket_gl_probe.inc"
#include "pocket_frame_texture_test.inc"
/* Request the actual scanout format, as the SM64 port does. Verify it
 * before writing any pixels: an indexed surface cannot hold our RGB565
 * output, even when its resolution is correct. */
static int
hlp_video_mode(int width, int height)
{
	of_video_mode_t want, mode;

	memset(&want, 0, sizeof(want));
	want.width = width;
	want.height = height;
	want.color_mode = OF_VIDEO_MODE_RGB565;
	/* Rows of 1,024 bytes would all fall on the same few lines of the GPU's
	 * render cache: 512x480 keeps the rows of 640x480. */
	if (width == 512) want.stride = 1280;
	if (of_video_check_mode(&want, &mode) != 0 || of_video_set_mode(&mode) != 0)
	{
		Com_Printf("of_gl1: failed to set %dx%d RGB565 video mode\n",
			want.width, want.height);
		return 0;
	}

	of_video_get_mode(&mode);
	if (mode.color_mode != OF_VIDEO_MODE_RGB565)
	{
		/* Older runtimes applied only the resolution through set_mode. */
		of_video_set_color_mode(OF_VIDEO_MODE_RGB565);
		of_video_get_mode(&mode);
	}
	if (mode.color_mode != OF_VIDEO_MODE_RGB565 ||
		mode.width != want.width || mode.height != want.height ||
		mode.stride < mode.width * 2 || (mode.stride & 1) ||
		mode.stride > OF_VIDEO_MAX_STRIDE)
	{
		Com_Printf("of_gl1: invalid video mode: %dx%d stride=%d color=%d\n",
			mode.width, mode.height, mode.stride, mode.color_mode);
		return 0;
	}
	ofgl_fb_width = mode.width;
	ofgl_fb_height = mode.height;
	ofgl_fb_stride = mode.stride;
	ofgl_fb_wide = mode.width == 512;
	ofgl_guard_x = mode.width > 320 ? 384.0f : 512.0f;
	return 1;
}

/* The depth buffer has the rows of the framebuffer. */
static int
hlp_depth_alloc(void)
{
	size_t zbytes = (size_t)ofgl_fb_stride * (size_t)ofgl_fb_height;
	uint8_t *zraw = (uint8_t *)malloc(zbytes + 64);

	if (!zraw)
	{
		return 0;
	}
	ofgl_zraw = zraw;
	uint8_t *aligned = (uint8_t *)(((uintptr_t)zraw + 63) & ~(uintptr_t)63);
	OFQ2_CacheClean(aligned, zbytes);
	ofgl_zbuf = (uint8_t *)of_uncached(aligned);
	ofgl_z_base = (uint32_t)(uintptr_t)ofgl_zbuf;
	ofgl_z_major = ofgl_fb_stride;
	hlp_state_forget();
	return 1;
}

/* The GPU must be idle. */
static void
hlp_depth_free(void)
{
	if (ofgl_zraw)
	{
		/* The CPU's cache may hold lines from before the GPU wrote here. */
		of_cache_inval_range((void *)(((uintptr_t)ofgl_zraw + 63) & ~(uintptr_t)63),
			(uint32_t)ofgl_z_major * ofgl_fb_height);
	}
	free(ofgl_zraw);
	ofgl_zraw = ofgl_zbuf = NULL;
	ofgl_z_base = 0;
	ofgl_z_major = 0;
}

/* size: width and height, NULL for 320x240. */
int
HLP_GL_Init(void *size)
{
	const int *want = size;

	ofgl_fb_clear.fb = NULL;
	hlp_first_present = 1;
	of_video_init();
	if (!hlp_video_mode(want ? want[0] : 320, want ? want[1] : 240) &&
		!hlp_video_mode(320, 240))
	{
		of_video_set_display_mode(OF_DISPLAY_TERMINAL);
		return false;
	}
	/* Keep the start-up picture until the first frame. A failure from here on
	 * ends in the terminal: every error path below switches to it. */
	Com_Printf("of_gl1: RGB565 %dx%d stride=%d\n",
		ofgl_fb_width, ofgl_fb_height, ofgl_fb_stride);


	/* Settle the kernel/display swap state with kernel-driven flips,
	 * clearing every back buffer through the UNCACHED alias (the display
	 * scans DRAM directly), before any drawing. Matches the soft renderer's
	 * SWimp_CreateRender; CMD_FLIP was found unreliable without this. */
	{
		int b;

		for (b = 0; b < 3; b++)
		{
			ofgl_refresh_fb();
			uint8_t *fb = ofgl_fb();

			if (!fb)
			{
				of_video_set_display_mode(OF_DISPLAY_TERMINAL);
				Com_Printf("of_gl1: video surface unavailable\n");
				return false;
			}
			extern void hlp_splash_draw(uint16_t *, unsigned, unsigned, unsigned);
			hlp_splash_draw((uint16_t *)fb, (unsigned)ofgl_fb_stride / 2, ofgl_fb_width, ofgl_fb_height);
			of_video_flip();
			of_video_wait_flip();
		}
		ofgl_refresh_fb();
	}

	/* Initialize CPU matrices and the GPU's truecolor screen-space triangle
	 * path. The depth buffer uses the uncached alias for GPU/CPU visibility. */
	/* bisect switches; see the OFGL_DRAW_* notes */
	hlp_gpu_cv = Cvar_Get("gl_pocket_gpu", "1", 0);
#ifdef HLP_CHECK_WORK
	hlp_short_cv = Cvar_Get("gl_pocket_short", "1023", 0);
#endif
	hlp_quad_cv = Cvar_Get("gl_pocket_quadbatch", "1", 0);
	hlp_profile_cv = Cvar_Get("gl_pocket_profile", "0", 0);
    extern void HLP_GL_StudioLODInit(void);
    HLP_GL_StudioLODInit();
	for(unsigned i=0;i<6;i++)hlp_profile_text[i][0]=0;
	hlp_frame_histogram_reset(&hlp_frame_hist);
	hlp_profile_mode=0;
	hlp_fragment_cv = Cvar_Get("gl_pocket_fragment", "1", 0);
	hlp_light_cv = Cvar_Get("gl_pocket_lightmaps", "7", 0);   /* 7: no grazing limit, decals after the lighting (8: decals before the lightmap pass, 9: masked entities in two passes, 6: all of that and the old limit) */
	hlp_shader_cv = Cvar_Get("gl_pocket_shader", "1", 0); /* material shader (OS30_SHADER cores) */
	hlp_fade_cv = Cvar_Get("gl_pocket_fadetint", "1", 0); /* screen fade as the shader's post tint */
	hlp_queue_cv = Cvar_Get("gl_pocket_queue", "2", 0); /* GPU software queue: 0 off, 1 on, 2 auto */
	hlp_rigpartial_cv = Cvar_Get("gl_pocket_rigpartial", "0", 0); /* GPU skinning of world models by bones (slower in qsim) */
	hlp_order_cv = Cvar_Get("gl_pocket_order", "1", 0); /* world from far to near without a depth test: 0 never, 1 while the CPU waits for the GPU, 2 always */
	hlp_band_cv = Cvar_Get("gl_pocket_band", "1", 0); /* the GPU clips what reaches far beyond the viewport (0: the CPU does) */
	hlp_rigfit_cv = Cvar_Get("gl_pocket_rigfit", "1.6", 0); /* how near to the eye the GPU may place a world model */
	/* Picture-changing experiments, all off by default */
	hlp_lmwarm_cv = Cvar_Get("gl_pocket_lmwarm", "4096", 0);   /* lightmap atlas rows warmed a frame (0: the old 128) */
	hlp_lmedge_cv = Cvar_Get("gl_pocket_lmedge", "0", 0);   /* 0: edge-on faces single pass too (1: the old two-pass rule) */
	hlp_farclip_cv = Cvar_Get("gl_pocket_farclip", "0", 0); /* far clip distance in units (0: the map's) */
	hlp_lmsmooth_cv = Cvar_Get("gl_pocket_lmsmooth", "1", 0); /* 1: smooth light in the single pass while the texture filter is on */
	hlp_lightlod_cv = Cvar_Get("gl_pocket_lightlod", "2", 0); /* models under ~96 px lit every other frame (0: every frame) */
	hlp_weapon_cv = Cvar_Get("gl_pocket_weapon", "1", 0);
	hlp_clear_cv = Cvar_Get("gl_pocket_clear", "0", 0);
	Cvar_Get("gl_pocket_watermesh", "1", 0); /* read at map load (GL_SubdivideSurface) */
	ofgl_draw_cv = Cvar_Get("ofgl_draw", "15", 0);
	ofgl_bisect_cv = Cvar_Get("ofgl_bisect", "0", 0);
	ofgl_world_cv = Cvar_Get("ofgl_world", "1", 0);
	ofgl_geometry_cv = Cvar_Get("ofgl_geometry", "1", 0);
    hlp_fetch_cv = Cvar_Get("gl_pocket_fetch", "1", 0);
    hlp_indexed_cv = Cvar_Get("gl_pocket_indexed_fetch", "1", 0);
    hlp_skin_cv = Cvar_Get("gl_pocket_skinning", "1", 0);

	ofgl_mat4_identity(ofgl_proj);
	ofgl_mat4_identity(ofgl_mv_stack[0]);
	ofgl_mv_sp = 0;
	ofgl_gpu_ok = 0;

	/* gl_pocket_fasttex 1 restores the fast texture tier (and its drains). */
	OFQ2_TexAllowFastTier(Cvar_Get("gl_pocket_fasttex","1",0)->value!=0.0f);
	hlp_dynfast_cv=Cvar_Get("gl_pocket_dynfast","1",0);
	if(!hlp_zone_reserve_save()){
		Com_Printf("Pocket GL: unable to reserve the save workspace\n");
		return false;
	}
	if (OFQ2_Init(ofgl_fb_stride))
	{
		hlp_gl_probe();
		ofgl_gpu_caps=HLP_GPU_Capabilities();
		hlp_fragment_refresh();
		hlp_state_forget();
		hlp_upload_cmd_refresh();
		ofgl_geometry_state_ready=0;
		hlp_lit_cv = Cvar_Get("gl_pocket_litcache", OFQ2_Supports(HLP_GPU_CAP_FRAGMENT)?"0":"1", 0);
		const struct of_capabilities *c = of_get_caps();

		Com_Printf("of_gl1: GPU caps: VERT_TRI=%d VCOLOR=%d VERT_TRI_RGB=%d "
			"XFORM_RGB=%d CLIP_LOAD=%d COMBINE=%d FASTTEX=%d GEOMETRY=%d WORKER=%d\n",
			OFQ2_Supports(OFQ2_CAP_VERT_TRI), OFQ2_Supports(OFQ2_CAP_VCOLOR),
			OFQ2_Supports(OFQ2_CAP_VERT_TRI_RGB),
			OFQ2_Supports(OFQ2_CAP_XFORM_RGB),
			OFQ2_Supports(OFQ2_CAP_CLIP_LOAD), OFQ2_Supports(OFQ2_CAP_COMBINE),
			OFQ2_HasFastTexMem(), OFQ2_Supports(OFQ2_CAP_GEOMETRY),
			OFQ2_Supports(OFQ2_CAP_GEOMETRY_WORKER));
		Com_Printf("of_gl1: raw GPU hw_features = 0x%08x\n",
			c ? c->hw_features : 0u);

		/* Depth is also shared by the ordered software fallback. */
		ofgl_gpu_ok = hlp_depth_alloc();
	}

	if (!ofgl_gpu_ok)
	{
		of_video_set_display_mode(OF_DISPLAY_TERMINAL);
		Com_Printf("of_gl1: 3D initialization failed: RGB565 GPU or depth buffer unavailable\n");
		OFQ2_Shutdown();
		ofgl_gpu_caps=0;
		hlp_fragment_refresh();
		return false;
	}
	Com_Printf("of_gl1: framebuffer %dx%d RGB565 truecolor; 2D HUD + GPU-raster 3D\n",
		ofgl_fb_width, ofgl_fb_height);
	hlp_draw_index=OFQ2_Supports(OFQ2_CAP_FLIP)?of_video_acquire_next(-1,0):-1;
    hlp_early.fence = 0;
    hlp_poll_flip = hlp_draw_index >= 0 && gEngfuncs.Sys_CheckParm("-pocket-early-flip")
                  ? hlp_poll_completed_flip : NULL;
    hlp_fixed_refresh = gEngfuncs.Sys_CheckParm("-pocket-fixed60") != 0;
    if (hlp_fixed_refresh) of_video_set_refresh_vtotal(OF_VIDEO_VTOTAL_60HZ);
	hlp_zone_set_reclaimer(hlp_lit_reclaim);
	if(gEngfuncs.Sys_CheckParm("-pocket-frame-texture-test"))hlp_frame_texture_test();
	return true;
}

/* gl_pocket_farclip (experiment): R_GetFarClip's distance, clamped. The
 * frustum's far plane then culls world nodes, surfaces and entities beyond
 * it: a clean cut-off to the clear colour, no fog. */
float HLP_GL_FarClip(float far)
{
    const float limit=hlp_farclip_cv?hlp_farclip_cv->value:0.0f;
    return limit>0.0f&&limit<far?limit:far;
}
/* Who waits for whom: by how many microseconds per picture the GPU is behind the
 * CPU, below 0 when it is idle until the next picture's first draw (an average
 * over about 4 pictures, begun anew at every step). Drawing the world from far to
 * near (pocket_world_order.inc) spares the GPU up to 8 ms at 640x480 and costs
 * the CPU about 1, so it pays as soon as the CPU waits, and until the GPU is idle
 * for longer than it saved. */
static int hlp_order_lag,hlp_order_on;
static void hlp_order_look(uint32_t waited)
{
    const uint32_t idle=HLP_GPU_WatchFlip(0)*1000u;
    int lag=idle?-(int)(idle<10000u?idle:10000u):(int)(waited<10000u?waited:10000u);
    waited=HLP_GPU_RoomWaited();
    lag+=waited<10000u?(int)waited:10000; /* with a full queue the CPU has waited earlier, while it drew */
    if(lag>10000)lag=10000; /* a menu of the system or the start of a level says nothing */
    hlp_order_lag+=(lag-hlp_order_lag)/4;
    if(hlp_order_on?hlp_order_lag<-(ofgl_fb_width*ofgl_fb_height/38):hlp_order_lag>1000){
        hlp_order_on=!hlp_order_on;hlp_order_lag=0;
    }
}
int HLP_GL_WorldOrder(void)
{
    const int mode=hlp_order_cv?(int)hlp_order_cv->value:0;
    return mode>=2||(mode==1&&hlp_order_on);
}
static void hlp_gl_acquire(void)
{
    uint32_t started=of_time_us();
    /* The kernel waits for the flip fence without pumping the SDK queue: the
     * CMD_FLIP (and everything before it) must be in the ring first. */
    {
        /* gl_pocket_queue: 0 off, 1 on, 2 auto (of_gpu.h OF_GPU_QUEUE_*) */
        int mode=hlp_queue_cv?(int)hlp_queue_cv->value:2;
        OFQ2_QueueFrame(mode<0||mode>2?2:mode);
    }
    uint32_t drained=hlp_pacing_enabled()?of_time_us():0;
    int next=hlp_take_buffer(&hlp_early,hlp_flip_index,hlp_flip_fence);
    hlp_order_look(of_time_us()-started);
    if(hlp_profile_enabled()){
        uint32_t done=of_time_us();
        hlp_profile_present_wait+=done-started;
        if(hlp_pacing_enabled()){
            hlp_window.pace.drain+=drained-started;
            hlp_window.pace.acquire+=done-drained;
        }
    }
    if(next<0||next>2)gEngfuncs.Host_Error("Pocket GPU: acquire failed (%d)",next);
    OFQ2_NotifyFlipRetired();ofgl_gpu_pending=0;
    hlp_texture_frame++; /* every draw of earlier frames has retired */
    hlp_upload_cmd_refresh();
    hlp_fragment_refresh();
    hlp_flip_fence=0;hlp_draw_index=next;
    ofgl_framebuffer=(uint8_t *)of_uncached(of_video_buffer_addr(next));
    ofgl_fb_clear.fb=NULL;
    hlp_retire_collect();
    OFQ2_BindFramebuffer(ofgl_framebuffer,ofgl_fb_stride);
    /* The engine asks for depth alone before a world view, as the original
     * does: the world covers every pixel (HLP_GL_WorldFrame). */
    if(!hlp_world_covers||hlp_deferred_clear!=GL_DEPTH_BUFFER_BIT){
        uint16_t saved_color=ofgl_clear565;
        if(hlp_deferred_clear)ofgl_clear565=hlp_deferred_color;
        ofgl_clear_fb565();ofgl_clear565=saved_color;
    }
    if((hlp_deferred_clear&GL_DEPTH_BUFFER_BIT)&&ofgl_zbuf){
        OFQ2_ClearDepth(ofgl_zbuf,ofgl_z_major,ofgl_fb_height,hlp_depth_cpu);
        ofgl_gpu_pending=1;
    }
    hlp_deferred_clear=0;
    OFQ2_KickNow();
}

static void hlp_gl_reveal_first_frame(void)
{
	if (!hlp_first_present) return;
	/* Only the first presentation blocks. A stalled initial GPU command
	 * must leave its diagnostics visible; subsequent frames stay async. */
	OFQ2_Finish();
	of_video_wait_flip();
	of_video_set_display_mode(OF_DISPLAY_FRAMEBUFFER);
	extern void hlp_boot_done(void);
	hlp_boot_done();
	hlp_first_present = 0;
}

void
HLP_GL_EndFrame(void)
{
	hlp_world_flush();
	hlp_light_finish();
	/* GL1 batches the last font/HUD texture until presentation. Flush it onto
	 * this draw buffer before the flip, just as the SDL backend does. */
	/* Xash completes immediate draws before presentation. */

	/* Present this frame, then clear the new draw buffer (RGB565) so the next
	 * frame starts clean (2D-only frames never call glClear). */

	ofgl_bisect_tick();
	{
		/* "Texture filtering" in the video options, saved with the renderer's settings */
		static cvar_t *nearest;
		if (!nearest) nearest = Cvar_Get("gl_texture_nearest", "0", 0);
		const int filter = nearest && nearest->value == 0;
		OFQ2_TextureFilter(filter);
		hlp_lm_smooth_look(filter);
	}
	if(hlp_draw_index>=0 && OFQ2_Supports(OFQ2_CAP_FLIP)){
		/* Nothing was drawn (a draw takes the buffer): the engine has such
		 * frames between two levels and while the menu opens. Keep the
		 * picture on screen instead of showing the cleared gray buffer. */
		if(!ofgl_framebuffer){
			hlp_profile_swap_wait();
			hlp_pacing_sample(-1);
			hlp_profile_frame();
			return;
		}
		/* Queue presentation and return to game logic/audio immediately. The
		 * next actual draw acquires a free buffer, after useful CPU work. */
		(void)ofgl_fb();
		if(hlp_flip_outstanding){
			/* No queue drain here: this waits for the previous frame's swap,
			 * whose CMD_FLIP retired at this frame's acquire (ofgl_fb above).
			 * Draining would block on this frame's own commands. */
			hlp_profile_swap_wait();
		}
		hlp_pacing_sample(hlp_draw_index);
		hlp_flip_index=hlp_draw_index;
		hlp_flip_fence=OFQ2_FlipTo(hlp_draw_index);
		if(!hlp_flip_fence)gEngfuncs.Host_Error("Pocket GPU: flip submission failed");
		HLP_GPU_WatchFlip(hlp_flip_fence);
		OFQ2_KickNow();ofgl_gpu_pending=1;hlp_flip_outstanding=1;
		ofgl_framebuffer=NULL;ofgl_fb_clear.fb=NULL;hlp_async_flips++;
		hlp_gl_reveal_first_frame();
		hlp_profile_frame();
		return;
	}

	/* Drain any 3D the HUD pass didn't already drain (e.g. a frame with no 2D):
	 * the kernel flip must not present a half-rasterised buffer. */
	if (ofgl_gpu_pending)
	{
		OFQ2_Finish();
		ofgl_gpu_pending = 0;
	}

	hlp_pacing_sample(-1);
	of_video_flip();
	hlp_profile_frame();
	hlp_gl_reveal_first_frame();
	ofgl_refresh_fb();
	/* of_video_surface() now names the next draw buffer; queue its clear on the
	 * GPU and publish it immediately, so the fill overlaps the client frame
	 * instead of costing the CPU a full-screen uncached memset. */
	ofgl_clear_fb565();
	if (ofgl_gpu_pending)
	{
		/* Advisory kicks retain short batches; this clear must start now. */
		OFQ2_KickNow();
	}
}

/* Another resolution while the game runs, between two frames. Returns 0 and
 * keeps the old one if there is no memory for the new depth buffer. */
int
HLP_GL_SetMode(int width, int height)
{
	const int old_width = ofgl_fb_width, old_height = ofgl_fb_height;
	int done = 0;

	if (width == old_width && height == old_height)
	{
		return 1;
	}
	if (!ofgl_gpu_ok)
	{
		return 0;
	}
	hlp_world_flush();
	hlp_light_finish();
	/* Take the buffer behind an outstanding flip, then wait for everything:
	 * nothing may still use the depth buffer or the old screen buffers. */
	(void)ofgl_fb();
	OFQ2_Finish();
	ofgl_gpu_pending = 0;
	of_video_wait_flip();
	hlp_depth_free();
	free(hlp_light_raw);
	hlp_light_raw = NULL;
	hlp_light_pixels = NULL;
	for (int attempt = 0; attempt < 2 && !done; attempt++)
	{
		int w = attempt ? old_width : width, h = attempt ? old_height : height;

		/* The picture goes black here until the next frame. */
		if (!hlp_video_mode(w, h) || !hlp_depth_alloc())
		{
			continue;
		}
		done = attempt ? -1 : 1;
	}
	if (!done)
	{
		gEngfuncs.Host_Error("Pocket GL: no memory for the depth buffer");
	}
	ofgl_fb_clear.fb = NULL;
	hlp_deferred_clear = 0;
	hlp_flip_fence = 0;
	hlp_flip_outstanding = 0;
	hlp_early.fence = 0;
	hlp_flip_index = -1;
	if (hlp_draw_index >= 0)
	{
		hlp_draw_index = of_video_acquire_next(-1, 0);
		ofgl_framebuffer = (uint8_t *)of_uncached(of_video_buffer_addr(hlp_draw_index));
	}
	else
	{
		ofgl_refresh_fb();
	}
	OFQ2_BindFramebuffer(ofgl_framebuffer, ofgl_fb_stride);
	ofgl_vp_x = ofgl_vp_y = 0;
	ofgl_vp_w = ofgl_fb_width;
	ofgl_vp_h = ofgl_fb_height;
	hlp_view_cleared[2] = hlp_view_cleared[3] = 0;
	ofgl_obj_dirty = 1;
	Com_Printf("of_gl1: RGB565 %dx%d stride=%d\n", ofgl_fb_width, ofgl_fb_height, ofgl_fb_stride);
	return done > 0;
}

void
HLP_GL_Shutdown(void)
{
    hlp_poll_flip = NULL;
    hlp_early.fence = 0;
    if (hlp_fixed_refresh) of_video_set_refresh_vtotal(OF_VIDEO_VTOTAL_AUTO);
    hlp_fixed_refresh = 0;
    extern void HLP_GL_StudioLODStats(void);
    HLP_GL_StudioLODStats();
    { extern void HLP_DetailStats(void); HLP_DetailStats(); }
    Com_Printf("HLP_TOPOLOGY_STATS hits=%u builds=%u bytes=%u exhausted=%u\n",hlp_topology_hits,hlp_topology_builds,hlp_topology_bytes,hlp_topology_exhausted);
	hlp_world_flush();
	int fragment_capability=OFQ2_Supports(HLP_GPU_CAP_FRAGMENT);
	int shader_capability=OFQ2_Supports(HLP_GPU_CAP_SHADER);
	/* The renderer is recreated by vid_restart. Drain before freeing any
	 * memory referenced by the GPU, including SDRAM textures and depth. */
	OFQ2_Shutdown();
	ofgl_gpu_caps=0;
	hlp_fragment_refresh();
	hlp_retire_collect();
	HLP_GL_ResetWorld();
	Com_Printf("HLP_GPU_STATS triangles=%u software_triangles=%u software_pixels=%u async_flips=%u texture_copies=%u retirement_stalls=%u\n",
		hlp_gpu_triangles,hlp_cpu_triangles,hlp_cpu_pixels,hlp_async_flips,hlp_texture_copies,hlp_retire_stalls);
	Com_Printf("HLP_WORLD_BATCH_STATS batches=%u surfaces=%u\n",hlp_world_batches,hlp_world_surfaces);
	Com_Printf("HLP_WORLD_CPU_STATS submit=%u state=%u clip=%u position=%u uv=%u near=%u far=%u span=%u precision=%u\n",
		hlp_world_cpu_reason[0],hlp_world_cpu_reason[1],hlp_world_cpu_reason[2],hlp_world_cpu_reason[3],
		hlp_world_cpu_reason[4],hlp_world_cpu_reason[5],hlp_world_cpu_reason[6],hlp_world_cpu_reason[7],hlp_world_cpu_reason[8]);
	Com_Printf("HLP_GEOMETRY_STATS triangles=%u cached_polygons=%u\n",hlp_geometry_triangles,hlp_geometry_builds);
	Com_Printf("HLP_TRANSFORM_STATS batches=%u indexed_batches=%u vertices=%u\n",hlp_raw_batches,hlp_array_batches,hlp_raw_vertices);
    Com_Printf("HLP_SKIN_STATS gpu_vertices=%u cpu_fallback_vertices=%u copies=%u\n",hlp_skin_vertices,hlp_skin_fallback_vertices,hlp_skin_copies);
    Com_Printf("HLP_SKIN_FIT attempts=%u state=%u fit=%u geometry=%u pool=%u range=%u no_world=%u bone_matrix=%u guard=%u near_far=%u grid=%u\n",
        hlp_skin_attempts,hlp_skin_reject[0],hlp_skin_reject[1],hlp_skin_reject[2],hlp_skin_reject[3],hlp_skin_reject[4],
        hlp_skin_fit[0],hlp_skin_fit[1],hlp_skin_fit[2],hlp_skin_fit[3],hlp_skin_fit[4]);
	Com_Printf("HLP_LIGHTMAP_STATS gpu_passes=%u composite_pixels=%u\n",hlp_light_passes,hlp_light_pixels_blended);
	Com_Printf("HLP_QUAD_STATS batches=%u merged=%u\n",hlp_quad_batches,hlp_quad_merged);
	Com_Printf("HLP_LM_REASONS lit=%u decal_near=%u entity=%u decals=%u dynamic=%u class=%u state=%u texture=%u atlas=%u uncached=%u block=%u graze_block=%u graze_page=%u\n",
		hlp_gc_stat[8],hlp_gc_stat[7],hlp_gc_stat[9],hlp_gc_stat[10],hlp_gc_stat[11],hlp_gc_stat[12],hlp_gc_stat[13],hlp_gc_stat[14],
		hlp_gc_stat[15],hlp_gc_stat[16],hlp_gc_stat[22],hlp_gc_stat[24],hlp_gc_stat[26]);
	{ uint32_t q[2]; OFQ2_QueueCounters(q); Com_Printf("HLP_QUEUE_STATS frames_on=%u switches=%u\n",q[0],q[1]); }
	Com_Printf("HLP_FRAGMENT_STATS capability=%d fog_uploads=%u blend_states=%u\n",
		fragment_capability,hlp_fragment_uploads,hlp_fragment_blends);
	if(shader_capability) /* material shader cores only: the release console is unchanged */
		Com_Printf("HLP_SHADER_STATS fog=%u lit=%u material=%u legacy=%u gl_fog=%u gl_fog_gpu=%u single_pass=%u fade_tinted=%u fade_quads=%u fade_mismatch=%u fade_multiply=%u\n",
			hlp_shader_stat[0],hlp_shader_stat[1],hlp_shader_stat[2],hlp_shader_stat[3],
			hlp_shader_stat[4],hlp_shader_stat[5],hlp_gc_stat[8],hlp_post_stat[0],hlp_post_stat[1],hlp_post_stat[2],hlp_post_stat[3]);
	hlp_zone_set_reclaimer(NULL);
	Com_Printf("HLP_LITCACHE_STATS hits=%u builds=%u pressure_reclaims=%u\n",hlp_lit_hits,hlp_lit_builds,hlp_lit_reclaims);
	Com_Printf("HLP_FALLBACK_STATS no_gpu=%u fog=%u depth=%u blend=%u gradient=%u alpha_test=%u npot=%u texture_alpha=%u no_blend=%u fast_pixels=%u\n",
		hlp_cpu_reasons[1],hlp_cpu_reasons[2],hlp_cpu_reasons[3],hlp_cpu_reasons[4],hlp_cpu_reasons[5],hlp_cpu_reasons[6],hlp_cpu_reasons[7],hlp_cpu_reasons[8],hlp_cpu_reasons[9],hlp_fast_pixels);
	free(hlp_light_raw);hlp_light_raw=NULL;hlp_light_pixels=NULL;hlp_light_active=hlp_light_blocked=0;
	hlp_draw_index=hlp_flip_index=-1;hlp_flip_fence=0;hlp_flip_outstanding=0;
	hlp_deferred_clear=0;
	ofgl_gpu_pending = 0;
	ofgl_gpu_ok = 0;
	OFGL_SetDrawBounds(NULL, NULL);
	OFGL_SetWorldDraw(0);
	ofgl_batch_world = 0;
	ofgl_framebuffer = NULL;
	ofgl_fb_clear.fb = NULL;
	for (int i = 0; i < OFGL_MAX_TEX; i++)
	{
		ofgl_release_tex(&ofgl_tex[i]);
	}
	for (int i = 0; i < OFGL_LM_BLOCKS; i++)
	{
		free(ofgl_lm[i]);
		ofgl_lm[i] = NULL;
	}
	ofgl_lm_bytes = 0;
	ofgl_lm_dropped = 0;
	ofgl_lm_cur = NULL;
	ofgl_lm_active = 0;
	hlp_depth_free();
	ofgl_flat_ready = 0;
	ofgl_gen_next = 1;
	ofgl_proj_sp = ofgl_mv_sp = 0;
	ofgl_proj_over = ofgl_mv_over = 0;
	ofgl_mat_mode = GL_MODELVIEW;
	ofgl_obj_dirty = 1;
	ofgl_active_tmu = ofgl_client_tmu = 0;
	memset(ofgl_tex_bound, 0, sizeof(ofgl_tex_bound));
	memset(&ofgl_va_vertex, 0, sizeof(ofgl_va_vertex));
	memset(ofgl_va_texcoord_tmu, 0, sizeof(ofgl_va_texcoord_tmu));
	memset(&ofgl_va_color, 0, sizeof(ofgl_va_color));
	ofgl_tex2d_on[0] = 1;
	ofgl_tex2d_on[1] = 0;
	ofgl_texenv[0] = ofgl_texenv[1] = GL_REPLACE;
	ofgl_depth_test = ofgl_depth_mask = 1;
	ofgl_blend_on = ofgl_cull_on = 0;
	ofgl_depth_scale = ofgl_view_scale = 1.0f;
	ofgl_cull_face = GL_FRONT;
	ofgl_front_face = GL_CCW;
	ofgl_Color4f(1, 1, 1, 1);
}

void
RI_SetVsync(void)
{
}

void
RI_UpdateGamma(void)
{
}

qboolean
RI_IsVSyncActive(void)
{
	return false;
}

void
RI_GetDrawableSize(int *width, int *height)
{
	if (width)
	{
		*width = ofgl_fb_wide ? 640 : ofgl_fb_width;
	}
	if (height)
	{
		*height = ofgl_fb_height;
	}
}

int
RI_GetSDLVersion(void)
{
	return 0;
}
