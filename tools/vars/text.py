# The game's print_string strings, kept mutable because the game patches them
# in place (HUD icon x positions B0DF/B0EA, menu highlight bytes B3BE..,
# GAME OVER colour B121, number fields B5C3.., name entry B5BF/B5D0).
# Code refers to a string by its DS offset through TXT(0xB3BA) (text.c).
VARS = [
    (0x2F4C, 'u8', 16, 'g_popup_text', '', 'score popup text: x, y, colour code, digits (patched)'),
    (0xAFA6, 'u8', 0x4A1, 'g_text', '', 'strings DS:AFA6..B446'),
    (0xB55F, 'u8', 0x77, 'g_text_names', '', 'canned names, blank name, erase/echo/number strings DS:B55F..B5D5'),
]
