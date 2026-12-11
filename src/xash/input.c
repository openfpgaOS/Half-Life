/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/platform.h"
#include "client.h"
#include "input.h"
#include "../../src/platform/platform.h"

static hlp_input input;
static unsigned movement;
static hlp_look_axis turning, looking;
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
    static int realtime = -1;
    if (realtime < 0) realtime = Sys_CheckParm("-pocket-realtime-look") != 0;
    float dt = (float)host.frametime;
    int game = cls.key_dest == key_game;
    if (realtime) {
        /* A skipped mouse sample or a transition breaks the hold. Never
         * accelerate through a pause, menu or level load. */
        static unsigned next_frame;
        if (host.framecount != next_frame)
            turning = looking = (hlp_look_axis){0};
        next_frame = host.framecount + 1;
        game = game && cls.state == ca_active && !cls.changelevel && !cls.disable_screen
                    && !cl.background && !cl.paused && !cl.intermission;
    } else if (dt > 0.1f) dt = 0.1f;
    float yaw = hlp_look_delta(&turning, game ? input.turn : 0.0f, game ? input.yaw : 0.0f,
                               dt, 0.3f, 1.4f);
    float pitch = hlp_look_delta(&looking, game ? input.look : 0.0f, game ? input.pitch : 0.0f,
                                 dt, 0.25f, 0.8f);
    /* Engine multiplies mouse motion by sensitivity (default 3): 1 is 119
     * degrees per second. */
    if (x) *x = yaw * 1800.0f;
    if (y) *y = pitch * 1800.0f;
}
