/* SPDX-License-Identifier: Apache-2.0
 * Functional stream cursor at the Pocket mixer's 48 kHz output clock. This
 * models rate/underrun semantics, not SDRAM arbitration or audio waveforms. */
static void pocket_stream_advance(qenv *E, uint64_t elapsed)
{
    uint64_t clock = elapsed * 48000u + E->audio_clock_frac;
    uint64_t ticks = clock / 1000000u;
    E->audio_clock_frac = clock % 1000000u;
    uint64_t available = E->audio_wr - E->audio_rd;
    /* audio_mixer.v holds the read position when fewer than four source
     * frames remain. Fractional source phase survives a starved hold. */
    if (available < 4) return;
    uint64_t limit = ((available - 3) * 65536u - E->audio_rd_frac + E->audio_rate_fp16 - 1) /
        E->audio_rate_fp16;
    if (ticks > limit) ticks = limit;
    uint64_t source = ticks * E->audio_rate_fp16 + E->audio_rd_frac;
    E->audio_rd += source >> 16;
    E->audio_rd_frac = source & 65535u;
}
