/* SPDX-License-Identifier: Apache-2.0 */
#ifndef HLP_PLATFORM_H
#define HLP_PLATFORM_H
#include <stddef.h>
#include <stdint.h>

/* The start-up picture and the software renderer; the GPU renderer has more (xash/video.c). */
#define HLP_WIDTH 320
#define HLP_HEIGHT 240
#define HLP_AUDIO_RATE 48000

/* Canonical Pocket masks, shared with of_input_types.h (checked in pocket.c). */
enum hlp_button {
    HLP_UP = 1u << 0, HLP_DOWN = 1u << 1, HLP_LEFT = 1u << 2, HLP_RIGHT = 1u << 3,
    HLP_A = 1u << 4, HLP_B = 1u << 5, HLP_X = 1u << 6, HLP_Y = 1u << 7,
    HLP_L = 1u << 8, HLP_R = 1u << 9, HLP_L2 = 1u << 10, HLP_R2 = 1u << 11,
    HLP_L3 = 1u << 12, HLP_R3 = 1u << 13, HLP_SELECT = 1u << 14, HLP_START = 1u << 15
};
enum hlp_action {
    HLP_JUMP = 1u << 0, HLP_ATTACK = 1u << 1, HLP_USE = 1u << 2,
    HLP_RELOAD = 1u << 3, HLP_DUCK = 1u << 4, HLP_ATTACK2 = 1u << 5,
    HLP_FLASHLIGHT = 1u << 6, HLP_NEXT_WEAPON = 1u << 7, HLP_MENU = 1u << 8,
    HLP_ACCEPT = 1u << 9, HLP_BACK = 1u << 10, HLP_MENU_UP = 1u << 11,
    HLP_MENU_DOWN = 1u << 12, HLP_MENU_LEFT = 1u << 13, HLP_MENU_RIGHT = 1u << 14,
    HLP_QUICKSAVE = 1u << 15, HLP_PREV_WEAPON = 1u << 16, HLP_LAST_WEAPON = 1u << 17
};
typedef struct {
    uint32_t held, pressed, released;
    float forward, strafe;
    float yaw, pitch;   /* sticks: full speed at full deflection */
    float turn, look;   /* buttons: -1, 0 or 1, through hlp_turn_speed */
} hlp_input;
typedef struct {
    uint32_t held;      /* actions of the last poll */
    uint32_t buttons;   /* raw buttons of the last poll */
    uint32_t shifted;   /* held buttons that went down while Select was held */
    uint32_t raised;    /* held face buttons that went down while R1 was held */
    uint32_t dead;      /* held buttons that do nothing until pressed again */
    int menu, crouch;   /* last poll's context; crouch locked by L3 */
    uint32_t stick;     /* menu direction of the left stick */
    int stick_dead;     /* pushed since before the menu opened: does nothing */
} hlp_input_history;
/* Button turning starts slow, so that a tap aims finely, and speeds up while
 * held. Returns the average speed over dt seconds, signed. */
typedef struct { float seconds, direction; } hlp_turn;
float hlp_turn_speed(hlp_turn *turn, float direction, float dt, float first, float last);
/* One camera axis has two independent controls. Sample both every frame,
 * passing zero for both while the camera is inactive to forget held input. */
typedef struct { hlp_turn button; float stick; } hlp_look_axis;
float hlp_look_delta(hlp_look_axis *axis, float button, float stick, float dt,
                     float first, float last);
/* A wireless controller reports taps shorter than a frame in `pressed` alone.
 * They count as held for one poll, but not those from a level load or another
 * long gap, which are no longer meant. Returns the buttons for translate. */
uint32_t hlp_input_taps(uint64_t *last_us, uint64_t now_us, uint32_t buttons, uint32_t pressed);
void hlp_input_translate(hlp_input_history *history, uint32_t buttons,
                         int16_t lx, int16_t ly, int16_t rx, int16_t ry,
                         int menu, hlp_input *out);

/* The portable device queue carries 48 kHz interleaved signed-16 stereo.
 * All counts are stereo frames, not bytes or individual channel samples. */
#define HLP_AUDIO_CHUNK 512
#define HLP_AUDIO_AHEAD 2048
typedef void (*hlp_mix_fn)(void *context, int16_t *stereo, unsigned frames);
typedef int (*hlp_write_fn)(void *context, const int16_t *stereo, unsigned frames);
typedef struct {
    int16_t samples[HLP_AUDIO_CHUNK * 2];
    unsigned pending, offset, capacity;
} hlp_audio_queue;
void hlp_audio_queue_init(hlp_audio_queue *queue, unsigned capacity);
unsigned hlp_audio_resample_44100(const int16_t *ring, unsigned ring_frames,
    uint64_t submitted, uint64_t painted, int16_t *output, unsigned requested);
unsigned hlp_audio_resample_22050(const int16_t *ring, unsigned ring_frames,
    uint64_t submitted, uint64_t painted, int16_t *output, unsigned requested);
int hlp_audio_queue_pump(hlp_audio_queue *queue, unsigned free_frames,
                         hlp_mix_fn mix, hlp_write_fn write, void *context);

int hlp_init(void);
/* Start-up picture. Boot messages go to the terminal underneath it. */
void hlp_splash_draw(uint16_t *pixels, unsigned stride_pixels, unsigned width, unsigned height);
void hlp_boot_screen(int splash);   /* 1: start-up picture, 0: the terminal */
void hlp_boot_done(void);           /* the game has drawn its first frame */
uint16_t *hlp_video_lock(void);
void hlp_video_present(void);
void hlp_poll_input(hlp_input *out, int menu);
/* Keyboard and mouse at the dock, as of the last hlp_poll_input: USB HID
 * usages as a bit map, modifiers and mouse buttons as in the HID reports.
 * Edges (pressed, released) and movement are given once. All zero when nothing is connected. */
typedef struct {
    uint32_t pressed[8], released[8];
    unsigned modifiers;
    unsigned buttons, buttons_pressed;
    int dx, dy;
} hlp_desk;
void hlp_poll_desk(hlp_desk *out);
uint64_t hlp_time_us(void);
void hlp_sleep_ms(unsigned milliseconds);
int hlp_audio_pump(hlp_mix_fn mix, void *context);
int hlp_selftest(void);
#endif
