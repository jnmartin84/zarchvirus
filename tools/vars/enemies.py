# objects.c, enemies.c, gameover.c: the r4 range (0x5C21-0x7D01): the object
# update loop, the object handlers, the high-score table.
# (The object list itself is registered by the particles module, objects.py.)
STRUCTS = {
    'HiScore': [('u32', 'score'), ('u8', 'name', 24)],
}
VARS = [
    (0x018A, 'u16', 1, 'g_obj_phase', '',
     'f_78BE: frame + object index + 1; handlers test its low bits to spread work over frames'),
    (0x2AE2, 's16', 3, 'g_view_org', '',
     'f_78BE: view window origin (cam x - 580h, cam y, cam z - 600h)'),
    (0x2AE8, 'u16', 1, 'g_obj_index', '', 'f_78BE: index of the object being updated'),
    (0xB447, 'HiScore', 10, 'g_hiscores', '', 'high-score table, best first; names padded with _'),
]
