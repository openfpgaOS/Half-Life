/* SPDX-License-Identifier: Apache-2.0 */
#ifndef POCKET_QSIM_MIXER_H
#define POCKET_QSIM_MIXER_H
typedef struct {
    uint64_t handle, phase;
    uint32_t offset, length, rate, loop_start, loop_end;
    unsigned active, loop, left, right, current_left, current_right;
    unsigned stalled; /* position written, no control write since */
    unsigned owned;   /* in the kernel's active set until stopped or reaped */
    unsigned group, volume, pan, ramp; /* kernel shadows; ramp = VOL_RATE */
    int priority;
} pocket_mixer_voice;
typedef struct {
    pocket_mixer_voice voices[31];
    uint64_t last_us, clock_fraction, generation;
    uint64_t starts, stops, ends, rejected, samples, voice_samples, nonzero, hash;
    uint32_t peak, max_active, errors;
    /* Core mix-down: output = s16 clamp(sum >> mixdown_shift). 2 (/4) for
     * API 0.9.1 kernels and their cores, 4 (/16) for older cores; 0 = 2.
     * sum_peak is the pre-mix-down voice sum, clipped counts clamped frames. */
    uint32_t mixdown_shift, sum_peak;
    uint64_t clipped;
    /* Group and master volume registers (255 after mixer_init; levels_set
     * marks them written, so a zeroed model starts at the kernel defaults). */
    unsigned group_volume[4], master_volume, levels_set;
    /* Kernel queue of one-shot handles that ended (of_mixer_poll_ended_h). */
    uint64_t ended[64];
    unsigned ended_head, ended_count;
    uint64_t ended_overflows;
} pocket_mixer;
#endif
