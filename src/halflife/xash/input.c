/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/platform.h"
#include "client.h"
#include "input.h"
#include "../platform/platform.h"

static hlp_input input;
static unsigned movement;
static hlp_look_axis turning, looking;
extern unsigned hlp_engine_frames, hlp_report_interval;
void hlp_storage_poll(void);
static float mouse_x, mouse_y;      /* counts the camera has not used yet */

/* Engine key of a USB HID usage, US layout; 0 if the engine has none. */
static int hid_key(unsigned usage)
{
    static const unsigned char keys[] = {
        [0x27] = '0', [0x28] = K_ENTER, [0x29] = K_ESCAPE, [0x2a] = K_BACKSPACE, [0x2b] = K_TAB,
        [0x2c] = K_SPACE, [0x2d] = '-', [0x2e] = '=', [0x2f] = '[', [0x30] = ']', [0x31] = '\\',
        [0x33] = ';', [0x34] = '\'', [0x35] = '`', [0x36] = ',', [0x37] = '.', [0x38] = '/',
        [0x39] = K_CAPSLOCK, [0x47] = K_SCROLLLOCK, [0x48] = K_PAUSE,
        [0x49] = K_INS, [0x4a] = K_HOME, [0x4b] = K_PGUP, [0x4c] = K_DEL, [0x4d] = K_END, [0x4e] = K_PGDN,
        [0x4f] = K_RIGHTARROW, [0x50] = K_LEFTARROW, [0x51] = K_DOWNARROW, [0x52] = K_UPARROW,
        [0x53] = K_KP_NUMLOCK, [0x54] = K_KP_SLASH, [0x55] = K_KP_MUL, [0x56] = K_KP_MINUS, [0x57] = K_KP_PLUS,
        [0x58] = K_KP_ENTER, [0x59] = K_KP_END, [0x5a] = K_KP_DOWNARROW, [0x5b] = K_KP_PGDN,
        [0x5c] = K_KP_LEFTARROW, [0x5d] = K_KP_5, [0x5e] = K_KP_RIGHTARROW, [0x5f] = K_KP_HOME,
        [0x60] = K_KP_UPARROW, [0x61] = K_KP_PGUP, [0x62] = K_KP_INS, [0x63] = K_KP_DEL};
    if (usage >= 0x04 && usage <= 0x1d) return 'a' + (int)usage - 0x04;
    if (usage >= 0x1e && usage <= 0x26) return '1' + (int)usage - 0x1e;
    if (usage >= 0x3a && usage <= 0x45) return K_F1 + (int)usage - 0x3a;
    return usage < sizeof(keys) ? keys[usage] : 0;
}
static int shifted(int c)
{
    static const char plain[] = "1234567890-=[]\\;'`,./", shift[] = "!@#$%^&*()_+{}|:\"~<>?";
    if (c >= 'a' && c <= 'z') return c - 'a' + 'A';
    const char *at = strchr(plain, c);
    return at ? shift[at - plain] : c;
}
/* Keyboard and mouse at the dock. Unlike the pad they go through the engine's
 * own key bindings: the game's default.cfg, or what the player set. */
static void desk_events(void)
{
    static const struct { unsigned mask; int key; } modifiers[] = {{0x11, K_CTRL}, {0x22, K_SHIFT}, {0x44, K_ALT}};
    static unsigned held_modifiers, held_buttons;
    static int cursor_x, cursor_y, width, height;
    hlp_desk desk;
    hlp_poll_desk(&desk);
    for (unsigned i = 0; i < 3; ++i) {
        unsigned down = (desk.modifiers & modifiers[i].mask) != 0;
        if (down != ((held_modifiers >> i) & 1)) Key_Event(modifiers[i].key, (int)down);
        held_modifiers = (held_modifiers & ~(1u << i)) | down << i;
    }
    for (unsigned usage = 0; usage < 256; ++usage) {
        uint32_t bit = 1u << (usage & 31);
        int key = hid_key(usage);
        if (!key) continue;
        if (desk.released[usage >> 5] & bit) Key_Event(key, false);
        if (desk.pressed[usage >> 5] & bit) {
            Key_Event(key, true);
            if (host.textmode && key >= 32 && key < 127)
                CL_CharEvent(desk.modifiers & 0x22 ? shifted(key) : key);
        }
    }
    for (int i = 0; i < 5; ++i) {
        unsigned bit = 1u << i;
        /* A click shorter than a frame still gives a press and a release. */
        if ((desk.buttons_pressed & bit) && !(held_buttons & bit)) {
            IN_MouseEvent(i, true);
            held_buttons |= bit;
        }
        if ((held_buttons & bit) && !(desk.buttons & bit)) {
            IN_MouseEvent(i, false);
            held_buttons &= ~bit;
        }
    }
    if (cls.key_dest == key_game) {
        mouse_x += (float)desk.dx;
        mouse_y += (float)desk.dy;
    } else {
        mouse_x = mouse_y = 0.0f;
        if (cls.key_dest == key_menu && (desk.dx || desk.dy)) {
            if (width != refState.width || height != refState.height) {     /* first use, or another resolution */
                width = refState.width; height = refState.height;
                cursor_x = width / 2; cursor_y = height / 2;
            }
            cursor_x += desk.dx; cursor_y += desk.dy;
            cursor_x = cursor_x < 0 ? 0 : cursor_x >= width ? width - 1 : cursor_x;
            cursor_y = cursor_y < 0 ? 0 : cursor_y >= height ? height - 1 : cursor_y;
            UI_MouseMove(cursor_x, cursor_y);
        }
    }
}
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
    desk_events();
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
    if (x) *x = yaw * 1800.0f + (game ? mouse_x : 0.0f);
    if (y) *y = pitch * 1800.0f + (game ? mouse_y : 0.0f);
    mouse_x = mouse_y = 0.0f;
}
