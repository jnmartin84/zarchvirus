/*
 * buckets.c - the depth buckets: the display list of the 3D view.
 *
 * DS:AF56 holds ten {write pointer, end} pairs over the record store
 * DS:2F5C..AF53 (ten buffers of 0CCCh bytes), reset at the end of every
 * frame from DS:AF7E (f_118A).  The original inlines the insert at every
 * producer (0x17EC.., 0x33F4, 0x4F74, 0x5008, 0x5040, 0x50D0, 0x7058,
 * 0x79C6); the two halves are here.
 */
#include "virus.h"

#define STORE_DS 0x2F5Cu

/* bucket byte offset (4 per bucket) from the view depth Z */
uint16_t bucket_off(int16_t view_z) {
    return (uint16_t)(((uint16_t)(view_z - 0x900) >> 6) & ~3u);
}

uint8_t *bucket_mem(uint16_t ds_off) {
    return &g_bucket_mem[(uint16_t)(ds_off - STORE_DS) % sizeof g_bucket_mem];
}

/* `bp = &bucket[off]; if ((u16)(bp->limit - size) < bp->ptr) drop;
 *  record at bp->ptr; bp->ptr += size` */
uint8_t *bucket_reserve(uint16_t off, uint16_t size) {
    if (off >= 0x28) return NULL;        /* PORT: callers drop or clamp before this, as the original */
    Bucket *b = &g_buckets[off >> 2];
    if ((uint16_t)(b->end - size) < b->ptr) return NULL;
    uint8_t *p = bucket_mem(b->ptr);
    interp_tag_record(b->ptr);           /* port: for the in-between pictures */
    b->ptr = (uint16_t)(b->ptr + size);
    return p;
}
