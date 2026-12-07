/*
 * bios_kbd.c - the BIOS keyboard service (from the Alpha Waves port).
 *
 * While the game's own INT 09h handler (0x2728) is not installed, key
 * presses go to the BIOS, which turns each scancode into a character in its
 * key buffer; the game then reads them through DOS: INT 21h AH=0Bh (is a
 * character waiting?) and AH=07h (read one, no echo).  This file is the
 * port's stand-in for that BIOS part: scancode set 1 to US-layout
 * characters and a 16-entry buffer.
 */
#include "virus.h"

static uint16_t buf[16];           /* scancode << 8 | character */
static unsigned head, tail;
static int shift_l, shift_r, caps;

/* scancode set 1 make codes 00h..39h: unshifted / shifted characters */
static const char normal[0x3A] =
    "\0\x1b" "1234567890-=\b\t" "qwertyuiop[]\r\0" "asdfghjkl;'`\0\\" "zxcvbnm,./\0*\0 ";
static const char shifted[0x3A] =
    "\0\x1b" "!@#$%^&*()_+\b\t" "QWERTYUIOP{}\r\0" "ASDFGHJKL:\"~\0|" "ZXCVBNM<>?\0*\0 ";

/* BIOS INT 09h: one raw scancode from port 60h. */
void bios_keyboard_irq(uint8_t sc) {
    int up = sc & 0x80;
    uint8_t code = sc & 0x7F;
    if (code == 0x2A) { shift_l = !up; return; }
    if (code == 0x36) { shift_r = !up; return; }
    if (code == 0x3A) { if (!up) caps = !caps; return; }
    if (up) return;
    uint8_t ch = 0;
    if (code < 0x3A) {
        int sh = shift_l || shift_r;
        ch = (uint8_t)(sh ? shifted[code] : normal[code]);
        if (caps && ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'))) ch ^= 0x20;
    }
    if (code == 0x1D || code == 0x38) return;        /* Ctrl, Alt */
    unsigned next = (tail + 1) % 16;
    if (next == head) return;                        /* buffer full: the BIOS beeps */
    buf[tail] = (uint16_t)(code << 8 | ch);
    tail = next;
}

static int pending_scan = -1;       /* DOS: second half of an extended key */

/* INT 21h AH=0Bh: AL = FFh if a character is waiting. */
int bios_key_waiting(void) { sys_pump(); return pending_scan >= 0 || head != tail; }

/* INT 21h AH=07h: wait for a character and take it.  A key without a
 * character (arrows, F-keys) comes as 00h followed by its scancode. */
uint8_t bios_read_char(void) {
    if (pending_scan >= 0) { uint8_t s = (uint8_t)pending_scan; pending_scan = -1; return s; }
    while (head == tail) sys_idle();
    uint16_t k = buf[head];
    head = (head + 1) % 16;
    if ((k & 0xFF) == 0) pending_scan = k >> 8;
    return (uint8_t)k;
}
