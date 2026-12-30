/*
 * Quake II openfpgaOS GPU command owner.
 */

#include "pocket_gl.h"
#include "of.h"
#include "of_cache.h"
#include "of_caps.h"
#include "of_gpu_profile_q2.h"
/* Keep the transport flush shared instead of expanding its CPU-ring/DMA
 * paths into every hot submission caller. Other SDK users keep the default. */
#define OF_GPU_FLUSH_INLINE __attribute__((noinline))
/* Stage commands through the SDK software queue (CPU-ring transport): the
 * ring-full spin becomes a FIFO in SDRAM pumped at emit time, in GPU waits
 * and from the 1 kHz timer.  Test builds may drop a private
 * of_gpu_queue_cfg.h next to this file to override the queue macros. */
#if defined(__has_include)
#if __has_include("of_gpu_queue_cfg.h")
#include "of_gpu_queue_cfg.h"
#endif
#endif
#ifndef OF_GPU_SOFT_QUEUE
#define OF_GPU_SOFT_QUEUE 1
#endif
#if !OF_GPU_SOFT_QUEUE
#undef OF_GPU_SOFT_QUEUE	/* cfg header asked for the unqueued transport */
#endif
/* Hand the pump 1,024-word batches (SDK default 256), a quarter of the ring:
 * the emit path pumps once per 1,024 staged words and a pump copies only when
 * a whole batch (or everything waiting) fits, so a GPU-bound frame still has
 * 3,072+ words in the ring at every refill, while the CPU pays fewer
 * reservation slow paths, pump calls and publishes. Units the timer closes
 * early, kicks with a fence/flip staged and every wait are unchanged. 512
 * gains less; 2,048 refills the ring late enough to cost more in waits. */
#ifndef OF_GPU_QUEUE_PUMP_WORDS
#define OF_GPU_QUEUE_PUMP_WORDS 1024u
#endif
/* Software queue of 16,384 words (SDK default 8,192). The renderer emits in
 * bursts: a wide world batch can stage more than ring (4,096) + queue words
 * while the GPU is still rasterizing an earlier pixel-heavy draw, and the CPU
 * then spins in the queue-full wait. The larger queue absorbs those bursts, so
 * the CPU goes on to its next work (the rest of the scene, studio setup) while
 * the GPU catches up. Commands, their order and every pixel are unchanged;
 * only the moment the pump publishes them moves. With a timed GPU model (qsim
 * scratch build at 16-32 clocks per fragment) this removes 1.5-8 ms of
 * queue-full waiting per frame in c4a3 and about 1 ms in a GPU-bound c1a0
 * firefight. 32,768 or 65,536 words gain nothing more, and 32,768 already
 * shrinks the level pool by one 64 KB step (c2a5e then loses LODs and maps);
 * this size costs 32 KB of BSS and leaves the pool unchanged. */
#ifndef OF_GPU_QUEUE_WORDS
#define OF_GPU_QUEUE_WORDS 16384u
#endif
/* AUTO (SDK cff494f): the queue costs CPU time on every emit and pays only
 * while the ring fills. of_gpu.h turns it on while ring waits exceed about
 * 0.5 ms a frame and off once the ring stops filling, switching only at the
 * frame boundary (OFQ2_QueueFrame). gl_pocket_queue 0/1 forces it off/on. */
#ifndef OF_GPU_QUEUE_MODE
#define OF_GPU_QUEUE_MODE OF_GPU_QUEUE_AUTO
#endif
#define OF_GPU_PALOOKUP_SLOTS 1 /* RGB565 output: no colour tables */
#include "of_gpu.h"
/* Material shader (0x69) and its fog curve (0x61) of the OS30_SHADER core.
 * Only of_gpu_set_shader() and of_gpu_shader_fog_table() are used: this file
 * keeps its own 0x60/0x66 emitters and shadows (HLP_GPU_SetFragmentState,
 * HLP_GPU_LightmapUnit), so the header's 0x60/0x66 setters stay unused. */
#include "of_gpu_shader.h"
#include "of_timer.h"
#include "of_texture.h"
#include "of_video.h"

#include "of_emit_q2.h"
#include "of_fastram.h"

#include <string.h>

#define OFQ2_CLEAN_ONCE_SLOTS 512
#define OFQ2_CLEAN_ONCE_HASH_SIZE 1024
#define OFQ2_CLEAN_ONCE_HASH_MASK (OFQ2_CLEAN_ONCE_HASH_SIZE - 1u)

typedef struct ofq2_clean_once_s {
	uintptr_t addr;
	uint32_t size;
} ofq2_clean_once_t;

static uint32_t ofq2_caps;
uint32_t hlp_gc_stat[32];
uint32_t hlp_gc_info[8];
/* Shadows of the sticky fragment state; of_emit_q2.h tests them inline. */
uint32_t hlp_fragment_state[3];
int hlp_fragment_state_valid;
static unsigned hlp_fragment_fog_serial;
/* Clears HLP_FRAGMENT_FOG on a core that uses this control bit for a constant
 * screen tint (GPU_STATUS bit 22, os30 of core 1.1.0). Such a core has no
 * distance fog, and with the bit set it would paint every pixel in the fog
 * colour. Cores with neither ignore the bit. */
static uint32_t hlp_fragment_control_mask=~0u;
int32_t hlp_fragment_depth_bias;
int hlp_offset_enabled;
static int hlp_offset_factor;
static int32_t hlp_offset_units;
uint32_t hlp_alpha_state[2];
int hlp_alpha_state_valid;
/* 0x66 shadow: base, {t_add,s_add}, control. Cleared with the GPU's own
 * state at soft reset (OFQ2_Init). */
static uint32_t hlp_lm_state[3];
static int hlp_lm_state_valid;
/* Unit setting of the lit run in progress (shift 0: none). */
static uint32_t hlp_lm_intent_base;
static unsigned hlp_lm_intent_pitch,hlp_lm_intent_shift;
static qboolean ofq2_ready;
static qboolean ofq2_pending;
static uint32_t hlp_read_epoch=1;
uint32_t HLP_GPU_ReadEpoch(void) { return hlp_read_epoch; }
static void hlp_reads_retired(void) { if(++hlp_read_epoch==0)hlp_read_epoch=1; }
static uint8_t *ofq2_bound_fb;
static int ofq2_bound_stride;
static ofq2_clean_once_t ofq2_clean_once_slots[OFQ2_CLEAN_ONCE_SLOTS];
static uint16_t ofq2_clean_once_hash[OFQ2_CLEAN_ONCE_HASH_SIZE];
static uint32_t ofq2_clean_once_next;

static uint32_t
ofq2_clean_hash(uintptr_t addr, uint32_t size)
{
	uint32_t x = (uint32_t)(addr >> 6) ^ (uint32_t)(addr >> 17) ^
		(size * 2654435761u);
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	return x & OFQ2_CLEAN_ONCE_HASH_MASK;
}

static int
ofq2_ranges_overlap(uintptr_t a, uint32_t asz, uintptr_t b, uint32_t bsz)
{
	uintptr_t ae = a + asz;
	uintptr_t be = b + bsz;
	return a < be && b < ae;
}

static void
ofq2_clean_once_unindex(uint32_t slot)
{
	if (slot >= OFQ2_CLEAN_ONCE_SLOTS)
	{
		return;
	}

	ofq2_clean_once_t *entry = &ofq2_clean_once_slots[slot];
	if (entry->addr == 0 || entry->size == 0)
	{
		return;
	}

	uint32_t h = ofq2_clean_hash(entry->addr, entry->size);
	if (ofq2_clean_once_hash[h] == slot + 1u)
	{
		ofq2_clean_once_hash[h] = 0;
	}
}

/* Sticky 0x4A surface-state shadow, shared by BOTH consumers — the
 * alias vert-tri path (0x4B, attr_q29 = 0) and the world records-only
 * param-tri path (0x4D, attr_q29 = 1).  Hardware contract: any 0x48
 * (>= 11 words), 0x49, or 0x4C header clears the GPU's tri_state_valid
 * (even on variants that drain the draw itself), so EVERY emission of
 * those commands in this file must set ofq2_tristate_dirty; 0x4B/0x4D
 * do not invalidate.  All 0x4A arming routes through OFQ2_SetTriState,
 * which re-emits only when the descriptor changed or the state was
 * dirtied — a missed dirty mark = stale sticky state = the GPU retires
 * 0x4B/0x4D as invisible no-op triangles. */
static uint32_t ofq2_tri_sent[HLP_TRI_WORDS] __attribute__((aligned(64))); /* its payload */
static int ofq2_tri_q29;
static qboolean ofq2_tristate_valid;
static qboolean ofq2_tristate_dirty = true;

/* 0x50 object-state shadow: the matrix + projection consts are frame-constant
 * for the world (only q29_shift varies per surface), so SetObjectState skips
 * re-emitting the 26-word command when nothing changed.  Invalidated on init
 * and once per frame (OFQ2_ObjectStateReset) — within a frame the GPU 0x50
 * register persists, but a reset/frame boundary can clear it. */
static ofq2_object_state_t ofq2_objstate_cur;
static qboolean ofq2_objstate_valid;

/* Fast-texture manager generation: OFQ2_TexReset bumps it so image_t handles
 * built in an older generation are detected stale and lazily re-created. */
static uint32_t ofq2_tex_generation = 1;
static uint32_t hlp_clear_generation;
static ofq2_texture_t hlp_clear_texture;

/* ofq2_texture_t (of_emit_q2.h) is cast to of_texture_t (of_texture.h); the
 * layouts must stay identical. Field order/types match by construction; guard
 * the size so a future drift fails the build rather than corrupting handles. */
typedef char ofq2_texture_layout_check[
	(sizeof(ofq2_texture_t) == sizeof(of_texture_t)) ? 1 : -1];

/* The texture route survives GPU soft reset and shutdown. Normalize it only
 * with an idle GPU and a reported fast-memory tier; SDRAM-only cores need no
 * route-register access. This does not recreate or migrate texture handles. */
static void
ofq2_texture_route_sdram(void)
{
	if (of_texture_has_fast_mem())
	{
		_of_gpu_route_fast_tex(0);
		_of_tex_bound = 0;
	}
}

/* Texture tier policy. With the fast tier enabled, the GPU's texture fetch
 * domain is an immediate MMIO route bit, so every switch between a fast-tier
 * texture and an SDRAM texture (dynamic lightmaps, alpha pairs that did not
 * fit) must drain the GPU first. Disabling the tier keeps every texture in
 * SDRAM at its upload address: the same texels are sampled, no switch or
 * drain ever happens, and no fast-tier upload (GPU idle + MMIO words) runs. */
static int ofq2_fast_tier_enabled = 1;
/* Bumped whenever the fast tier's allocator restarts (init/reset): fast-tier
 * copies owned by the GL layer are valid only within one epoch. */
static uint32_t ofq2_fast_epoch = 1;
uint32_t OFQ2_FastEpoch(void) { return ofq2_fast_epoch; }
uint32_t OFQ2_FastUsed(void)
{
#ifndef OF_PC
	return _of_tex_fast_top;
#else
	return 0;
#endif
}
uint32_t OFQ2_FastFree(void)
{
#ifndef OF_PC
	return _of_tex_fast_size > _of_tex_fast_top ? _of_tex_fast_size - _of_tex_fast_top : 0;
#else
	return 0;
#endif
}
/* Bump-allocate fast-tier bytes (16-byte aligned), or ~0u if none/full. */
uint32_t OFQ2_FastAlloc(uint32_t nbytes)
{
#ifndef OF_PC
	uint32_t need = (nbytes + 15u) & ~15u;
	if (!_of_tex_fast_size || _of_tex_fast_top + need > _of_tex_fast_size)
		return ~0u;
	uint32_t off = _of_tex_fast_top;
	_of_tex_fast_top += need;
	return off;
#else
	(void)nbytes;
	return ~0u;
#endif
}
/* Write bytes into the fast tier at a word-aligned offset. The upload port is
 * only valid with the GPU idle: callers drain first. */
void OFQ2_FastWrite(uint32_t off, const void *src, uint32_t nbytes)
{
#ifndef OF_PC
	_of_gpu_fast_tex_upload(off, (const uint32_t *)src, (nbytes + 3u) >> 2);
#else
	(void)off; (void)src; (void)nbytes;
#endif
}
/* 0x67: the same words as OFQ2_FastWrite, carried by the command stream.
 * The GPU stores them between draws, in order, 27 cycles per word. One
 * command (256 words) fits a software-queue unit. */
#define HLP_UPLOAD_CMD_WORDS 254u
void HLP_GPU_FastUpload(uint32_t off, const void *src, uint32_t nbytes, int flush)
{
#ifndef OF_PC
	const uint32_t *p = (const uint32_t *)src;
	uint32_t words = (nbytes + 3u) >> 2;
	if (!OFQ2_Supports(HLP_GPU_CAP_UPLOAD_CMD) || !words)
		return;
	hlp_gc_stat[3] += words;
	while (words)
	{
		uint32_t n = words > HLP_UPLOAD_CMD_WORDS ? HLP_UPLOAD_CMD_WORDS : words;
		_gpu_stream_reserve_words(2u + n);
		uint32_t *w = _gpu_ring_claim();
		w[0] = 0x67000000u | (1u + n);
		w[1] = (off & 0x00fffffcu) | ((flush && n == words) ? 0x80000000u : 0u);
		for (uint32_t i = 0; i < n; i++) w[2 + i] = p[i];
		_gpu_ring_commit(2u + n);
		off += n * 4u; p += n; words -= n;
	}
	ofq2_pending = true;
#else
	(void)off; (void)src; (void)nbytes; (void)flush;
#endif
}
/* Point a texture handle at a fast-tier copy. */
void OFQ2_TexSetFast(ofq2_texture_t *t, uint32_t off, uint16_t w, uint16_t h)
{
	of_texture_t *x = (of_texture_t *)t;
	x->width = w; x->height = h; x->_addr = off;
#ifndef OF_PC
	x->_flags = _OF_TEX_FAST;
#endif
}
int OFQ2_TexIsFast(const ofq2_texture_t *t)
{
#ifndef OF_PC
	return t && (t->flags & _OF_TEX_FAST) != 0;
#else
	(void)t; return 0;
#endif
}
static void ofq2_apply_fast_tier(void)
{
#ifndef OF_PC
	if (!ofq2_fast_tier_enabled)
		_of_tex_fast_size = 0u;
#endif
}
void OFQ2_TexAllowFastTier(int enable)
{
	ofq2_fast_tier_enabled = enable != 0;
}

/* Software-queue timer pump. Nothing else in the port uses the kernel timer
 * callback (the kernel has one slot, pinned at 1 kHz). The tick only removes
 * latency: every wait that needs the queue empty drains it explicitly. */
static int ofq2_queue_timer_on;
int OFQ2_FlipReached(uint32_t token);
static volatile uint32_t hlp_watch_flip, hlp_watch_ms;	/* the picture whose end is watched; milliseconds since then */
static void
ofq2_queue_tick(void)
{
	of_gpu_queue_tick();
	if (hlp_watch_flip && OFQ2_FlipReached(hlp_watch_flip))
		hlp_watch_ms++;
}
static void
ofq2_queue_timer_start(void)
{
#ifndef HLP_GPU_QUEUE_NO_TIMER
	if (of_gpu_queue_active() && !ofq2_queue_timer_on)
	{
		of_timer_set_callback(ofq2_queue_tick, 1000);
		ofq2_queue_timer_on = 1;
	}
#endif
}
static void
ofq2_queue_timer_stop(void)
{
	if (ofq2_queue_timer_on)
	{
		of_timer_stop();
		ofq2_queue_timer_on = 0;
	}
}

int
OFQ2_Init(int fb_stride)
{
	const struct of_capabilities *caps = of_get_caps();
	uint32_t hw;

	if (!caps || caps->gpu_base == 0)
	{
		ofq2_ready = false;
		return 0;
	}

	hw = caps->hw_features;
	if ((hw & OF_HW_GPU_SPAN) == 0)
	{
		ofq2_ready = false;
		return 0;
	}

	of_gpu_init();
	ofq2_queue_timer_start();

	/* of_gpu_init() soft-resets the GPU, clearing the hardware
	 * tri_state_valid latch; mirror that on the port side so the first
	 * SetTriState after any (re)init re-arms the HW unconditionally —
	 * otherwise a vid_restart that re-acquires identical fb/z/skin
	 * addresses could short-circuit the re-emit and silently drop the
	 * first alias model. */
	ofq2_tristate_valid = false;
	hlp_fragment_state_valid = 0;
	hlp_fragment_fog_serial++;
	hlp_fragment_depth_bias=0;
	hlp_offset_enabled=0;
	hlp_alpha_state_valid=0;
	hlp_lm_state_valid=0;
	hlp_lm_state[0]=hlp_lm_state[1]=hlp_lm_state[2]=0;
	hlp_lm_intent_shift=0;
	ofq2_tristate_dirty = true;
	memset(ofq2_tri_sent, 0, sizeof(ofq2_tri_sent));
	ofq2_tri_q29 = 0;
	ofq2_objstate_valid = false;
	memset(&ofq2_objstate_cur, 0, sizeof(ofq2_objstate_cur));

	ofq2_caps = OFQ2_CAP_SPAN;
	if (hw & OF_HW_GPU_PERSP)
	{
		ofq2_caps |= OFQ2_CAP_PERSP;
	}
	if (hw & OF_HW_GPU_ALPHA)
	{
		ofq2_caps |= OFQ2_CAP_ALPHA;
	}
	if (hw & OF_HW_GPU_VCOLOR)
	{
		ofq2_caps |= OFQ2_CAP_VCOLOR;
	}
	/* Screen-space truecolor triangle (0x4E) only needs the raw vert-tri plane
	 * derivation + per-vertex color -- NOT the param-tri edge walker. */
	if ((hw & OF_HW_GPU_VERT_TRI) && (hw & OF_HW_GPU_VCOLOR))
	{
		ofq2_caps |= OFQ2_CAP_VERT_TRI_RGB;
	}
	/* GPU-queued CMD_FLIP needs the kernel's acquire/buffer-addr
	 * services (same derivation as the Quake reference). */
	if (OF_SVC && OF_SVC->magic == OF_SVC_MAGIC && OF_SVC->count >= 14 &&
		OF_SVC->video_acquire_next && OF_SVC->video_buffer_addr)
	{
		ofq2_caps |= OFQ2_CAP_FLIP;
	}
	if (hw & OF_HW_GPU_PARAM_SPAN_LIST)
	{
		ofq2_caps |= OFQ2_CAP_PARAM_SPAN_LIST;
	}
	/* The dependent caps are meaningless without the span-list
	 * command itself — compose like the reference does. */
	if ((hw & (OF_HW_GPU_PARAM_SPAN_LIST | OF_HW_GPU_PARAM_SPAN_Z)) ==
		(OF_HW_GPU_PARAM_SPAN_LIST | OF_HW_GPU_PARAM_SPAN_Z))
	{
		ofq2_caps |= OFQ2_CAP_PARAM_SPAN_Z;
	}
	if ((hw & (OF_HW_GPU_PARAM_SPAN_LIST | OF_HW_GPU_PARAM_SPAN_ZTEST)) ==
		(OF_HW_GPU_PARAM_SPAN_LIST | OF_HW_GPU_PARAM_SPAN_ZTEST))
	{
		ofq2_caps |= OFQ2_CAP_PARAM_SPAN_ZTEST;
	}
	if ((hw & (OF_HW_GPU_PARAM_SPAN_LIST | OF_HW_GPU_PARAM_SPAN_Q29_SCALE)) ==
		(OF_HW_GPU_PARAM_SPAN_LIST | OF_HW_GPU_PARAM_SPAN_Q29_SCALE))
	{
		ofq2_caps |= OFQ2_CAP_Q29_SCALE;
	}
	/* the triangle walker emits ATTR_PERSP commands through the param
	 * header path — both dependencies must exist or the RTL header
	 * gate silently drops every triangle */
	if ((hw & (OF_HW_GPU_PARAM_TRI | OF_HW_GPU_PERSP |
			OF_HW_GPU_PARAM_SPAN_LIST)) ==
		(OF_HW_GPU_PARAM_TRI | OF_HW_GPU_PERSP |
			OF_HW_GPU_PARAM_SPAN_LIST))
	{
		ofq2_caps |= OFQ2_CAP_PARAM_TRI;
	}
	/* Vertex-triangle (0x4A sticky + 0x4B HW plane derivation) needs ONLY
	 * OF_HW_GPU_VERT_TRI — of_gpu.h gates the emitter on exactly that bit.
	 * It must NOT be chained off OFQ2_CAP_PARAM_TRI: the lean 3D bitstream
	 * (Pocket os30) ships the vert-tri derivation while deliberately cutting
	 * the 0x49 param-tri edge walker (bit 19 clear), so the old chain
	 * silently zeroed vert-tri, the transform front-end and the truecolor
	 * transform cluster on the one core that implements all three. */
	if (hw & OF_HW_GPU_VERT_TRI)
	{
		ofq2_caps |= OFQ2_CAP_VERT_TRI;
	}
	/* transform front-end (0x50 object state + 0x51 xform tri): its own
	 * feature bit, coupled to vert-tri in the RTL decode */
	if ((ofq2_caps & OFQ2_CAP_VERT_TRI) && (hw & OF_HW_GPU_XFORM_RGB))
	{
		ofq2_caps |= OFQ2_CAP_XFORM_TRI;
	}
	/* truecolor transform cluster (0x52 xform_tri_rgb): the RTL gates it on
	 * the xform-rgb feature plus the truecolor pair (vert-tri + vcolor). */
	if ((ofq2_caps & OFQ2_CAP_XFORM_TRI) && (ofq2_caps & OFQ2_CAP_VCOLOR))
	{
		ofq2_caps |= OFQ2_CAP_XFORM_RGB;
	}
	/* GPU vertex cache fed with CPU clip-space verts (0x56 + 0x54).  Its own
	 * bit, independent of the matrix MAC cluster — a build can ship the cache
	 * load without the transform front-end and vice versa. */
	if ((ofq2_caps & OFQ2_CAP_VERT_TRI) && (hw & OF_HW_GPU_CLIP_LOAD))
	{
		ofq2_caps |= OFQ2_CAP_CLIP_LOAD;
	}
	uint32_t geometry_status = GPU_STATUS;
	if ((ofq2_caps & OFQ2_CAP_CLIP_LOAD) &&
		(ofq2_caps & OFQ2_CAP_VERT_TRI_RGB) && (geometry_status & (1u << 10)))
	{
		ofq2_caps |= OFQ2_CAP_GEOMETRY;
		/* Status bit 11 distinguishes the independent worker from the
		 * inline geometry decoder, whose raw packet limit is three vertices. */
		if (geometry_status & (1u << 11)) ofq2_caps |= OFQ2_CAP_GEOMETRY_WORKER;
	}
	if ((ofq2_caps & OFQ2_CAP_VERT_TRI_RGB) && (geometry_status & (1u << 12)))
		ofq2_caps |= HLP_GPU_CAP_FRAGMENT;
	hlp_fragment_control_mask = (geometry_status & (1u << 22)) ? ~64u : ~0u;
	if ((ofq2_caps & HLP_GPU_CAP_FRAGMENT) && (geometry_status & (1u << 13)))
		ofq2_caps |= HLP_GPU_CAP_ALPHA_PLANE;
	if ((ofq2_caps & OFQ2_CAP_GEOMETRY_WORKER) && (geometry_status & (1u << 14)))
		ofq2_caps |= HLP_GPU_CAP_WIDE;
	if ((ofq2_caps & HLP_GPU_CAP_FRAGMENT) && (geometry_status & (1u << 15)))
		ofq2_caps |= HLP_GPU_CAP_OFFSET;
	if ((ofq2_caps & HLP_GPU_CAP_WIDE) && (geometry_status & (1u << 16)))
		ofq2_caps |= HLP_GPU_CAP_FETCH;
	if ((ofq2_caps & HLP_GPU_CAP_FETCH) && (geometry_status & (1u << 17)))
		ofq2_caps |= HLP_GPU_CAP_INDEXED_FETCH;
	/* full texel*C+D colour combiner (22-word 0x4E + control bit 30) */
	if ((ofq2_caps & OFQ2_CAP_VCOLOR) && (hw & OF_HW_GPU_COMBINE))
	{
		ofq2_caps |= OFQ2_CAP_COMBINE;
	}
	/* records-only param triangle (0x4A sticky + 0x4D): the same edge
	 * walker and plane datapath as 0x49, so it needs every PARAM_TRI
	 * dependency plus its own decode arm */
	if ((hw & OF_HW_GPU_PARAM_TRI_RECS) &&
		(ofq2_caps & OFQ2_CAP_PARAM_TRI))
	{
		ofq2_caps |= OFQ2_CAP_PARAM_TRI_RECS;
	}

	memset(ofq2_clean_once_slots, 0, sizeof(ofq2_clean_once_slots));
	memset(ofq2_clean_once_hash, 0, sizeof(ofq2_clean_once_hash));
	ofq2_clean_once_next = 0;
	ofq2_bound_fb = NULL;
	ofq2_bound_stride = fb_stride;
	ofq2_pending = false;

	/* fast-texture manager: read tex_fast_size now that the GPU is up
	 * (no-op / SDRAM-only when the target has no fast texture tier). */
	of_texture_init();
	ofq2_apply_fast_tier();
	ofq2_fast_epoch++;
	ofq2_texture_route_sdram();
	ofq2_tex_generation = 1;
	/* gc co-design commands. 0x67 writes fast texture memory, so it needs
	 * the tier; the lightmap unit lives in the fragment extension and reads
	 * its atlas from that tier too. Both bits read 0 on the card core. */
	if (of_texture_has_fast_mem() && (geometry_status & (1u << 18)))
		ofq2_caps |= HLP_GPU_CAP_UPLOAD_CMD;
	if ((ofq2_caps & HLP_GPU_CAP_UPLOAD_CMD) && (ofq2_caps & HLP_GPU_CAP_FRAGMENT) &&
		(geometry_status & (1u << 19)))
		ofq2_caps |= HLP_GPU_CAP_LIGHTMAP;
	/* OS30_SHADER (GPU_STATUS bit 21): 0x69 material program, 0x61 fog curve
	 * indexed by the Z-test depth. of_gpu_init() above cleared the SDK's
	 * shader/fog shadows (_gpu_state_valid), as the soft reset did the GPU's. */
	if ((ofq2_caps & HLP_GPU_CAP_FRAGMENT) && of_gpu_shader_available())
		ofq2_caps |= HLP_GPU_CAP_SHADER;
	hlp_shader_ready = (ofq2_caps & HLP_GPU_CAP_SHADER) != 0;

	ofq2_ready = true;
	hlp_clear_generation = 0;

	return 1;
}

/* ---- Fast-texture wrappers (the of_texture manager lives in this TU). ---- */

void
OFQ2_TexInit(void)
{
	if (!ofq2_ready)
		return;
	/* Reinitialization invalidates all handles: finish their draws first. */
	OFQ2_Finish();
	of_texture_init();
	ofq2_apply_fast_tier();
	ofq2_fast_epoch++;
	ofq2_texture_route_sdram();
	ofq2_tex_generation = 1;
	hlp_clear_generation = 0;
}

void
OFQ2_TexReset(void)
{
	if (!ofq2_ready)
		return;
	/* Drain before new uploads reuse offsets referenced by queued draws. */
	OFQ2_Finish();
	of_texture_reset();
	ofq2_fast_epoch++;
	ofq2_tex_generation++;
	hlp_clear_generation = 0;
}

uint32_t
OFQ2_TexGeneration(void)
{
	return ofq2_tex_generation;
}

static int hlp_upload_stream;
void HLP_GPU_UploadStream(int enable)
{
	hlp_upload_stream = enable && OFQ2_Supports(HLP_GPU_CAP_UPLOAD_CMD);
}
#ifndef OF_PC
/* of_texture_create's fast-tier branch with the words sent by 0x67: same
 * allocator, same offsets, no idle GPU needed. Returns 0 when the tier is
 * full (the caller keeps the SDK path, which then places the texture in SDRAM). */
static int
hlp_stream_create(of_texture_t *x, const void *pixels, uint16_t w, uint16_t h, uint32_t nbytes)
{
	if (!hlp_upload_stream || !_of_tex_fast_size ||
		_of_tex_fast_top + ((nbytes + 15u) & ~15u) > _of_tex_fast_size)
		return 0;
	uint32_t off = _of_tex_fast_top;
	HLP_GPU_FastUpload(off, pixels, nbytes, 0);
	_of_tex_fast_top = (off + nbytes + 15u) & ~15u;
	x->width = w; x->height = h; x->_src = pixels;
	x->_addr = off; x->_flags = _OF_TEX_FAST;
	return 1;
}
#endif

void
OFQ2_TexCreate(ofq2_texture_t *t, const void *pixels,
	uint16_t w, uint16_t h, uint32_t nbytes)
{
	if (!t || !pixels)
		return;
#ifndef OF_PC
	if (ofq2_ready && hlp_stream_create((of_texture_t *)t, pixels, w, h, nbytes))
		return;
#endif
	/* The GPU reads the source in place on SDRAM-only targets, and the
	 * fast upload reads it too — commit it from the CPU D-cache first. */
	if (ofq2_ready)
		OFQ2_CacheClean(pixels, nbytes);
	/* The SDK upload port is only valid with the GPU idle. Lazy creation
	 * can happen after another surface has already submitted raster work. */
	if (ofq2_ready && of_texture_has_fast_mem())
	{
		hlp_gc_stat[6]++;
		of_gpu_finish();
	}
	of_texture_create((of_texture_t *)t, pixels, w, h, nbytes);
}

void
OFQ2_TexSetColormap(const void *cm, uint32_t nbytes)
{
	if (!ofq2_ready || !cm)
		return;
	OFQ2_Finish();
	/* of_texture_set_colormap points the GPU at `cm` in place for the SDRAM
	 * domain (and copies it into fast memory if present); commit the CPU
	 * writes so the GPU's AXI fetch sees them. */
	OFQ2_CacheClean(cm, nbytes);
	of_texture_set_colormap(cm, nbytes);
	GPU_TEX_FLUSH = 1;
}

uint32_t HLP_GPU_TexCreateAlphaPair(ofq2_texture_t *t,const void *pixels,
    const uint8_t *alpha,uint16_t w,uint16_t h)
{
    /* Both cache ports share one fetch domain. Reserve space for both planes
     * before uploading either; a full fast tier must never split the pair. */
    uint32_t n=(uint32_t)w*h;
    OFQ2_CacheClean(pixels,n*2);OFQ2_CacheClean(alpha,n);
#ifndef OF_PC
    uint32_t need=((n*2+15)&~15u)+((n+15)&~15u);
    if(hlp_upload_stream && _of_tex_fast_size && need<=of_texture_budget_free()){
        of_texture_t a;
        hlp_stream_create((of_texture_t *)t,pixels,w,h,n*2);
        hlp_stream_create(&a,alpha,w,h,n);
        return of_texture_gpu_addr(&a);
    }
    if(_of_tex_fast_size && need<=of_texture_budget_free()){
        hlp_gc_stat[6]++;
        of_gpu_finish();
        of_texture_t a;
        of_texture_create((of_texture_t *)t,pixels,w,h,n*2);
        of_texture_create(&a,alpha,w,h,n);
        return of_texture_gpu_addr(&a);
    }
    of_texture_create_dynamic((of_texture_t *)t,(void *)pixels,w,h);
    return _of_tex_gpu_addr(alpha);
#else
    of_texture_create((of_texture_t *)t,pixels,w,h,n*2);return 0;
#endif
}

uint32_t HLP_GPU_TexCreateDynamic(ofq2_texture_t *t,void *pixels,
    const uint8_t *alpha,uint16_t w,uint16_t h)
{
    /* Updating a lightmap must not consume a fresh fast-bank allocation each
     * frame. The renderer owns cache-cleaned, immutable-until-retired SDRAM
     * storage for both planes, so no CPU upload or bank allocation is needed. */
    of_texture_create_dynamic((of_texture_t *)t,pixels,w,h);
#ifndef OF_PC
    return alpha?_of_tex_gpu_addr(alpha):0;
#else
    return 0;
#endif
}

void
OFQ2_TexBind(const ofq2_texture_t *t)
{
	if (!ofq2_ready || !t)
		return;
	of_texture_bind((const of_texture_t *)t);
}

void
OF_FASTTEXT OFQ2_TexBindDomain(const ofq2_texture_t *t)
{
	int want_fast;

	if (!ofq2_ready || !t || !_of_tex_fast_size)
		return;	/* SDRAM-only target: one domain, nothing to route */
	want_fast = (t->flags & _OF_TEX_FAST) ? 1 : 0;
	if (want_fast == _of_tex_bound)
		return;	/* already in this tier — the common per-surface no-op */
	hlp_gc_stat[6]++;
	of_gpu_finish();			/* drain before the fetch-domain switch */
	_of_gpu_route_fast_tex(want_fast);
	GPU_PALOOKUP_BASE = (want_fast && _of_tex_cmap_has_fast)
			  ? _of_tex_cmap_fast : _of_tex_cmap_sdram;
	_of_tex_bound = want_fast;
}

void
OFQ2_TexDomainSDRAM(void)
{
	if (!ofq2_ready || !_of_tex_fast_size || _of_tex_bound == 0)
		return;
	of_gpu_finish();
	_of_gpu_route_fast_tex(0);
	GPU_PALOOKUP_BASE = _of_tex_cmap_sdram;
	_of_tex_bound = 0;
}

void
OFQ2_Shutdown(void)
{
	if (ofq2_ready)
	{
		OFQ2_Finish();
		ofq2_texture_route_sdram();
		of_gpu_shutdown();	/* drains the queue (of_gpu_finish) */
		ofq2_queue_timer_stop();
	}

	ofq2_ready = false;
	ofq2_caps = 0;
	hlp_shader_ready = 0;
	ofq2_bound_fb = NULL;
	ofq2_bound_stride = 0;
	ofq2_pending = false;
}

int
OFQ2_Supports(uint32_t cap)
{
	return ofq2_ready && ((ofq2_caps & cap) == cap);
}

uint32_t HLP_GPU_Capabilities(void)
{
	return ofq2_ready ? ofq2_caps : 0;
}

uint32_t HLP_GPU_WaitTime(int enabled)
{
	hlp_profile_active=enabled;
	return hlp_profile_wait_us;
}
uint32_t HLP_GPU_WaitSample(void)
{
	return hlp_profile_wait_us;
}
/* For the choice of the world's drawing order (hlp_order_look). */
uint32_t HLP_GPU_RoomWaited(void)
{
	const uint32_t us = hlp_room_us;
	hlp_room_us = 0;
	return us;
}
/* Count the milliseconds from the end of this picture on; 0: stop. Returns the count so far. */
uint32_t HLP_GPU_WatchFlip(uint32_t token)
{
	const uint32_t ms = hlp_watch_ms;
	hlp_watch_flip = 0;
	hlp_watch_ms = 0;
	hlp_watch_flip = token;
	return ms;
}
unsigned hlp_model_stage_depth,hlp_model_drains;

int
OFQ2_HasFastTexMem(void)
{
	return of_texture_has_fast_mem();
}

void
OFQ2_TextureFilter(int on)
{
	if (!ofq2_ready || (on != 0) == (_of_gpu_tex_filter != 0))
	{
		return;
	}

	of_gpu_finish();
	_of_gpu_set_tex_filter(on, _of_tex_bound == 1);
}

void
OFQ2_BindFramebuffer(uint8_t *fb, int stride)
{
	if (!ofq2_ready || !fb)
	{
		return;
	}

	if (ofq2_bound_fb == fb && ofq2_bound_stride == stride)
	{
		return;
	}

	of_gpu_set_framebuffer((uint32_t)(uintptr_t)fb, (uint16_t)stride);
	ofq2_bound_fb = fb;
	ofq2_bound_stride = stride;
}

void
OFQ2_Kick(void)
{
	if (ofq2_ready)
	{
		of_gpu_kick();
	}
}

/* Publish a frame-boundary batch without waiting for its GPU completion. */
void
OFQ2_KickNow(void)
{
	if (ofq2_ready)
	{
		of_gpu_kick_now();
	}
}

/* perf forensics: microseconds spent waiting for the GPU, and the
 * volume of submitted span work — read+reset by the renderer's perf
 * heartbeat each window */
uint32_t ofq2_stat_sync_us;
uint32_t ofq2_stat_lists;
uint32_t ofq2_stat_records;

/* which call site is draining: 0 = CPU drawers (alias fallback,
 * particles, translucency), 1 = 2D prepare, 2 = turb/water z barrier,
 * 3 = presentation/fb-validate */
uint8_t ofq2_sync_tag;
uint32_t ofq2_stat_sync_site[4];
uint32_t ofq2_stat_2d;	/* 2D GPU draws this window (chars + pics) */
uint32_t ofq2_stat_verttri;	/* vert-tri (0x4B) draws emitted this window */
uint32_t ofq2_stat_trirecs;	/* records-only tri (0x4D) draws this window */
uint32_t ofq2_stat_tristate;	/* sticky-state (0x4A) re-arms this window:
				 * trirecs/tristate is the header-dedup hit
				 * rate vs the 0x49 baseline (17 vs 38 words
				 * per triangle, +17 per re-arm) */
uint32_t ofq2_stat_2d_us;	/* us building 2D GPU blits this window */

/* Ring-backpressure counts, not elapsed time. MMIO polling latency varies;
 * use the optional episode timers to measure time spent waiting. */
void
OFQ2_RingStats(uint32_t *waits, uint32_t *spins,
	uint32_t *dma_waits, uint32_t *dma_spins)
{
	*waits = _gpu_dbg_ring_waits;
	*spins = _gpu_dbg_ring_spin_iters;
	*dma_waits = _gpu_dbg_dma_waits;
	*dma_spins = _gpu_dbg_dma_spin_iters;
	_gpu_dbg_ring_waits = 0;
	_gpu_dbg_ring_spin_iters = 0;
	_gpu_dbg_dma_waits = 0;
	_gpu_dbg_dma_spin_iters = 0;
}

/* Software-queue counters since the previous call: [0] queue high-water mark
 * (words), [1] units, [2] words staged, [3] pumps, [4] publishes, [5] RDPTR
 * polls, [6] timer pumps, [7] timer words, [8] queue-full waits, [9] their
 * spins, [10] drain waits, [11] their spins, [12] units closed by a flush or
 * wait, [13] units closed at the timer's request. Returns 0 without the queue. */
int
OFQ2_QueueStats(uint32_t out[14])
{
	of_gpu_queue_stats_t s;
	int active = ofq2_ready ? of_gpu_queue_stats(&s, 1) : 0;

	if (!active)
		memset(&s, 0, sizeof(s));
	out[0] = s.high_water; out[1] = s.units; out[2] = s.words;
	out[3] = s.pumps; out[4] = s.publishes; out[5] = s.rdptr_polls;
	out[6] = s.tick_pumps; out[7] = s.tick_words;
	out[8] = s.block_waits; out[9] = s.block_spins;
	out[10] = s.drain_waits; out[11] = s.drain_spins;
	out[12] = s.flush_closes; out[13] = s.tick_closes;
	return active;
}

/* Put every staged command in the GPU ring. Required before any wait the
 * SDK does not own: the kernel's of_video_acquire_next() spins on the flip
 * fence without pumping the queue. */
void
OFQ2_QueueDrain(void)
{
	if (ofq2_ready)
	{
		of_gpu_queue_drain();
	}
}

/* Frame boundary, before of_video_acquire_next(): drains the queue (as
 * OFQ2_QueueDrain) and lets AUTO switch it on or off for the next frame.
 * mode: OF_GPU_QUEUE_OFF, _ON or _AUTO (gl_pocket_queue). */
static uint32_t ofq2_queue_frames_on, ofq2_queue_switches;
void
OFQ2_QueueFrame(int mode)
{
	if (!ofq2_ready)
		return;
	if (mode != of_gpu_queue_mode())
		of_gpu_queue_set_mode(mode);
	int was = of_gpu_queue_active();
	int on = of_gpu_queue_frame();
	if (on != was) ofq2_queue_switches++;
	if (on)
	{
		ofq2_queue_frames_on++;
		ofq2_queue_timer_start();
	}
	else
		ofq2_queue_timer_stop();
}
void
OFQ2_QueueCounters(uint32_t out[2])
{
	out[0] = ofq2_queue_frames_on;
	out[1] = ofq2_queue_switches;
}

void
OFQ2_Finish(void)
{
	if (ofq2_ready && ofq2_pending)
	{
		uint32_t t0 = of_time_us();
		uint32_t dt;

		if (hlp_model_stage_depth)
			hlp_model_drains++;
		hlp_gc_stat[5]++;
		of_gpu_finish();
		dt = of_time_us() - t0;
		ofq2_stat_sync_us += dt;
		ofq2_stat_sync_site[ofq2_sync_tag & 3] += dt;
		ofq2_pending = false;
		hlp_reads_retired();
	}
}

void
OFQ2_PrepareForCPU(void)
{
	OFQ2_Finish();
}

uint32_t
OFQ2_FlipTo(int idx)
{
	if (!ofq2_ready)
	{
		return 0;
	}

	return of_gpu_flip_to(idx);
}

int
OFQ2_FlipReached(uint32_t token)
{
#ifdef OF_PC
    (void)token;
    return 0;
#else
    return ofq2_ready && (int32_t)(GPU_FENCE_REACHED - token) >= 0;
#endif
}

void
OFQ2_NotifyFlipRetired(void)
{
	/* of_video_acquire_next() proved the queued CMD_FLIP retired,
	 * which orders after every prior raster command in the ring. */
	ofq2_pending = false;
    hlp_reads_retired();
}

void
OFQ2_TextureCacheFlush(void)
{
	if (ofq2_ready)
	{
		/* This is immediate MMIO, not an ordered ring command. A flush
		 * clears the alpha request/response queues as well as texture tags;
		 * issuing it during a draw can discard live fragment responses.
		 * Drain the SDK stream directly, including queued flips and clears. */
		hlp_gc_stat[6]++;
		of_gpu_finish();
		GPU_TEX_FLUSH = 1;
	}
}

void
OFQ2_CacheClean(const void *addr, uint32_t size)
{
	volatile const uint32_t *p;
	uintptr_t a, start, end;
	uint32_t sink = 0;

	if (!addr || size == 0)
	{
		return;
	}

	of_cache_flush_range((void *)addr, size);

	/* of_cache_flush_range's trailing fence orders the CPU but does
	 * NOT wait for d_axi writebacks to reach SDRAM (see the kernel
	 * HAL's own comment); the GPU may fetch these texels microseconds
	 * after submit. Re-read each line through the cached alias — the
	 * refill on d_axi drains the pending writebacks first (the
	 * reference port's readback fence). */
	start = (uintptr_t)addr & ~(uintptr_t)63u;
	end = ((uintptr_t)addr + size + 63u) & ~(uintptr_t)63u;
	for (a = start; a < end; a += 64u)
	{
		p = (volatile const uint32_t *)a;
		sink ^= *p;
	}
	(void)sink;
}

void
OFQ2_CacheCleanOnce(const void *addr, uint32_t size)
{
	uintptr_t a;
	uint32_t h, slot;

	if (!addr || size == 0)
	{
		return;
	}

	a = (uintptr_t)addr;
	h = ofq2_clean_hash(a, size);
	slot = ofq2_clean_once_hash[h];
	if (slot)
	{
		ofq2_clean_once_t *entry = &ofq2_clean_once_slots[slot - 1u];
		if (entry->addr == a && entry->size == size)
		{
			return;
		}

		/* (#18) Hash bucket is occupied by a DIFFERENT (addr,size) — a
		 * collision. Only then can our entry still be living in some other
		 * slot, so only then is the full table scan worthwhile. When the
		 * bucket is empty (slot==0) our entry cannot be in the table at all
		 * (every insert sets its bucket; eviction/forget clears it), so the
		 * ~512-wide scan is provably futile — skip it on the common
		 * first-clean-of-a-texture path. */
		for (uint32_t i = 0; i < OFQ2_CLEAN_ONCE_SLOTS; i++)
		{
			if (ofq2_clean_once_slots[i].addr == a &&
				ofq2_clean_once_slots[i].size == size)
			{
				ofq2_clean_once_hash[h] = (uint16_t)(i + 1u);
				return;
			}
		}
	}

	OFQ2_CacheClean(addr, size);

	ofq2_clean_once_unindex(ofq2_clean_once_next);
	ofq2_clean_once_slots[ofq2_clean_once_next].addr = a;
	ofq2_clean_once_slots[ofq2_clean_once_next].size = size;
	ofq2_clean_once_hash[h] = (uint16_t)(ofq2_clean_once_next + 1u);
	ofq2_clean_once_next =
		(ofq2_clean_once_next + 1u) % OFQ2_CLEAN_ONCE_SLOTS;
}

void
OFQ2_CacheCleanForget(const void *addr, uint32_t size)
{
	uintptr_t a;

	if (!addr || size == 0)
	{
		return;
	}

	a = (uintptr_t)addr;
	for (uint32_t i = 0; i < OFQ2_CLEAN_ONCE_SLOTS; i++)
	{
		ofq2_clean_once_t *entry = &ofq2_clean_once_slots[i];
		if (entry->addr && ofq2_ranges_overlap(a, size, entry->addr, entry->size))
		{
			ofq2_clean_once_unindex(i);
			entry->addr = 0;
			entry->size = 0;
		}
	}
}

void
OFQ2_PalookupUpload(int slot, const void *data, uint32_t size)
{
	if (!ofq2_ready || !data || slot < 0)
	{
		return;
	}

	/* The GPU reads palookup bytes through the texture cache; make the
	 * upload visible to in-flight and future fetches alike. */
	OFQ2_Finish();
	of_gpu_palookup_upload((uint8_t)slot, (const uint8_t *)data, size);
	GPU_TEX_FLUSH = 1;
}

/* last-N GPU submission log — dumped by the .text watchdog when code
 * memory corrupts, to identify the scribbling command */
#define OFQ2_CMDLOG_N 8
typedef struct {
	uint32_t fb_base, z_base;
	uint8_t z_mode, attr_mode, flags;
	uint16_t maxv, maxcount, nrec;
} ofq2_cmdlog_t;
static ofq2_cmdlog_t ofq2_cmdlog[OFQ2_CMDLOG_N];
static uint32_t ofq2_cmdlog_next;


void
OFQ2_CmdLogDump(void)
{
	uint32_t i;

	for (i = 0; i < OFQ2_CMDLOG_N; i++)
	{
		const ofq2_cmdlog_t *e =
			&ofq2_cmdlog[(ofq2_cmdlog_next + i) % OFQ2_CMDLOG_N];

		Com_Printf("  cmd[-%u] fb=%08x z=%08x zm=%u am=%u fl=%02x maxv=%u maxc=%u n=%u\n",
			OFQ2_CMDLOG_N - i, e->fb_base, e->z_base, e->z_mode,
			e->attr_mode, e->flags, e->maxv, e->maxcount, e->nrec);
	}
}

int
OFQ2_DrawParamSpanList(const ofq2_param_span_list_t *params,
		const ofq2_param_span_record_t *records, uint32_t record_count)
{
	ofq2_cmdlog_t *e;
	uint32_t i;

	if (!OFQ2_Supports(OFQ2_CAP_PARAM_SPAN_LIST) ||
		!params || !records || record_count == 0)
	{
		return 0;
	}

	e = &ofq2_cmdlog[ofq2_cmdlog_next % OFQ2_CMDLOG_N];
	ofq2_cmdlog_next++;
	e->fb_base = params->fb_base;
	e->z_base = params->z_base;
	e->z_mode = params->z_mode;
	e->attr_mode = params->attr_mode;
	e->flags = params->flags;
	e->maxv = 0;
	e->maxcount = 0;
	e->nrec = (uint16_t)record_count;
	for (i = 0; i < record_count; i++)
	{
		if (records[i].v > e->maxv)
			e->maxv = records[i].v;
		if (records[i].count > e->maxcount)
			e->maxcount = records[i].count;
	}

	ofq2_stat_lists++;
	ofq2_stat_records += record_count;

	of_gpu_draw_param_span_list((const of_gpu_param_span_list_t *)params,
		(const of_gpu_param_span_record_t *)records, record_count);
	ofq2_tristate_dirty = true;
	ofq2_pending = true;
	return (int)record_count;
}

int
OFQ2_DrawParamTri(const ofq2_param_span_list_t *params,
		const int16_t vx[3], const int16_t vy[3],
		int16_t clip_x0, int16_t clip_x1,
		int16_t clip_y0, int16_t clip_y1)
{
	of_gpu_tri_vert_t v[3];
	ofq2_cmdlog_t *e;
	int i;

	if (!OFQ2_Supports(OFQ2_CAP_PARAM_SPAN_LIST | OFQ2_CAP_PARAM_TRI) ||
		!params || !vx || !vy)
	{
		return 0;
	}

	e = &ofq2_cmdlog[ofq2_cmdlog_next % OFQ2_CMDLOG_N];
	ofq2_cmdlog_next++;
	e->fb_base = params->fb_base;
	e->z_base = params->z_base;
	e->z_mode = params->z_mode;
	e->attr_mode = params->attr_mode;
	e->flags = params->flags;
	e->maxv = (uint16_t)clip_y1;
	e->maxcount = (uint16_t)(clip_x1 - clip_x0);
	e->nrec = 0xFFFF;	/* marks a HW-walked triangle in the log */

	for (i = 0; i < 3; i++)
	{
		v[i].x = vx[i];
		v[i].y = vy[i];
	}

	ofq2_stat_lists++;

	/* Records-only lowering (0x4A sticky surface state + 17-word 0x4D
	 * per triangle instead of one 38-word 0x49): take it whenever the
	 * cap is present and the attr mode is PERSP-family — the sticky
	 * control word can only express PERSP/PERSP_Q29.  The per-triangle
	 * q29 shift rides in the 0x4D payload, so a varying shift does NOT
	 * force a re-arm; only the MODE bit (attr_q29) is sticky.  Even a
	 * full surface switch (0x4A + 0x4D = 34 words) beats one 0x49.
	 * Degenerate clips fall through so the 0x49 emitter's refusal keeps
	 * today's behavior. */
	if ((ofq2_caps & OFQ2_CAP_PARAM_TRI_RECS) &&
		(params->attr_mode == OFQ2_PARAM_ATTR_PERSP ||
			params->attr_mode == OFQ2_PARAM_ATTR_PERSP_Q29) &&
		clip_x0 < clip_x1 && clip_y0 < clip_y1)
	{
		ofq2_tri_state_t st;

		memset(&st, 0, sizeof(st));
		st.fb_base = params->fb_base;
		st.fb_major_step = params->fb_major_step;
		st.fb_minor_step = params->fb_minor_step;
		st.tex_addr = params->tex_addr;
		st.tex_width = params->tex_width;
		st.tex_w_mask = params->tex_w_mask;
		st.tex_h_mask = params->tex_h_mask;
		st.flags = params->flags;
		st.colormap_id = params->colormap_id;
		st.z_mode = params->z_mode;
		st.clamp_min[0] = params->clamp_min[0];
		st.clamp_max[0] = params->clamp_max[0];
		st.clamp_min[1] = params->clamp_min[1];
		st.clamp_max[1] = params->clamp_max[1];
		st.z_base = params->z_base;
		st.z_major_step = params->z_major_step;
		st.z_minor_step = params->z_minor_step;
		st.clip_x0 = clip_x0;
		st.clip_x1 = clip_x1;
		st.clip_y0 = clip_y0;
		st.clip_y1 = clip_y1;
		st.attr_q29 =
			(params->attr_mode == OFQ2_PARAM_ATTR_PERSP_Q29);

		/* shadow-aware: emits the 0x4A only when a surface-relevant
		 * field differs or another command dirtied the sticky state.
		 * Gate the 0x4D on SetTriState having ARMED THIS descriptor
		 * (returns false on a z_mode/cap refusal), so a refusal can't
		 * reuse a stale-but-clean sticky from a different surface. */
		if (OFQ2_SetTriState(&st))
		{
			e->nrec = 0xFFFD;	/* marks a records-only (0x4D) tri */
			ofq2_stat_trirecs++;
			of_gpu_draw_param_tri_recs(
				(const of_gpu_param_span_list_t *)params, v);
			ofq2_pending = true;
			return 1;
		}
		/* SetTriState refused — fall through to the full 0x49 */
	}

	of_gpu_draw_param_tri((const of_gpu_param_span_list_t *)params, v,
		clip_x0, clip_x1, clip_y0, clip_y1);
	ofq2_tristate_dirty = true;
	ofq2_pending = true;
	return 1;
}

/* The payload of 0x4A, as of_gpu_set_tri_state builds it. */
static void
ofq2_tri_words(uint32_t *w, const ofq2_tri_state_t *st)
{
	w[0] = st->fb_base;
	w[1] = (uint32_t)st->fb_major_step;
	w[2] = (uint32_t)st->fb_minor_step;
	w[3] = st->tex_addr;
	w[4] = st->tex_width;
	w[5] = ((uint32_t)st->tex_h_mask << 16) | st->tex_w_mask;
	w[6] = ((uint32_t)st->flags & 0xFFu)
		| (((uint32_t)st->colormap_id & 0x0Fu) << 8)
		| ((uint32_t)(st->attr_q29 ? OF_GPU_PARAM_ATTR_PERSP_Q29 : OF_GPU_PARAM_ATTR_PERSP) << 12)
		| ((uint32_t)OF_GPU_PARAM_AXIS_X << 16)
		| ((uint32_t)OF_GPU_PARAM_RECORD_U16V16_COUNT16 << 20)
		| (((uint32_t)st->z_mode & 0x0Fu) << 24)
		| ((uint32_t)(st->mirror_s & 1u) << 28)
		| ((uint32_t)(st->mirror_t & 1u) << 29)
		| ((uint32_t)(st->cd_combine & 1u) << 30)
		| ((uint32_t)(st->subpix_y & 1u) << 31);
	w[7] = (uint32_t)st->clamp_min[0];
	w[8] = (uint32_t)st->clamp_max[0];
	w[9] = (uint32_t)st->clamp_min[1];
	w[10] = (uint32_t)st->clamp_max[1];
	w[11] = st->z_base;
	w[12] = (uint32_t)st->z_major_step;
	w[13] = (uint32_t)st->z_minor_step;
	w[14] = ((uint32_t)(uint16_t)st->clip_x1 << 16) | (uint16_t)st->clip_x0;
	w[15] = ((uint32_t)(uint16_t)st->clip_y1 << 16) | (uint16_t)st->clip_y0;
	w[16] = st->const_alpha;
}

/* Sends a surface state (the payload of 0x4A) unless it is the one in force. */
OF_FASTTEXT void
HLP_GPU_SetTriWords(const uint32_t words[HLP_TRI_WORDS])
{
	/* The lightmap unit follows the surface state. A state with the port-B
	 * flag sent during a lit run arms the unit first; it then stays armed
	 * across lit batches. The first state without the flag is a draw that
	 * must not be lit: the unit is switched off in front of it. (Outside a
	 * lit run a flagged state is an alpha-plane draw, which the unit
	 * ignores.) Draws issued between the two, such as a deferred clear
	 * inside the batch setup, therefore never see a stale unit. This runs
	 * before the unchanged-state shortcut: two lit batches can share one
	 * surface state and still differ in the unit's shift. */
	if (words[6] & OFQ2_EMIT_COLORMAP)
	{
		if (hlp_lm_intent_shift)
			HLP_GPU_LightmapUnit(hlp_lm_intent_base, hlp_lm_intent_pitch, hlp_lm_intent_shift, 1);
	}
	else if (hlp_lm_state[2] & 0x80u)
		HLP_GPU_LightmapUnit(hlp_lm_state[0], hlp_lm_state[2] & 15u, (hlp_lm_state[2] >> 4) & 7u, 0);

	/* The texture usually changes between batches: look at it first. */
	if (ofq2_tristate_valid && !ofq2_tristate_dirty && words[3] == ofq2_tri_sent[3])
	{
		int i = 0;
		while (i < HLP_TRI_WORDS && words[i] == ofq2_tri_sent[i]) i++;
		if (i == HLP_TRI_WORDS)
		{
			return;
		}
	}
	_gpu_span_hdr_valid = 0;	/* overwrites the GPU's shared staging */
	_gpu_cmd_header(GPU_CMD_SET_TRI_STATE, HLP_TRI_WORDS);
	{
		uint32_t *w = _gpu_ring_claim();
		for (int i = 0; i < HLP_TRI_WORDS; i++) w[i] = ofq2_tri_sent[i] = words[i];
	}
	_gpu_ring_commit(HLP_TRI_WORDS);
	ofq2_stat_tristate++;
	ofq2_tristate_valid = true;
	ofq2_tristate_dirty = false;
	ofq2_pending = true;
}

/* The state in force; 0 when none is. */
int
HLP_GPU_GetTriWords(uint32_t words[HLP_TRI_WORDS])
{
	if (!ofq2_ready || !ofq2_tristate_valid || ofq2_tristate_dirty)
	{
		return 0;
	}
	memcpy(words, ofq2_tri_sent, sizeof(ofq2_tri_sent));
	return 1;
}

int
OFQ2_SetTriState(const ofq2_tri_state_t *st)
{
	uint32_t words[HLP_TRI_WORDS];

	/* 0x4A serves every sticky-state consumer — 0x4B (VERT_TRI), 0x4D
	 * (PARAM_TRI_RECS), and the truecolor 0x4E (VERT_TRI_RGB). Accept it
	 * when any of those is present (mirrors of_gpu_set_tri_state, which
	 * gates on the raw OF_HW_GPU_VERT_TRI). */
	if (!ofq2_ready || !st ||
		!(ofq2_caps & (OFQ2_CAP_VERT_TRI | OFQ2_CAP_PARAM_TRI_RECS |
			OFQ2_CAP_VERT_TRI_RGB)))
	{
		return false;
	}

	/* mirror the SDK emitter's z_mode refusal BEFORE touching the
	 * shadow: otherwise the shadow would claim an armed state the SDK
	 * never put on the wire and the next 0x4B/0x4D would no-op */
	if (st->z_mode != OFQ2_PARAM_Z_NONE &&
		st->z_mode != OFQ2_PARAM_Z_WRITE_ZI &&
		st->z_mode != OFQ2_PARAM_Z_TEST_ZI &&
		st->z_mode != OFQ2_PARAM_Z_TEST_WRITE)
	{
		return false;
	}
	ofq2_tri_words(words, st);
	ofq2_tri_q29 = st->attr_q29;
	HLP_GPU_SetTriWords(words);
	return true;
}

int
OFQ2_DrawVertTri(const int16_t x[3], const int16_t y[3],
		const int32_t s[3], const int32_t t[3],
		const int32_t zi[3], const uint8_t light[3])
{
	ofq2_cmdlog_t *e;

	if (!OFQ2_Supports(OFQ2_CAP_VERT_TRI) || !ofq2_tristate_valid ||
		ofq2_tristate_dirty || ofq2_tri_q29)
	{
		/* no current sticky state — caller must SetTriState first.
		 * A Q29-armed state (world 0x4D path) also refuses: the 0x4B
		 * derivation emits plain persp planes, which a Q29 sticky
		 * control would misscale. */
		return 0;
	}

	e = &ofq2_cmdlog[ofq2_cmdlog_next % OFQ2_CMDLOG_N];
	ofq2_cmdlog_next++;
	e->fb_base = ofq2_tri_sent[0];
	e->z_base = ofq2_tri_sent[11];
	e->z_mode = (uint8_t)((ofq2_tri_sent[6] >> 24) & 15u);
	e->attr_mode = OFQ2_PARAM_ATTR_PERSP;
	e->flags = (uint8_t)ofq2_tri_sent[6];
	e->maxv = 0;
	e->maxcount = 0;
	e->nrec = 0xFFFE;	/* marks a HW-derived vertex triangle */

	ofq2_stat_lists++;

	ofq2_stat_verttri++;
	of_gpu_draw_vert_tri(x, y, s, t, zi, light);
	ofq2_pending = true;
	return 1;
}

/* memcmp(a, b, bytes) == 0 for word-aligned objects whose size is a whole
 * number of words, as one word compare per step instead of a library call. */
static inline int
ofq2_same_words(const void *a, const void *b, size_t bytes)
{
	const unsigned char *pa = __builtin_assume_aligned(a, 4);
	const unsigned char *pb = __builtin_assume_aligned(b, 4);
	for (size_t i = 0; i < bytes; i += 4)
	{
		uint32_t wa, wb;
		memcpy(&wa, pa + i, 4);
		memcpy(&wb, pb + i, 4);
		if (wa != wb) return 0;
	}
	return 1;
}
_Static_assert(sizeof(ofq2_object_state_t) % 4 == 0, "object state is whole words");
_Static_assert(_Alignof(ofq2_object_state_t) >= 4, "object state is word aligned");

int
OFQ2_SetObjectState(const ofq2_object_state_t *st)
{
	of_gpu_object_state_t hw;
	int i, j;

	if ((!OFQ2_Supports(OFQ2_CAP_XFORM_TRI) &&
		 !OFQ2_Supports(OFQ2_CAP_CLIP_LOAD)) || !st)
		return 0;

	/* Shadow-skip: re-emit the 26-word 0x50 only when the object state
	 * actually changed (callers memset the struct, so the trailing pad byte
	 * compares clean).  Runs of same-distance surfaces share one shift =>
	 * one 0x50, fewer command-stream words. */
	if (ofq2_objstate_valid && ofq2_same_words(&ofq2_objstate_cur, st, sizeof(*st)))
		return 1;
	ofq2_objstate_cur = *st;
	ofq2_objstate_valid = true;
	memset(&hw, 0, sizeof(hw));	/* future-proof: every SDK byte is live */

	for (i = 0; i < 5; i++)
		for (j = 0; j < 4; j++)
			hw.matrix[i][j] = st->matrix[i][j];
	hw.xcenter = st->xcenter;
	hw.ycenter = st->ycenter;
	hw.xscale = st->xscale;
	hw.yscale = st->yscale;
	hw.near_clip = st->near_clip;
	hw.rows = st->rows;
	hw.q29_en = st->q29_en;
	hw.q29_shift = st->q29_shift;

	/* 0x50 is sticky and does NOT clear the GPU tri_state_valid, so it must
	 * NOT dirty the 0x4A shadow — a following 0x51 still needs it armed. */
	of_gpu_set_object_state(&hw);
	ofq2_pending = true;
	return 1;
}

void
OFQ2_ObjectStateReset(void)
{
	/* Drop the 0x50 shadow so the next SetObjectState re-arms the HW.  Call
	 * once at the start of the world tri pass each frame. */
	ofq2_objstate_valid = false;
}

/* Geometry packets and staging cursors are word aligned. Copy four words
 * together to avoid the general libc memcpy's byte/alignment paths on every
 * small face. Like memcpy, source and destination must not overlap. */
static inline void hlp_copy_packet(uint32_t *restrict dst,const uint32_t *restrict src,unsigned words)
{
    while(words>=4){
        uint32_t a=src[0],b=src[1],c=src[2],d=src[3];
        dst[0]=a;dst[1]=b;dst[2]=c;dst[3]=d;
        src+=4;dst+=4;words-=4;
    }
    while(words--)*dst++=*src++;
}

int
OFQ2_DrawGeometryFan(const uint32_t *vertices, unsigned count, unsigned cull)
{
	if (!OFQ2_Supports(OFQ2_CAP_GEOMETRY) || !ofq2_tristate_valid ||
		ofq2_tristate_dirty || !ofq2_objstate_valid || !vertices ||
		count < 3 || count > 32 || cull > 2)
		return 0;

	uint32_t triangles[30];
	for(unsigned i=1;i+1<count;i++)triangles[i-1]=(i<<5)|((i+1)<<10)|(cull<<15);
	return HLP_GPU_DrawGeometryBatch(vertices,count,triangles,count-2);
}

void HLP_GPU_DisableCapabilities(uint32_t mask) { ofq2_caps &= ~mask; hlp_shader_ready = (ofq2_caps & HLP_GPU_CAP_SHADER) != 0; }

OF_FASTTEXT void HLP_GPU_SetFragmentStateEmit(uint32_t control,uint32_t fog_rg,uint32_t fog_b)
{
    if(!OFQ2_Supports(HLP_GPU_CAP_FRAGMENT))return;
    control&=hlp_fragment_control_mask;
    if(hlp_fragment_state_valid&&hlp_fragment_state[0]==control&&
       hlp_fragment_state[1]==fog_rg&&hlp_fragment_state[2]==fog_b)return;
    _gpu_stream_reserve_words(4u);
    uint32_t *w=_gpu_ring_claim();
    w[0]=0x60000003u;w[1]=control;w[2]=fog_rg;w[3]=fog_b;
    _gpu_ring_commit(4u);
    hlp_fragment_state[0]=control;hlp_fragment_state[1]=fog_rg;hlp_fragment_state[2]=fog_b;
    hlp_fragment_state_valid=1;ofq2_pending=true;
}
void HLP_GPU_LoadFogTable(const uint32_t table[512])
{
    if(!OFQ2_Supports(HLP_GPU_CAP_FRAGMENT))return;
    /* Same 16 commands; the SDK then knows the curve is loaded (a GPU reset
     * clears it: HLP_GPU_ShaderFogLoaded). */
    if(OFQ2_Supports(HLP_GPU_CAP_SHADER)&&of_gpu_shader_fog_table(table)){
        ofq2_pending=true;hlp_fragment_fog_serial++;return;
    }
    for(unsigned i=0;i<512;i+=32){
        _gpu_stream_reserve_words(34u);
        uint32_t *w=_gpu_ring_claim();w[0]=0x61000021u;w[1]=i;
        for(unsigned j=0;j<32;j++)w[j+2]=table[i+j];
        _gpu_ring_commit(34u);
    }
    ofq2_pending=true;hlp_fragment_fog_serial++;
}
unsigned HLP_GPU_FogSerial(void){return hlp_fragment_fog_serial;}
_Static_assert(HLP_SHADER_TINT==OF_GPU_SHADER_TINT&&HLP_SHADER_LIGHTMAP==OF_GPU_SHADER_LIGHTMAP&&
    HLP_SHADER_DOUBLE==OF_GPU_SHADER_DOUBLE&&HLP_SHADER_RAW==OF_GPU_SHADER_RAW&&
    HLP_SHADER_DISCARD_ZERO==OF_GPU_SHADER_DISCARD_ZERO&&HLP_SHADER_QUAD==OF_GPU_SHADER_QUAD&&
    HLP_SHADER_FOG==OF_GPU_SHADER_FOG,"of_gpu_shader.h flags");
int hlp_shader_ready;
static uint16_t hlp_post_target,hlp_post_weight;
void HLP_GPU_SetPostTint(uint16_t target,uint16_t weight)
{
    hlp_post_target=target;hlp_post_weight=weight;
}
int HLP_GPU_SetShaderEmit(const hlp_shader_t *s)
{
    if(!OFQ2_Supports(HLP_GPU_CAP_SHADER))return 0;
    of_gpu_shader_t program,*p=NULL;
    hlp_shader_t post;
    if(!s&&hlp_post_weight){
        /* legacy shading under the frame's screen tint */
        post=(hlp_shader_t){0};post.post_target=hlp_post_target;post.post_weight=hlp_post_weight;s=&post;
    }
    if(s){
        program=(of_gpu_shader_t){s->flags,s->tint,s->add,s->target,s->weight,s->post_target,s->post_weight};
        p=&program;
    }
    if(!of_gpu_set_shader(p))return 0;
    ofq2_pending=true;
    return 1;
}
int HLP_GPU_ShaderFogLoaded(void){return OFQ2_Supports(HLP_GPU_CAP_SHADER)&&of_gpu_shader_fog_loaded();}
void HLP_GPU_SetAlphaStateEmit(uint32_t address,uint32_t control)
{
    if(!OFQ2_Supports(HLP_GPU_CAP_ALPHA_PLANE))return;
    if(hlp_alpha_state_valid&&hlp_alpha_state[0]==address&&hlp_alpha_state[1]==control)return;
    _gpu_stream_reserve_words(3u);
    uint32_t *p=_gpu_ring_claim();
    p[0]=(0x63u<<24)|2u;p[1]=address;p[2]=control;
    _gpu_ring_commit(3u);hlp_alpha_state[0]=address;hlp_alpha_state[1]=control;
    hlp_alpha_state_valid=1;ofq2_pending=true;
}
OF_FASTTEXT void HLP_GPU_SetDepthBiasEmit(int32_t bias)
{
    if(!OFQ2_Supports(HLP_GPU_CAP_FRAGMENT)||(!hlp_offset_enabled&&bias==hlp_fragment_depth_bias))return;
    _gpu_stream_reserve_words(2u);
    uint32_t *w=_gpu_ring_claim();w[0]=0x62000001u;w[1]=(uint32_t)bias;
    _gpu_ring_commit(2u);hlp_fragment_depth_bias=bias;hlp_offset_enabled=0;ofq2_pending=true;
}
void HLP_GPU_SetPolygonOffset(int factor_half,int32_t units)
{
    if(!OFQ2_Supports(HLP_GPU_CAP_OFFSET))return;
    if(hlp_offset_enabled&&hlp_offset_factor==factor_half&&hlp_offset_units==units)return;
    _gpu_stream_reserve_words(3u);
    uint32_t *w=_gpu_ring_claim();w[0]=0x64000002u;w[1]=(uint32_t)factor_half;w[2]=(uint32_t)units;
    _gpu_ring_commit(3u);hlp_offset_enabled=1;hlp_offset_factor=factor_half;
    hlp_offset_units=units;ofq2_pending=true;
}

int HLP_GPU_Clear565(uint8_t *dst,int stride,int width,int height,uint16_t color)
{
    if(!OFQ2_Supports(OFQ2_CAP_VERT_TRI_RGB))return 0;
    HLP_GPU_SetFragmentState(0,0,0);
    /* The shader runs for every fragment, fragment state or not. */
    HLP_GPU_SetShader(NULL);
    static const uint16_t white[32] __attribute__((aligned(64)))={65535};
    OFQ2_CacheCleanOnce(white,sizeof(white));
    if(hlp_clear_generation!=ofq2_tex_generation){
        OFQ2_TexCreate(&hlp_clear_texture,white,1,1,sizeof(white));
        hlp_clear_generation=ofq2_tex_generation;
    }
    /* A clear can sample its constant white texel from either bank. Keep
     * the current route so the deferred clear need not drain the previous
     * frame and then drain again when world textures bind the fast bank. */
    uint32_t texture=(uint32_t)(uintptr_t)white;
    if(_of_tex_bound==1&&(hlp_clear_texture.flags&_OF_TEX_FAST))texture=hlp_clear_texture.addr;
    else OFQ2_TexDomainSDRAM();
    ofq2_tri_state_t state={0};
    state.fb_base=(uint32_t)(uintptr_t)dst;state.fb_major_step=stride;state.fb_minor_step=2;
    state.tex_addr=texture;state.tex_width=1;
    state.flags=OFQ2_EMIT_TRUECOLOR|OFQ2_EMIT_PERSP;
    state.const_alpha=255;state.subpix_y=1;state.clip_x1=width;state.clip_y1=height;
    OFQ2_SetTriState(&state);
    uint32_t v[17]={0};
    v[1]=width*16;v[2]=v[1]|((uint32_t)height*16<<16);
    v[9]=v[10]=v[11]=65536;v[12]=(uint32_t)color|((uint32_t)color<<16);v[13]=color;
    if(!OFQ2_DrawVertTriRGBPacked(v))return 0;
    v[1]=v[2];v[2]=(uint32_t)height*16<<16;
    return OFQ2_DrawVertTriRGBPacked(v);
}

int HLP_GPU_DrawGeometryBatch(const uint32_t *vertices,unsigned count,
    const uint32_t *triangles,unsigned triangle_count)
{
	if(!OFQ2_Supports(OFQ2_CAP_GEOMETRY)||!ofq2_tristate_valid||ofq2_tristate_dirty||
	   !ofq2_objstate_valid||!vertices||!triangles||count<3||count>32||!triangle_count||triangle_count>30)return 0;
	/* Publish a complete upload and its fan together. No per-vertex fence or
	 * per-triangle capacity check; the worker and rasterizer run in parallel. */
	/* Only the independent worker accepts all 32 vertices in one 0x59.
	 * Both implementations still require one index word per 0x5B packet. */
	int worker = OFQ2_Supports(OFQ2_CAP_GEOMETRY_WORKER);
	unsigned group_size = worker ? count : 3;
	unsigned groups = worker ? 1 : (count + 2) / 3;
	unsigned words = groups + 5 * count + 2 * triangle_count;
	_gpu_stream_reserve_words(words);
	uint32_t *w = _gpu_ring_claim();
	for (unsigned i = 0; i < count; i += group_size)
	{
		unsigned n = count - i;
		if (n > group_size) n = group_size;
		*w++ = 0x59000000u | (5 * n);
		hlp_copy_packet(w, vertices + i * 5, n * 5);
		w += n * 5;
	}
	for (unsigned i = 0; i < triangle_count; i++)
	{
		*w++ = 0x5b000001u;
		*w++ = triangles[i];
	}
	_gpu_ring_commit(words);
	ofq2_pending = true;
	return 1;
}

int HLP_GPU_DrawWideFan(const uint32_t *vertices,unsigned count,unsigned cull)
{
	if(!OFQ2_Supports(HLP_GPU_CAP_WIDE)||!ofq2_tristate_valid||ofq2_tristate_dirty||
	   !ofq2_objstate_valid||!vertices||count<3||count>32)return 0;
	unsigned words=1+count*6+(count-2)*2;
	_gpu_stream_reserve_words(words);
	uint32_t *w=_gpu_ring_claim();
	*w++=0x5d000000u|count*6;
	hlp_copy_packet(w,vertices,count*6);w+=count*6;
	for(unsigned i=1;i+1<count;i++){
		*w++=0x5b000001u;*w++=(i<<5)|((i+1)<<10)|(cull<<15);
	}
	_gpu_ring_commit(words);ofq2_pending=true;
	return 1;
}

int HLP_GPU_DrawWideFans(const hlp_wide_fan_t *fans,unsigned count,unsigned cull)
{
    if(!OFQ2_Supports(HLP_GPU_CAP_WIDE)||!ofq2_tristate_valid||ofq2_tristate_dirty||
       !ofq2_objstate_valid||!fans||!count||count>8)return 0;
    unsigned words=0;
    for(unsigned j=0;j<count;j++){
        if(!fans[j].vertices||fans[j].count<3||fans[j].count>32)return 0;
        if(fans[j].fetch&&!OFQ2_Supports(HLP_GPU_CAP_FETCH))return 0;
        words+=fans[j].fetch?3:8*fans[j].count-3;
    }
    /* Eight maximum-sized fans fit one reservation. Every upload and index
     * packet remains byte-identical and ordered before the following fan. */
    _gpu_stream_reserve_words(words);uint32_t *w=_gpu_ring_claim();
    for(unsigned j=0;j<count;j++){
        unsigned n=fans[j].count;
        if(fans[j].fetch){
            *w++=0x5f000002u;
            *w++=(uintptr_t)fans[j].vertices&0x03ffffffu;
            *w++=n|(cull<<6);
            continue;
        }
        *w++=0x5d000000u|n*6;
        hlp_copy_packet(w,fans[j].vertices,n*6);w+=n*6;
        for(unsigned i=1;i+1<n;i++){
            *w++=0x5b000001u;*w++=(i<<5)|((i+1)<<10)|(cull<<15);
        }
    }
    _gpu_ring_commit(words);ofq2_pending=true;return 1;
}

void HLP_GPU_LightmapIntent(uint32_t base,unsigned pitch_log2,unsigned shift)
{
    hlp_lm_intent_base=base;hlp_lm_intent_pitch=pitch_log2;hlp_lm_intent_shift=shift;
}
void HLP_GPU_LightmapUnit(uint32_t base,unsigned pitch_log2,unsigned shift,int enable)
{
    if(!OFQ2_Supports(HLP_GPU_CAP_LIGHTMAP))return;
    uint32_t control=(enable?0x80u:0u)|((shift&7u)<<4)|(pitch_log2&15u);
    base&=0x03fffffeu;
    if(hlp_lm_state_valid&&hlp_lm_state[0]==base&&hlp_lm_state[2]==control)return;
    _gpu_stream_reserve_words(4u);
    uint32_t *w=_gpu_ring_claim();
    w[0]=0x66000003u;w[1]=base;w[2]=hlp_lm_state[1];w[3]=control;
    _gpu_ring_commit(4u);
    hlp_lm_state[0]=base;hlp_lm_state[2]=control;hlp_lm_state_valid=1;ofq2_pending=true;
}
void HLP_GPU_LightmapFace(uint32_t adds)
{
    if(!hlp_lm_state_valid||hlp_lm_state[1]==adds)return;
    _gpu_stream_reserve_words(2u);
    uint32_t *w=_gpu_ring_claim();
    w[0]=0x66000001u;w[1]=adds;
    _gpu_ring_commit(2u);
    hlp_lm_state[1]=adds;ofq2_pending=true;
}
void HLP_GPU_LightmapTag(uint32_t tag)
{
    if(!OFQ2_Supports(HLP_GPU_CAP_LIGHTMAP))return;
    _gpu_stream_reserve_words(2u);
    uint32_t *w=_gpu_ring_claim();
    w[0]=0x66000001u;w[1]=tag;
    _gpu_ring_commit(2u);
    hlp_lm_state[1]=tag;ofq2_pending=true;
}
/* The state in force with another texture: its address, width and the masks of
 * its size. 0: no state is in force. */
int
HLP_GPU_SetTriTexture(uint32_t addr, uint32_t width, uint32_t masks)
{
	uint32_t *const s = ofq2_tri_sent;

	if (!ofq2_tristate_valid || ofq2_tristate_dirty) return 0;
	if (s[3] == addr && s[4] == width && s[5] == masks) return 1;
	s[3] = addr; s[4] = width; s[5] = masks;
	_gpu_span_hdr_valid = 0;	/* overwrites the GPU's shared staging */
	_gpu_cmd_header(GPU_CMD_SET_TRI_STATE, HLP_TRI_WORDS);
	hlp_copy_packet(_gpu_ring_claim(), s, HLP_TRI_WORDS);
	_gpu_ring_commit(HLP_TRI_WORDS);
	ofq2_stat_tristate++;
	ofq2_pending = true;
	return 1;
}

int HLP_GPU_DrawWideFansLit(const hlp_wide_fan_t *fans,const uint32_t *adds,unsigned count,unsigned cull)
{
    if(!OFQ2_Supports(HLP_GPU_CAP_WIDE)||!ofq2_tristate_valid||ofq2_tristate_dirty||
       !ofq2_objstate_valid||!fans||!adds||!count||count>8||!hlp_lm_state_valid)return 0;
    unsigned words=0;
    uint32_t last=hlp_lm_state[1];
    for(unsigned j=0;j<count;j++){
        if(!fans[j].vertices||fans[j].count<3||fans[j].count>32)return 0;
        if(fans[j].fetch&&!OFQ2_Supports(HLP_GPU_CAP_FETCH))return 0;
        words+=fans[j].fetch?3:8*fans[j].count-3;
        if(adds[j]!=last){words+=2;last=adds[j];}
    }
    /* The constants of a face sit directly in front of its fan. */
    _gpu_stream_reserve_words(words);uint32_t *w=_gpu_ring_claim();
    last=hlp_lm_state[1];
    for(unsigned j=0;j<count;j++){
        unsigned n=fans[j].count;
        if(adds[j]!=last){*w++=0x66000001u;*w++=adds[j];last=adds[j];}
        if(fans[j].fetch){
            *w++=0x5f000002u;
            *w++=(uintptr_t)fans[j].vertices&0x03ffffffu;
            *w++=n|(cull<<6);
            continue;
        }
        *w++=0x5d000000u|n*6;
        hlp_copy_packet(w,fans[j].vertices,n*6);w+=n*6;
        for(unsigned i=1;i+1<n;i++){
            *w++=0x5b000001u;*w++=(i<<5)|((i+1)<<10)|(cull<<15);
        }
    }
    _gpu_ring_commit(words);hlp_lm_state[1]=last;ofq2_pending=true;return 1;
}

static int hlp_draw_lists(const hlp_gpu_list_t *lists,unsigned count,int object)
{
    if(!OFQ2_Supports(HLP_GPU_CAP_INDEXED_FETCH)||!ofq2_tristate_valid||ofq2_tristate_dirty||
       (!object&&!ofq2_objstate_valid)||!lists||!count||count>8)return 0;
    for(unsigned i=0;i<count;i++)
        if(!lists[i].words||!lists[i].count||lists[i].count>1024)return 0;
    if(object&&(lists[0].count!=27||lists[0].words[0]!=0x5000001au))return 0;
    _gpu_stream_reserve_words(count*3);uint32_t *w=_gpu_ring_claim();
    for(unsigned i=0;i<count;i++){
        *w++=0x65000002u;*w++=(uintptr_t)lists[i].words&0x03ffffffu;*w++=lists[i].count;
    }
    _gpu_ring_commit(count*3);ofq2_pending=true;
    if(object)ofq2_objstate_valid=false;
    return 1;
}
int HLP_GPU_DrawLists(const hlp_gpu_list_t *lists,unsigned count)
{return hlp_draw_lists(lists,count,0);}
int HLP_GPU_DrawObjectLists(const hlp_gpu_list_t *lists,unsigned count)
{return hlp_draw_lists(lists,count,1);}

int HLP_GPU_DrawSkinLists(const uint32_t poses[][32],const uint16_t *matrix,
    const uint8_t *bones,const uint16_t *begin,unsigned groups,const uint32_t *packet,unsigned total)
{
    /* The skin packet builder records one complete upload for each bone,
     * followed by the indices. Each pose is a complete 27-word matrix.
     * A single reservation keeps those lists adjacent, including at wrap. */
    if(!OFQ2_Supports(HLP_GPU_CAP_INDEXED_FETCH)||!ofq2_tristate_valid||ofq2_tristate_dirty||
       !groups||groups>32||total>256||begin[groups]>=total)return 0;
    const unsigned count=6*groups;
    _gpu_stream_reserve_words(count);
    uint32_t *w=_gpu_ring_claim();
    unsigned first=begin[0];
    for(unsigned i=0;i<groups;i++){
        /* The index commands follow the last vertex upload in this same
         * immutable packet. Let the last fetch cover both command ranges. */
        const unsigned next=i+1==groups?total:begin[i+1];
        *w++=0x65000002u;
        *w++=(uintptr_t)poses[matrix[bones[i]]]&0x03ffffffu;
        *w++=27;
        *w++=0x65000002u;
        *w++=(uintptr_t)(packet+first)&0x03ffffffu;
        *w++=next-first;
        first=next;
    }
    _gpu_ring_commit(count);
    ofq2_pending=true;
    ofq2_objstate_valid=false;
    return 1;
}

int HLP_GPU_DrawWideBatch(const uint32_t *vertices,unsigned count,
    const uint32_t *triangles,unsigned triangle_count)
{
    if(!OFQ2_Supports(HLP_GPU_CAP_WIDE)||!ofq2_tristate_valid||ofq2_tristate_dirty||
       !ofq2_objstate_valid||!vertices||!triangles||count<3||count>32||!triangle_count||triangle_count>30)return 0;
    unsigned words=1+count*6+triangle_count*2;
    _gpu_stream_reserve_words(words);
    uint32_t *w=_gpu_ring_claim();
    *w++=0x5d000000u|count*6;
    hlp_copy_packet(w,vertices,count*6);w+=count*6;
    for(unsigned i=0;i<triangle_count;i++){
        *w++=0x5b000001u;*w++=triangles[i];
    }
    _gpu_ring_commit(words);ofq2_pending=true;
    return 1;
}

static unsigned hlp_wide_claimed;
uint32_t *HLP_GPU_BeginWideBatch(unsigned count,const uint32_t *triangles,
    unsigned triangle_count,unsigned cull)
{
    if(!OFQ2_Supports(HLP_GPU_CAP_WIDE)||!ofq2_tristate_valid||ofq2_tristate_dirty||
       !ofq2_objstate_valid||!triangles||count<3||count>32||!triangle_count||triangle_count>30)return NULL;
    if(hlp_wide_claimed)__builtin_trap();
    unsigned words=1+count*6+triangle_count*2;
    _gpu_stream_reserve_words(words);
    uint32_t *w=_gpu_ring_claim();
    *w++=0x5d000000u|count*6;
    uint32_t *indices=w+count*6;
    for(unsigned i=0;i<triangle_count;i++){
        *indices++=0x5b000001u;*indices++=triangles[i]|(cull<<15);
    }
    hlp_wide_claimed=words;
    return w;
}
void HLP_GPU_CommitWideBatch(void)
{
    if(!hlp_wide_claimed)__builtin_trap();
    _gpu_ring_commit(hlp_wide_claimed);hlp_wide_claimed=0;ofq2_pending=true;
}

int
OFQ2_DrawClipIndexed(const uint32_t *vertices, unsigned count, uint32_t triangle)
{
	if (!OFQ2_Supports(OFQ2_CAP_GEOMETRY) || !ofq2_tristate_valid ||
		ofq2_tristate_dirty || !ofq2_objstate_valid || count > 3 ||
		(count && !vertices)) return 0;
	unsigned words = count * 9 + 2;
	_gpu_stream_reserve_words(words);
	uint32_t *w = _gpu_ring_claim();
	for (unsigned i = 0; i < count; i++)
	{
		*w++ = 0x56000008u;
		const uint32_t *v = vertices + i * 8;
		w[0] = v[0]; w[1] = v[1]; w[2] = v[2]; w[3] = v[3];
		w[4] = v[4]; w[5] = v[5]; w[6] = v[6]; w[7] = v[7];
		w += 8;
	}
	*w++ = 0x5b000001u;
	*w++ = triangle;
	_gpu_ring_commit(words);
	ofq2_pending = true;
	return 1;
}

int
OFQ2_DrawXformTri(const int32_t vx[3], const int32_t vy[3],
		const int32_t vz[3], const int32_t s[3], const int32_t t[3],
		const uint8_t light[3])
{
	/* needs the 0x4A surface state armed (same contract as 0x4B); the 0x50
	 * matrix is sticky, assumed set by the caller for this surface.  Unlike
	 * 0x4B this DOES support Q29 (carried in the 0x50 object state). */
	if (!OFQ2_Supports(OFQ2_CAP_XFORM_TRI) || !ofq2_tristate_valid ||
		ofq2_tristate_dirty)
		return 0;

	of_gpu_draw_xform_tri(vx, vy, vz, s, t, light);
	ofq2_pending = true;
	return 1;
}

int
OFQ2_DrawXformTriRGB(const int32_t vx[3], const int32_t vy[3],
		const int32_t vz[3], const int32_t s[3], const int32_t t[3],
		const uint16_t rgb[3])
{
	/* truecolor sibling of OFQ2_DrawXformTri: per-vertex RGB565 instead of an
	 * 8-bit light row.  Same armed-state contract (0x4A surface + sticky 0x50
	 * matrix). */
	if (!OFQ2_Supports(OFQ2_CAP_XFORM_RGB) || !ofq2_tristate_valid ||
		ofq2_tristate_dirty)
		return 0;

	of_gpu_draw_xform_tri_rgb(vx, vy, vz, s, t, rgb);
	ofq2_pending = true;
	return 1;
}

/* Packed 0x4E payload: three XY, S, T and ZI words, two RGB565 words,
 * and three independent depth words. Keep reservation and publication here
 * so no renderer translation unit acquires its own SDK ring state. */
int
OFQ2_DrawVertTriRGBPacked(const uint32_t words[17])
{
	if (!OFQ2_Supports(OFQ2_CAP_VERT_TRI_RGB) || !ofq2_tristate_valid ||
		ofq2_tristate_dirty)
		return 0;

#ifndef OF_PC
	if (of_has_feature(OF_HW_GPU_VERT_TRI) && of_has_feature(OF_HW_GPU_VCOLOR))
#endif
	{
		_gpu_stream_reserve_words(18u);
		uint32_t *w = _gpu_ring_claim();
		w[0] = ((uint32_t)GPU_CMD_DRAW_VERT_TRI_RGB << 24) | 17u;
		/* Keep this fixed payload inline: the target libc copy call costs
		 * more than its seventeen aligned word loads/stores. */
		w[1] = words[0]; w[2] = words[1]; w[3] = words[2]; w[4] = words[3];
		w[5] = words[4]; w[6] = words[5]; w[7] = words[6]; w[8] = words[7];
		w[9] = words[8]; w[10] = words[9]; w[11] = words[10]; w[12] = words[11];
		w[13] = words[12]; w[14] = words[13]; w[15] = words[14]; w[16] = words[15];
		w[17] = words[16];
		_gpu_ring_commit(18u);
	}
	ofq2_pending = true;
	return 1;
}

int HLP_GPU_BeginTriangles(void)
{
	if (!OFQ2_Supports(OFQ2_CAP_VERT_TRI_RGB) || !ofq2_tristate_valid ||
		ofq2_tristate_dirty)
		return 0;
#ifndef OF_PC
	if (!of_has_feature(OF_HW_GPU_VERT_TRI) || !of_has_feature(OF_HW_GPU_VCOLOR))
		return 0;
#endif
	ofq2_pending = true;
	return 1;
}
uint32_t *HLP_GPU_TriangleClaim(void)
{
	_gpu_stream_reserve_words(18u);
	uint32_t *w = _gpu_ring_claim();
	w[0] = ((uint32_t)GPU_CMD_DRAW_VERT_TRI_RGB << 24) | 17u;
	return w + 1;
}
void HLP_GPU_TriangleCommit(void)
{
	_gpu_ring_commit(18u);
}

int
OFQ2_DrawVertTriRGB(const int16_t x[3], const int16_t y[3],
		const int32_t s[3], const int32_t t[3], const int32_t zi[3],
		const uint16_t rgb[3], const int32_t depth[3])
{
	/* CPU-projected screen-space truecolor triangle. Needs the 0x4A surface
	 * state armed. q29 override 0 (use the sticky tri-state attr mode). */
	if (!OFQ2_Supports(OFQ2_CAP_VERT_TRI_RGB) || !ofq2_tristate_valid ||
		ofq2_tristate_dirty)
		return 0;

	/* rgb_d=NULL keeps the 19-word legacy form (no decoupled RGB565 pair). */
	of_gpu_draw_vert_tri_rgb(x, y, s, t, zi, rgb, 0u, depth, NULL);
	ofq2_pending = true;
	return 1;
}

int
OFQ2_StretchBlit(uint8_t *dst, int dst_stride, int dst_w, int dst_h,
		const void *src, int src_pitch,
		int32_t s_origin, int32_t t_origin,
		int32_t sstep, int32_t tstep,
		int skip_transparent)
{
	static ofq2_param_span_record_t recs[OFQ2_PARAM_SPAN_MAX_RECORDS];
	ofq2_param_span_list_t params;
	int row = 0;
	uint32_t blit_t0 = of_time_us();

	if (!OFQ2_Supports(OFQ2_CAP_PARAM_SPAN_LIST) ||
		!dst || !src || dst_w <= 0 || dst_h <= 0 ||
		src_pitch <= 0 || src_pitch > 0xFFFF)
	{
		return 0;
	}

	/* No SET_FB rebind: span lists carry absolute fb addresses, so the
	 * bound-framebuffer state only matters for legacy scalar spans.
	 * Zeroed clamp_min/clamp_max disable attr clamping (matches the
	 * SDK's own legacy-span lowering). */
	memset(&params, 0, sizeof(params));
	params.fb_base = (uint32_t)(uintptr_t)dst;
	params.fb_major_step = dst_stride;
	params.fb_minor_step = 1;
	params.tex_addr = (uint32_t)(uintptr_t)src;
	params.tex_width = (uint16_t)src_pitch;
	params.flags = skip_transparent ? OFQ2_EMIT_SKIP_ZERO : 0;
	params.attr_mode = OFQ2_PARAM_ATTR_AFFINE;
	params.span_axis = OFQ2_PARAM_AXIS_X;
	params.attr_origin[0] = s_origin;
	params.attr_origin[1] = t_origin;
	params.attr_du[0] = sstep;
	params.attr_dv[1] = tstep;

	while (row < dst_h)
	{
		uint32_t n = 0;

		while (n < OFQ2_PARAM_SPAN_MAX_RECORDS && row + (int)n < dst_h)
		{
			recs[n].u = 0;
			recs[n].v = (uint16_t)(row + (int)n);
			recs[n].count = (uint16_t)dst_w;
			n++;
		}

		of_gpu_draw_param_span_list(
			(const of_gpu_param_span_list_t *)&params,
			(const of_gpu_param_span_record_t *)recs, n);
		row += (int)n;
	}

	ofq2_tristate_dirty = true;
	ofq2_pending = true;
	ofq2_stat_2d_us += of_time_us() - blit_t0;
	return dst_h;
}

int
OFQ2_Blit(uint8_t *dst, int dst_stride, int w, int h,
		const void *src, int src_pitch, int skip_transparent)
{
	return OFQ2_StretchBlit(dst, dst_stride, w, h, src, src_pitch,
		0, 0, 1 << 16, 1 << 16, skip_transparent);
}

void
OFQ2_ClearRect(uint8_t *dst, int stride, int w, int h, uint32_t color)
{
	_Static_assert(OFQ2_CLEAR_GPU_ONLY == OF_GPU_CLEAR_GPU_ONLY, "clear flag");

	if (!ofq2_ready || !dst || w <= 0 || h <= 0)
	{
		return;
	}

	/* clear_rect carries an absolute address — no SET_FB rebind. */
	of_gpu_clear_rect_flags((uint32_t)(uintptr_t)dst,
		(uint16_t)w, (uint16_t)h, (uint16_t)stride, color);
	ofq2_tristate_dirty = true;
	ofq2_pending = true;
}

/* A large depth buffer that only the GPU reads is marked as cleared instead of
 * written, on a core that can: flag 0x100 of CLEAR_RECT. GPU_STATUS bit 22 is
 * the mark, bit 24 its larger size (1280 bytes by 511 rows). */
void
OFQ2_ClearDepth(uint8_t *dst, int stride, int h, int cpu)
{
#ifndef OF_PC
	uint32_t can = GPU_STATUS;

	if (ofq2_ready && dst && !cpu && stride > 640 && stride <= 1280 && h <= 511 &&
		!(stride & 63) && !((uintptr_t)dst & 63) && (can >> 22 & 1) && (can >> 24 & 1))
	{
		_gpu_cmd_header(GPU_CMD_CLEAR_RECT, 3);
		_gpu_ring_write((uint32_t)(uintptr_t)dst);
		_gpu_ring_write(((uint32_t)stride << 16) | (uint32_t)h);
		_gpu_ring_write(((uint32_t)stride << 16) | 0x100u);
		ofq2_tristate_dirty = true;
		ofq2_pending = true;
		return;
	}
#endif
	OFQ2_ClearRect(dst, stride, stride, h, 0);
}

int
OFQ2_HasPendingWork(void)
{
	return ofq2_pending;
}

#if OFQ2_GPU_PROFILE
/* Windows end after presentation. No additional GPU barrier is inserted.
 * The frozen overlay is drawn only after collection has stopped. */
void OFQ2_GPUProfileToggle(void)
{
    if (ofq2_profile_visible)
    {
        ofq2_profile_visible = 0;
        ofq2_profile_active = 0;
        ofq2_profile_warmup = 2;
    }
    else if (ofq2_profile_valid)
    {
        ofq2_profile_visible = 1;
        ofq2_profile_active = 0;
    }
}

const char *OFQ2_GPUProfileLine(unsigned line)
{
    return ofq2_profile_visible && line < 6 ? ofq2_profile_lines[line] : NULL;
}

static uint32_t ofq2_profile_ms10(uint32_t us)
{
    return (uint32_t)((uint64_t)us / ((uint64_t)ofq2_profile_frames * 100u));
}

void OFQ2_GPUProfileFrame(int gameplay)
{
    if (!gameplay)
    {
        ofq2_profile_reset();
        return;
    }
    if (ofq2_profile_visible) return;
    if (ofq2_profile_warmup) { ofq2_profile_warmup--; return; }
    uint32_t now = of_time_us();
    if (!ofq2_profile_active)
    {
        ofq2_profile_counters_clear();
        ofq2_profile_window = now;
        ofq2_profile_active = 1;
        return;
    }
    ofq2_profile_frames++;
    uint32_t elapsed = now - ofq2_profile_window;
    if (elapsed < 2000000u) return;
    if (elapsed <= 4000000u)
    {
        uint32_t fps10 = (uint32_t)((uint64_t)ofq2_profile_frames * 10000000u / elapsed);
        uint32_t frame = ofq2_profile_ms10(elapsed);
        uint32_t ring = ofq2_profile_ms10(ofq2_profile_wait[0]);
        uint32_t dma = ofq2_profile_ms10(ofq2_profile_wait[1]);
        uint32_t fence = ofq2_profile_ms10(ofq2_profile_wait[2]);
        uint32_t copy = ofq2_profile_ms10(ofq2_profile_copy_us);
        snprintf(ofq2_profile_lines[0], 40, "Q2 P1 GPU SNAPSHOT");
        snprintf(ofq2_profile_lines[1], 40, "FPS %u.%u FRAME %u.%u MS", fps10/10, fps10%10, frame/10, frame%10);
        snprintf(ofq2_profile_lines[2], 40, "RING %u.%u DMA %u.%u MS", ring/10, ring%10, dma/10, dma%10);
        snprintf(ofq2_profile_lines[3], 40, "FENC %u.%u COPY %u.%u MS", fence/10, fence%10, copy/10, copy%10);
        snprintf(ofq2_profile_lines[4], 40, "WORDS %u BATCH %u / FRAME", ofq2_profile_words/ofq2_profile_frames, ofq2_profile_batches/ofq2_profile_frames);
        snprintf(ofq2_profile_lines[5], 40, "MODE %s TEX FREE %uK", ofq2_profile_modes == 2 ? "CPU" : ofq2_profile_modes == 1 ? "DMA" : "MIX", of_texture_budget_free()/1024u);
        ofq2_profile_valid = 1;
    }
    /* Formatting is outside the next measurement window. */
    ofq2_profile_counters_clear();
    ofq2_profile_window = of_time_us();
}
#endif
