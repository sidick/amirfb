/*
 * rfb_splash.h -- the "AmiRFB is alive, no Amiga screen active" splash
 * (issue #62).
 *
 * Rendered by the RFB server in place of the (black, MEMF_CLEAR-zeroed)
 * shadow framebuffer whenever the board has never been drawn to since
 * load -- so a client that connects before any P96 screen has opened
 * sees a branded idle screen, not an ambiguous black one it can't
 * distinguish from a hang.
 *
 * Portable C99 (host + m68k), no OS includes. Rendered ONE ROW AT A TIME
 * rather than into a whole-frame buffer -- an 800x600 R5G6B5 splash
 * would be ~940KB of static BSS for a screen shown only while idle,
 * which isn't worth carrying; the content is a pure function of (x, y)
 * so streaming it costs nothing. Pixels are written big-endian R5G6B5,
 * byte-identical to what the real m68k shadow framebuffer holds, so the
 * server sends them through exactly the same path as real content.
 */
#ifndef AMIRFB_RFB_SPLASH_H
#define AMIRFB_RFB_SPLASH_H

#include "rfb_types.h"

/* Fill one scanline `y` (0..h-1) of a w x h splash into `out`, which must
 * hold w*2 bytes; written as big-endian R5G6B5 (native shadow-buffer
 * byte order). Safe for any w/h >= 1 (text that doesn't fit is clipped;
 * a tiny buffer just shows background). */
void rfb_splash_render_row(uint16_t y, uint16_t w, uint16_t h, uint8_t *out);

#endif /* AMIRFB_RFB_SPLASH_H */
