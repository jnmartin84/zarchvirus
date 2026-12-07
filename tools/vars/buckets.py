# buckets.c: the depth buckets, the display list of the 3D view.
STRUCTS = {
    'Bucket': [('u16', 'ptr'), ('u16', 'end')],
}
VARS = [
    (0x2F5C, 'u8', 0x7FF8, 'g_bucket_mem', '', 'bucket records DS:2F5C..AF53'),
    (0xAF56, 'Bucket', 10, 'g_buckets', '', 'write pointer and end of each bucket'),
    (0xAF7E, 'Bucket', 10, 'g_buckets_init', 'const', 'bucket start/end'),
]
