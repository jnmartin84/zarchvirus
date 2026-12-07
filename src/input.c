/*
 * input.c - the keyboard handler and the control readers (r2: 0x26DE-0x29CB,
 * 0x2D09-0x2F83).
 *
 * The game reads its controls in one of three ways, chosen in
 * define_controls and kept in DS:005C:
 *   0 keyboard  its own INT 09h handler (0x2728) keeps a table of 128 key
 *               states (DS:007A + scancode: 00h held, 80h released); the
 *               eight bindings DS:006A..0078 hold the DS addresses of the
 *               chosen keys' entries, not scancodes.
 *   1 joystick  game port 201h, calibrated at the centre (DS:005E..0067).
 *   2 mouse     INT 33h, cursor range 0..7Fh on both axes.
 * In the joystick and mouse modes the BIOS keyboard handler stays installed
 * and the missile and pause keys arrive as characters through DOS (main
 * loop, DS:005D).
 *
 * Every reader leaves the same outputs in the scratch block:
 *   S(0) target tilt, S(2) target heading, S(4) bit 0 fire gun, bit 1 thrust.
 * The keyboard moves the targets by steps (persistent accumulators
 * DS:011A/011C); the joystick and the mouse are absolute sticks whose
 * offset from the centre is turned into polar form (heading = direction,
 * tilt = deflection).
 */
#include "virus.h"

/* The game's handler is installed (INT 09h points at 0x2728): sys.c sends
 * the scancodes to keyboard_irq instead of the BIOS (bios_kbd.c). */
int g_kbd_hooked;

#define KEY_TABLE 0x7Au            /* DS:007A: the key table's DS address */

enum { KEY_NOSE_DOWN, KEY_NOSE_UP, KEY_LEFT, KEY_RIGHT, KEY_THRUST, KEY_FIRE, KEY_MISSILE, KEY_PAUSE };

/* `mov bx, [binding]; cmp byte ptr [bx], 0`: the bound key is held. */
static int key_held(int k) {
    return g_key_state[(uint16_t)(g_key_bind[k] - KEY_TABLE) & 0x7F] == 0;
}

/* ----------------------------------------------------------- INT 09h */

/* 0x26DE: install the game's keyboard handler, all keys released.  The
 * vector in force is saved the first time only (DS:004D = 0 until then);
 * that first call is at start-up, so what is saved is always the BIOS
 * handler. */
void kbd_install(void) {
    if (g_old_int9_seg == 0) {
        /* INT 21h AX=3509h.  PORT: the port keeps which handler is installed
         * in g_kbd_hooked; the saved address (here the reference machine's
         * BIOS entry F000:0090) only has to be non-zero. */
        g_old_int9_off = 0x0090;
        g_old_int9_seg = 0xF000;
    }
    for (int i = 0; i < 0x80; i++) g_key_state[i] = 0x80;
    g_kbd_hooked = 1;              /* INT 21h AX=2509h, DS:DX = 0000:2728 */
}

/* 0x2715: give INT 09h back to the saved (BIOS) handler, so that DOS key
 * input works again. */
void kbd_restore(void) {
    g_kbd_hooked = 0;              /* INT 21h AX=2509h, DS:DX = [004D]:[004B] */
}

/* 0x2728: the INT 09h handler.  It reads the scancode from port 60h,
 * acknowledges it (port 61h bit 7 pulse, EOI) and does not chain to the
 * BIOS.  E0h prefixes are ignored, so the extended keys share the entries
 * of their keypad twins; so is Left Shift (2Ah), which the keyboard also
 * sends as a fake shift around extended keys: it can never be bound. */
void keyboard_irq(uint8_t scancode) {
    if (scancode == 0xE0) return;
    if ((scancode & 0x7F) == 0x2A) return;
    g_key_state[scancode & 0x7F] = scancode & 0x80;
}

/* `repne scasb` for a 00h byte over the 128 entries: the index of the lowest
 * held key, or -1.  A hit on the last entry (scancode 7Fh) leaves CX = 0 and
 * counts as nothing found. */
static int lowest_held_key(void) {
    for (int i = 0; i < 0x7F; i++)
        if (g_key_state[i] == 0) return i;
    return -1;
}

/* 0x29B2: wait until no key is held, then until one is; returns the DS
 * address of its key-table entry (DI - 1).  Needs the game's handler. */
static uint16_t kbd_wait_new_key(void) {
    while (lowest_held_key() >= 0) sys_idle();
    int k;
    while ((k = lowest_held_key()) < 0) sys_idle();
    return (uint16_t)(KEY_TABLE + (unsigned)k);
}

/* ---------------------------------------------------- defining controls */

/* The joystick buttons and one-shots on port 201h for joystick A (mask 33h:
 * x bit 0, y bit 1, buttons bits 4-5) or B (CCh: bits 2-3, 6-7). */

/* 0x2948: calibrate the joystick selected by DS:005E, which must be at
 * rest: count how long each axis one-shot stays high (the original times it
 * with `loopne` from CX = 0, interrupts off, after a `loop` delay of 4000h).
 * A count of 1 or 0 means no joystick (centre_x = 0).  The scales make the
 * centre read 40h in joystick_read. */
static void joy_calibrate(void) {
    g_joy_centre_x = joy_port_count((uint8_t)(0x05 & g_joy_mask));
    g_joy_centre_y = joy_port_count((uint8_t)(0x0A & g_joy_mask));
    if (g_joy_centre_x == 1) g_joy_centre_x = 0;
    if (g_joy_centre_x == 0) return;
    /* `mov ax, 8000h; xor dx, dx; div cx` with cx = 2 * centre.  PORT: the
     * original takes a divide error (and DOS ends the program) when 2 * centre
     * is 0 mod 10000h, e.g. a joystick whose y axis does not answer; the port
     * leaves that scale 0. */
    uint16_t cx = (uint16_t)(g_joy_centre_x << 1);
    g_joy_scale_x = cx ? (uint16_t)(0x8000u / cx) : 0;
    cx = (uint16_t)(g_joy_centre_y << 1);
    g_joy_scale_y = cx ? (uint16_t)(0x8000u / cx) : 0;
}

/* The prompts of the key definition ("Lower nose of craft:", ...), one per
 * binding DS:006A..0078. */
static const uint16_t key_prompt[8] = {
    0xB193, 0xB1C6, 0xB1DF, 0xB1F6, 0xB20E, 0xB21A, 0xB228, 0xB23A,
};

/* 0x279B: keyboard.  The prompts go to the page on display (the draw page
 * is toggled around them).  Each key must differ from the ones already
 * bound; a repeated key is simply waited out. */
static void define_keys(void) {
    kbd_install();
    g_ctrl_mode = 0;
    g_draw_page ^= 0x200;
    for (int k = 0; k < 8; k++) {
        print_string(TXT(key_prompt[k]));
        uint16_t key;
        for (;;) {
            key = kbd_wait_new_key();
            int j = 0;
            while (j < k && key != g_key_bind[j]) j++;
            if (j == k) break;
        }
        g_key_bind[k] = key;
    }
    g_draw_page ^= 0x200;
}

/* 0x28C0: joystick A, else B.  Returns 0 if neither answers.  Quirk: the
 * draw page is then left toggled (the original jumps back to 0x275F before
 * toggling it back). */
static int select_joystick(void) {
    g_ctrl_mode = 1;
    g_draw_page ^= 0x200;
    print_string(TXT(0xB24A));     /* "Joystick control selected ... press spacebar" */
    (void)bios_read_char();
    g_joy_mask = 0x33;
    joy_calibrate();
    if (g_joy_centre_x == 0) {
        g_joy_mask = 0xCC;
        joy_calibrate();
        if (g_joy_centre_x == 0) return 0;
    }
    g_draw_page ^= 0x200;
    return 1;
}

/* 0x2900: mouse.  Returns 0 if there is no mouse driver. */
static int select_mouse(void) {
    if (!mouse_reset()) return 0;
    mouse_set_range(0, 0, 0x7F);   /* AX=7: x 0..7Fh */
    mouse_set_range(1, 0, 0x7F);   /* AX=8: y 0..7Fh */
    mouse_set_pos(0x3F, 0x3F);     /* AX=4: the centre */
    g_ctrl_mode = 2;
    g_draw_page ^= 0x200;
    print_string(TXT(0xB2E0));     /* "Mouse control selected ..." */
    (void)bios_read_char();
    g_draw_page ^= 0x200;
    return 1;
}

/* 0x275F: the DEFINE CONTROLS screen.  K, J or M (either case, read through
 * DOS with the BIOS keyboard handler); a joystick or mouse that is not
 * there brings the screen back (`jmp 0x275F`, with the game's handler
 * installed in between). */
void define_controls(void) {
    for (;;) {
        clear_page();
        hud_fill_strip(0);
        print_string(TXT(0xB12C)); /* "DEFINE CONTROLS / Select: K ... J ... M ..." */
        video_flip_page();
        kbd_restore();
        uint8_t c;
        do c = bios_read_char();
        while (c != 'K' && c != 'k' && c != 'J' && c != 'j' && c != 'M' && c != 'm');
        if (c == 'K' || c == 'k') { define_keys(); return; }
        if (c == 'J' || c == 'j') { if (select_joystick()) return; }
        else if (select_mouse()) return;
        kbd_install();
    }
}

/* ------------------------------------------------------ control readers */

/* 0x2D09: keyboard.  The targets are accumulators: nose down/up move the
 * tilt by 600h (kept in 0..7FFFh), left/right the heading by C00h (it
 * wraps). */
static void read_keyboard(void) {
    uint16_t cx = g_kbd_tilt, dx = g_kbd_heading;
    if (key_held(KEY_NOSE_DOWN)) {
        cx = (uint16_t)(cx + 0x600);
        if (cx >= 0x7FFF) cx = 0x7FFF;                 /* jb: unsigned */
    }
    if (key_held(KEY_NOSE_UP)) {
        cx = (uint16_t)(cx - 0x600);
        if (cx & 0x8000) cx = 0;                       /* jns */
    }
    if (key_held(KEY_LEFT)) dx = (uint16_t)(dx - 0xC00);
    if (key_held(KEY_RIGHT)) dx = (uint16_t)(dx + 0xC00);
    g_kbd_tilt = cx;
    S(0) = (int16_t)cx;
    g_kbd_heading = dx;
    S(2) = (int16_t)dx;
    S(4) = (int16_t)((key_held(KEY_FIRE) ? 1 : 0) | (key_held(KEY_THRUST) ? 2 : 0));
}

/* 0x2D9C-0x2E42 (mouse) and 0x2EC9-0x2F6F (joystick), the same code twice:
 * a stick position 0..7Fh per axis (centre 40h) to polar form.
 *   S(2) = heading = atan2(sy, sx) in binary angle units (screen right 0,
 *          screen down 4000h; the centre itself gives 2000h)
 *   S(0) = tilt = 2 * min(|(sx, sy)| / 2, 3FFFh), sx, sy = offsets << 9
 * The arctangent comes from DS:C590 (128 entries over 0..45 degrees), the
 * magnitude from the square-root table DS:C690.  Returns AX as the
 * original leaves it (the table magnitude before the clamp). */
static uint16_t stick_to_polar(uint16_t cx, uint16_t dx) {
    /* shl; sub 80h; mov ch, cl; xor cl, cl */
    uint16_t sx = (uint16_t)(((uint16_t)(cx * 2u - 0x80u) & 0xFFu) << 8);
    uint16_t sy = (uint16_t)(((uint16_t)(dx * 2u - 0x80u) & 0xFFu) << 8);
    uint16_t ang = 0;
    if (sx & 0x8000) { ang ^= 0x6000; sx = (uint16_t)(0u - sx); }   /* 8000h stays 8000h */
    if (sy & 0x8000) { ang ^= 0xE000; sy = (uint16_t)(0u - sy); }
    uint16_t t;
    if (sx == sy) {
        t = 0x2000;                                    /* 45 degrees (also at the centre) */
    } else {
        uint16_t big = sx, small = sy;
        if (sx < sy) { ang ^= 0x2000; big = sy; small = sx; }
        if (big == 0) t = 0;
        else {
            uint16_t q = (uint16_t)(((uint32_t)small << 16) / big);   /* small < big */
            t = g_atan_tab[q >> 9];
        }
    }
    if (ang & 0x2000) { ang = (uint16_t)(ang + 0x2000); t = (uint16_t)(0u - t); }
    S(2) = (int16_t)(uint16_t)(ang + t);
    uint32_t s = (uint32_t)sy * sy + (uint32_t)sx * sx;   /* at most 80000000h */
    uint16_t m = g_sqrt_tab[(uint16_t)(s >> 16) >> 5];
    uint16_t tilt = m >= 0x4000 ? 0x3FFF : m;
    S(0) = (int16_t)(uint16_t)(tilt << 1);
    return m;
}

/* 0x2D80: mouse (INT 33h AX=3).  Left button thrust, right button fire. */
static void read_mouse(void) {
    int16_t x, y;
    uint16_t b;
    mouse_read(&x, &y, &b);
    S(4) = (int16_t)(((b & 1) ? 2 : 0) | ((b & 2) ? 1 : 0));
    (void)stick_to_polar((uint16_t)x, (uint16_t)y);
}

/* An axis count scaled by the calibration: `mul [scale]; mov al, ah;
 * mov ah, dl` = bits 8..23 of the product, at most 7Fh. */
static uint16_t joy_axis(uint16_t count, uint16_t scale) {
    uint16_t v = (uint16_t)(((uint32_t)count * scale) >> 8);
    return v > 0x7F ? 0x7F : v;
}

/* 0x2E43: joystick.  Both one-shots are triggered by each `out 201h`; the
 * original times x, waits for y to expire, triggers again and times y, then
 * waits for x to expire.  Button 1 thrust, button 2 fire (active low).  The
 * y position is also kept in DS:0067 for the pause menu.  Returns AX as
 * stick_to_polar leaves it. */
uint16_t joystick_read(void) {
    uint8_t xm = (uint8_t)(0x05 & g_joy_mask), ym = (uint8_t)(0x0A & g_joy_mask);
    uint16_t jx = joy_axis(joy_port_count(xm), g_joy_scale_x);
    while (joy_port_read() & ym) sys_idle();
    uint16_t jy = joy_axis(joy_port_count(ym), g_joy_scale_y);
    while (joy_port_read() & xm) sys_idle();
    uint8_t b = (uint8_t)(joy_port_read() & g_joy_mask);
    S(4) = (int16_t)((!(b & 0x50) ? 2 : 0) | (!(b & 0xA0) ? 1 : 0));
    g_joy_y = jy;
    return stick_to_polar(jx, jy);
}

/* 0x2F70: the reader of the selected device (the demo's autopilot replaces
 * it in player_update).  Not in virus.h: used by player.c only. */
void read_controls(void) {
    if (g_ctrl_mode == 0) read_keyboard();
    else if (g_ctrl_mode == 1) (void)joystick_read();
    else read_mouse();
}
