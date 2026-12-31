/* SPDX-License-Identifier: Apache-2.0 */
#include "platform.h"
#include "pak.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void write_pak(const char *path, unsigned char *bytes, size_t count)
{
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(bytes, 1, count, f) == count);
    assert(fclose(f) == 0);
}

static void check_resampler(void)
{
    int16_t ring[128], actual[1024], expected[1024];
    for (unsigned i = 0; i < 128; ++i)
        ring[i] = i & 1 ? (int16_t)(32767 - i * 257) : (int16_t)(-32768 + i * 199);
    for (unsigned rate = 22050; rate <= 44100; rate *= 2) {
    for (unsigned test = 0; test < 640; ++test) {
        uint64_t submitted = 1000000000ULL + test;
        uint64_t painted = submitted * rate / 48000 + (test & 1 ? 1000 : 33);
        memset(actual, 0x44, sizeof(actual));
        memset(expected, 0x44, sizeof(expected));
        unsigned count = 0;
        for (; count < 512; ++count) {
            uint64_t phase = (submitted + count) * rate;
            uint64_t frame = phase / 48000;
            unsigned fraction = phase % 48000;
            if (frame + 1 >= painted) break;
            for (unsigned channel = 0; channel < 2; ++channel) {
                int first = ring[(frame % 64) * 2 + channel];
                int second = ring[((frame + 1) % 64) * 2 + channel];
                expected[count * 2 + channel] = (int16_t)(first + (int64_t)(second - first) * fraction / 48000);
            }
        }
        unsigned n = rate == 44100 ? hlp_audio_resample_44100(ring, 64, submitted, painted, actual, 512) :
            hlp_audio_resample_22050(ring, 64, submitted, painted, actual, 512);
        assert(n == count);
        assert(!memcmp(actual, expected, sizeof(actual)));
    }
    }
    assert(hlp_audio_resample_44100(ring, 64, 0, 1, actual, 512) == 0);
    assert(hlp_audio_resample_44100(ring, 63, 0, 1000, actual, 512) == 0);
    assert(hlp_audio_resample_22050(ring, 64, 0, 1, actual, 512) == 0);
    assert(hlp_audio_resample_22050(ring, 63, 0, 1000, actual, 512) == 0);
    puts("22050/44100-to-48000 resamplers: 1280 bit-exact phase/wrap/boundary comparisons passed");
}

static hlp_input_history pad;
static hlp_input in;
static void poll(uint32_t buttons, int menu)
{
    hlp_input_translate(&pad, buttons, 0, 0, 0, 0, menu, &in);
}
static void fresh(uint32_t buttons)
{
    memset(&pad, 0, sizeof(pad));
    poll(buttons, 0);
}

static void check_camera(void)
{
    hlp_look_axis axis = {0};
    const float first = 0.3f, last = 1.4f;
    /* First press, even after a stall, is the original 100 ms tap. */
    hlp_turn reference = {0};
    float tap = hlp_turn_speed(&reference, 1, 0.1f, first, last) * 0.1f;
    assert(hlp_look_delta(&axis, 1, 0, 0.2f, first, last) == tap);
    /* Hold for another 900 ms at variable frame times, crossing the ramp. */
    const float frames[] = {0.15f, 0.2f, 0.12f, 0.03f, 0.2f, 0.2f};
    float angle = tap;
    for (unsigned i = 0; i < sizeof(frames) / sizeof(*frames); ++i)
        angle += hlp_look_delta(&axis, 1, 0, frames[i], first, last);
    assert(fabsf(angle - (last - 0.45f * (last - first) / 2)) < 1e-5f);
    assert(hlp_look_delta(&axis, -1, 0, 0.15f, first, last) == -tap);
    assert(hlp_look_delta(&axis, 0, 0, 0.25f, first, last) == 0);
    assert(hlp_look_delta(&axis, 1, 0, 0.15f, first, last) == tap);

    /* A new button cannot borrow a held stick's extra time or vice versa. */
    axis = (hlp_look_axis){0};
    assert(hlp_look_delta(&axis, 0, 1, 0.2f, first, last) == 0.1f);
    assert(hlp_look_delta(&axis, 1, 1, 0.2f, first, last) == tap + 0.2f);
    float held = hlp_turn_speed(&reference, 1, 0.2f, first, last) * 0.2f;
    assert(hlp_look_delta(&axis, 1, -1, 0.2f, first, last) == held - 0.1f);
    assert(hlp_look_delta(&axis, 0, -0.5f, 0.15f, first, last) == -0.075f);
    assert(hlp_look_delta(&axis, 0, 0, 0.25f, first, last) == 0);
    assert(hlp_look_delta(&axis, 0, -1, 0.15f, first, last) == -0.1f);
}

static void check_controls(void)
{
    const struct { uint32_t button, plain, shifted; } map[] = {
        {HLP_A, HLP_ATTACK, HLP_ATTACK2}, {HLP_B, HLP_USE, HLP_LAST_WEAPON},
        {HLP_X, HLP_JUMP, HLP_FLASHLIGHT}, {HLP_Y, HLP_DUCK, HLP_RELOAD},
        {HLP_L, 0, HLP_PREV_WEAPON}, {HLP_R, 0, HLP_NEXT_WEAPON},
        {HLP_START, HLP_MENU, HLP_QUICKSAVE}, {HLP_R2, HLP_ATTACK, HLP_ATTACK},
        {HLP_L2, HLP_ATTACK2, HLP_ATTACK2}, {HLP_R3, HLP_LAST_WEAPON, HLP_LAST_WEAPON},
        {HLP_UP, 0, 0}, {HLP_DOWN, 0, 0}, {HLP_LEFT, 0, 0}, {HLP_RIGHT, 0, 0}};
    const unsigned count = sizeof(map) / sizeof(map[0]);
    for (unsigned i = 0; i < count; ++i) {
        uint32_t b = map[i].button;
        fresh(b);
        assert(in.held == map[i].plain && in.pressed == map[i].plain);
        /* Select pressed and released later changes nothing. */
        hlp_input first = in;
        poll(b | HLP_SELECT, 0);
        assert(in.held == map[i].plain && !in.pressed && !in.released);
        assert(in.forward == first.forward && in.strafe == first.strafe && in.turn == first.turn && in.look == 0);
        poll(b, 0);
        assert(in.held == map[i].plain && !in.pressed && !in.released);
        poll(0, 0);
        assert(!in.held && in.released == map[i].plain);
        fresh(HLP_SELECT);
        assert(!in.held);
        poll(HLP_SELECT | b, 0);
        assert(in.held == map[i].shifted && in.pressed == map[i].shifted && in.forward == 0 && in.strafe == 0);
        poll(b, 0);
        assert(in.held == map[i].shifted && !in.pressed && !in.released);
        poll(0, 0);
        assert(!in.held && in.released == map[i].shifted);
        /* Two buttons never disturb each other, whatever the order. */
        for (unsigned j = 0; j < count; ++j) {
            if (i == j) continue;
            fresh(b);
            poll(b | HLP_SELECT, 0);
            poll(b | HLP_SELECT | map[j].button, 0);
            assert(in.held == (map[i].plain | map[j].shifted));
        }
        /* Nothing held crosses into the menu or back as a new press. */
        fresh(b);
        poll(b, 1);
        assert(!in.held && in.released == map[i].plain && in.forward == 0 && in.strafe == 0 && in.turn == 0);
        poll(b, 0);
        assert(!in.held && !in.pressed);
    }
    /* R1 gives the face buttons their second action, decided on the press. */
    const struct { uint32_t button, held; float look; } raised[] = {
        {HLP_A, 0, -1}, {HLP_B, 0, 1}, {HLP_X, HLP_NEXT_WEAPON, 0}, {HLP_Y, HLP_PREV_WEAPON, 0}};
    for (unsigned i = 0; i < 4; ++i) {
        fresh(HLP_R);
        assert(!in.held && in.look == 0);
        poll(HLP_R | raised[i].button, 0);
        assert(in.held == raised[i].held && in.pressed == raised[i].held && in.look == raised[i].look);
        poll(raised[i].button, 0);
        assert(in.held == raised[i].held && !in.pressed && in.look == raised[i].look);
        poll(0, 0);
        assert(!in.held && in.look == 0);
        /* Select wins over R1. */
        fresh(HLP_R | HLP_SELECT);
        poll(HLP_R | HLP_SELECT | raised[i].button, 0);
        assert(in.look == 0 && !(in.held & raised[i].held & ~HLP_NEXT_WEAPON));
    }
    /* L1 turns the d-pad's turn into a strafe while it is held. */
    fresh(HLP_RIGHT);
    assert(in.turn == 1 && in.strafe == 0);
    poll(HLP_RIGHT | HLP_L, 0);
    assert(in.turn == 0 && in.strafe == 1 && !in.held);
    poll(HLP_LEFT | HLP_L, 0);
    assert(in.turn == 0 && in.strafe == -1);
    poll(HLP_LEFT, 0);
    assert(in.turn == -1 && in.strafe == 0);
    /* Vents, crouch-jump, long jump. */
    fresh(HLP_Y);
    poll(HLP_Y | HLP_UP | HLP_L | HLP_RIGHT, 0);
    assert(in.held == HLP_DUCK && in.forward == 1 && in.strafe == 1);
    poll(HLP_Y | HLP_UP | HLP_X, 0);
    assert(in.held == (HLP_DUCK | HLP_JUMP) && in.pressed == HLP_JUMP && in.forward == 1);
    /* Aim up and down while firing. */
    fresh(HLP_A);
    poll(HLP_A | HLP_SELECT | HLP_UP, 0);
    assert(in.held == HLP_ATTACK && in.look == -1 && in.forward == 0);
    poll(HLP_A | HLP_SELECT | HLP_DOWN, 0);
    assert(in.held == HLP_ATTACK && in.look == 1);
    fresh(HLP_A);
    poll(HLP_A | HLP_R, 0);
    poll(HLP_A | HLP_R | HLP_B, 0);
    assert(in.held == HLP_ATTACK && in.look == 1);
    /* Walking goes on through a level change that closes and opens the game. */
    fresh(HLP_UP | HLP_L | HLP_LEFT);
    poll(HLP_UP | HLP_L | HLP_LEFT, 1);
    poll(HLP_UP | HLP_L | HLP_LEFT, 0);
    assert(in.forward == 1 && in.strafe == -1 && in.turn == 0 && !in.held);
    /* A press in the poll that changes the context counts. */
    fresh(0);
    poll(HLP_A, 1);
    assert(in.pressed == HLP_ACCEPT);
    /* L3 locks crouch until it is pressed again. */
    fresh(HLP_L3);
    assert(in.pressed == HLP_DUCK);
    poll(HLP_L3, 0);
    poll(0, 0);
    assert(in.held == HLP_DUCK && !in.released);
    poll(HLP_L3, 0);
    assert(!in.held && in.released == HLP_DUCK);

    /* Sticks: right turns right, down looks down, forward is up. */
    pad = (hlp_input_history){0};
    hlp_input_translate(&pad, 0, 32767, 0, 32767, 32767, 0, &in);
    assert(in.strafe == 1 && in.forward == 0 && in.yaw == 1 && in.pitch == 1);
    hlp_input_translate(&pad, 0, -32768, -32768, -32768, -32768, 0, &in);
    assert(in.strafe == -1 && in.forward == 1 && in.yaw == -1 && in.pitch == -1);
    /* A stick held while the menu opens must come back to the middle first. */
    hlp_input_translate(&pad, 0, 0, -32768, 0, 0, 1, &in);
    assert(!in.held);
    hlp_input_translate(&pad, 0, 0, 0, 0, 0, 1, &in);
    assert(!in.held);
    const struct { int16_t x, y; uint32_t held; } pushes[] = {
        {0, -32768, HLP_MENU_UP}, {0, 32767, HLP_MENU_DOWN}, {-32768, 9000, HLP_MENU_LEFT},
        {32767, -9000, HLP_MENU_RIGHT}, {15000, 0, 0}, {0, -15000, 0}};
    for (unsigned i = 0; i < sizeof(pushes) / sizeof(pushes[0]); ++i) {
        hlp_input_translate(&pad, 0, pushes[i].x, pushes[i].y, 0, 0, 1, &in);
        assert(in.held == pushes[i].held && in.pressed == pushes[i].held);
        hlp_input_translate(&pad, 0, pushes[i].x / 2, pushes[i].y / 2, 0, 0, 1, &in);
        assert(in.held == pushes[i].held && !in.pressed && !in.released);
        hlp_input_translate(&pad, 0, 0, 0, 0, 0, 1, &in);
        assert(!in.held && in.released == pushes[i].held);
    }
    /* A tap between two polls gives one press and one release. */
    uint64_t last = 0;
    fresh(0);
    assert(hlp_input_taps(&last, 1000000, 0, HLP_A) == 0);
    poll(hlp_input_taps(&last, 1045000, 0, HLP_R2), 0);
    assert(in.pressed == HLP_ATTACK);
    poll(hlp_input_taps(&last, 1090000, 0, 0), 0);
    assert(!in.held && in.released == HLP_ATTACK);
    assert(hlp_input_taps(&last, 9000000, HLP_B, HLP_A | HLP_B) == HLP_B);

    /* Turning: the same angle at any frame rate, slow first, capped. */
    float angle[3];
    const int rate[] = {15, 30, 120};
    for (int r = 0; r < 3; ++r) {
        hlp_turn t = {0};
        angle[r] = 0;
        for (int f = 0; f < rate[r]; ++f) angle[r] += hlp_turn_speed(&t, 1, 1.0f / rate[r], 0.3f, 1.4f) / rate[r];
        assert(fabsf(hlp_turn_speed(&t, 1, 1.0f / rate[r], 0.3f, 1.4f) - 1.4f) < 1e-3f);
        assert(hlp_turn_speed(&t, -1, 0.001f, 0.3f, 1.4f) > -0.32f);
        assert(hlp_turn_speed(&t, 0, 0.1f, 0.3f, 1.4f) == 0);
    }
    assert(fabsf(angle[0] - angle[1]) < 1e-3f && fabsf(angle[1] - angle[2]) < 1e-3f);
    hlp_turn t = {0};
    float tap = hlp_turn_speed(&t, 1, 1.0f / 30, 0.3f, 1.4f);
    printf("controls: all combinations passed; a one-frame tap turns %.1f degrees, one second %.0f\n",
           tap * 118.8f / 30, angle[1] * 118.8f);
}

int main(void)
{
    assert(hlp_selftest() == 0);
    check_resampler();
    check_controls();
    check_camera();
    unsigned char bytes[80] = {'P','A','C','K',16,0,0,0,64,0,0,0,'t','e','s','t'};
    memcpy(bytes + 16, "valve/probe.txt", 16);
    bytes[72] = 12;
    bytes[76] = 4;
    const char *path = "build/test-reader.pak";
    write_pak(path, bytes, sizeof(bytes));
    hlp_pak pak;
    hlp_pak_entry entry;
    char out[9];
    memset(out, '!', sizeof(out));
    assert(hlp_pak_open(&pak, path) == 0);
    assert(hlp_pak_find(&pak, "valve/probe.txt", &entry) == 0);
    assert(hlp_pak_read(&pak, &entry, 1, out, 9) == 3);
    assert(!memcmp(out, "est!", 4));
    assert(hlp_pak_read(&pak, &entry, 5, out, 9) == 0);
    assert(hlp_pak_find(&pak, "missing", &entry) == -1);
    hlp_pak_close(&pak);
    /* Reject truncated directories, integer overflow and escaping paths. */
    write_pak(path, bytes, 79);
    assert(hlp_pak_open(&pak, path) == -1 && !pak.file);
    bytes[76] = 255; bytes[77] = 255; bytes[78] = 255; bytes[79] = 255;
    write_pak(path, bytes, sizeof(bytes));
    assert(hlp_pak_open(&pak, path) == -1);
    bytes[76] = 4; bytes[77] = bytes[78] = bytes[79] = 0;
    memcpy(bytes + 16, "../unsafe", 10);
    write_pak(path, bytes, sizeof(bytes));
    assert(hlp_pak_open(&pak, path) == -1);
    memset(bytes + 16, 'x', 56);
    write_pak(path, bytes, sizeof(bytes));
    assert(hlp_pak_open(&pak, path) == -1);
    assert(remove(path) == 0);
    puts("PACK corruption/bounds tests passed");
    return 0;
}
