/* SPDX-License-Identifier: Apache-2.0 */
/* The os30 Half-Life core profile in the qsim GPU model (tools/build_qsim.py
 * --core): what gpu_core.v leaves out drains without writes, GC_NO_MIRROR
 * ignores the mirror bits, GC_TRUECOLOR_ONLY draws 0x4E in RGB565 whatever
 * the surface flag, and the sticky 0x4A state follows the raw size ranges. */
#include "gpu.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAM (1u << 20)
#define FB 0x1000u
#define TEX 0x4000u

static void state(gpu_t *g, uint32_t control, uint32_t masks)
{
    uint32_t s[] = {0x4a000011, FB, 32, 2, TEX, 8, masks, control, 0, 0, 0, 0,
                    0x2000, 32, 2, 16u << 16, 16u << 16, 255};
    gpu_execute(g, s, sizeof s / 4);
}

static void triangle(gpu_t *g, int32_t s1)
{
    uint32_t t[] = {0x4e000011, 0, 16 * 16, (16 * 16) << 16, 0, (uint32_t)s1, 0, 0, 0, 0,
                    65536, 65536, 65536, 0xffffffffu, 65535, 1u << 24, 1u << 24, 1u << 24};
    gpu_execute(g, t, sizeof t / 4);
}

static gpu_t *fresh(uint8_t *ram, int no_mirror)
{
    memset(ram, 0, RAM);
    for (unsigned i = 0; i < 64; ++i) { ram[TEX + 2 * i] = (uint8_t)(i + 1); ram[TEX + 2 * i + 1] = 0; }
    gpu_config_t cfg; gpu_default_config(&cfg); cfg.sched = GPU_SCHED_LAZY;
    cfg.no_mirror = (uint8_t)no_mirror;
    gpu_mem_if_t mem = {.base = ram, .mask = RAM - 1};
    gpu_t *g = gpu_create(&cfg, &mem); assert(g);
    return g;
}

static int fb_written(const uint8_t *ram)
{
    for (unsigned i = 0; i < 32 * 20; ++i) if (ram[FB + i]) return 1;
    return 0;
}

int main(void)
{
    gpu_config_t cfg; gpu_default_config(&cfg);
    assert(!cfg.param_span_list && !cfg.compact_span && !cfg.column_list && !cfg.palette &&
           !cfg.transluc && !cfg.param_q29 && cfg.no_mirror && cfg.truecolor_only);
    uint8_t *ram = malloc(RAM), *a = malloc(RAM); assert(ram && a);
    const uint32_t control = 0x83001080u;   /* subpixel, z test+write, persp, truecolor flag */

    /* GC_TRUECOLOR_ONLY: the surface flag (bit 7) does not matter. */
    gpu_t *g = fresh(ram, 1); state(g, control, 0); triangle(g, 0);
    assert(fb_written(ram)); memcpy(a, ram, RAM); gpu_destroy(g);
    g = fresh(ram, 1); state(g, control & ~0x80u, 0); triangle(g, 0);
    assert(!memcmp(a + FB, ram + FB, 32 * 20)); gpu_destroy(g);

    /* GC_NO_MIRROR: mirror bits 28/29 change nothing; a mirroring core would
     * reflect s past the 8-texel mask (the test is sensitive to it). */
    g = fresh(ram, 1); state(g, control, 0x00070007u); triangle(g, 40 << 16);
    memcpy(a, ram, RAM); gpu_destroy(g);
    g = fresh(ram, 1); state(g, control | (3u << 28), 0x00070007u); triangle(g, 40 << 16);
    assert(!memcmp(a + FB, ram + FB, 32 * 20)); gpu_destroy(g);
    g = fresh(ram, 0); state(g, control | (3u << 28), 0x00070007u); triangle(g, 40 << 16);
    assert(memcmp(a + FB, ram + FB, 32 * 20)); gpu_destroy(g);

    /* EXCLUDE_GPU_PARAM_SPAN_LIST, no INCLUDE_COMPACT_SPAN / COLUMN_LIST:
     * long-form and compact 0x48 and 0x4C drain without writes. */
    g = fresh(ram, 1);
    uint32_t list[1 + 35];
    list[0] = 0x48000000u | 35;
    for (unsigned i = 1; i <= 35; ++i) list[i] = 0;
    list[1] = FB; list[2] = 32; list[3] = 1; list[4] = TEX; list[5] = 8; list[34] = 0; list[35] = 16;
    memcpy(a, ram, RAM);
    gpu_execute(g, list, 36);
    list[0] = 0x48000000u | 11; list[1] = 0; gpu_execute(g, list, 12);
    list[0] = 0x4c000000u | 9; gpu_execute(g, list, 10);
    assert(!memcmp(a, ram, RAM));
    assert(gpu_get_stats(g)->cmd_nop[0x48] == 2 && gpu_get_stats(g)->cmd_nop[0x4c] == 1);
    gpu_destroy(g);

    /* The sticky 0x4A state survives a 0x48 below 11 words, not one of 11+. */
    g = fresh(ram, 1); state(g, control, 0);
    list[0] = 0x48000000u | 5; gpu_execute(g, list, 6);
    triangle(g, 0); assert(fb_written(ram)); gpu_destroy(g);
    g = fresh(ram, 1); state(g, control, 0);
    list[0] = 0x48000000u | 11; gpu_execute(g, list, 12);
    triangle(g, 0); assert(!fb_written(ram)); gpu_destroy(g);

    free(ram); free(a);
    puts("Core profile: span lists drained, no mirroring, RGB565-only 0x4E and 0x4A staging ranges passed");
    return 0;
}
