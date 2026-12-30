/* SPDX-License-Identifier: Apache-2.0 */
/* PGO training builds only (port.mk PGO=generate): write the profile
 * counters to the console when the program exits.
 *
 * Units compiled with -fprofile-info-section register nothing at start-up;
 * GCC puts a pointer to each unit's gcov_info in .gcov_info, which
 * tools/link_order.py --gcov-info keeps between __gcov_info_start and
 * __gcov_info_end. libgcov's __gcov_info_to_gcda serializes each unit as
 * a .gcda image, preceded by its file name (__gcov_filename_to_gcfn): the
 * stream `gcov-tool merge-stream` reads. The stream goes to stdout as hex
 * lines, which qsim copies byte for byte into console.log:
 *
 *   HLP_PGO_BEGIN
 *   HLP_PGO <hex>            (up to 128 bytes per line)
 *   HLP_PGO_END units=N bytes=M
 *
 * tools/pgo.py decodes it and merges the runs. Nothing here touches the
 * file system, and the counters are only read, so the exit path is the one
 * the normal build takes. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

struct gcov_info;
extern const struct gcov_info *const __gcov_info_start[];
extern const struct gcov_info *const __gcov_info_end[];
void __gcov_info_to_gcda(const struct gcov_info *info,
                         void (*filename_fn)(const char *, void *),
                         void (*dump_fn)(const void *, unsigned, void *),
                         void *(*allocate_fn)(unsigned, void *), void *arg);
void __gcov_filename_to_gcfn(const char *filename,
                             void (*dump_fn)(const void *, unsigned, void *), void *arg);

#define PGO_LINE_BYTES 128u

static struct {
    unsigned char line[PGO_LINE_BYTES];
    unsigned fill;
    unsigned long total;
} pgo;

__attribute__((no_profile_instrument_function))
static void pgo_flush(void)
{
    static const char digits[] = "0123456789abcdef";
    char text[8 + 2 * PGO_LINE_BYTES + 2];
    unsigned n = 0;
    if (!pgo.fill) return;
    for (const char *p = "HLP_PGO "; *p; ++p) text[n++] = *p;
    for (unsigned i = 0; i < pgo.fill; ++i) {
        text[n++] = digits[pgo.line[i] >> 4];
        text[n++] = digits[pgo.line[i] & 15];
    }
    text[n++] = '\n';
    fwrite(text, 1, n, stdout);
    pgo.fill = 0;
}

__attribute__((no_profile_instrument_function))
static void pgo_bytes(const void *data, unsigned length, void *arg)
{
    const unsigned char *p = data;
    (void)arg;
    pgo.total += length;
    while (length--) {
        pgo.line[pgo.fill++] = *p++;
        if (pgo.fill == PGO_LINE_BYTES) pgo_flush();
    }
}

__attribute__((no_profile_instrument_function))
static void pgo_filename(const char *name, void *arg)
{
    __gcov_filename_to_gcfn(name, pgo_bytes, arg);
}

/* Only value-profile (top-N) counters ask for memory, a few bytes each. */
__attribute__((no_profile_instrument_function))
static void *pgo_allocate(unsigned length, void *arg)
{
    (void)arg;
    return malloc(length);
}

/* The merge functions that the gcov_info records name pull libgcov's file
 * driver (newlib stdio) in through this reader. Merging happens on the host
 * (gcov-tool), never here. */
__attribute__((no_profile_instrument_function))
long long __gcov_read_counter(void)
{
    abort();
}

/* Instrumented calls to execv become __gcov_execv, which would flush the
 * counters through the same driver first. */
__attribute__((no_profile_instrument_function))
int __gcov_execv(const char *path, char *const argv[])
{
    return execv(path, argv);
}

__attribute__((no_profile_instrument_function, destructor))
static void pgo_dump(void)
{
    const struct gcov_info *const *info = __gcov_info_start;
    const struct gcov_info *const *end = __gcov_info_end;
    unsigned units = 0;
    /* Hide the bounds' provenance: they delimit one array. */
    __asm__("" : "+r"(info));
    fflush(stdout);
    fputs("HLP_PGO_BEGIN\n", stdout);
    for (; info != end; ++info, ++units)
        __gcov_info_to_gcda(*info, pgo_filename, pgo_bytes, pgo_allocate, NULL);
    pgo_flush();
    printf("HLP_PGO_END units=%u bytes=%lu\n", units, pgo.total);
    fflush(stdout);
}
