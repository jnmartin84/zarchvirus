# main.c, hud.c: game_main (0x0000), pause menu, HUD (0x05A0..), score state.
VARS = [
    (0x005D, 'u8', 1, 'g_dos_key', '', 'DOS key read by the main loop (joystick/mouse modes)'),
    (0x00FC, 's16', 1, 'g_lives', '', 'lives, 3 at game start'),
    (0x00FE, 's16', 1, 'g_missiles', '', 'missiles, 3 at game start'),
    (0x0186, 'u16', 1, 'g_frame_count', '', 'incremented every main-loop frame'),
    (0x019A, 's16', 1, 'g_wave', '', 'attack wave, 0-based'),
    (0x01A0, 'u32', 1, 'g_score_shown', '', 'score last drawn (low word 1E61h at a new game)'),
    (0x01A4, 'u32', 1, 'g_next_bonus', '', 'next extra-life threshold, +5000'),
    (0x01A8, 'u32', 1, 'g_score', '', 'score'),
    (0x01AC, 'u32', 1, 'g_best_score', '', 'best score this run'),
    (0x01B0, 'u16', 4, 'g_rng', '', 'random generator state (rng())'),
    (0x2B6C, 'u8', 1, 'g_demo_mode', '', 'FFh: demo autopilot'),
    (0x2B81, 'u8', 1, 'g_cheat', '', 'FFh: cheat mode (pause-menu sequence)'),
    (0x2B85, 'u8', 1, 'g_shadows_off', '', 'FFh: shadows off'),
    (0x2BB6, 'u8', 16, 'g_pal_game', 'const', 'game palette (AC); DAC part at 2B86'),
]
