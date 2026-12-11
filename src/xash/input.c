/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/platform.h"
#include "client.h"
#include "input.h"
#include "../../src/platform/platform.h"

static hlp_input input;
static unsigned movement;
static hlp_turn turning, looking;
extern unsigned hlp_engine_frames, hlp_report_interval;
void hlp_storage_poll(void);
static void command(unsigned bit, const char *down, const char *up)
{
    if (input.pressed & bit) Cbuf_AddText(down);
    if (up && (input.released & bit)) Cbuf_AddText(up);
}
void Platform_RunEvents(void)
{
    hlp_storage_poll();
    int menu = cls.key_dest != key_game;
    hlp_poll_input(&input, menu);
    if (hlp_report_interval && (input.pressed || input.released))
        printf("HLP_INPUT frame=%u menu=%d dest=%d pressed=%u released=%u\n",
               hlp_engine_frames, menu, cls.key_dest, input.pressed, input.released);
    const struct { unsigned bit; int key; } keys[] = {
        {HLP_MENU, K_ESCAPE}, {HLP_ACCEPT, K_ENTER}, {HLP_BACK, K_ESCAPE},
        {HLP_MENU_UP, K_UPARROW}, {HLP_MENU_DOWN, K_DOWNARROW},
        {HLP_MENU_LEFT, K_LEFTARROW}, {HLP_MENU_RIGHT, K_RIGHTARROW}
    };
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        if (input.pressed & keys[i].bit) Key_Event(keys[i].key, true);
        if (input.released & keys[i].bit) Key_Event(keys[i].key, false);
    }
    command(HLP_JUMP, "+jump\n", "-jump\n");
    command(HLP_ATTACK, "+attack\n", "-attack\n");
    command(HLP_USE, "+use\n", "-use\n");
    command(HLP_RELOAD, "+reload\n", "-reload\n");
    command(HLP_DUCK, "+duck\n", "-duck\n");
    command(HLP_ATTACK2, "+attack2\n", "-attack2\n");
    command(HLP_FLASHLIGHT, "impulse 100\n", NULL);
    command(HLP_NEXT_WEAPON, "invnext\n", NULL);
    command(HLP_PREV_WEAPON, "invprev\n", NULL);
    command(HLP_LAST_WEAPON, "lastinv\n", NULL);
    command(HLP_QUICKSAVE, "savequick\n", NULL);
    unsigned next = menu ? 0 : ((input.forward > 0.1f) | ((input.forward < -0.1f) << 1) |
                    ((input.strafe > 0.1f) << 2) | ((input.strafe < -0.1f) << 3));
    const char *start[] = {"+forward\n", "+back\n", "+moveright\n", "+moveleft\n"};
    const char *stop[] = {"-forward\n", "-back\n", "-moveright\n", "-moveleft\n"};
    for (int i = 0; i < 4; ++i)
        if ((next ^ movement) & (1u << i)) Cbuf_AddText((next & (1u << i)) ? start[i] : stop[i]);
    movement = next;
}
void Platform_MouseMove(float *x, float *y)
{
    float dt = (float)host.frametime;
    if (dt > 0.1f) dt = 0.1f;
    int game = cls.key_dest == key_game;
    float turn = hlp_turn_speed(&turning, game ? input.turn : 0.0f, dt, 0.3f, 1.4f);
    float look = hlp_turn_speed(&looking, game ? input.look : 0.0f, dt, 0.25f, 0.8f);
    /* Engine multiplies mouse motion by sensitivity (default 3): 1 is 119
     * degrees per second. */
    if (x) *x = game ? (input.yaw + turn) * dt * 1800.0f : 0;
    if (y) *y = game ? (input.pitch + look) * dt * 1800.0f : 0;
}
