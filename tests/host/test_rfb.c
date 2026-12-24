/*
 * Host unit tests for the portable RFB core. No Amiga, no emulator.
 * Build & run: make test
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../../src/rfb/rfb_proto.h"
#include "../../src/rfb/rfb_pixfmt.h"
#include "../../src/rfb/rfb_encode.h"

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        failures++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

static void test_wire_helpers(void)
{
    uint8_t buf[4];
    rfb_put_u16(buf, 0x1234);
    CHECK(buf[0] == 0x12 && buf[1] == 0x34);
    CHECK(rfb_get_u16(buf) == 0x1234);

    rfb_put_u32(buf, 0xDEADBEEF);
    CHECK(buf[0] == 0xDE && buf[1] == 0xAD && buf[2] == 0xBE && buf[3] == 0xEF);
    CHECK(rfb_get_u32(buf) == 0xDEADBEEF);

    rfb_put_s32(buf, RFB_ENC_PSEUDO_CURSOR); /* -239 */
    CHECK(rfb_get_u32(buf) == 0xFFFFFF11u);
}

static void test_pixfmt_serialise(void)
{
    rfb_pixfmt pf, back;
    uint8_t wire[RFB_PIXEL_FORMAT_LEN];

    rfb_pixfmt_r5g6b5(&pf);
    CHECK(rfb_pixfmt_write(&pf, wire) == RFB_PIXEL_FORMAT_LEN);
    CHECK(wire[0] == 16);            /* bpp */
    CHECK(wire[2] == 1);             /* big-endian */
    CHECK(wire[3] == 1);             /* true-colour */
    CHECK(rfb_get_u16(wire + 6) == 63);  /* green max */
    CHECK(wire[10] == 11);           /* red shift */
    CHECK(wire[13] == 0 && wire[14] == 0 && wire[15] == 0); /* padding */

    CHECK(rfb_pixfmt_read(&back, wire) == 0);
    CHECK(memcmp(&back, &pf, sizeof(pf)) == 0);
    CHECK(rfb_pixfmt_bytespp(&pf) == 2);

    wire[0] = 24; /* 24bpp is not a legal RFB wire format */
    CHECK(rfb_pixfmt_read(&back, wire) == -1);
}

static void test_pixfmt_convert(void)
{
    rfb_pixfmt native, a8r8g8b8, little16;
    uint8_t row[8];

    rfb_pixfmt_r5g6b5(&native);
    CHECK(rfb_pixfmt_is_r5g6b5(&native));

    rfb_pixfmt_a8r8g8b8(&a8r8g8b8);
    CHECK(!rfb_pixfmt_is_r5g6b5(&a8r8g8b8));

    /* White (all channels maxed in R5G6B5) -> white in any true-colour target. */
    CHECK(rfb_pixfmt_convert_pixel(0xFFFF, &a8r8g8b8) == 0x00FFFFFFu);
    /* Black -> black. */
    CHECK(rfb_pixfmt_convert_pixel(0x0000, &a8r8g8b8) == 0u);
    /* Pure red (r5=31,g6=0,b5=0) -> red channel maxed, others zero, shifted to bits 16-23. */
    CHECK(rfb_pixfmt_convert_pixel(0xF800, &a8r8g8b8) == (255u << 16));

    /* Row conversion, big-endian 32bpp target: two pixels, white then black. */
    {
        uint8_t src[4];
        rfb_put_u16(src, 0xFFFF);
        rfb_put_u16(src + 2, 0x0000);
        rfb_pixfmt_convert_row(src, 2, &a8r8g8b8, row);
        CHECK(rfb_get_u32(row) == 0x00FFFFFFu);
        CHECK(rfb_get_u32(row + 4) == 0u);
    }

    /* Same, but little-endian target: byte order should reverse. */
    little16 = native;
    little16.big_endian = 0;
    CHECK(!rfb_pixfmt_is_r5g6b5(&little16)); /* endianness differs from native */
    {
        uint8_t src[2];
        rfb_put_u16(src, 0xFFFF);
        rfb_pixfmt_convert_row(src, 1, &little16, row);
        CHECK(row[0] == 0xFF && row[1] == 0xFF); /* white round-trips regardless of order */
    }
}

/* issue #66 follow-up: rfb_pixfmt_convert_pixel() caches a per-channel
 * lookup table keyed on the target format's red/green/blue_max (to avoid
 * a division per pixel -- see the comment at its definition). This
 * exercises that cache across repeated format switches to catch a stale-
 * cache bug that a single-format test (test_pixfmt_convert above) can't:
 * alternating between two different formats must give each its own
 * correct answer every time, not whatever the OTHER format's cached
 * table happens to contain. */
static void test_pixfmt_convert_cache_across_format_switches(void)
{
    rfb_pixfmt a8r8g8b8, rgb555;

    rfb_pixfmt_a8r8g8b8(&a8r8g8b8);

    /* A second true-colour format with DIFFERENT channel maxes (5-bit
     * channels, not 8-bit) so its lookup table's values genuinely differ
     * from a8r8g8b8's -- a bug that only clears the cache's "valid" flag
     * without checking the max fields would still pass a test that only
     * ever used one non-native format. */
    memset(&rgb555, 0, sizeof(rgb555));
    rgb555.bits_per_pixel = 16;
    rgb555.depth = 15;
    rgb555.true_colour = 1;
    rgb555.red_max = 31; rgb555.green_max = 31; rgb555.blue_max = 31;
    rgb555.red_shift = 10; rgb555.green_shift = 5; rgb555.blue_shift = 0;

    /* Pure red, alternating target format several times: each call must
     * see ITS OWN format's correct scaled value, never a stale one left
     * over from the previous call's cache rebuild. */
    CHECK(rfb_pixfmt_convert_pixel(0xF800, &a8r8g8b8) == (255u << 16));
    CHECK(rfb_pixfmt_convert_pixel(0xF800, &rgb555)   == (31u << 10));
    CHECK(rfb_pixfmt_convert_pixel(0xF800, &a8r8g8b8) == (255u << 16));
    CHECK(rfb_pixfmt_convert_pixel(0xF800, &rgb555)   == (31u << 10));

    /* Same red/green/blue_max as a8r8g8b8 but different shifts (e.g. a
     * client that wants ABGR instead of ARGB byte order) -- since issue
     * #76 the shifts are BAKED into the cached table (per-pixel work is
     * three loads and two ORs, no variable shifts), so shifts are part
     * of the cache key and this MUST trigger a rebuild: each format has
     * to get its own correctly-shifted values, alternating or not. */
    {
        rfb_pixfmt abgr = a8r8g8b8;
        abgr.red_shift = 0; abgr.blue_shift = 16;
        CHECK(rfb_pixfmt_convert_pixel(0xF800, &a8r8g8b8) == (255u << 16));
        CHECK(rfb_pixfmt_convert_pixel(0xF800, &abgr)     == (255u << 0));
    }
}

/* issue #76: rfb_pixfmt_convert_row's per-format specialised loops (and
 * the shift-baked LUT behind them) must agree byte-exactly with the
 * per-pixel reference path (rfb_pixfmt_convert_pixel + pack_pixel) for
 * every bpp/endianness/shift-layout combination -- including cache
 * invalidation when only the SHIFTS change between formats (RGB then
 * BGR at identical maxes), which the shift-baking made part of the LUT
 * identity. */
static void test_convert_row_specialised(void)
{
    uint8_t src[257 * 2];
    uint8_t want[257 * 4], got[257 * 4];
    rfb_pixfmt fmts[5];
    size_t f, i;

    /* Source pixels covering all five-bit/six-bit channel patterns. */
    for (i = 0; i < 257; i++)
        rfb_put_u16(src + i * 2, (uint16_t)(i * 251));

    rfb_pixfmt_a8r8g8b8(&fmts[0]);          /* 32bpp BE RGB */

    rfb_pixfmt_a8r8g8b8(&fmts[1]);          /* 32bpp BE BGR: same maxes,
                                             * different shifts -- exercises
                                             * shift-aware invalidation */
    fmts[1].red_shift = 0; fmts[1].blue_shift = 16;

    rfb_pixfmt_a8r8g8b8(&fmts[2]);          /* 32bpp LE RGB */
    fmts[2].big_endian = 0;

    memset(&fmts[3], 0, sizeof(fmts[3]));   /* 16bpp LE R5G6B5 */
    fmts[3].bits_per_pixel = 16; fmts[3].depth = 16; fmts[3].true_colour = 1;
    fmts[3].red_max = 31; fmts[3].green_max = 63; fmts[3].blue_max = 31;
    fmts[3].red_shift = 11; fmts[3].green_shift = 5; fmts[3].blue_shift = 0;

    memset(&fmts[4], 0, sizeof(fmts[4]));   /* 8bpp BGR233-ish */
    fmts[4].bits_per_pixel = 8; fmts[4].depth = 8; fmts[4].true_colour = 1;
    fmts[4].red_max = 7; fmts[4].green_max = 7; fmts[4].blue_max = 3;
    fmts[4].red_shift = 0; fmts[4].green_shift = 3; fmts[4].blue_shift = 6;

    for (f = 0; f < 5; f++) {
        size_t bytespp = rfb_pixfmt_bytespp(&fmts[f]);

        for (i = 0; i < 257; i++)
            rfb_pixfmt_pack_pixel(
                rfb_pixfmt_convert_pixel(rfb_get_u16(src + i * 2), &fmts[f]),
                &fmts[f], want + i * bytespp);

        rfb_pixfmt_convert_row(src, 257, &fmts[f], got);
        CHECK(memcmp(got, want, 257 * bytespp) == 0);
    }

    /* Rows are converted a pair at a time, reusing a repeated pair: every
     * short length, over runs that start and end anywhere in a pair. */
    for (i = 0; i < 257; i++)
        rfb_put_u16(src + i * 2, (i / 3) % 4 == 0 ? 0xF81F : (i / 5) & 1 ? 0x1234 : 0xFFFF);
    for (f = 0; f < 5; f++) {
        size_t bytespp = rfb_pixfmt_bytespp(&fmts[f]);
        size_t n;

        for (i = 0; i < 257; i++)
            rfb_pixfmt_pack_pixel(
                rfb_pixfmt_convert_pixel(rfb_get_u16(src + i * 2), &fmts[f]),
                &fmts[f], want + i * bytespp);

        for (n = 0; n <= 40; n++) {
            memset(got, 0xA5, sizeof(got));
            rfb_pixfmt_convert_row(src + 2, n, &fmts[f], got);
            CHECK(memcmp(got, want + bytespp, n * bytespp) == 0);
            CHECK(got[n * bytespp] == 0xA5);
        }
    }
}

static void test_clut_convert(void)
{
    rfb_pixfmt a8r8g8b8, clut8;
    uint8_t clut[256][3];

    memset(clut, 0, sizeof(clut));
    clut[0][0] = 0;   clut[0][1] = 0;   clut[0][2] = 0;     /* index 0: black */
    clut[1][0] = 255; clut[1][1] = 255; clut[1][2] = 255;   /* index 1: white */
    clut[2][0] = 255; clut[2][1] = 0;   clut[2][2] = 0;     /* index 2: red */

    rfb_pixfmt_a8r8g8b8(&a8r8g8b8);
    CHECK(rfb_pixfmt_convert_clut_pixel(0, clut, &a8r8g8b8) == 0u);
    CHECK(rfb_pixfmt_convert_clut_pixel(1, clut, &a8r8g8b8) == 0x00FFFFFFu);
    CHECK(rfb_pixfmt_convert_clut_pixel(2, clut, &a8r8g8b8) == (255u << 16));

    /* A client that itself negotiated a colour-map format (true_colour==0)
     * is unsupported (issue #11's own scoping) -- same "convert to 0"
     * convention as rfb_pixfmt_convert_pixel for that case. */
    rfb_pixfmt_clut8(&clut8);
    CHECK(rfb_pixfmt_convert_clut_pixel(1, clut, &clut8) == 0u);
}

/* issue #71: the precomputed CLUT LUT and its hoisted-dispatch row
 * converter must agree exactly with the per-pixel reference path
 * (rfb_pixfmt_convert_clut_pixel + rfb_pixfmt_pack_pixel) for every
 * palette entry and every bpp/endianness combination a client can
 * negotiate. */
static void test_clut_lut(void)
{
    uint8_t clut[256][3];
    uint32_t lut[256];
    uint8_t src[256];
    /* Reference vs LUT output for a full 256-index row at worst-case
     * 4 bytes/pixel. */
    uint8_t want[256 * 4], got[256 * 4];
    rfb_pixfmt fmts[3];
    size_t f, i;

    /* A palette exercising all channel values, not just endpoints. */
    for (i = 0; i < 256; i++) {
        clut[i][0] = (uint8_t)i;
        clut[i][1] = (uint8_t)(255 - i);
        clut[i][2] = (uint8_t)(i ^ 0x5A);
        src[i] = (uint8_t)i;
    }

    rfb_pixfmt_a8r8g8b8(&fmts[0]);          /* 32bpp big-endian */

    rfb_pixfmt_a8r8g8b8(&fmts[1]);          /* 32bpp little-endian */
    fmts[1].big_endian = 0;

    memset(&fmts[2], 0, sizeof(fmts[2]));   /* 16bpp little-endian R5G6B5 */
    fmts[2].bits_per_pixel = 16;
    fmts[2].depth = 16;
    fmts[2].true_colour = 1;
    fmts[2].red_max = 31; fmts[2].green_max = 63; fmts[2].blue_max = 31;
    fmts[2].red_shift = 11; fmts[2].green_shift = 5; fmts[2].blue_shift = 0;

    for (f = 0; f < 3; f++) {
        size_t bytespp = rfb_pixfmt_bytespp(&fmts[f]);

        rfb_pixfmt_build_clut_lut(clut, &fmts[f], lut);
        for (i = 0; i < 256; i++) {
            uint32_t v = rfb_pixfmt_convert_clut_pixel((uint8_t)i, clut, &fmts[f]);
            CHECK(rfb_pixfmt_wire_order(lut[i], &fmts[f]) == v);
            rfb_pixfmt_pack_pixel(v, &fmts[f], want + i * bytespp);
        }

        rfb_pixfmt_convert_clut_row(src, 256, &fmts[f], lut, got);
        CHECK(memcmp(got, want, 256 * bytespp) == 0);
    }
}

static void test_server_init(void)
{
    rfb_pixfmt pf;
    uint8_t msg[64];
    static const char name[] = "AmiRFB";
    size_t n;

    rfb_pixfmt_r5g6b5(&pf);
    n = rfb_write_server_init(msg, 800, 600, &pf, name, sizeof(name) - 1);
    CHECK(n == RFB_SERVER_INIT_FIXED_LEN + 6);
    CHECK(rfb_get_u16(msg + 0) == 800);
    CHECK(rfb_get_u16(msg + 2) == 600);
    CHECK(rfb_get_u32(msg + 4 + RFB_PIXEL_FORMAT_LEN) == 6);
    CHECK(memcmp(msg + RFB_SERVER_INIT_FIXED_LEN, "AmiRFB", 6) == 0);
}

static void test_raw_encode(void)
{
    /* 4x3 fb of 16-bit pixels with an oversized stride (16 bytes/row) to
     * prove the encoder honours stride, not width. */
    uint8_t fb[3 * 16];
    uint8_t out[RFB_RECT_HEADER_LEN + 2 * 2 * 2];
    size_t n, i;

    for (i = 0; i < sizeof(fb); i++)
        fb[i] = (uint8_t)i;

    /* 2x2 rect at (1,1), bytespp 2 */
    n = rfb_encode_raw(out, fb, 16, 1, 1, 2, 2, 2);
    CHECK(n == RFB_RECT_HEADER_LEN + 8);
    CHECK(rfb_get_u16(out + 0) == 1);   /* x */
    CHECK(rfb_get_u16(out + 4) == 2);   /* w */
    CHECK((int32_t)rfb_get_u32(out + 8) == RFB_ENC_RAW);
    /* row 1 starts at fb[16], pixel x=1 at +2 => bytes 18,19,20,21 */
    CHECK(out[12] == 18 && out[13] == 19 && out[14] == 20 && out[15] == 21);
    /* row 2 => bytes 34..37 */
    CHECK(out[16] == 34 && out[17] == 35 && out[18] == 36 && out[19] == 37);
}

static void test_copyrect_and_update_header(void)
{
    uint8_t out[RFB_RECT_HEADER_LEN + 4];
    uint8_t hdr[4];

    CHECK(rfb_write_update_header(hdr, 3) == 4);
    CHECK(hdr[0] == RFB_MSG_FRAMEBUFFER_UPDATE);
    CHECK(rfb_get_u16(hdr + 2) == 3);

    CHECK(rfb_encode_copyrect(out, 10, 20, 30, 40, 5, 6) ==
          RFB_RECT_HEADER_LEN + 4);
    CHECK((int32_t)rfb_get_u32(out + 8) == RFB_ENC_COPYRECT);
    CHECK(rfb_get_u16(out + 12) == 5 && rfb_get_u16(out + 14) == 6);
}

static void test_rre_solid_encode(void)
{
    rfb_pixfmt a8r8g8b8, little16;
    uint8_t out[RFB_RECT_HEADER_LEN + 4 + 4];
    size_t n;

    /* Native 16bpp target: colour is already a packed R5G6B5 value,
     * written big-endian, 2 bytes/pixel. */
    {
        rfb_pixfmt native;
        rfb_pixfmt_r5g6b5(&native);
        n = rfb_encode_rre_solid(out, 10, 20, 30, 40, 0xF800, &native);
        CHECK(n == RFB_RECT_HEADER_LEN + 4 + 2);
        CHECK(rfb_get_u16(out + 0) == 10 && rfb_get_u16(out + 4) == 30); /* x, w */
        CHECK((int32_t)rfb_get_u32(out + 8) == RFB_ENC_RRE);
        CHECK(rfb_get_u32(out + RFB_RECT_HEADER_LEN) == 0); /* num-subrects */
        CHECK(rfb_get_u16(out + RFB_RECT_HEADER_LEN + 4) == 0xF800);
    }

    /* 32bpp big-endian target. */
    rfb_pixfmt_a8r8g8b8(&a8r8g8b8);
    n = rfb_encode_rre_solid(out, 0, 0, 5, 5, 0x00FF0000u, &a8r8g8b8);
    CHECK(n == RFB_RECT_HEADER_LEN + 4 + 4);
    CHECK(rfb_get_u32(out + RFB_RECT_HEADER_LEN) == 0);
    CHECK(rfb_get_u32(out + RFB_RECT_HEADER_LEN + 4) == 0x00FF0000u);

    /* Little-endian 16bpp target: byte order should reverse. */
    rfb_pixfmt_r5g6b5(&little16);
    little16.big_endian = 0;
    n = rfb_encode_rre_solid(out, 0, 0, 1, 1, 0x1234, &little16);
    CHECK(n == RFB_RECT_HEADER_LEN + 4 + 2);
    CHECK(out[RFB_RECT_HEADER_LEN + 4] == 0x34 && out[RFB_RECT_HEADER_LEN + 5] == 0x12);
}

static void test_cursor_encode(void)
{
    rfb_pixfmt native, a8r8g8b8;
    rfb_pixfmt_r5g6b5(&native);

    /* 2x2, native 16bpp: top-left and bottom-right pixels opaque, the
     * other two transparent. Row bytes: 1 (ceil(2/8)), MSB = column 0. */
    {
        uint8_t mask[2] = { 0x80 /* 10...... */, 0x40 /* 01...... */ };
        uint32_t pixels[4] = { 0xF800, 0xF800, 0xF800, 0xF800 };
        uint8_t out[RFB_RECT_HEADER_LEN + 2 * 2 * 2 + 2];
        size_t n = rfb_encode_cursor(out, 3, 4, 2, 2, mask, pixels, &native);

        CHECK(n == sizeof(out));
        CHECK(rfb_get_u16(out + 0) == 3 && rfb_get_u16(out + 2) == 4); /* hotspot x,y */
        CHECK(rfb_get_u16(out + 4) == 2 && rfb_get_u16(out + 6) == 2); /* w,h */
        CHECK((int32_t)rfb_get_u32(out + 8) == RFB_ENC_PSEUDO_CURSOR);

        /* Pixel data: row-major, 2 bytes/pixel. */
        CHECK(rfb_get_u16(out + RFB_RECT_HEADER_LEN + 0) == 0xF800); /* (0,0) opaque */
        CHECK(rfb_get_u16(out + RFB_RECT_HEADER_LEN + 2) == 0x0000); /* (1,0) transparent */
        CHECK(rfb_get_u16(out + RFB_RECT_HEADER_LEN + 4) == 0x0000); /* (0,1) transparent */
        CHECK(rfb_get_u16(out + RFB_RECT_HEADER_LEN + 6) == 0xF800); /* (1,1) opaque */

        /* Mask bytes pass through verbatim as the trailing payload. */
        CHECK(out[RFB_RECT_HEADER_LEN + 8] == 0x80);
        CHECK(out[RFB_RECT_HEADER_LEN + 9] == 0x40);
    }

    /* Width 10 (not a multiple of 8): 2 mask bytes/row, exercising the
     * col/8 + 7-(col%8) bit addressing across a byte boundary. All 10
     * columns opaque in row 0 -- top byte all-ones, second byte's
     * top 2 bits set (columns 8,9), bottom 6 bits unused/zero. */
    {
        uint8_t mask[2] = { 0xFF, 0xC0 };
        uint32_t pixels[10] = { 0x1234, 0x1234, 0x1234, 0x1234, 0x1234,
                                0x1234, 0x1234, 0x1234, 0x1234, 0x1234 };
        uint8_t out[RFB_RECT_HEADER_LEN + 10 * 1 * 2 + 2];
        size_t n = rfb_encode_cursor(out, 0, 0, 10, 1, mask, pixels, &native);
        int col;

        CHECK(n == sizeof(out));
        for (col = 0; col < 10; col++)
            CHECK(rfb_get_u16(out + RFB_RECT_HEADER_LEN + (size_t)col * 2) == 0x1234);
    }

    /* 32bpp big-endian target: fg colour packed per dst's format, same
     * as any other encoder. */
    rfb_pixfmt_a8r8g8b8(&a8r8g8b8);
    {
        uint8_t mask[1] = { 0x80 };
        uint32_t pixels[1] = { 0x00FF0000u };
        uint8_t out[RFB_RECT_HEADER_LEN + 1 * 1 * 4 + 1];
        size_t n = rfb_encode_cursor(out, 0, 0, 1, 1, mask, pixels, &a8r8g8b8);

        CHECK(n == sizeof(out));
        CHECK(rfb_get_u32(out + RFB_RECT_HEADER_LEN) == 0x00FF0000u);
        CHECK(out[RFB_RECT_HEADER_LEN + 4] == 0x80); /* mask byte passed through */
    }
}

static void test_ext_desktop_size_encode(void)
{
    uint8_t out[RFB_EXT_DESKTOP_SIZE_LEN];
    size_t n = rfb_encode_ext_desktop_size(out, RFB_EXT_DESKTOP_STATUS_OK, 800, 600);

    CHECK(n == RFB_EXT_DESKTOP_SIZE_LEN);
    CHECK(rfb_get_u16(out + 0) == 1);                    /* x = number-of-screens */
    CHECK(rfb_get_u16(out + 2) == RFB_EXT_DESKTOP_STATUS_OK); /* y = status */
    CHECK(rfb_get_u16(out + 4) == 800 && rfb_get_u16(out + 6) == 600);
    CHECK((int32_t)rfb_get_u32(out + 8) == RFB_ENC_PSEUDO_EXT_DESKTOP_SIZE);

    CHECK(out[RFB_RECT_HEADER_LEN] == 1);                /* number-of-screens */
    CHECK(out[RFB_RECT_HEADER_LEN + 1] == 0 &&
          out[RFB_RECT_HEADER_LEN + 2] == 0 &&
          out[RFB_RECT_HEADER_LEN + 3] == 0);             /* padding */

    {
        const uint8_t *scr = out + RFB_RECT_HEADER_LEN + 4;
        CHECK(rfb_get_u32(scr) == 0);                    /* screen id */
        CHECK(rfb_get_u16(scr + 4) == 0 && rfb_get_u16(scr + 6) == 0); /* x, y */
        CHECK(rfb_get_u16(scr + 8) == 800 && rfb_get_u16(scr + 10) == 600);
        CHECK(rfb_get_u32(scr + 12) == 0);                /* flags */
    }

    n = rfb_encode_ext_desktop_size(out, RFB_EXT_DESKTOP_STATUS_PROHIBITED, 640, 480);
    CHECK(rfb_get_u16(out + 2) == RFB_EXT_DESKTOP_STATUS_PROHIBITED);
    CHECK(rfb_get_u16(out + 4) == 640 && rfb_get_u16(out + 6) == 480);
}

int main(void)
{
    test_wire_helpers();
    test_pixfmt_serialise();
    test_pixfmt_convert();
    test_pixfmt_convert_cache_across_format_switches();
    test_convert_row_specialised();
    test_clut_convert();
    test_clut_lut();
    test_server_init();
    test_raw_encode();
    test_copyrect_and_update_header();
    test_rre_solid_encode();
    test_cursor_encode();
    test_ext_desktop_size_encode();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all RFB host tests passed\n");
    return 0;
}
