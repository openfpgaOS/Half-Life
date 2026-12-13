/* SPDX-License-Identifier: Apache-2.0 */
/* musl's generic memcmp compares one byte per iteration. The engine and
 * renderer compare small aligned structures every frame (weapon data,
 * GPU object state, view keys), so that loop costs several hundred cycles
 * per call on RV32. When both operands share the same alignment, compare
 * aligned words, then finish byte by byte. Word loads are only issued on
 * 4-byte-aligned addresses: misaligned accesses trap on this CPU.
 * The result is exactly musl's: the difference of the first differing bytes
 * (as unsigned char), or zero. */
#include <stddef.h>
#include <stdint.h>

typedef uint32_t __attribute__((__may_alias__)) hlp_word;

int memcmp(const void *vl, const void *vr, size_t n)
{
    const unsigned char *l = vl, *r = vr;
    if (n >= 8 && !(((uintptr_t)l ^ (uintptr_t)r) & 3)) {
        for (; (uintptr_t)l & 3; n--, l++, r++)
            if (*l != *r) return *l - *r;
        const hlp_word *wl = (const hlp_word *)l, *wr = (const hlp_word *)r;
        for (; n >= 8; n -= 8, wl += 2, wr += 2) {
            uint32_t a = wl[0], b = wr[0], c = wl[1], d = wr[1];
            if (a != b) break;
            if (c != d) { wl++; wr++; n -= 4; break; }
        }
        for (; n >= 4 && *wl == *wr; n -= 4) { wl++; wr++; }
        l = (const unsigned char *)wl;
        r = (const unsigned char *)wr;
    }
    for (; n && *l == *r; n--, l++, r++);
    return n ? *l - *r : 0;
}
