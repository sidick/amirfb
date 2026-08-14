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

/* Hextile subencoding bits (RFC 6143 §7.7.4). RFB_HEXTILE_RAW is never
 * emitted by hex_encode_tile below (see its own comment for why a tile
 * can never need it as a subrect-count safety valve) -- named here
 * purely so the bit layout is documented in one place. */
#define RFB_HEXTILE_RAW               0x01
#define RFB_HEXTILE_BACKGROUND_SPEC   0x02
#define RFB_HEXTILE_FOREGROUND_SPEC   0x04
#define RFB_HEXTILE_ANY_SUBRECTS      0x08
#define RFB_HEXTILE_SUBRECTS_COLOURED 0x10

/* Emits one subrect per same-colour horizontal run, counting them into
 * *run_count as it goes (issue #74: the wire format's num-subrects byte
 * precedes the subrects, but its POSITION is known before they're
 * emitted, so the caller backpatches it afterwards instead of paying a
 * whole separate counting pass over the tile -- and since the count now
 * derives from the very same loop that emitted the runs, count/emitted
 * agreement is structural, not a two-pass invariant to maintain).
 * `coloured` selects whether each subrect carries its own packed colour
 * (SubrectsColoured) or just position/size (the single-foreground case).
 * Operates on `snap`, a frozen per-tile pixel snapshot (see
 * hex_encode_tile), not the live framebuffer -- see that function's
 * comment for why. `snap` is indexed row-major at exactly `tw` pixels
 * per row (the tile's own width, not the framebuffer's stride). */
static size_t hex_emit_runs(uint8_t *out, const uint16_t *snap, uint16_t tw, uint16_t th,
                            uint16_t bg, int coloured, const rfb_pixfmt *dst,
                            size_t *run_count)
{
    size_t n = 0;
    size_t count = 0;
    size_t bytespp = rfb_pixfmt_bytespp(dst);
    uint16_t row;

    for (row = 0; row < th; row++) {
        const uint16_t *snap_row = snap + (size_t)row * tw;
        uint16_t col = 0;
        while (col < tw) {
            uint16_t run_start, run_len, run_colour;
            uint16_t px = snap_row[col];

            if (px == bg) {
                col++;
                continue;
            }
            run_start = col;
            run_colour = px;
            col++;
            while (col < tw && snap_row[col] == run_colour)
                col++;
            run_len = (uint16_t)(col - run_start);

            if (coloured) {
                rfb_pixfmt_pack_pixel(rfb_pixfmt_convert_pixel(run_colour, dst), dst, out + n);
                n += bytespp;
            }
            out[n++] = (uint8_t)((run_start << 4) | row);
            out[n++] = (uint8_t)((run_len - 1) << 4);
            count++;
        }
    }
    *run_count = count;
    return n;
}

/* Encodes one tile's subencoding byte + body; see rfb_encode_hextile's
 * doc comment in rfb_encode.h for the solid/2-colour/multi-colour
 * decision and the CPU-cost reasoning behind it.
 *
 * Snapshots the tile's pixels into `snapshot` FIRST, in one single pass
 * over the live framebuffer, and every later pass reads only from that
 * frozen copy -- found live (2026-07-27, issue #28, independent review):
 * this used to read straight from the live framebuffer in four SEPARATE
 * passes, and the framebuffer is exactly what other tasks are
 * concurrently rendering into with no lock, by design (see CLAUDE.md's
 * architecture notes) -- guaranteed to happen during any heavy repaint,
 * which includes the Workbench redraw storm around a mode switch. A
 * pixel changing between passes made the declared subrect-count byte
 * disagree with the subrects actually emitted -- a real protocol
 * violation, confirmed live as both TigerVNC's "HEXTILE_DECODE: Hextile
 * out of bounds" and "unknown message type N"; and `bg` itself going
 * stale could push the run count to 256, which `(uint8_t)` truncates to
 * a declared 0 while still emitting ~256 runs' worth of bytes.
 *
 * issue #74 later removed the separate counting pass entirely (the
 * num-subrects byte is backpatched from the emit loop's own count, so
 * count/emitted agreement is now single-pass-structural, not an
 * invariant spanning two passes) -- but the snapshot is still
 * load-bearing, for the passes that remain: `bg` and the
 * solid/two-colour classification below must describe the exact pixels
 * hex_emit_runs later walks, or the subenc byte lies about the body
 * (e.g. a tile classified two-colour emitting a third colour's runs
 * uncoloured), and the 255-run ceiling (the tile's own top-left pixel
 * is always background by definition -- it's where `bg` was read from,
 * so at most 255 of the remaining pixels can differ) only holds while
 * `bg` and the emitted pixels come from the same frozen view. Content
 * can still tear relative to the moment the caller decided this tile
 * needed re-sending at all -- that's an already-accepted, self-healing
 * staleness (the next scan catches up), not a protocol violation. */
static size_t hex_encode_tile(uint8_t *out, const uint8_t *fb, size_t stride,
                              uint16_t tx, uint16_t ty, uint16_t tw, uint16_t th,
                              const rfb_pixfmt *dst)
{
    static uint16_t snapshot[RFB_HEXTILE_TILE_SIZE * RFB_HEXTILE_TILE_SIZE];
    uint16_t bg;
    int solid = 1, two_colour = 1, have_second = 0;
    uint16_t second = 0;
    uint16_t row, col;
    size_t bytespp = rfb_pixfmt_bytespp(dst);
    size_t n = 0;
    size_t run_count;

    for (row = 0; row < th; row++) {
        const uint8_t *fb_row = fb + (size_t)(ty + row) * stride + (size_t)tx * 2;
        uint16_t *snap_row = snapshot + (size_t)row * tw;
        for (col = 0; col < tw; col++)
            snap_row[col] = rfb_get_u16(fb_row + (size_t)col * 2);
    }

    bg = snapshot[0];
    for (row = 0; row < th; row++) {
        const uint16_t *snap_row = snapshot + (size_t)row * tw;
        for (col = 0; col < tw; col++) {
            uint16_t px = snap_row[col];
            if (px == bg)
                continue;
            solid = 0;
            if (!have_second) {
                second = px;
                have_second = 1;
            } else if (px != second) {
                /* issue #74: a third colour settles the classification
                 * completely (not solid, not two-colour) -- nothing the
                 * remaining pixels could say changes the subenc choice,
                 * so stop scanning them. */
                two_colour = 0;
                goto classified;
            }
        }
    }
classified:

    if (solid) {
        out[n++] = RFB_HEXTILE_BACKGROUND_SPEC;
        rfb_pixfmt_pack_pixel(rfb_pixfmt_convert_pixel(bg, dst), dst, out + n);
        n += bytespp;
        return n;
    }

    {
        uint8_t subenc = RFB_HEXTILE_BACKGROUND_SPEC | RFB_HEXTILE_ANY_SUBRECTS;
        size_t count_pos;

        if (two_colour)
            subenc |= RFB_HEXTILE_FOREGROUND_SPEC;
        else
            subenc |= RFB_HEXTILE_SUBRECTS_COLOURED;
        out[n++] = subenc;

        rfb_pixfmt_pack_pixel(rfb_pixfmt_convert_pixel(bg, dst), dst, out + n);
        n += bytespp;
        if (two_colour) {
            rfb_pixfmt_pack_pixel(rfb_pixfmt_convert_pixel(second, dst), dst, out + n);
            n += bytespp;
        }
        /* num-subrects: position known now, value known only after the
         * emit pass -- backpatched below (issue #74, replacing the old
         * separate hex_count_runs pass over the whole tile). */
        count_pos = n++;
        n += hex_emit_runs(out + n, snapshot, tw, th, bg, !two_colour, dst,
                           &run_count);
        out[count_pos] = (uint8_t)run_count;
    }
    return n;
}

size_t rfb_encode_hextile(uint8_t *out, const uint8_t *fb, size_t stride,
                          uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                          const rfb_pixfmt *dst)
{
    size_t n = rfb_write_rect_header(out, x, y, w, h, RFB_ENC_HEXTILE);
    uint16_t tiles_x = (uint16_t)((w + RFB_HEXTILE_TILE_SIZE - 1) / RFB_HEXTILE_TILE_SIZE);
    uint16_t tiles_y = (uint16_t)((h + RFB_HEXTILE_TILE_SIZE - 1) / RFB_HEXTILE_TILE_SIZE);
    uint16_t ty, tx;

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

            n += hex_encode_tile(out + n, fb, stride, tile_x, tile_y, tile_w, tile_h, dst);
        }
    }
    return n;
}
