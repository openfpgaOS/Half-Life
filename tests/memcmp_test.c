/* SPDX-License-Identifier: Apache-2.0 */
/* The Pocket memcmp must return exactly musl's result (difference of the
 * first differing unsigned bytes) for every length and relative alignment. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int hlp_memcmp(const void *, const void *, size_t);

static int reference(const void *vl, const void *vr, size_t n)
{
    const unsigned char *l = vl, *r = vr;
    for (; n && *l == *r; n--, l++, r++);
    return n ? *l - *r : 0;
}

int main(void)
{
    static unsigned char a[512 + 16], b[512 + 16];
    uint32_t seed = 0x12345678u;
    unsigned long checks = 0;
    for (int round = 0; round < 200000; ++round) {
        seed = seed * 1664525u + 1013904223u;
        size_t oa = seed & 7, ob = (seed >> 3) & 7, n = (seed >> 6) % 300;
        if (round & 1) ob = oa; /* exercise the shared-alignment word path */
        for (size_t i = 0; i < n + 8; ++i) a[oa + i] = b[ob + i] = (unsigned char)(i * 37u + round);
        int mode = (seed >> 20) % 4;
        if (mode && n) {
            size_t at = (seed >> 9) % n;
            b[ob + at] = (unsigned char)(b[ob + at] + 1 + ((seed >> 24) % 255));
            if (mode == 2 && at + 1 < n) a[oa + at + 1] ^= 0x80; /* later difference is ignored */
        }
        int want = reference(a + oa, b + ob, n), got = hlp_memcmp(a + oa, b + ob, n);
        if (want != got) {
            fprintf(stderr, "memcmp mismatch: oa=%zu ob=%zu n=%zu want=%d got=%d\n", oa, ob, n, want, got);
            return 1;
        }
        ++checks;
    }
    printf("memcmp: %lu comparisons match musl semantics\n", checks);
    return 0;
}
