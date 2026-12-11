/* SPDX-License-Identifier: Apache-2.0 */
#include "gpu.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static void draw(gpu_t *g, unsigned alpha)
{
    uint32_t state[] = {0x4a000011, 0x1000, 32, 2, 0x4000, 1, 0,
        0x83001080u | (alpha ? 3 : 0), 0, 0, 0, 0, 0x2000, 32, 2, 16u<<16, 16u<<16, 255};
    uint32_t fragment[] = {0x60000003, 128u | (3u<<3) | (255u<<8) | (alpha ? 5 : 0), 0, 0};
    uint32_t plane[] = {0x63000002, 0x5000, alpha ? (1u<<20) : 0};
    uint32_t triangle[] = {0x4e000011, 0, 16*16, (16*16)<<16,
        0,0,0, 0,0,0, 65536,65536,65536, 0xffffffffu,65535, 1u<<24,1u<<24,1u<<24};
    gpu_execute(g, fragment, sizeof fragment/4);
    gpu_execute(g, plane, sizeof plane/4);
    gpu_execute(g, state, sizeof state/4);
    gpu_execute(g, triangle, sizeof triangle/4);
}

static uint16_t at(const uint8_t *ram, unsigned p) { return ram[p] | ram[p+1]<<8; }
int main(void)
{
    uint8_t *ram = calloc(1, 1<<20);
    assert(ram);
    ram[0x4000] = 31; /* SDRAM texture is blue, independent fast bank is red. */
    gpu_config_t cfg; gpu_default_config(&cfg); cfg.sched = GPU_SCHED_LAZY;
    gpu_mem_if_t mem = {.base=ram,.mask=(1<<20)-1};
    gpu_t *g = gpu_create(&cfg,&mem); assert(g);
    gpu_mmio_write(g,0x08,0x4000/4); gpu_mmio_write(g,0x3c,0xf800f800u);
    gpu_mmio_write(g,0x08,0x5000/4); gpu_mmio_write(g,0x3c,0x80808080u);
    draw(g,0); assert(at(ram,0x1000+34)==31);
    gpu_mmio_write(g,0x38,1); gpu_mmio_write(g,0x28,1);
    draw(g,0); assert(at(ram,0x1000+34)==0xf800);
    assert(at(ram,0x2000+34)!=0); /* depth stays in SDRAM */
    ram[0x1000+34]=31; ram[0x1000+35]=0;
    draw(g,1); assert(at(ram,0x1000+34)==0x800f); /* fast alpha, SDRAM destination */
    gpu_mmio_write(g,0x08,0x4000/4); gpu_mmio_write(g,0x3c,0x07e007e0u);
    draw(g,0); assert(at(ram,0x1000+34)==0xf800); /* old cached texel until flush */
    gpu_mmio_write(g,0x28,1); draw(g,0); assert(at(ram,0x1000+34)==0x07e0);
    gpu_mmio_write(g,0x38,0); gpu_mmio_write(g,0x28,1);
    draw(g,0); assert(at(ram,0x1000+34)==31);
    assert(gpu_get_stats(g)->fast_unsafe_switches==0);
    gpu_mmio_write(g,0x00,16); gpu_mmio_write(g,0x04,0x02000001);
    gpu_mmio_write(g,0x04,1); gpu_mmio_write(g,0x00,8);
    gpu_mmio_write(g,0x38,1);
    assert(gpu_get_stats(g)->fast_unsafe_switches==1); /* catches a missing drain */
    gpu_mmio_write(g,0x08,0x6000/4);
    gpu_mmio_write(g,0x28,1);
    assert(gpu_get_stats(g)->fast_unsafe_uploads==1);
    assert(gpu_get_stats(g)->unsafe_tex_flushes==1);
    gpu_destroy(g); free(ram);
    puts("Fast texture model: independent banks, alpha, SDRAM depth/blend, stale cache and unsafe switches passed");
}
