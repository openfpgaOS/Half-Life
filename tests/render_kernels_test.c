/* SPDX-License-Identifier: Apache-2.0 */
#include "render_math.h"
#include "pocket_blit.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    float maximum = 0;
    for (int i = -1000000; i <= 1000000; ++i) {
        float x = (float)i * (32768.0f / 1000000.0f), s, c;
        hlp_render_sincos(x, &s, &c);
        float error = fmaxf(fabsf(s - sinf(x)), fabsf(c - cosf(x)));
        maximum = fmaxf(maximum, error);
        assert(error <= 2.5e-7f);
        assert(fabsf(s*s + c*c - 1.0f) <= 4e-7f);
    }
    const float special[] = {32768.01f, -32769.0f, 1e8f, -1e30f, INFINITY, NAN};
    for (unsigned i = 0; i < sizeof(special)/sizeof(*special); ++i) {
        float s, c, x = special[i];
        hlp_render_sincos(x, &s, &c);
        if (isfinite(x)) assert(s == sinf(x) && c == cosf(x));
        else assert(isnan(s) && isnan(c));
    }
    uint16_t table[65536], src[65536];
    uint16_t *dst = malloc((65536 + 16) * sizeof(*dst));
    assert(dst);
    for (unsigned i = 0; i < 65536; ++i) {
        src[i] = (uint16_t)(i * 40503u + 107u);
        table[i] = (uint16_t)(i * 23117u + 5u);
    }
    const unsigned lengths[] = {0, 1, 7, 8, 9, 319, 320, 321, 65536};
    for (unsigned offset = 0; offset < 4; ++offset)
    for (unsigned j = 0; j < sizeof(lengths)/sizeof(*lengths); ++j) {
        unsigned n = lengths[j];
        memset(dst, 0xa5, (65536 + 16) * sizeof(*dst));
        hlp_blit_rgb565(dst + offset, src, table, n);
        for (unsigned i = 0; i < n; ++i) assert(dst[offset+i] == table[src[i]]);
        for (unsigned i = 0; i < offset; ++i) assert(dst[i] == 0xa5a5);
        for (unsigned i = offset+n; i < 65536+16; ++i) assert(dst[i] == 0xa5a5);
    }
    free(dst);
    printf("Rendering kernels: all 65536 colors, alignment/tails, 2000001 angles; max trig error %.9g\n", maximum);
    return 0;
}
