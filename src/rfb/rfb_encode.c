#include <string.h>

#include "rfb_encode.h"
#include "rfb_proto.h"

size_t rfb_write_update_header(uint8_t *out, uint16_t nrects)
{
    rfb_put_u8(out + 0, RFB_MSG_FRAMEBUFFER_UPDATE);
    rfb_put_u8(out + 1, 0);
    rfb_put_u16(out + 2, nrects);
    return 4;
}

size_t rfb_write_rect_header(uint8_t *out, uint16_t x, uint16_t y,
                             uint16_t w, uint16_t h, int32_t encoding)
{
    rfb_put_u16(out + 0, x);
    rfb_put_u16(out + 2, y);
    rfb_put_u16(out + 4, w);
    rfb_put_u16(out + 6, h);
    rfb_put_s32(out + 8, encoding);
    return RFB_RECT_HEADER_LEN;
}

size_t rfb_encode_raw(uint8_t *out, const uint8_t *fb, size_t stride,
                      uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                      size_t bytespp)
{
    size_t n = rfb_write_rect_header(out, x, y, w, h, RFB_ENC_RAW);
    const uint8_t *src = fb + (size_t)y * stride + (size_t)x * bytespp;
    size_t row_bytes = (size_t)w * bytespp;
    uint16_t row;

    for (row = 0; row < h; row++) {
        memcpy(out + n, src, row_bytes);
        n += row_bytes;
        src += stride;
    }
    return n;
}

size_t rfb_encode_copyrect(uint8_t *out, uint16_t x, uint16_t y,
                           uint16_t w, uint16_t h,
                           uint16_t src_x, uint16_t src_y)
{
    size_t n = rfb_write_rect_header(out, x, y, w, h, RFB_ENC_COPYRECT);
    rfb_put_u16(out + n, src_x);
    rfb_put_u16(out + n + 2, src_y);
    return n + 4;
}

size_t rfb_encode_rre_solid(uint8_t *out, uint16_t x, uint16_t y,
                            uint16_t w, uint16_t h, uint32_t color,
                            const rfb_pixfmt *dst)
{
    size_t n = rfb_write_rect_header(out, x, y, w, h, RFB_ENC_RRE);

    rfb_put_u32(out + n, 0);  /* number-of-subrectangles */
    n += 4;
    rfb_pixfmt_pack_pixel(color, dst, out + n);
    n += rfb_pixfmt_bytespp(dst);
    return n;
}

size_t rfb_encode_ext_desktop_size(uint8_t *out, uint16_t status,
                                   uint16_t w, uint16_t h)
{
    /* x = number-of-screens, y = status -- the extension's own repurposing
     * of the rect header's position fields, not a real x/y. */
    size_t n = rfb_write_rect_header(out, 1, status, w, h,
                                     RFB_ENC_PSEUDO_EXT_DESKTOP_SIZE);

    out[n]     = 1;   /* number-of-screens */
    out[n + 1] = 0;   /* padding */
    out[n + 2] = 0;
    out[n + 3] = 0;
    n += 4;

    rfb_put_u32(out + n, 0);       /* screen id */
    rfb_put_u16(out + n + 4, 0);   /* x */
    rfb_put_u16(out + n + 6, 0);   /* y */
    rfb_put_u16(out + n + 8, w);
    rfb_put_u16(out + n + 10, h);
    rfb_put_u32(out + n + 12, 0);  /* flags */
    return n + RFB_EXT_DESKTOP_SCREEN_LEN;
}

size_t rfb_encode_cursor(uint8_t *out, uint16_t hotspot_x, uint16_t hotspot_y,
                         uint16_t w, uint16_t h, const uint8_t *mask,
                         const uint32_t *pixels, const rfb_pixfmt *dst)
{
    size_t n = rfb_write_rect_header(out, hotspot_x, hotspot_y, w, h,
                                     RFB_ENC_PSEUDO_CURSOR);
    size_t bytespp = rfb_pixfmt_bytespp(dst);
    size_t mask_row_bytes = ((size_t)w + 7) / 8;
    size_t mask_bytes = mask_row_bytes * h;
    uint16_t row, col;

    for (row = 0; row < h; row++) {
        const uint8_t *mask_row = mask + (size_t)row * mask_row_bytes;
        for (col = 0; col < w; col++) {
            int opaque = (mask_row[col / 8] >> (7 - (col % 8))) & 1;
            rfb_pixfmt_pack_pixel(opaque ? pixels[(size_t)row * w + col] : 0, dst, out + n);
            n += bytespp;
        }
    }
    memcpy(out + n, mask, mask_bytes);
    n += mask_bytes;
    return n;
}

/* Hextile subencoding bits (RFC 6143 §7.7.4). */
#define RFB_HEXTILE_RAW               0x01
#define RFB_HEXTILE_BACKGROUND_SPEC   0x02
#define RFB_HEXTILE_FOREGROUND_SPEC   0x04
#define RFB_HEXTILE_ANY_SUBRECTS      0x08
#define RFB_HEXTILE_SUBRECTS_COLOURED 0x10

/* How many of the tile's rows, from the top, are entirely the colour of its
 * first pixel, stored in *colour. Desktops are mostly flat, so a longword
 * compare covers 2 (R5G6B5) or 4 (CLUT) pixels at once, and a tile with
 * any detail usually drops out within a row or two.
 *
 * Returns 0 for the odd-width edge tiles whose rows aren't whole
 * longwords. */
static uint16_t hex_solid_rows(const uint8_t *p, size_t stride,
                               size_t row_bytes, uint16_t th, int is_clut,
                               uint16_t *colour)
{
    size_t longs = row_bytes / 4;
    uint32_t pattern;
    uint16_t row;

    if (is_clut) {
        pattern = p[0];
        *colour = (uint16_t)pattern;
        pattern |= pattern << 8;
    } else {
        pattern = rfb_get_u16(p);
        *colour = (uint16_t)pattern;
    }
    pattern |= pattern << 16;

    if (row_bytes & 3)
        return 0;

    for (row = 0; row < th; row++) {
        size_t n = longs;

        do {
            if (rfb_get_u32(p) != pattern)
                return row;
            p += 4;
        } while (--n);
        p += stride - row_bytes;
    }
    return th;
}

int rfb_rect_is_solid(const uint8_t *fb, size_t stride,
                      uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                      int is_clut, uint16_t *colour)
{
    size_t bytespp = is_clut ? 1 : 2;

    return hex_solid_rows(fb + (size_t)y * stride + (size_t)x * bytespp,
                          stride, (size_t)w * bytespp, h, is_clut, colour) == h;
}

/* A busy tile's pixels, for when its subrects would take more bytes. Reads
 * the live framebuffer, which is safe here: each pixel is read once and
 * nothing else in the tile describes it. */
static size_t hex_encode_raw_tile(uint8_t *out, const uint8_t *row_ptr,
                                  size_t stride, uint16_t tw, uint16_t th,
                                  const rfb_pixfmt *dst, const uint32_t *lut)
{
    size_t row_bytes = (size_t)tw * rfb_pixfmt_bytespp(dst);
    size_t n = 0;
    uint16_t row;

    out[n++] = RFB_HEXTILE_RAW;
    for (row = 0; row < th; row++) {
        if (lut)
            rfb_pixfmt_convert_clut_row(row_ptr, tw, dst, lut, out + n);
        else
            rfb_pixfmt_convert_row(row_ptr, tw, dst, out + n);
        n += row_bytes;
        row_ptr += stride;
    }
    return n;
}

/* Rewrites `count` uncoloured subrects at `runs` as coloured ones starting
 * at `base`, where the foreground colour was going to go. Each grows by a
 * pixel, so it works backwards from the last. Returns the end. */
static uint8_t *hex_colour_runs(uint8_t *base, const uint8_t *runs, size_t count,
                                uint32_t wire, size_t bytespp)
{
    uint8_t *end = base + count * (bytespp + 2);
    uint8_t *o = end;

    while (count-- > 0) {
        uint8_t xy = runs[count * 2];
        uint8_t wh = runs[count * 2 + 1];

        o -= bytespp + 2;
        rfb_pixfmt_put_wire(o, wire, bytespp);
        o[bytespp] = xy;
        o[bytespp + 1] = wh;
    }
    return end;
}

/* Encodes one tile's subencoding byte + body; see rfb_encode_hextile's
 * doc comment in rfb_encode.h for the solid/2-colour/multi-colour
 * decision and the CPU-cost reasoning behind it.
 *
 * Emits one subrect per same-colour horizontal run in a single pass,
 * starting out two-colour and converting what it has written if a third
 * colour turns up.
 *
 * The framebuffer is exactly what other tasks are concurrently rendering
 * into with no lock, by design, so the same pixel read twice can differ.
 * Separate passes over it once disagreed about the subrect count and
 * desynced the client (issue #28), and it was copied to a snapshot first
 * until this became one pass. What keeps it safe now is that everything
 * the output says comes from the reads that produced it: a run is described
 * by the colour and end this loop saw, the count is of runs written, and
 * the subencoding follows from the colours written. A concurrent write can
 * make the pixels stale, which the next scan corrects, but not make the
 * message malformed. The one thing that isn't structural is the count
 * fitting its byte: that relies on the first pixel being background, and
 * it is read again after `bg` was, hence the check at the end.
 *
 * `lut` is only used for a CLUT source, 1-byte pens; two pens showing the
 * same colour stay two runs, which is merely less compact. Inlined into
 * hex_encode_rect once per source type. */
static inline __attribute__((always_inline)) size_t hex_encode_tile(uint8_t *out, const uint8_t *fb_tile,
                                     size_t stride, uint16_t tw, uint16_t th,
                                     const rfb_pixfmt *dst, size_t bytespp,
                                     const uint32_t *lut, int is_clut)
{
#define HEX_PIXEL(p)     (is_clut ? *(p) : rfb_get_u16(p))
#define HEX_CONVERT(px)  (is_clut ? lut[px] : rfb_pixfmt_convert_prepared(px))
    size_t src_bytespp = is_clut ? 1 : 2;
    size_t row_bytes = tw * src_bytespp;
    const uint8_t *raw_end = out + 1 + (size_t)tw * th * bytespp;
    const uint8_t *fb_row;
    uint8_t *after_bg, *runs, *o;
    uint32_t bg_pattern, wire = 0;
    uint16_t bg, second = 0, run_colour = 0;
    size_t count = 0;
    int coloured = 0;
    uint16_t row = hex_solid_rows(fb_tile, stride, row_bytes, th, is_clut, &bg);

    after_bg = rfb_pixfmt_put_wire(out + 1, HEX_CONVERT(bg), bytespp);
    if (row == th)
        goto solid;

    /* Two-colour layout: foreground, count, then 2 bytes per run. */
    runs = after_bg + bytespp + 1;
    if (runs >= raw_end)
        goto raw;
    o = runs;
    bg_pattern = is_clut ? bg * 0x01010101u : bg * 0x00010001u;
    fb_row = fb_tile + row * stride;

    for (; row < th; row++, fb_row += stride) {
        const uint8_t *p = fb_row;
        const uint8_t *end = fb_row + row_bytes;

        while (end - p >= 4 && rfb_get_u32(p) == bg_pattern)
            p += 4;

        while (p != end) {
            const uint8_t *start = p;
            uint16_t px = HEX_PIXEL(p);

            p += src_bytespp;
            if (px == bg)
                continue;

            if (count == 0) {
                second = run_colour = px;
            } else if (px != run_colour) {
                if (!coloured) {
                    /* Coloured layout: count, then a pixel + 2 bytes per
                     * run. */
                    if (after_bg + 1 + count * (bytespp + 2) > raw_end)
                        goto raw;
                    o = hex_colour_runs(after_bg + 1, runs, count,
                                        HEX_CONVERT(second), bytespp);
                    coloured = 1;
                }
                run_colour = px;
                wire = HEX_CONVERT(px);
            }

            while (p != end && HEX_PIXEL(p) == px)
                p += src_bytespp;

            if (coloured)
                o = rfb_pixfmt_put_wire(o, wire, bytespp);
            *o++ = (uint8_t)((((size_t)(start - fb_row) / src_bytespp) << 4) | row);
            *o++ = (uint8_t)(((size_t)(p - start) / src_bytespp - 1) << 4);
            count++;
        }
        if (o > raw_end)
            goto raw;
    }
    if (count == 0)     /* solid, but too narrow for hex_solid_rows */
        goto solid;
    if (count > 255)
        goto raw;

    out[0] = RFB_HEXTILE_BACKGROUND_SPEC | RFB_HEXTILE_ANY_SUBRECTS;
    if (coloured) {
        out[0] |= RFB_HEXTILE_SUBRECTS_COLOURED;
        after_bg[0] = (uint8_t)count;
    } else {
        out[0] |= RFB_HEXTILE_FOREGROUND_SPEC;
        rfb_pixfmt_put_wire(after_bg, HEX_CONVERT(second), bytespp);
        runs[-1] = (uint8_t)count;
    }
    return (size_t)(o - out);

solid:
    out[0] = RFB_HEXTILE_BACKGROUND_SPEC;
    return (size_t)(after_bg - out);

raw:
    return hex_encode_raw_tile(out, fb_tile, stride, tw, th, dst,
                               is_clut ? lut : NULL);
#undef HEX_PIXEL
#undef HEX_CONVERT
}

static size_t hex_encode_rect(uint8_t *out, const uint8_t *fb, size_t stride,
                              uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                              const rfb_pixfmt *dst, const uint32_t *lut)
{
    size_t n = rfb_write_rect_header(out, x, y, w, h, RFB_ENC_HEXTILE);
    uint16_t tiles_x = (uint16_t)((w + RFB_HEXTILE_TILE_SIZE - 1) / RFB_HEXTILE_TILE_SIZE);
    uint16_t tiles_y = (uint16_t)((h + RFB_HEXTILE_TILE_SIZE - 1) / RFB_HEXTILE_TILE_SIZE);
    size_t bytespp = rfb_pixfmt_bytespp(dst);
    uint16_t ty, tx;

    if (!lut)
        rfb_pixfmt_prepare(dst);

    for (ty = 0; ty < tiles_y; ty++) {
        uint16_t tile_y = (uint16_t)(y + ty * RFB_HEXTILE_TILE_SIZE);
        uint16_t tile_h = (uint16_t)RFB_HEXTILE_TILE_SIZE;
        if ((uint32_t)(ty * RFB_HEXTILE_TILE_SIZE) + tile_h > h)
            tile_h = (uint16_t)(h - ty * RFB_HEXTILE_TILE_SIZE);

        for (tx = 0; tx < tiles_x; tx++) {
            uint16_t tile_x = (uint16_t)(x + tx * RFB_HEXTILE_TILE_SIZE);
            uint16_t tile_w = (uint16_t)RFB_HEXTILE_TILE_SIZE;
            if ((uint32_t)(tx * RFB_HEXTILE_TILE_SIZE) + tile_w > w)
                tile_w = (uint16_t)(w - tx * RFB_HEXTILE_TILE_SIZE);

            if (lut)
                n += hex_encode_tile(out + n,
                                     fb + (size_t)tile_y * stride + tile_x,
                                     stride, tile_w, tile_h, dst, bytespp, lut, 1);
            else
                n += hex_encode_tile(out + n,
                                     fb + (size_t)tile_y * stride + (size_t)tile_x * 2,
                                     stride, tile_w, tile_h, dst, bytespp, NULL, 0);
        }
    }
    return n;
}

size_t rfb_encode_hextile(uint8_t *out, const uint8_t *fb, size_t stride,
                          uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                          const rfb_pixfmt *dst)
{
    return hex_encode_rect(out, fb, stride, x, y, w, h, dst, NULL);
}

size_t rfb_encode_hextile_clut(uint8_t *out, const uint8_t *fb, size_t stride,
                               uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                               const rfb_pixfmt *dst, const uint32_t lut[256])
{
    return hex_encode_rect(out, fb, stride, x, y, w, h, dst, lut);
}
