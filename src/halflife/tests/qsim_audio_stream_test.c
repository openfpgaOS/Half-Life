/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef struct {
    uint64_t audio_clock_frac, audio_wr, audio_rd, audio_rd_frac;
    uint32_t audio_rate_fp16;
} qenv;
#include "../../../tools/qsim_audio_stream.c"

int main(void)
{
    const uint32_t rates[] = {11025, 22050, 44100, 48000, 96000};
    for (unsigned r = 0; r < sizeof rates / sizeof *rates; ++r) {
        uint32_t rate = ((uint64_t)rates[r] << 16) / 48000;
        qenv e = {.audio_wr = 200000, .audio_rate_fp16 = rate};
        uint64_t elapsed = 0;
        for (unsigned i = 0; i < 1000; ++i) {
            unsigned step = i % 2 ? 333 : 1667;
            elapsed += step;
            pocket_stream_advance(&e, step);
            /* Independent per-output-sample accumulator including fractional
             * clock reads; no rounding source Hz before advancing. */
            uint64_t expected_phase = (elapsed * 48000 / 1000000) * rate;
            assert(e.audio_rd == expected_phase / 65536);
            assert(e.audio_rd_frac == expected_phase % 65536);
        }
        e.audio_wr = e.audio_rd + 123;
        pocket_stream_advance(&e, 1000000);
        assert(e.audio_wr - e.audio_rd < 4 && e.audio_wr > e.audio_rd);
        uint64_t held = e.audio_rd, fraction = e.audio_rd_frac;
        pocket_stream_advance(&e, 9000000);
        assert(e.audio_rd == held && e.audio_rd_frac == fraction);
        e.audio_wr += 123;
        pocket_stream_advance(&e, 1000000);
        assert(e.audio_rd == held + 123 || e.audio_rd == held + 124 || e.audio_rd == held + 122);
        assert(e.audio_rd < e.audio_wr);
    }
    puts("qsim audio stream: source rate, fractional reads, underrun hold and resume passed");
}
