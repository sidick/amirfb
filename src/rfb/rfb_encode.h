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

#endif /* AMIRFB_RFB_ENCODE_H */
