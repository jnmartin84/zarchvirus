# particles.c, scanner.c, score.c, waves.c: the r3 range (0x3EAF-0x5C20) and the
# particle spawn core 0x3DAD..0x3EAE.
STRUCTS = {
    # 16 bytes, written by the spawn core 0x3E74, run by particles_update 0x4EB6
    'Particle': [('s16', 'x'), ('s16', 'y'), ('s16', 'z'), ('s16', 'vx'), ('s16', 'vy'), ('s16', 'vz'),
                 ('s16', 'life'), ('u16', 'handler')],
    # 18 bytes, written by object_spawn 0x5BF5 / object_spawn_missile 0x5BC9, run by objects_update 0x78BE
    'Object': [('s16', 'x'), ('s16', 'y'), ('s16', 'z'), ('s16', 'vx'), ('s16', 'vy'), ('s16', 'vz'),
               ('u16', 'state'), ('u16', 'aux'), ('u16', 'handler')],
    # 6 bytes, appended by the object handlers and hud_draw_scanner 0x5309
    'ScanDot': [('s16', 'x'), ('s16', 'z'), ('u16', 'colour')],
}
VARS = [
    (0x0474, 'Particle', 350, 'g_particles', '', 'particle list, packed'),
    (0x1A54, 'u16', 1, 'g_particles_end', '', 'one past the last particle (DS address)'),
    (0x1A56, 's16', 1, 'g_particle_count', '', 'live particles, max 350'),
    (0x1A58, 'u8', 0x800, 'g_scanner', '', 'scanner bitmap 64x64, 4 planes, 32 bytes a row'),
    (0x2258, 'ScanDot', 170, 'g_scan_dots', '', 'scanner dots for this frame (no bound check in the original; DS:2658 follows)'),
    (0x265A, 'u16', 1, 'g_scan_dots_end', '', 'DS address one past the last dot'),
    (0x265C, 'u16', 1, 'g_scan_dots_last_end', '', 'end of the list drawn last frame'),
    (0x265E, 's16', 1, 'g_object_count', '', 'live objects, max 64'),
    (0x2660, 'u16', 1, 'g_objects_end', '', 'one past the last object (DS address)'),
    (0x2662, 'Object', 64, 'g_objects', '', 'object list'),
    (0x2AEA, 's16', 12, 'g_target_queue', '', 'infection targets: 4 x {x, y, z}'),
    (0x2B46, 'u16', 16, 'g_scanner_plot', 'const', 'scanner dot routine per colour'),
    (0x2B70, 'u8', 1, 'g_popup_new', '', 'score popup started'),
    (0x2B71, 'u8', 1, 'g_fuel_critical', '', 'fuel < 155h'),
    # dot routines (0x38D3.., drawn by the bucket dispatcher) of the particle types
    (0xB600, 'u16', 8, 'g_pcol_spark', 'const', 'ph_spark dot routine by (life >> 1) & 7'),
    (0xB610, 'u16', 4, 'g_pcol_droplet', 'const', 'ph_droplet dot routine by (vy >> 2) & 3'),
    (0xB618, 'u16', 8, 'g_pcol_debris', 'const', 'ph_debris dot routine by (vy >> 2) & 7'),
    (0xB628, 'u16', 4, 'g_pcol_ember', 'const', 'ph_ember dot routine by (life >> 2) & 3'),
    (0xB630, 'u16', 16, 'g_pcol_exhaust', 'const', 'ph_exhaust dot routine by (life >> 4) & 15'),
    (0xB650, 'u16', 0x10D, 'g_wave_groups', 'const', 'wave spawn groups {count, timer0, step, shift, handler}..., 0'),
    (0xB86A, 'u16', 16, 'g_wave_tables', 'const', 'wave spawn table (DS address in g_wave_groups) per wave & 15'),
]
