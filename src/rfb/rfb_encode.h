/*
 * rfb_encode.h -- rectangle encoders for FramebufferUpdate messages.
 *
 * Phase 1 ships Raw only. CopyRect and RRE are synthesis targets for the
 * card's accelerated ops (Phase 2); Hextile/ZRLE follow in Phase 3. All
 * encoders are pure functions over (framebuffer, stride) so they run and
 * unit-test on the host.
 */
#ifndef AMIRFB_RFB_ENCODE_H
#define AMIRFB_RFB_ENCODE_H

#include "rfb_types.h"
#include "rfb_pixfmt.h"

/* FramebufferUpdate message header: type, pad, number-of-rectangles.
 * Writes 4 bytes, returns 4. */
size_t rfb_write_update_header(uint8_t *out, uint16_t nrects);

/* Rectangle header (x, y, w, h, encoding). Writes 12 bytes, returns 12. */
size_t rfb_write_rect_header(uint8_t *out, uint16_t x, uint16_t y,
                             uint16_t w, uint16_t h, int32_t encoding);

/* Raw-encode one rectangle from a framebuffer.
 *   fb        base of the (shadow) framebuffer
 *   stride    bytes per framebuffer row
 *   bytespp   bytes per pixel
 * Writes header + w*h*bytespp payload into out; returns total bytes.
 * The caller sizes out accordingly (RFB_RECT_HEADER_LEN + w*h*bytespp). */
size_t rfb_encode_raw(uint8_t *out, const uint8_t *fb, size_t stride,
                      uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                      size_t bytespp);

/* CopyRect: rectangle whose content is copied from (src_x, src_y).
 * Header + 4 bytes payload; returns total bytes. */
size_t rfb_encode_copyrect(uint8_t *out, uint16_t x, uint16_t y,
                           uint16_t w, uint16_t h,
                           uint16_t src_x, uint16_t src_y);

/* RRE (RFC 6143 §7.7.2), specialised to zero subrectangles -- exactly
 * the shape a solid FillRect synthesises to: a background pixel value
 * and no exception subrects, which RFB's decoder renders as "fill this
 * rect with this colour". `color` must already be in dst's target
 * format (see rfb_pixfmt_convert_pixel) -- this only handles the RRE
 * framing and endianness-correct packing, not colour conversion.
 * Header + 4 (num-subrects=0) + bytespp payload; returns total bytes. */
size_t rfb_encode_rre_solid(uint8_t *out, uint16_t x, uint16_t y,
                            uint16_t w, uint16_t h, uint32_t color,
                            const rfb_pixfmt *dst);

/* Cursor pseudo-encoding (RFC 6143 §7.7.2, encoding -239): tells the
 * client to render a cursor bitmap locally at whatever position it's
 * already tracking pointer input from, rather than the server pushing
 * pixels into the framebuffer at the pointer's location. x/y in the
 * rect header are the cursor's hotspot, not a framebuffer position.
 *
 * `mask` is the validity bitmask in its exact wire form: one bit per
 * pixel, most-significant-bit first within each row, each row padded
 * to a whole byte (ceil(w/8) bytes/row, ceil(w/8)*h bytes total) -- a
 * set bit marks that pixel opaque (painted from `pixels`) and a clear
 * bit transparent. Passing the mask already in wire form (rather than
 * one byte per pixel) means it doubles as the trailing payload with no
 * repacking.
 *
 * `pixels` is one value per pixel, row-major (w*h entries), already in
 * dst's wire pixel format (see rfb_pixfmt_convert_pixel) -- a real
 * Amiga pointer sprite is multi-colour, not a single foreground colour,
 * so unlike rfb_encode_rre_solid's single `color` this takes a full
 * per-pixel array. Transparent pixels' array entries are never read.
 *
 * Header + w*h*bytespp(dst) pixel data + ceil(w/8)*h mask bytes;
 * returns total bytes. Caller sizes `out` accordingly. */
size_t rfb_encode_cursor(uint8_t *out, uint16_t hotspot_x, uint16_t hotspot_y,
                         uint16_t w, uint16_t h, const uint8_t *mask,
                         const uint32_t *pixels, const rfb_pixfmt *dst);

/* Hextile (RFC 6143 §7.7.4): the workhorse tiled encoding for arbitrary
 * dirty regions (issue #9) -- unlike the other encoders here, this reads
 * directly from the native shadow framebuffer and converts internally
 * (rfb_pixfmt_convert_pixel/rfb_pixfmt_pack_pixel) per distinct colour
 * it finds, the same shape as amirfb_send_shadow_rect's Raw path, since
 * this is meant as a smarter alternative for that same GENERIC/PALETTE
 * re-encode case -- not a single externally-known colour like FillRect's
 * RRE synthesis.
 *
 * Tiles the rect into 16x16 blocks (RFB_HEXTILE_TILE_SIZE), row-major,
 * no per-tile position (implicit from raster order). Each tile is
 * whichever of these is valid and cheapest to determine:
 *   - solid: BackgroundSpecified only, no subrects.
 *   - <=2 colours: BackgroundSpecified + ForegroundSpecified + AnySubrects,
 *     one subrect per same-colour horizontal run (uncoloured -- all runs
 *     are the one foreground colour).
 *   - >2 colours: BackgroundSpecified + AnySubrects + SubrectsColoured,
 *     one subrect per run, each carrying its own colour.
 *   - Raw: when the subrects would take more bytes than the pixels
 *     themselves (photos, dithering, dense text at a low client bpp).
 * The subrect count always fits its byte: a 16x16 tile is at most 256
 * pixels, and the tile's own top-left pixel always counts as background by
 * definition, so at most 255 pixels can be non-background.
 *
 * Deliberately NOT stateful across tiles (always resends background/
 * foreground even unchanged from the previous tile, per spec's own
 * "MAY assume unchanged" wording being optional, not mandatory) --
 * simpler and still fully spec-compliant, just less compact than the
 * theoretical best case; a possible future optimisation, not a
 * correctness requirement.
 *
 * Background is the tile's top-left pixel (O(1)), not a computed
 * statistical mode -- correctness never depends on optimal background
 * choice, and each tile does at most three O(tile_w*tile_h) passes
 * (snapshot, classification -- which exits early the moment a third
 * colour settles it -- and the run-emit pass, whose count byte is
 * backpatched rather than paying a fourth counting pass; issue #74),
 * never the O(n^2) an actual mode computation would cost, keeping this
 * cheap enough for real 68030-class hardware (this issue's own stated
 * concern: measure cost, fall back to Raw+RRE+CopyRect if too heavy).
 *
 * Solid tiles, the bulk of a typical desktop, skip even that: a longword
 * compare over the tile finds them before any snapshot is taken.
 *
 * No tile comes out longer than its Raw form, 1 + tile_w*tile_h*bytespp(dst)
 * bytes, but `out` needs more room than that: subrects are written there
 * before they turn out to be too long. Caller sizes it for header +
 * tiles_across*tiles_down * (2 + bytespp(dst) + 255*(bytespp(dst)+2)), the
 * >2-colour/255-runs case. Returns total bytes written. */
#define RFB_HEXTILE_TILE_SIZE 16

size_t rfb_encode_hextile(uint8_t *out, const uint8_t *fb, size_t stride,
                          uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                          const rfb_pixfmt *dst);

/* rfb_encode_hextile for a 1-byte/pixel CLUT framebuffer: `lut` maps each
 * pen to dst's format and must have been built for this same dst by
 * rfb_pixfmt_build_clut_lut. Same output format and worst case. */
size_t rfb_encode_hextile_clut(uint8_t *out, const uint8_t *fb, size_t stride,
                               uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                               const rfb_pixfmt *dst, const uint32_t lut[256]);

/* Non-zero if every pixel of a non-empty framebuffer rect is the same
 * native value, stored in *colour. May answer 0 for a solid rect whose
 * rows aren't whole longwords. */
int rfb_rect_is_solid(const uint8_t *fb, size_t stride,
                      uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                      int is_clut, uint16_t *colour);

/* ExtendedDesktopSize pseudo-encoding (issue #13; TigerVNC/RealVNC
 * extension, not RFC 6143 itself -- see rfb_proto.h). Single-screen only
 * (this driver never presents more than one Amiga screen): the rect
 * header's x/y fields are repurposed as number-of-screens/status per the
 * extension's own wire format, not a real position. Payload is a
 * number-of-screens byte + 3 padding bytes, then one 16-byte screen
 * entry (id=0, x=0, y=0, width, height, flags=0).
 * Header(12) + 4 + 16 = 32 bytes; caller sizes `out` accordingly
 * (RFB_EXT_DESKTOP_SIZE_LEN). Returns total bytes written (always 32). */
#define RFB_EXT_DESKTOP_SCREEN_LEN 16
#define RFB_EXT_DESKTOP_SIZE_LEN  (RFB_RECT_HEADER_LEN + 4 + RFB_EXT_DESKTOP_SCREEN_LEN)

size_t rfb_encode_ext_desktop_size(uint8_t *out, uint16_t status,
                                   uint16_t w, uint16_t h);

#endif /* AMIRFB_RFB_ENCODE_H */
