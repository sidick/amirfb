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

/* ServerInit message (§7.3.2): width, height, server pixel format, name.
 * Writes into out (which must hold RFB_SERVER_INIT_FIXED_LEN + name_len)
 * and returns the total length. */
size_t rfb_write_server_init(uint8_t *out, uint16_t width, uint16_t height,
                             const rfb_pixfmt *pf,
                             const char *name, size_t name_len);

#endif /* AMIRFB_RFB_PIXFMT_H */
