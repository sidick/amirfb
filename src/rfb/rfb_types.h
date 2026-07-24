/*
 * rfb_types.h -- fixed-width types and big-endian wire helpers.
 *
 * The RFB wire format is big-endian (RFC 6143 §7.1). The m68k is natively
 * big-endian and most dev hosts are not, so all wire access goes through
 * these explicit byte-wise helpers; the host unit tests then catch any
 * byte-order mistake before it ever reaches the Amiga.
 */
#ifndef AMIRFB_RFB_TYPES_H
#define AMIRFB_RFB_TYPES_H

#include <stdint.h>
#include <stddef.h>

static inline void rfb_put_u8(uint8_t *p, uint8_t v)   { p[0] = v; }

static inline void rfb_put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static inline void rfb_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static inline void rfb_put_s32(uint8_t *p, int32_t v)
{
    rfb_put_u32(p, (uint32_t)v);
}

static inline uint16_t rfb_get_u16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static inline uint32_t rfb_get_u32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

#endif /* AMIRFB_RFB_TYPES_H */
