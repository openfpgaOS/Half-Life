/* SPDX-License-Identifier: Apache-2.0 */
#include "platform.h"
#include <string.h>

static unsigned resample(const int16_t *ring, unsigned ring_frames,
    uint64_t submitted, uint64_t painted, int16_t *output, unsigned requested,
    unsigned denominator)
{
    if (!ring || !output || !ring_frames || (ring_frames & (ring_frames - 1))) return 0;
    /* The rate ratios are 147/160 and 147/320. Divide once per batch,
     * then advance the rational phase with integer additions. The interpolation
     * numerator fits int32 even at the full signed 16-bit sample range. */
    uint64_t phase = submitted * 147;
    uint64_t source = phase / denominator;
    unsigned fraction = phase % denominator, count = 0;
    for (; count < requested && source + 1 < painted; ++count) {
        unsigned a = ((unsigned)source & (ring_frames - 1)) * 2;
        unsigned b = (((unsigned)source + 1) & (ring_frames - 1)) * 2;
        for (unsigned channel = 0; channel < 2; ++channel) {
            int first = ring[a + channel], second = ring[b + channel];
            output[count * 2 + channel] = (int16_t)(first + (second - first) * (int)fraction / (int)denominator);
        }
        fraction += 147;
        if (fraction >= denominator) { fraction -= denominator; ++source; }
    }
    return count;
}

unsigned hlp_audio_resample_44100(const int16_t *ring, unsigned ring_frames,
    uint64_t submitted, uint64_t painted, int16_t *output, unsigned requested)
{
    return resample(ring, ring_frames, submitted, painted, output, requested, 160);
}

unsigned hlp_audio_resample_22050(const int16_t *ring, unsigned ring_frames,
    uint64_t submitted, uint64_t painted, int16_t *output, unsigned requested)
{
    return resample(ring, ring_frames, submitted, painted, output, requested, 320);
}

void hlp_audio_queue_init(hlp_audio_queue *queue, unsigned capacity)
{
    memset(queue, 0, sizeof(*queue));
    queue->capacity = capacity;
}

int hlp_audio_queue_pump(hlp_audio_queue *queue, unsigned free_frames,
                         hlp_mix_fn mix, hlp_write_fn write, void *context)
{
    if (!mix || !write || free_frames > queue->capacity) return -1;
    unsigned queued = queue->capacity - free_frames;
    unsigned target = queue->capacity < HLP_AUDIO_AHEAD ? queue->capacity : HLP_AUDIO_AHEAD;
    if (queued >= target) return 0;
    unsigned budget = target - queued;
    unsigned total = 0;
    while (budget) {
        if (!queue->pending) {
            queue->offset = 0;
            queue->pending = budget < HLP_AUDIO_CHUNK ? budget : HLP_AUDIO_CHUNK;
            mix(context, queue->samples, queue->pending);
        }
        unsigned count = queue->pending < budget ? queue->pending : budget;
        int written = write(context, queue->samples + queue->offset * 2, count);
        if (written < 0 || (unsigned)written > count) return -1;
        queue->offset += (unsigned)written;
        queue->pending -= (unsigned)written;
        total += (unsigned)written;
        budget -= (unsigned)written;
        /* A short write leaves unaccepted samples intact for the next frame. */
        if ((unsigned)written < count) break;
    }
    return (int)total;
}
