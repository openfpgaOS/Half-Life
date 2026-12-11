/* SPDX-License-Identifier: Apache-2.0 */
#ifndef HLP_POCKET_BLIT_H
#define HLP_POCKET_BLIT_H
#include <stdint.h>

/* The table includes the current display gamma. Pairing stores halves
 * framebuffer writes; unrolling exposes independent lookup loads to RV32. */
static inline void hlp_blit_rgb565(uint16_t *dest, const uint16_t *src,
                                 const uint16_t *table, unsigned count)
{
    unsigned i = 0;
    if (!((uintptr_t)dest & 3)) {
        uint32_t *words = (uint32_t *)dest;
        for (; i + 8 <= count; i += 8) {
            uint32_t a = table[src[i]], b = table[src[i+1]];
            uint32_t c = table[src[i+2]], d = table[src[i+3]];
            uint32_t e = table[src[i+4]], f = table[src[i+5]];
            uint32_t g = table[src[i+6]], h = table[src[i+7]];
            words[i/2] = a | b << 16;
            words[i/2+1] = c | d << 16;
            words[i/2+2] = e | f << 16;
            words[i/2+3] = g | h << 16;
        }
    }
    for (; i < count; ++i) dest[i] = table[src[i]];
}
#endif
