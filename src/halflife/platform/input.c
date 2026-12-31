/* SPDX-License-Identifier: Apache-2.0 */
#include "platform.h"
#include <string.h>

static float axis(int16_t value)
{
    const int deadzone = 6000;
    int v = value;
    int magnitude = v < 0 ? -v : v;
    if (magnitude <= deadzone) return 0.0f;
    /* Account for the extra representable negative value without overflow. */
    float scaled = (float)(magnitude - deadzone) / (float)(32767 - deadzone);
    if (scaled > 1.0f) scaled = 1.0f;
    return v < 0 ? -scaled : scaled;
}

static float clamp_axis(float v)
{
    return v < -1.0f ? -1.0f : v > 1.0f ? 1.0f : v;
}

float hlp_turn_speed(hlp_turn *turn, float direction, float dt, float first, float last)
{
    const float ramp = 0.45f;
    if (direction == 0.0f || direction != turn->direction) turn->seconds = 0.0f;
    turn->direction = direction;
    if (direction == 0.0f || dt <= 0.0f) return 0.0f;
    float start = turn->seconds, end = start + dt;
    turn->seconds = end;
    /* Average of the ramp over [start, end], so the frame rate does not matter. */
    float a = start < ramp ? start : ramp, b = end < ramp ? end : ramp;
    float turned = first * dt + (last - first) * ((b * b - a * a) / (2.0f * ramp) + (end - b) - (start - a));
    return direction * turned / dt;
}

float hlp_look_delta(hlp_look_axis *axis, float button, float stick, float dt,
                     float first, float last)
{
    /* On a slow frame we cannot tell when a new input began. Keep the
     * original tap limit on each control separately, including reversals. */
    float tap = dt > 0.1f ? 0.1f : dt;
    float button_dt = button == axis->button.direction ? dt : tap;
    float stick_dt = stick * axis->stick > 0.0f ? dt : tap;
    axis->stick = stick;
    float speed = hlp_turn_speed(&axis->button, button, button_dt, first, last);
    if (button_dt == stick_dt) return (stick + speed) * button_dt;
    return stick * stick_dt + speed * button_dt;
}

uint32_t hlp_input_taps(uint64_t *last_us, uint64_t now_us, uint32_t buttons, uint32_t pressed)
{
    int recent = *last_us && now_us - *last_us < 250000;
    *last_us = now_us;
    return recent ? buttons | pressed : buttons;
}

/* The left stick as a d-pad for menus: one direction at a time, with a gap
 * between push and release so that it does not flutter at the edge. */
static uint32_t menu_stick(hlp_input_history *history, int entered, int16_t lx, int16_t ly)
{
    float x = axis(lx), y = axis(ly);
    float ax = x < 0.0f ? -x : x, ay = y < 0.0f ? -y : y;
    float most = ax > ay ? ax : ay;
    if (entered) {
        history->stick = 0;
        history->stick_dead = most > 0.0f;
    }
    if (most < 0.3f) history->stick = 0, history->stick_dead = 0;
    else if (most > 0.6f && !history->stick && !history->stick_dead)
        history->stick = ax > ay ? (x < 0.0f ? HLP_LEFT : HLP_RIGHT) : (y < 0.0f ? HLP_UP : HLP_DOWN);
    return history->stick;
}

/* The Quake port's layout: A fires, B uses, X jumps, Y crouches, L1 + Left
 * or Right strafes, R1 + A/B looks up/down and R1 + X/Y picks the next or
 * previous weapon. Select gives the extras Half-Life needs on top.
 *
 * A face button's action is decided when it goes down: Select or R1 pressed
 * or released later does not change what a held button does. So fire can be
 * held while R1 + B or Select + Up aims, and letting go of Select never turns
 * alternate fire into fire. L1 is read live, like a run key: pressing it
 * under a held Left or Right turns the turn into a strafe. */
void hlp_input_translate(hlp_input_history *history, uint32_t buttons,
                         int16_t lx, int16_t ly, int16_t rx, int16_t ry,
                         int menu, hlp_input *out)
{
    memset(out, 0, sizeof(*out));
    uint32_t down = buttons & ~history->buttons;
    const uint32_t faces = HLP_A | HLP_B | HLP_X | HLP_Y;
    history->shifted &= buttons;
    history->raised &= buttons;
    history->dead &= buttons;
    if (buttons & HLP_SELECT) history->shifted |= down;
    else if (buttons & HLP_R) history->raised |= down & faces;
    menu = menu != 0;
    int entered = menu && !history->menu;
    if (menu != history->menu) {
        /* A button held from the game must not press something in the menu,
         * nor the other way round. Walking simply goes on. */
        uint32_t kept = buttons & ~down;
        const uint32_t walk = HLP_UP | HLP_DOWN | HLP_LEFT | HLP_RIGHT | HLP_L | HLP_R;
        history->dead = menu ? kept : kept & ~walk;
        if (!menu) history->shifted &= ~(kept & walk);
        history->menu = menu;
    }
    uint32_t live = buttons & ~history->dead;
    uint32_t shifted = live & history->shifted, raised = live & history->raised;
    uint32_t plain = live & ~history->shifted & ~history->raised;
    if (menu) {
        live |= menu_stick(history, entered, lx, ly);
        if (live & HLP_A) out->held |= HLP_ACCEPT;
        if (live & HLP_B) out->held |= HLP_BACK;
        if (live & HLP_START) out->held |= HLP_MENU;
        if (live & HLP_UP) out->held |= HLP_MENU_UP;
        if (live & HLP_DOWN) out->held |= HLP_MENU_DOWN;
        if (live & HLP_LEFT) out->held |= HLP_MENU_LEFT;
        if (live & HLP_RIGHT) out->held |= HLP_MENU_RIGHT;
    } else {
        static const struct { uint32_t button, plain, shifted; } map[] = {
            {HLP_A, HLP_ATTACK, HLP_ATTACK2}, {HLP_B, HLP_USE, HLP_LAST_WEAPON},
            {HLP_X, HLP_JUMP, HLP_FLASHLIGHT}, {HLP_Y, HLP_DUCK, HLP_RELOAD},
            {HLP_L, 0, HLP_PREV_WEAPON}, {HLP_R, 0, HLP_NEXT_WEAPON},
            {HLP_START, HLP_MENU, HLP_QUICKSAVE},
            /* Docked controllers only. */
            {HLP_R2, HLP_ATTACK, HLP_ATTACK}, {HLP_L2, HLP_ATTACK2, HLP_ATTACK2},
            {HLP_R3, HLP_LAST_WEAPON, HLP_LAST_WEAPON}};
        for (unsigned i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
            if (plain & map[i].button) out->held |= map[i].plain;
            if (shifted & map[i].button) out->held |= map[i].shifted;
        }
        if (raised & HLP_X) out->held |= HLP_NEXT_WEAPON;
        if (raised & HLP_Y) out->held |= HLP_PREV_WEAPON;
        /* A stick cannot be moved well while it is pressed in: L3 locks. */
        if (down & HLP_L3) history->crouch = !history->crouch;
        if (history->crouch) out->held |= HLP_DUCK;
        out->forward = clamp_axis((float)!!(plain & HLP_UP) - (float)!!(plain & HLP_DOWN) - axis(ly));
        float dpad = (float)!!(live & HLP_RIGHT) - (float)!!(live & HLP_LEFT);
        int strafe = (plain & HLP_L) != 0;
        out->strafe = clamp_axis((strafe ? dpad : 0.0f) + axis(lx));
        out->turn = strafe ? 0.0f : dpad;
        out->look = clamp_axis((float)!!(shifted & HLP_DOWN) - (float)!!(shifted & HLP_UP) +
                               (float)!!(raised & HLP_B) - (float)!!(raised & HLP_A));
        out->yaw = axis(rx);
        out->pitch = axis(ry);
    }
    out->pressed = out->held & ~history->held;
    out->released = history->held & ~out->held;
    history->held = out->held;
    history->buttons = buttons;
}
