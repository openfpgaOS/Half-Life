/* SPDX-License-Identifier: Apache-2.0 */
#include "platform.h"
#include "pak.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Deliberately labelled platform test: no substitute gameplay or engine stub. */
uint32_t hlp_frame;
static unsigned phase;

static void tone(void *context, int16_t *stereo, unsigned frames)
{
    int enabled = *(int *)context;
    for (unsigned i = 0; i < frames; ++i) {
        int sample = enabled ? (phase < 48 ? 1800 : -1800) : 0;
        stereo[i * 2] = (int16_t)sample;
        stereo[i * 2 + 1] = (int16_t)sample;
        phase = (phase + 1) % 96; /* 500 Hz at 48 kHz. */
    }
}

/* A compact 5x7 alphabet for a readable device-side status message. */
static const unsigned char alphabet[26][5] = {
 {0x7e,0x11,0x11,0x11,0x7e},{0x7f,0x49,0x49,0x49,0x36},{0x3e,0x41,0x41,0x41,0x22},
 {0x7f,0x41,0x41,0x22,0x1c},{0x7f,0x49,0x49,0x49,0x41},{0x7f,0x09,0x09,0x09,0x01},
 {0x3e,0x41,0x49,0x49,0x7a},{0x7f,0x08,0x08,0x08,0x7f},{0x41,0x41,0x7f,0x41,0x41},
 {0x20,0x40,0x41,0x3f,0x01},{0x7f,0x08,0x14,0x22,0x41},{0x7f,0x40,0x40,0x40,0x40},
 {0x7f,0x02,0x0c,0x02,0x7f},{0x7f,0x04,0x08,0x10,0x7f},{0x3e,0x41,0x41,0x41,0x3e},
 {0x7f,0x09,0x09,0x09,0x06},{0x3e,0x41,0x51,0x21,0x5e},{0x7f,0x09,0x19,0x29,0x46},
 {0x46,0x49,0x49,0x49,0x31},{0x01,0x01,0x7f,0x01,0x01},{0x3f,0x40,0x40,0x40,0x3f},
 {0x1f,0x20,0x40,0x20,0x1f},{0x3f,0x40,0x38,0x40,0x3f},{0x63,0x14,0x08,0x14,0x63},
 {0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43}
};
static void text(uint16_t *frame, int x, int y, const char *s, uint16_t color)
{
    for (; *s; ++s, x += 6) {
        if (*s < 'A' || *s > 'Z') continue;
        for (int dx = 0; dx < 5; ++dx)
            for (int dy = 0; dy < 7; ++dy)
                if (x + dx >= 0 && x + dx < HLP_WIDTH && y + dy >= 0 && y + dy < HLP_HEIGHT &&
                    (alphabet[*s - 'A'][dx] & (1 << dy)))
                    frame[(y + dy) * HLP_WIDTH + x + dx] = color;
    }
}

static int file_test(void)
{
    hlp_pak pak;
    hlp_pak_entry entry;
    char buffer[64] = {0};
    const char expected[] = "Half-Life Pocket file-service probe\n";
    if (hlp_pak_open(&pak, "hlprobe.pak")) return -1;
    int ok = hlp_pak_find(&pak, "probe.txt", &entry) == 0 &&
        entry.size == sizeof(expected) - 1 &&
        hlp_pak_read(&pak, &entry, 0, buffer, sizeof(buffer)) == sizeof(expected) - 1 &&
        memcmp(buffer, expected, sizeof(expected) - 1) == 0 &&
        hlp_pak_read(&pak, &entry, entry.size, buffer, 1) == 0;
    hlp_pak_close(&pak);
    if (ok) puts("HLP_FILETEST: slot-backed PACK lookup and bounded read passed");
    return ok ? 0 : -1;
}

int main(int argc, char **argv)
{
    unsigned limit = 0;
    int require_file = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) {
            char *end;
            unsigned long value = strtoul(argv[++i], &end, 10);
            if (*end || value == 0 || value > 36000) return 2;
            limit = (unsigned)value;
        } else if (!strcmp(argv[i], "--file-test")) require_file = 1;
        else return 2;
    }
    puts("Half-Life Pocket platform diagnostic. Engine integration is pending.");
    if (hlp_selftest() || hlp_init()) return 1;
    if (require_file && file_test()) {
        puts("HLP_ERROR: file-service probe failed");
        return 1;
    }
    uint64_t previous = hlp_time_us();
    if (!previous) { puts("HLP_ERROR: monotonic clock is unavailable"); return 1; }
    uint64_t start = previous;
    unsigned audio_frames = 0;
    do {
        hlp_input input;
        hlp_poll_input(&input, 0);
        if (input.pressed & HLP_MENU) break;
        int sound = (input.held & HLP_JUMP) != 0;
        /* Exercise nonzero PCM during automated platform verification. */
        if (limit) sound = 1;
        int written = hlp_audio_pump(tone, &sound);
        if (written < 0) { puts("HLP_ERROR: audio write failed"); return 1; }
        audio_frames += (unsigned)written;
        uint16_t *pixels = hlp_video_lock();
        if (!pixels) { puts("HLP_ERROR: missing framebuffer"); return 1; }
        for (int y = 0; y < HLP_HEIGHT; ++y)
            for (int x = 0; x < HLP_WIDTH; ++x) pixels[y * HLP_WIDTH + x] = 0x0841;
        text(pixels, 20, 20, "HALF LIFE POCKET", 0xfd20);
        text(pixels, 20, 36, "PLATFORM TEST", 0xffff);
        text(pixels, 20, 58, "ENGINE INTEGRATION PENDING", 0xffe0);
        text(pixels, 20, 80, "HOLD A FOR AUDIO", 0xffff);
        text(pixels, 20, 94, "START TO EXIT", 0xffff);
        static const uint16_t colors[] = {0xf800, 0x07e0, 0x001f, 0xffff, 0xffe0, 0xf81f, 0x07ff, 0};
        for (int y = 120; y < 168; ++y)
            for (int x = 20; x < 300; ++x) pixels[y * HLP_WIDTH + x] = colors[(x - 20) / 35];
        for (int y = 190; y < 202; ++y)
            for (int x = 20; x < 20 + (int)(hlp_frame % 280); ++x)
                pixels[y * HLP_WIDTH + x] = input.held ? 0x07e0 : 0xfd20;
        hlp_video_present();
        uint64_t now = hlp_time_us();
        if (now < previous) { puts("HLP_ERROR: nonmonotonic clock"); return 1; }
        previous = now;
        ++hlp_frame;
    } while (!limit || hlp_frame < limit);
    if (limit && previous <= start) { puts("HLP_ERROR: clock did not advance"); return 1; }
    printf("HLP_DIAGNOSTIC_OK frames=%u audio_frames=%u\n", hlp_frame, audio_frames);
    return 0;
}
