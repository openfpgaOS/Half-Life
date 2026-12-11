/* SPDX-License-Identifier: Apache-2.0 */
#include "platform.h"
#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    printf("HLP_ERROR: platform test line %d: %s\n", __LINE__, #condition); return -1; \
} } while (0)

struct audio_test { unsigned mixed, written, max_write; int error; };
static void mix_test(void *context, int16_t *stereo, unsigned frames)
{
    struct audio_test *test = context;
    for (unsigned i = 0; i < frames; ++i) {
        stereo[i * 2] = (int16_t)test->mixed;
        stereo[i * 2 + 1] = (int16_t)-(int)test->mixed;
        ++test->mixed;
    }
}
static int write_test(void *context, const int16_t *stereo, unsigned frames)
{
    struct audio_test *test = context;
    if (frames > test->max_write) frames = test->max_write;
    for (unsigned i = 0; i < frames; ++i) {
        if (stereo[i * 2] != (int16_t)test->written || stereo[i * 2 + 1] != (int16_t)-(int)test->written)
            test->error = 1;
        ++test->written;
    }
    return (int)frames;
}

int hlp_selftest(void)
{
    hlp_input_history history = {0};
    hlp_input input;
    hlp_input_translate(&history, HLP_B, 0, 0, 0, 0, 0, &input);
    CHECK(input.held == HLP_ATTACK && input.pressed == HLP_ATTACK && !input.released);
    hlp_input_translate(&history, HLP_B, 0, 0, 0, 0, 0, &input);
    CHECK(!input.pressed && !input.released);
    hlp_input_translate(&history, HLP_B | HLP_SELECT, 0, 0, 0, 0, 0, &input);
    CHECK(input.held == HLP_ATTACK && !input.pressed && !input.released);
    hlp_input_translate(&history, HLP_B | HLP_UP | HLP_A, 0, 0, 0, 0, 1, &input);
    CHECK(input.released == HLP_ATTACK && input.held == (HLP_ACCEPT | HLP_MENU_UP));
    CHECK(input.forward == 0 && input.strafe == 0 && input.yaw == 0 && input.pitch == 0);
    hlp_input_translate(&history, HLP_UP | HLP_RIGHT | HLP_L, -32768, -32768, 32767, -32768, 0, &input);
    CHECK(input.forward == 1 && input.strafe == -1 && input.yaw == 1 && input.pitch == -1 && input.turn == 1);
    hlp_input_translate(&history, 0, 5999, -6000, 0, 0, 0, &input);
    CHECK(input.forward == 0 && input.strafe == 0 && input.held == 0);

    hlp_audio_queue queue;
    hlp_audio_queue_init(&queue, 4096);
    struct audio_test test = {0, 0, 37, 0};
    /* Force partial writes across many pumps; verify no skipped or replayed samples. */
    while (test.written < HLP_AUDIO_AHEAD) {
        CHECK(hlp_audio_queue_pump(&queue, 4096 - test.written, mix_test, write_test, &test) > 0);
    }
    CHECK(test.written == HLP_AUDIO_AHEAD && test.mixed == HLP_AUDIO_AHEAD && !test.error);
    CHECK(hlp_audio_queue_pump(&queue, 4096 - test.written, mix_test, write_test, &test) == 0);
    CHECK(hlp_audio_queue_pump(&queue, 4097, mix_test, write_test, &test) == -1);
    test.max_write = 0;
    CHECK(hlp_audio_queue_pump(&queue, 4096, mix_test, write_test, &test) == 0);
    CHECK(queue.pending == HLP_AUDIO_CHUNK);
    test.max_write = HLP_AUDIO_CHUNK;
    CHECK(hlp_audio_queue_pump(&queue, 4096, mix_test, write_test, &test) == HLP_AUDIO_AHEAD);
    CHECK(test.written == HLP_AUDIO_AHEAD * 2 && !queue.pending && !test.error);
    printf("HLP_SELFTEST: input transitions and partial audio writes passed\n");
    return 0;
}
