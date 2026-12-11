/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Batched rasterization of Xash's prelit world spans. The renderer's packed
 * 16-bit color is NOT RGB565. Two byte lanes preserve its bits unchanged;
 * clearing bit zero of the texture X mask selects the same 16-bit texel in
 * both lanes. CPU lighting, transparency and final color conversion remain
 * authoritative. No GPU/CPU framebuffer ownership overlaps are permitted. */
#include "r_local.h"
#include "pocket_gpu.h"
#include "of_caps.h"
#include "of_cache.h"
#define OF_GPU_FLUSH_INLINE __attribute__((noinline))
#include "of_gpu.h"
#include <math.h>
#include <stdint.h>
#include <string.h>

CVAR_DEFINE_AUTO(sw_pocket_gpu, "1", FCVAR_ARCHIVE, "GPU world rasterization: 0 CPU, 1 automatic, 2 Q16 compatibility");
static int ready, pending, owns_buffer, has_q29;
static pixel_t *owned_buffer;
static unsigned owned_bytes;
static of_gpu_param_span_record_t records[MAXSPANS] __attribute__((aligned(4)));
static struct { const void *base; unsigned bytes; } clean[256];

void HLP_GPU_Sync(void)
{
    if (pending) of_gpu_finish();
    if (owns_buffer) of_cache_inval_range(owned_buffer, owned_bytes);
    pending = 0;
    owns_buffer = 0;
}

void HLP_GPU_CacheWrite(void)
{
    /* Only the texture cache is about to change. Drain its readers while
     * retaining GPU ownership of the framebuffer. Invalidating/cleaning all
     * 150 KiB here used to repeat for every newly lit surface. */
    if (pending) of_gpu_finish();
    pending = 0;
    memset(clean, 0, sizeof(clean));
    if (ready) GPU_TEX_FLUSH = 1;
}

static void draw_lanes(of_gpu_param_span_list_t *p,
                       const of_gpu_param_span_record_t *r, unsigned n)
{
    of_gpu_draw_param_span_list(p, r, n);
    ++p->fb_base;
    ++p->tex_addr;
    of_gpu_draw_param_span_list(p, r, n);
    --p->fb_base;
    --p->tex_addr;
}

void HLP_GPU_Init(void)
{
    const struct of_capabilities *caps = of_get_caps();
    static uint16_t source[32] __attribute__((aligned(64)));
    static uint16_t target[32] __attribute__((aligned(64)));
    gEngfuncs.Cvar_RegisterVariable(&sw_pocket_gpu);
    ready = pending = owns_buffer = 0;
    const unsigned required = OF_HW_GPU_SPAN | OF_HW_GPU_PERSP | OF_HW_GPU_PARAM_SPAN_LIST;
    if (!caps || !caps->gpu_base || (caps->hw_features & required) != required)
        return;
    has_q29 = !!(caps->hw_features & OF_HW_GPU_PARAM_SPAN_Q29_SCALE);
    of_gpu_init();
    for (unsigned i = 0; i < 32; ++i) source[i] = (uint16_t)(i * 2039 + 37);
    memset(target, 0, sizeof(target));
    of_cache_flush_range(source, sizeof(source));
    of_cache_flush_range(target, sizeof(target));
    of_gpu_param_span_list_t p = {0};
    of_gpu_param_span_record_t r = {0, 0, 32};
    p.fb_base = (uint32_t)(uintptr_t)target;
    p.fb_major_step = sizeof(target);
    p.fb_minor_step = 2;
    p.tex_addr = (uint32_t)(uintptr_t)source;
    p.tex_width = 64;
    p.tex_w_mask = 0xfffe;
    p.attr_du[0] = 2 << 16;
    draw_lanes(&p, &r, 1);
    of_gpu_finish();
    of_cache_inval_range(target, sizeof(target));
    ready = !memcmp(target, source, sizeof(target));
    gEngfuncs.Con_Printf("HLP_GPU: world raster %s, perspective=%s\n",
        ready ? "ready" : "probe failed; using CPU", has_q29 ? "Q29" : "Q16");
    HLP_GPU_CacheWrite();
}

int HLP_GPU_DrawWorld(espan_t *span)
{
    if (!ready || !sw_pocket_gpu.value || sw_texfilt.value || !span ||
        cachewidth <= 0 || cachewidth > 8192 || bbextents < 0 || bbextentt < 0)
        return 0;
    unsigned n = 0;
    int x0 = vid.width, y0 = vid.height, x1 = 0, y1 = 0;
    for (espan_t *s = span; s; s = s->pnext) {
        if (s->count <= 0) continue;
        if (n == MAXSPANS || s->u < 0 || s->v < 0 ||
            s->u + s->count > vid.width || s->v >= vid.height) return 0;
        records[n++] = (of_gpu_param_span_record_t){s->u, s->v, s->count};
        if (s->u < x0) x0 = s->u;
        if (s->v < y0) y0 = s->v;
        if (s->u + s->count - 1 > x1) x1 = s->u + s->count - 1;
        if (s->v > y1) y1 = s->v;
    }
    if (!n) return 1;
    const float sa = (float)sadjust * (1.0f / 65536.0f);
    const float ta = (float)tadjust * (1.0f / 65536.0f);
    float o[3] = {2.0f * (d_sdivzorigin + sa * d_ziorigin),
                 d_tdivzorigin + ta * d_ziorigin, d_ziorigin};
    float du[3] = {2.0f * (d_sdivzstepu + sa * d_zistepu),
                  d_tdivzstepu + ta * d_zistepu, d_zistepu};
    float dv[3] = {2.0f * (d_sdivzstepv + sa * d_zistepv),
                  d_tdivzstepv + ta * d_zistepv, d_zistepv};
    float maximum = 0.0f, max_z = 0.0f;
    for (int i = 0; i < 3; ++i) {
        o[i] += dv[i] * (float)y0 + du[i] * (float)x0;
        float a = du[i] * (float)(x1 - x0), b = dv[i] * (float)(y1 - y0);
        float m = fmaxf(fmaxf(fabsf(o[i]), fabsf(o[i] + a)),
                        fmaxf(fabsf(o[i] + b), fabsf(o[i] + a + b)));
        m = fmaxf(m, fmaxf(fabsf(du[i]), fabsf(dv[i])));
        maximum = fmaxf(maximum, m);
        if (i == 2) max_z = m;
    }
    if (!isfinite(maximum) || maximum == 0.0f || max_z == 0.0f) return 0;
    of_gpu_param_span_list_t p = {0};
    float scale;
    if (has_q29 && sw_pocket_gpu.value != 2) {
        union { float f; uint32_t u; } bits = {maximum}, power;
        int shift = (int)((bits.u >> 23) & 255) - 127;
        if (shift < 0) shift = 0;
        if (shift > 31) return 0;
        power.u = (uint32_t)(127 + 29 - shift) << 23;
        scale = power.f;
        p.attr_mode = OF_GPU_PARAM_ATTR_PERSP_Q29;
        p.q29_attr_shift = (uint8_t)shift;
    } else {
        /* Color-only projection is invariant to a common plane scale. Four
         * Q16 units balance plane-gradient and reciprocal quantization;
         * depth stays in the original CPU coordinate system. */
        scale = fminf(262144.0f / max_z, 536870912.0f / maximum);
        p.attr_mode = OF_GPU_PARAM_ATTR_PERSP;
    }
    for (int i = 0; i < 3; ++i) {
        p.attr_origin[i] = (int32_t)__builtin_lrintf(o[i] * scale);
        p.attr_du[i] = (int32_t)__builtin_lrintf(du[i] * scale);
        p.attr_dv[i] = (int32_t)__builtin_lrintf(dv[i] * scale);
    }
    p.flags = OF_GPU_SPAN_PERSP;
    p.fb_base = (uint32_t)(uintptr_t)(d_viewbuffer + y0 * r_screenwidth + x0);
    p.fb_major_step = r_screenwidth * 2;
    p.fb_minor_step = 2;
    p.tex_addr = (uint32_t)(uintptr_t)cacheblock;
    p.tex_width = cachewidth * 2;
    p.tex_w_mask = 0xfffe;
    p.tex_h_mask = 0xffff;
    p.clamp_max[0] = (bbextents >> 16) * 131072;
    p.clamp_max[1] = bbextentt;
    for (unsigned i = 0; i < n; ++i) {
        records[i].u -= x0;
        records[i].v -= y0;
    }
    if (!owns_buffer) {
        owned_buffer = d_viewbuffer;
        owned_bytes = r_screenwidth * vid.height * sizeof(pixel_t);
        of_cache_flush_range(owned_buffer, owned_bytes);
        owns_buffer = 1;
    }
    unsigned bytes = cachewidth * ((bbextentt >> 16) + 1) * sizeof(pixel_t);
    unsigned slot = ((uintptr_t)cacheblock >> 6) & 255;
    if (clean[slot].base != cacheblock || clean[slot].bytes != bytes) {
        of_cache_flush_range(cacheblock, bytes);
        clean[slot].base = cacheblock;
        clean[slot].bytes = bytes;
    }
    for (unsigned i = 0; i < n; i += OF_GPU_PARAM_SPAN_MAX_RECORDS) {
        unsigned count = n - i;
        if (count > OF_GPU_PARAM_SPAN_MAX_RECORDS) count = OF_GPU_PARAM_SPAN_MAX_RECORDS;
        draw_lanes(&p, records + i, count);
    }
    pending = 1;
    of_gpu_kick();
    return 1;
}
