/* SPDX-License-Identifier: GPL-3.0-or-later
 * strcasecmp with the results of musl's. The engine looks up models, sounds and
 * archive members by name in linear lists, and most of these names begin with
 * the same folder: skip equal words, then fold case without a call. */
#include <stdint.h>
#include <strings.h>

int strcasecmp(const char *a, const char *b)
{
    const unsigned char *l = (const void *)a, *r = (const void *)b;
    if (!(((uintptr_t)l | (uintptr_t)r) & 3)) {
        const uint32_t *x = (const void *)l, *y = (const void *)r;
        for (uint32_t v; (v = *x) == *y && !((v - 0x01010101u) & ~v & 0x80808080u); ++x) ++y;
        l = (const void *)x; r = (const void *)y;
    }
    for (;;) {
        unsigned c = *l++, d = *r++;
        if (c != d) {
            if (c - 'A' < 26u) c |= 32;
            if (d - 'A' < 26u) d |= 32;
            if (c != d) return (int)c - (int)d;
        }
        if (!c) return 0;
    }
}
