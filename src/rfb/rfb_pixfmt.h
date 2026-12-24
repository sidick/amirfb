/*
 * rfb_pixfmt.h -- RFB PIXEL_FORMAT (RFC 6143 §7.4) construction and
 * serialisation, with constructors for the Amiga-native P96 formats we
 * advertise so the common case ships with zero per-pixel conversion.
 */
#ifndef AMIRFB_RFB_PIXFMT_H
#define AMIRFB_RFB_PIXFMT_H

#include "rfb_types.h"

typedef struct rfb_pixfmt {
    uint8_t  bits_per_pixel;   /* 8, 16 or 32 */
    uint8_t  depth;
    uint8_t  big_endian;       /* boolean */
    uint8_t  true_colour;      /* boolean; 0 => colour-map (CLUT) */
    uint16_t red_max, green_max, blue_max;
    uint8_t  red_shift, green_shift, blue_shift;
} rfb_pixfmt;

/* P96 RGBFB_R5G6B5 (big-endian 16-bit), the real-hardware default. */
void rfb_pixfmt_r5g6b5(rfb_pixfmt *pf);

/* P96 RGBFB_A8R8G8B8 (big-endian 32-bit). */
void rfb_pixfmt_a8r8g8b8(rfb_pixfmt *pf);

/* 8-bit CLUT screen: colour-map pixel format. */
void rfb_pixfmt_clut8(rfb_pixfmt *pf);

/* Serialise to the 16-byte wire form. Returns RFB_PIXEL_FORMAT_LEN. */
size_t rfb_pixfmt_write(const rfb_pixfmt *pf, uint8_t *out);

/* Parse from the wire (SetPixelFormat payload). Returns 0 on success,
 * -1 if the format is one we cannot serve (e.g. bpp not 8/16/32). */
int rfb_pixfmt_read(rfb_pixfmt *pf, const uint8_t *in);

/* Bytes per pixel for a format. */
size_t rfb_pixfmt_bytespp(const rfb_pixfmt *pf);

/* True if `pf` is wire-identical to the server's native R5G6B5 format
 * (including endianness) -- i.e. the raw framebuffer bytes can be sent
 * to the client as-is, with zero per-pixel conversion. */
int rfb_pixfmt_is_r5g6b5(const rfb_pixfmt *pf);

/* Convert one pixel from the server's native big-endian R5G6B5 (as
 * stored directly in the Amiga framebuffer) to an arbitrary
 * client-negotiated true-colour format, returned as a plain integer
 * (caller packs it per dst->bits_per_pixel/big_endian). CLUT targets
 * (true_colour == 0) are not supported and convert to 0. */
uint32_t rfb_pixfmt_convert_pixel(uint16_t src_r5g6b5, const rfb_pixfmt *dst);

/* A pixel value in "wire order" is one whose big-endian bytes are dst's
 * wire bytes: byte-swapped for a little-endian client, unchanged for a
 * big-endian one. Storing it is then one rfb_put_u16/u32 for every client.
 * The conversion is its own inverse. */
uint32_t rfb_pixfmt_wire_order(uint32_t v, const rfb_pixfmt *dst);

/* Store a wire-order pixel of `bytespp` bytes. Returns the next free byte. */
static inline uint8_t *rfb_pixfmt_put_wire(uint8_t *o, uint32_t wire,
                                           size_t bytespp)
{
    if (bytespp == 4)
        rfb_put_u32(o, wire);
    else if (bytespp == 2)
        rfb_put_u16(o, (uint16_t)wire);
    else
        *o = (uint8_t)wire;
    return o + bytespp;
}

/* rfb_pixfmt_convert_pixel for many pixels of one format, giving wire-order
 * values: call rfb_pixfmt_prepare(dst) once, then
 * rfb_pixfmt_convert_prepared() per pixel. rfb_pixfmt_convert_pixel
 * compares every field of dst with the format its tables were built for on
 * each call, which with real memory latency costs several times the
 * conversion itself. Any other conversion to a different format in between
 * needs a new prepare. */
typedef struct rfb_pixfmt_tables {
    uint32_t r[32], g[64], b[32];
} rfb_pixfmt_tables;
extern rfb_pixfmt_tables g_rfb_pixfmt_tables;   /* for the inline below only */

void rfb_pixfmt_prepare(const rfb_pixfmt *dst);

static inline uint32_t rfb_pixfmt_convert_prepared(uint16_t src_r5g6b5)
{
    return g_rfb_pixfmt_tables.r[src_r5g6b5 >> 11] |
           g_rfb_pixfmt_tables.g[(src_r5g6b5 >> 5) & 0x3Fu] |
           g_rfb_pixfmt_tables.b[src_r5g6b5 & 0x1Fu];
}

/* Pack an already-converted pixel value into dst's wire bytes (bpp and
 * endianness). o must hold rfb_pixfmt_bytespp(dst) bytes. Split out from
 * rfb_pixfmt_convert_pixel so callers that already have a target-format
 * value in hand (e.g. a solid fill colour for RRE) can skip the R5G6B5
 * conversion step entirely. */
void rfb_pixfmt_pack_pixel(uint32_t v, const rfb_pixfmt *dst, uint8_t *o);

/* Convert npixels of native big-endian R5G6B5 source (2 bytes/pixel) into
 * dst's wire format. out must hold npixels * rfb_pixfmt_bytespp(dst)
 * bytes. Safe to call with dst == a native R5G6B5 format too (though
 * rfb_pixfmt_is_r5g6b5() lets the caller skip this entirely then). */
void rfb_pixfmt_convert_row(const uint8_t *src, size_t npixels,
                            const rfb_pixfmt *dst, uint8_t *out);

/* issue #11: convert one CLUT-indexed source pixel to an arbitrary
 * client-negotiated true-colour format. `clut` is 256 R,G,B UBYTE
 * triples (already plain 0-255/channel -- see rfb_server.h's own
 * comment on AMIRFB_CLUT_ENTRIES), indexed by `index`. Always converts
 * to the client's true-colour format, never emits RFB's own
 * SetColourMapEntries message (a client that itself negotiated a
 * colour-map pixel format -- true_colour == 0 -- is not supported here,
 * same "not supported, convert to 0" convention as
 * rfb_pixfmt_convert_pixel for that case): a real Amiga colour cycle can
 * change what a given index displays as at any time, and re-deriving a
 * fresh SetColourMapEntries payload (plus tracking whether the client's
 * own map is still in sync) is meaningfully more machinery than this
 * increment's scope -- always-true-colour is correct for every client
 * regardless of what it declared, just not maximally bandwidth-efficient
 * for one that would've accepted a colour-map format directly. */
uint32_t rfb_pixfmt_convert_clut_pixel(uint8_t index, const uint8_t clut[][3],
                                       const rfb_pixfmt *dst);

/* issue #71: precompute all 256 possible rfb_pixfmt_convert_clut_pixel
 * results for one (palette, dst format) pair into `lut`, so per-pixel
 * CLUT conversion becomes a single table load instead of three 32-bit
 * divisions -- the same memoisation already applied to the R5G6B5 path
 * (see rebuild_pixfmt_lut in rfb_pixfmt.c), but keyed per palette, so
 * the CALLER owns invalidation (rebuild when the palette or the client
 * format changes) rather than this module guessing at it. Entries are in
 * wire order (see rfb_pixfmt_wire_order). */
void rfb_pixfmt_build_clut_lut(const uint8_t clut[][3], const rfb_pixfmt *dst,
                               uint32_t lut[256]);

/* issue #71: convert npixels of 1-byte CLUT-indexed source through a LUT
 * built by rfb_pixfmt_build_clut_lut for this same dst, packing into
 * dst's wire format. out must hold npixels * rfb_pixfmt_bytespp(dst)
 * bytes. The bpp/endianness dispatch happens once per call, not per
 * pixel -- the CLUT counterpart of rfb_pixfmt_convert_row. */
void rfb_pixfmt_convert_clut_row(const uint8_t *src, size_t npixels,
                                 const rfb_pixfmt *dst, const uint32_t lut[256],
                                 uint8_t *out);

/* ServerInit message (§7.3.2): width, height, server pixel format, name.
 * Writes into out (which must hold RFB_SERVER_INIT_FIXED_LEN + name_len)
 * and returns the total length. */
size_t rfb_write_server_init(uint8_t *out, uint16_t width, uint16_t height,
                             const rfb_pixfmt *pf,
                             const char *name, size_t name_len);

#endif /* AMIRFB_RFB_PIXFMT_H */
