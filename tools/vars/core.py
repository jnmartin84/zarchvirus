# Core: scratch block, video, text, sound, startup (src/video.c, text.c, sound.c, main.c).
VARS = [
    (0x0000, 's16', 0x23, 'g_scr', '', 'scratch words DS:0000-0045 (S(off))'),
    (0x0046, 'u16', 1, 'g_draw_page', '', 'segment of the page being drawn, A000h/A200h'),
    (0x0048, 'u8', 1, 'g_vga_dac', '', '1: palettes go to the VGA DAC (command-line argument)'),
    (0x0049, 'u16', 1, 'g_psp_seg', 'nodump', 'PSP segment'),
    (0x004B, 'u16', 1, 'g_old_int9_off', 'nodump', 'saved BIOS INT 9 vector'),
    (0x004D, 'u16', 1, 'g_old_int9_seg', 'nodump', 'saved BIOS INT 9 vector (0 = not saved)'),
    (0x004F, 'u8', 1, 'g_orig_video_mode', 'nodump', 'video mode at startup'),
    (0xB890, 'u16', 16, 'g_glyph_fn_by_code', 'const', 'glyph renderer per colour code'),
    (0xB8B0, 'u16', 1, 'g_glyph_fn', '', 'current glyph renderer (address)'),
    (0xB8C0, 'u16', 1, 'g_timer_ticks', 'nodump', 'INT 8 ticks (55.5 Hz)'),
    (0xBD89, 'u8', 1, 'g_sound_off', '', 'FFh = sound off'),
    (0xBD90, 's16', 1024, 'g_sin_tab', 'const', 'sine, Q15, 1024 entries per turn'),
    (0xC590, 'u16', 128, 'g_atan_tab', 'const', 'atan(k/128) in binary angle units'),
    (0xC690, 'u16', 2048, 'g_sqrt_tab', 'const', 'sqrt table, value[i] ~ 32768*sqrt(i/2048)'),
    (0xF3B0, 'u8', 1080, 'g_font', 'const', 'font: 10 bytes per character 20h..8Bh'),
]
