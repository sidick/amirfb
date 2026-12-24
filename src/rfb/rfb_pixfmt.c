#include <string.h>

#include "rfb_pixfmt.h"
#include "rfb_proto.h"

void rfb_pixfmt_r5g6b5(rfb_pixfmt *pf)
{
    memset(pf, 0, sizeof(*pf));
    pf->bits_per_pixel = 16;
    pf->depth = 16;
    pf->big_endian = 1;
    pf->true_colour = 1;
    pf->red_max = 31;  pf->green_max = 63;  pf->blue_max = 31;
    pf->red_shift = 11; pf->green_shift = 5; pf->blue_shift = 0;
}

void rfb_pixfmt_a8r8g8b8(rfb_pixfmt *pf)
{
    memset(pf, 0, sizeof(*pf));
    pf->bits_per_pixel = 32;
    pf->depth = 24;
    pf->big_endian = 1;
    pf->true_colour = 1;
    pf->red_max = 255;  pf->green_max = 255;  pf->blue_max = 255;
    pf->red_shift = 16; pf->green_shift = 8;  pf->blue_shift = 0;
}

void rfb_pixfmt_clut8(rfb_pixfmt *pf)
{
    memset(pf, 0, sizeof(*pf));
    pf->bits_per_pixel = 8;
    pf->depth = 8;
    pf->big_endian = 1;
    pf->true_colour = 0;
}

size_t rfb_pixfmt_write(const rfb_pixfmt *pf, uint8_t *out)
{
    memset(out, 0, RFB_PIXEL_FORMAT_LEN);
    rfb_put_u8(out + 0, pf->bits_per_pixel);
    rfb_put_u8(out + 1, pf->depth);
    rfb_put_u8(out + 2, pf->big_endian);
    rfb_put_u8(out + 3, pf->true_colour);
    rfb_put_u16(out + 4, pf->red_max);
    rfb_put_u16(out + 6, pf->green_max);
    rfb_put_u16(out + 8, pf->blue_max);
    rfb_put_u8(out + 10, pf->red_shift);
    rfb_put_u8(out + 11, pf->green_shift);
    rfb_put_u8(out + 12, pf->blue_shift);
    /* bytes 13..15 padding, already zero */
    return RFB_PIXEL_FORMAT_LEN;
}

int rfb_pixfmt_read(rfb_pixfmt *pf, const uint8_t *in)
{
    memset(pf, 0, sizeof(*pf));
    pf->bits_per_pixel = in[0];
    pf->depth          = in[1];
    pf->big_endian     = in[2] ? 1 : 0;
    pf->true_colour    = in[3] ? 1 : 0;
    pf->red_max     = rfb_get_u16(in + 4);
    pf->green_max   = rfb_get_u16(in + 6);
    pf->blue_max    = rfb_get_u16(in + 8);
    pf->red_shift   = in[10];
    pf->green_shift = in[11];
    pf->blue_shift  = in[12];

    if (pf->bits_per_pixel != 8 && pf->bits_per_pixel != 16 &&
        pf->bits_per_pixel != 32)
        return -1;
    return 0;
}

size_t rfb_pixfmt_bytespp(const rfb_pixfmt *pf)
{
    return pf->bits_per_pixel / 8;
}

int rfb_pixfmt_is_r5g6b5(const rfb_pixfmt *pf)
{
    return pf->bits_per_pixel == 16 && pf->big_endian == 1 &&
           pf->true_colour == 1 &&
           pf->red_max == 31 && pf->green_max == 63 && pf->blue_max == 31 &&
           pf->red_shift == 11 && pf->green_shift == 5 && pf->blue_shift == 0;
}

/* issue #66 follow-up: this is the hot per-pixel path for every client
 * that didn't negotiate our native R5G6B5 (full-frame Raw sends, Hextile
 * tile encoding, cursor conversion) -- live-measured under Copperline at
 * ~71us/pixel (33.94 real seconds to convert one 800x600 frame), almost
 * entirely three 32-bit integer divisions per pixel below. 68020's
 * DIVU.L is tens of cycles versus a handful for an array lookup, and the
 * three divisors (31/63/31) only ever produce 32/64/32 distinct results
 * for a GIVEN target format -- which changes rarely (once per
 * SetPixelFormat message, not per pixel) -- so precompute all 96 possible
 * per-channel results once per format and reuse them instead of dividing
 * per pixel. Same arithmetic, same results, just memoised; the cache
 * check below is a handful of cheap compares against a division that's
 * two orders of magnitude more expensive, so doing it unconditionally
 * here (rather than pushing the caching decision onto every caller) is a
 * clear win even though it runs once per pixel too. */
/* issue #76 refinement: the channel shifts are baked into the LUT
 * entries at rebuild time (each entry stores the channel value already
 * shifted into wire position), so per-pixel composition is three
 * indexed loads and two ORs -- no variable-count shifts. That makes
 * the shifts part of the cache identity: two formats sharing maxes but
 * differing in shift layout (RGB vs BGR 32bpp, both max 255) must
 * rebuild, where the unbaked LUT could share entries between them. */
static struct {
    int valid;
    int true_colour;
    uint16_t red_max, green_max, blue_max;
    uint8_t red_shift, green_shift, blue_shift;
    uint32_t r[32], g[64], b[32];
} g_pixfmt_lut;

static void rebuild_pixfmt_lut(const rfb_pixfmt *dst)
{
    /* Colour-map clients are unsupported and convert to 0. */
    uint16_t red_max   = dst->true_colour ? dst->red_max : 0;
    uint16_t green_max = dst->true_colour ? dst->green_max : 0;
    uint16_t blue_max  = dst->true_colour ? dst->blue_max : 0;
    int i;

    for (i = 0; i < 32; i++)
        g_pixfmt_lut.r[i] = ((uint32_t)i * red_max / 31)
                            << dst->red_shift;
    for (i = 0; i < 64; i++)
        g_pixfmt_lut.g[i] = ((uint32_t)i * green_max / 63)
                            << dst->green_shift;
    for (i = 0; i < 32; i++)
        g_pixfmt_lut.b[i] = ((uint32_t)i * blue_max / 31)
                            << dst->blue_shift;
    g_pixfmt_lut.valid       = 1;
    g_pixfmt_lut.true_colour = dst->true_colour;
    g_pixfmt_lut.red_max     = dst->red_max;
    g_pixfmt_lut.green_max   = dst->green_max;
    g_pixfmt_lut.blue_max    = dst->blue_max;
    g_pixfmt_lut.red_shift   = dst->red_shift;
    g_pixfmt_lut.green_shift = dst->green_shift;
    g_pixfmt_lut.blue_shift  = dst->blue_shift;
}

/* Rebuild the LUT if `dst` isn't what it currently describes. Callers on
 * per-pixel paths run this ONCE up front (issue #76) and then use
 * convert_pixel_nocheck below; standalone one-shot callers just use
 * rfb_pixfmt_convert_pixel, which still checks per call. */
static void ensure_pixfmt_lut(const rfb_pixfmt *dst)
{
    if (!g_pixfmt_lut.valid || g_pixfmt_lut.true_colour != dst->true_colour ||
        g_pixfmt_lut.red_max != dst->red_max || g_pixfmt_lut.green_max != dst->green_max ||
        g_pixfmt_lut.blue_max != dst->blue_max ||
        g_pixfmt_lut.red_shift != dst->red_shift ||
        g_pixfmt_lut.green_shift != dst->green_shift ||
        g_pixfmt_lut.blue_shift != dst->blue_shift)
        rebuild_pixfmt_lut(dst);
}

static uint32_t convert_pixel_nocheck(uint16_t src_r5g6b5)
{
    return g_pixfmt_lut.r[(src_r5g6b5 >> 11) & 0x1Fu] |
           g_pixfmt_lut.g[(src_r5g6b5 >> 5)  & 0x3Fu] |
           g_pixfmt_lut.b[ src_r5g6b5        & 0x1Fu];
}

void rfb_pixfmt_prepare(const rfb_pixfmt *dst)
{
    ensure_pixfmt_lut(dst);
}

uint32_t rfb_pixfmt_convert_prepared(uint16_t src_r5g6b5)
{
    return convert_pixel_nocheck(src_r5g6b5);
}

uint32_t rfb_pixfmt_convert_pixel(uint16_t src_r5g6b5, const rfb_pixfmt *dst)
{
    if (!dst->true_colour)
        return 0;

    ensure_pixfmt_lut(dst);
    return convert_pixel_nocheck(src_r5g6b5);
}

uint32_t rfb_pixfmt_convert_clut_pixel(uint8_t index, const uint8_t clut[][3],
                                       const rfb_pixfmt *dst)
{
    uint32_t r8 = clut[index][0];
    uint32_t g8 = clut[index][1];
    uint32_t b8 = clut[index][2];
    uint32_t r, g, b;

    if (!dst->true_colour)
        return 0;

    /* Already 0..255/channel (unlike R5G6B5's 5/6/5-bit native maxes
     * above), so scaling to the target's declared max is a plain /255. */
    r = dst->red_max   ? (r8 * dst->red_max)   / 255 : 0;
    g = dst->green_max ? (g8 * dst->green_max) / 255 : 0;
    b = dst->blue_max  ? (b8 * dst->blue_max)  / 255 : 0;

    return (r << dst->red_shift) | (g << dst->green_shift) | (b << dst->blue_shift);
}

void rfb_pixfmt_build_clut_lut(const uint8_t clut[][3], const rfb_pixfmt *dst,
                               uint32_t lut[256])
{
    size_t i;
    for (i = 0; i < 256; i++)
        lut[i] = rfb_pixfmt_convert_clut_pixel((uint8_t)i, clut, dst);
}

void rfb_pixfmt_convert_clut_row(const uint8_t *src, size_t npixels,
                                 const rfb_pixfmt *dst, const uint32_t lut[256],
                                 uint8_t *out)
{
    size_t i;

    switch (rfb_pixfmt_bytespp(dst)) {
    case 1:
        for (i = 0; i < npixels; i++)
            out[i] = (uint8_t)lut[src[i]];
        break;
    case 2:
        if (dst->big_endian) {
            for (i = 0; i < npixels; i++)
                rfb_put_u16(out + i * 2, (uint16_t)lut[src[i]]);
        } else {
            for (i = 0; i < npixels; i++) {
                uint32_t v = lut[src[i]];
                out[i * 2]     = (uint8_t)v;
                out[i * 2 + 1] = (uint8_t)(v >> 8);
            }
        }
        break;
    default: /* 4 */
        if (dst->big_endian) {
            for (i = 0; i < npixels; i++)
                rfb_put_u32(out + i * 4, lut[src[i]]);
        } else {
            for (i = 0; i < npixels; i++) {
                uint32_t v = lut[src[i]];
                out[i * 4]     = (uint8_t)v;
                out[i * 4 + 1] = (uint8_t)(v >> 8);
                out[i * 4 + 2] = (uint8_t)(v >> 16);
                out[i * 4 + 3] = (uint8_t)(v >> 24);
            }
        }
        break;
    }
}

void rfb_pixfmt_pack_pixel(uint32_t v, const rfb_pixfmt *dst, uint8_t *o)
{
    switch (rfb_pixfmt_bytespp(dst)) {
    case 1:
        o[0] = (uint8_t)v;
        break;
    case 2:
        if (dst->big_endian) rfb_put_u16(o, (uint16_t)v);
        else { o[0] = (uint8_t)v; o[1] = (uint8_t)(v >> 8); }
        break;
    default: /* 4 */
        if (dst->big_endian) rfb_put_u32(o, v);
        else {
            o[0] = (uint8_t)v;       o[1] = (uint8_t)(v >> 8);
            o[2] = (uint8_t)(v >> 16); o[3] = (uint8_t)(v >> 24);
        }
        break;
    }
}

/* issue #76: the LUT validity check runs once per row (not per pixel)
 * and the bytespp/endianness dispatch is hoisted out of the loop, same
 * shape as rfb_pixfmt_convert_clut_row -- with the shifts baked into
 * the LUT (rebuild_pixfmt_lut above), per-pixel work is one source
 * load, three indexed loads, two ORs, and the packed store (a native
 * move.w/move.l on the m68k build, see rfb_types.h). */
void rfb_pixfmt_convert_row(const uint8_t *src, size_t npixels,
                            const rfb_pixfmt *dst, uint8_t *out)
{
    size_t i;

    if (!dst->true_colour) {
        /* Same "colour-map clients unsupported, convert to 0" convention
         * as rfb_pixfmt_convert_pixel. */
        memset(out, 0, npixels * rfb_pixfmt_bytespp(dst));
        return;
    }

    ensure_pixfmt_lut(dst);

    switch (rfb_pixfmt_bytespp(dst)) {
    case 1:
        for (i = 0; i < npixels; i++)
            out[i] = (uint8_t)convert_pixel_nocheck(rfb_get_u16(src + i * 2));
        break;
    case 2:
        if (dst->big_endian) {
            for (i = 0; i < npixels; i++)
                rfb_put_u16(out + i * 2,
                            (uint16_t)convert_pixel_nocheck(rfb_get_u16(src + i * 2)));
        } else {
            for (i = 0; i < npixels; i++) {
                uint32_t v = convert_pixel_nocheck(rfb_get_u16(src + i * 2));
                out[i * 2]     = (uint8_t)v;
                out[i * 2 + 1] = (uint8_t)(v >> 8);
            }
        }
        break;
    default: /* 4 */
        if (dst->big_endian) {
            for (i = 0; i < npixels; i++)
                rfb_put_u32(out + i * 4,
                            convert_pixel_nocheck(rfb_get_u16(src + i * 2)));
        } else {
            for (i = 0; i < npixels; i++) {
                uint32_t v = convert_pixel_nocheck(rfb_get_u16(src + i * 2));
                out[i * 4]     = (uint8_t)v;
                out[i * 4 + 1] = (uint8_t)(v >> 8);
                out[i * 4 + 2] = (uint8_t)(v >> 16);
                out[i * 4 + 3] = (uint8_t)(v >> 24);
            }
        }
        break;
    }
}

size_t rfb_write_server_init(uint8_t *out, uint16_t width, uint16_t height,
                             const rfb_pixfmt *pf,
                             const char *name, size_t name_len)
{
    rfb_put_u16(out + 0, width);
    rfb_put_u16(out + 2, height);
    rfb_pixfmt_write(pf, out + 4);
    rfb_put_u32(out + 4 + RFB_PIXEL_FORMAT_LEN, (uint32_t)name_len);
    memcpy(out + RFB_SERVER_INIT_FIXED_LEN, name, name_len);
    return RFB_SERVER_INIT_FIXED_LEN + name_len;
}
