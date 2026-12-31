/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include "platform.h"
#include "of_audio.h"
#include "of_caps.h"
#include "of_input.h"
#include "of_video.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <errno.h>

_Static_assert(HLP_UP == OF_BTN_UP && HLP_START == OF_BTN_START &&
               HLP_A == OF_BTN_A && HLP_L == OF_BTN_L1 && HLP_R == OF_BTN_R1 &&
               HLP_L2 == OF_BTN_L2 && HLP_R2 == OF_BTN_R2 && HLP_L3 == OF_BTN_L3 &&
               HLP_R3 == OF_BTN_R3 && HLP_SELECT == OF_BTN_SELECT, "Pocket input ABI changed");

static hlp_input_history input_history;
static hlp_audio_queue audio;
static int frame_visible;

#define HAS_SERVICE(field) (OF_SVC->count > \
    (offsetof(struct of_services_table, field) - offsetof(struct of_services_table, video_init)) / sizeof(void *) \
    && OF_SVC->field != NULL)

/* "LOADING" in 8x8 cells, drawn at twice the size where the engine's own
 * loading screen writes it. No game file is readable yet at this point. */
static const uint8_t splash_glyphs[7][8] = {
    {0x60,0x60,0x60,0x60,0x60,0x60,0x7e,0x00}, {0x3c,0x66,0x66,0x66,0x66,0x66,0x3c,0x00},
    {0x18,0x3c,0x66,0x66,0x7e,0x66,0x66,0x00}, {0x7c,0x66,0x66,0x66,0x66,0x66,0x7c,0x00},
    {0x3c,0x18,0x18,0x18,0x18,0x18,0x3c,0x00}, {0x66,0x76,0x7e,0x7e,0x6e,0x66,0x66,0x00},
    {0x3c,0x66,0x60,0x6e,0x66,0x66,0x3c,0x00}};
void hlp_splash_draw(uint16_t *pixels, unsigned stride, unsigned width, unsigned height)
{
    for (unsigned y = 0; y < height; ++y) memset(pixels + y * stride, 0, width * 2);
    const unsigned sx = width / 160, sy = height / 120;
    const unsigned x0 = (width - 7 * 8 * sx) / 2, y0 = height - 20 * sy;
    for (unsigned c = 0; c < 7; ++c)
        for (unsigned y = 0; y < 8 * sy; ++y)
            for (unsigned x = 0; x < 8 * sx; ++x)
                if (splash_glyphs[c][y / sy] & (0x80 >> (x / sx)))
                    pixels[(y0 + y) * stride + x0 + c * 8 * sx + x] = 0xfda6; /* the game's orange */
}
/* Nothing on screen for 45 s means the start has hung: bring the messages
 * back. Counted by the display, so a stuck main loop cannot stop it. */
#define BOOT_LIMIT_VBLANKS (45u * 60u)
static volatile unsigned boot_vblanks;
static void boot_watch(void)
{
    if (boot_vblanks <= BOOT_LIMIT_VBLANKS && ++boot_vblanks > BOOT_LIMIT_VBLANKS)
        of_video_set_display_mode(OF_DISPLAY_TERMINAL);
}
void hlp_boot_screen(int splash)
{
    of_video_set_display_mode(splash ? OF_DISPLAY_FRAMEBUFFER : OF_DISPLAY_TERMINAL);
}
void hlp_boot_done(void)
{
    if (HAS_SERVICE(video_set_vsync_callback)) of_video_set_vsync_callback(NULL);
}

int hlp_init(void)
{
    const struct of_capabilities *caps = of_get_caps();
    if (!OF_SVC || OF_SVC->magic != OF_SVC_MAGIC || OF_SVC->version != OF_SVC_VERSION ||
        !caps || caps->magic != OF_CAPS_MAGIC) {
        fprintf(stderr, "HLP_ERROR: incompatible openfpgaOS boot ABI\n");
        return -1;
    }
    if (!HAS_SERVICE(video_init) || !HAS_SERVICE(video_set_color_mode) ||
        !HAS_SERVICE(video_set_display_mode) || !HAS_SERVICE(video_get_surface) ||
        !HAS_SERVICE(video_flip) || !HAS_SERVICE(video_wait_flip) ||
        !HAS_SERVICE(input_poll_p0) ||
        !HAS_SERVICE(audio_init) || !HAS_SERVICE(audio_write) || !HAS_SERVICE(audio_get_free)) {
        fprintf(stderr, "HLP_ERROR: required OS services are unavailable\n");
        return -1;
    }
    of_video_init();
    of_video_mode_t mode = {HLP_WIDTH, HLP_HEIGHT, HLP_WIDTH * 2, OF_VIDEO_MODE_RGB565, 0};
    if (of_video_set_mode(&mode) < 0) {
        /* Older runtime boots at the required dimensions. */
        of_video_set_color_mode(OF_VIDEO_MODE_RGB565);
    }
    /* The messages below go to the terminal, which stays hidden unless the
     * start fails (every error exit shows it) or takes too long. */
    of_video_mode_t actual;
    of_video_get_mode(&actual);
    if (actual.color_mode == OF_VIDEO_MODE_RGB565 && actual.width == HLP_WIDTH && actual.height == HLP_HEIGHT) {
        hlp_splash_draw((uint16_t *)of_video_surface(), actual.stride / 2, HLP_WIDTH, HLP_HEIGHT);
        of_video_flip();
        of_video_wait_flip();
        hlp_boot_screen(1);
        if (HAS_SERVICE(video_set_vsync_callback)) of_video_set_vsync_callback(boot_watch);
    } else hlp_boot_screen(0);
    frame_visible = 0;
    puts("HLP_BOOT: initializing audio");
    fflush(stdout);
    of_audio_init();
    int capacity = of_audio_free();
    if (capacity <= 0) {
        fprintf(stderr, "HLP_ERROR: audio ring has no capacity\n");
        return -1;
    }
    hlp_audio_queue_init(&audio, (unsigned)capacity);
    printf("HLP_PLATFORM: RGB565 %dx%d, audio %d Hz stereo, ring=%d frames\n",
           HLP_WIDTH, HLP_HEIGHT, HLP_AUDIO_RATE, capacity);
    return 0;
}

uint16_t *hlp_video_lock(void) { return (uint16_t *)of_video_surface(); }

void hlp_video_present(void)
{
    /* Pocket's video_flip cleans the entire draw buffer before scanout. */
    of_video_flip();
    of_video_wait_flip();
    if (!frame_visible) {
        of_video_set_display_mode(OF_DISPLAY_FRAMEBUFFER);
        frame_visible = 1;
        hlp_boot_done();
    }
}

void hlp_poll_input(hlp_input *out, int menu)
{
    of_input_poll_p0();
    static uint64_t last;
    uint32_t buttons = hlp_input_taps(&last, hlp_time_us(), _of_input_p0.buttons, _of_input_p0.buttons_pressed);
    hlp_input_translate(&input_history, buttons,
        _of_input_p0.joy_lx, _of_input_p0.joy_ly, _of_input_p0.joy_rx, _of_input_p0.joy_ry, menu, out);
}

void hlp_poll_desk(hlp_desk *out)
{
    _Static_assert(sizeof(out->pressed) == sizeof(((of_keyboard_state_t *)0)->keys_pressed), "Keyboard map changed");
    of_keyboard_state_t keyboard;
    of_mouse_state_t mouse;
    of_input_keyboard_state(&keyboard);
    of_input_mouse_state(&mouse);
    memcpy(out->pressed, keyboard.keys_pressed, sizeof(out->pressed));
    memcpy(out->released, keyboard.keys_released, sizeof(out->released));
    out->modifiers = keyboard.modifiers;
    out->buttons = mouse.buttons;
    out->buttons_pressed = mouse.buttons_pressed;
    out->dx = mouse.dx;
    out->dy = mouse.dy;
}

uint64_t hlp_time_us(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    return (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
}

void hlp_sleep_ms(unsigned milliseconds)
{
    struct timespec delay = {(time_t)(milliseconds / 1000u), (long)(milliseconds % 1000u) * 1000000L};
    while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {}
}

struct mix_context { hlp_mix_fn mix; void *context; };
static void mix_proxy(void *context, int16_t *samples, unsigned frames)
{
    struct mix_context *mix = context;
    mix->mix(mix->context, samples, frames);
}
static int write_proxy(void *context, const int16_t *samples, unsigned frames)
{
    (void)context;
    return of_audio_write(samples, (int)frames);
}
int hlp_audio_pump(hlp_mix_fn mix, void *context)
{
    int available = of_audio_free();
    if (available < 0 || !mix) return -1;
    struct mix_context proxy = {mix, context};
    return hlp_audio_queue_pump(&audio, (unsigned)available, mix_proxy, write_proxy, &proxy);
}
