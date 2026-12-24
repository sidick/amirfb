/*
 * Host unit tests for the Hextile encoder (Phase 3, issue #9): tile
 * classification (solid/2-colour/multi-colour), edge clamping, and
 * pixel format conversion. No Amiga, no emulator, run via `make test`.
 *
 * Rather than hand-computing expected bytes (easy to get subtly wrong
 * in a way that matches an equally-wrong implementation), most tests
 * here decode the encoder's own output back into pixels via a small
 * test-only Hextile decoder and compare against the source framebuffer
 * directly -- catches off-by-one nibble packing, row/col swaps, etc.
 * that a hand-checked byte assertion could miss.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/rfb/rfb_encode.h"
#include "../../src/rfb/rfb_proto.h"
#include "../../src/rfb/rfb_pixfmt.h"

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        failures++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

/* Hextile subencoding bits, mirrored from rfb_encode.c for test-side
 * decoding/assertions (not part of the public API). */
#define HEX_RAW               0x01
#define HEX_BACKGROUND_SPEC   0x02
#define HEX_FOREGROUND_SPEC   0x04
#define HEX_ANY_SUBRECTS      0x08
#define HEX_SUBRECTS_COLOURED 0x10

static void set_px(uint8_t *fb, size_t stride, uint16_t x, uint16_t y, uint16_t v)
{
    uint8_t *p = fb + (size_t)y * stride + (size_t)x * 2;
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static uint16_t get_px(const uint8_t *fb, size_t stride, uint16_t x, uint16_t y)
{
    const uint8_t *p = fb + (size_t)y * stride + (size_t)x * 2;
    return (uint16_t)((p[0] << 8) | p[1]);
}

/* Test-only Hextile decoder for a native r5g6b5 destination (bytespp=2,
 * big-endian -- matches rfb_get_u16 directly, so no separate
 * endianness-aware unpacker is needed for these round-trip checks).
 * Returns bytes consumed (excluding the rect header). */
static size_t decode_hextile_native(const uint8_t *data, uint16_t w, uint16_t h,
                                    uint16_t *out)
{
    size_t pos = 0;
    uint16_t tiles_x = (uint16_t)((w + 15) / 16);
    uint16_t tiles_y = (uint16_t)((h + 15) / 16);
    uint16_t bg = 0, fg = 0;
    uint16_t ty, tx;

    for (ty = 0; ty < tiles_y; ty++) {
        uint16_t tile_y = (uint16_t)(ty * 16);
        uint16_t tile_h = 16;
        uint16_t r, c;
        if (tile_y + tile_h > h)
            tile_h = (uint16_t)(h - tile_y);

        for (tx = 0; tx < tiles_x; tx++) {
            uint16_t tile_x = (uint16_t)(tx * 16);
            uint16_t tile_w = 16;
            uint8_t subenc;
            if (tile_x + tile_w > w)
                tile_w = (uint16_t)(w - tile_x);

            subenc = data[pos++];

            if (subenc & HEX_RAW) {
                for (r = 0; r < tile_h; r++)
                    for (c = 0; c < tile_w; c++) {
                        uint16_t px = rfb_get_u16(data + pos);
                        pos += 2;
                        out[(tile_y + r) * w + (tile_x + c)] = px;
                    }
                continue;
            }

            if (subenc & HEX_BACKGROUND_SPEC) {
                bg = rfb_get_u16(data + pos);
                pos += 2;
            }
            for (r = 0; r < tile_h; r++)
                for (c = 0; c < tile_w; c++)
                    out[(tile_y + r) * w + (tile_x + c)] = bg;

            if (subenc & HEX_FOREGROUND_SPEC) {
                fg = rfb_get_u16(data + pos);
                pos += 2;
            }
            if (subenc & HEX_ANY_SUBRECTS) {
                uint8_t nsub = data[pos++];
                int i;
                for (i = 0; i < nsub; i++) {
                    uint16_t colour = fg;
                    uint8_t xy, wh;
                    uint16_t sx, sy, sw, sh;

                    if (subenc & HEX_SUBRECTS_COLOURED) {
                        colour = rfb_get_u16(data + pos);
                        pos += 2;
                    }
                    xy = data[pos++];
                    wh = data[pos++];
                    sx = (uint16_t)(xy >> 4);
                    sy = (uint16_t)(xy & 0xF);
                    sw = (uint16_t)((wh >> 4) + 1);
                    sh = (uint16_t)((wh & 0xF) + 1);
                    for (r = 0; r < sh; r++)
                        for (c = 0; c < sw; c++)
                            out[(tile_y + sy + r) * w + (tile_x + sx + c)] = colour;
                }
            }
        }
    }
    return pos;
}

/* Encodes fb (w*h, native r5g6b5) at (0,0), decodes it back, and checks
 * every pixel matches. Returns the encoded rect's total byte count (for
 * callers that also want to assert on size/subencoding). */
static size_t check_roundtrip(const uint8_t *fb, uint16_t w, uint16_t h, const char *label)
{
    rfb_pixfmt native;
    uint16_t tiles_x = (uint16_t)((w + 15) / 16);
    uint16_t tiles_y = (uint16_t)((h + 15) / 16);
    size_t cap = RFB_RECT_HEADER_LEN + (size_t)tiles_x * tiles_y * (2 + 2 + 255 * (2 + 2));
    uint8_t *out = malloc(cap);
    uint16_t *decoded = malloc((size_t)w * h * sizeof(uint16_t));
    size_t n, consumed;
    uint16_t x, y;
    int mismatches = 0;

    rfb_pixfmt_r5g6b5(&native);
    n = rfb_encode_hextile(out, fb, (size_t)w * 2, 0, 0, w, h, &native);
    CHECK(n <= cap);

    CHECK(rfb_get_u16(out + 0) == 0 && rfb_get_u16(out + 2) == 0);
    CHECK(rfb_get_u16(out + 4) == w && rfb_get_u16(out + 6) == h);
    CHECK((int32_t)rfb_get_u32(out + 8) == RFB_ENC_HEXTILE);

    consumed = decode_hextile_native(out + RFB_RECT_HEADER_LEN, w, h, decoded);
    CHECK(RFB_RECT_HEADER_LEN + consumed == n);

    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            if (decoded[y * w + x] != get_px(fb, (size_t)w * 2, x, y))
                mismatches++;
    if (mismatches)
        fprintf(stderr, "%s: %d pixel mismatch(es)\n", label, mismatches);
    CHECK(mismatches == 0);

    free(decoded);
    free(out);
    return n;
}

static void test_solid_tile(void)
{
    uint8_t fb[16 * 16 * 2];
    uint16_t x, y;
    size_t n;

    for (y = 0; y < 16; y++)
        for (x = 0; x < 16; x++)
            set_px(fb, 32, x, y, 0x1234);

    n = check_roundtrip(fb, 16, 16, "solid");
    /* Cheapest possible encoding: header + 1 subencoding byte + 2-byte
     * background colour, nothing else. */
    CHECK(n == RFB_RECT_HEADER_LEN + 1 + 2);
}

/* A tile whose rows aren't whole longwords can't take the longword solid
 * check, but still has to come out as background only. */
static void test_solid_narrow_tile(void)
{
    uint8_t fb[5 * 7 * 2];
    uint16_t x, y;

    for (y = 0; y < 7; y++)
        for (x = 0; x < 5; x++)
            set_px(fb, 10, x, y, 0x1234);

    CHECK(check_roundtrip(fb, 5, 7, "solid-narrow") == RFB_RECT_HEADER_LEN + 1 + 2);
}

/* The encoder writes runs as two-colour until it meets a third colour,
 * then rewrites them: try that at every position in the tile, with more
 * and more runs already written. */
static void test_late_third_colour(void)
{
    uint8_t fb[16 * 16 * 2];
    uint16_t x, y, at;

    for (at = 1; at < 256; at++) {
        for (y = 0; y < 16; y++)
            for (x = 0; x < 16; x++)
                set_px(fb, 32, x, y,
                       (y * 16 + x) == at ? (uint16_t)0x07E0
                       : ((x + y * 3) % 7 == 1) ? (uint16_t)0xF800 : (uint16_t)0x001F);
        check_roundtrip(fb, 16, 16, "late-third-colour");
    }
}

static void test_two_colour_subencoding(void)
{
    uint8_t fb[16 * 16 * 2];
    rfb_pixfmt native;
    uint8_t out[RFB_RECT_HEADER_LEN + 1 + 2 + 2 + 1 + 16 * 2];
    uint16_t x, y;
    size_t n;

    for (y = 0; y < 16; y++)
        for (x = 0; x < 16; x++)
            set_px(fb, 32, x, y, (uint16_t)(x < 8 ? 0x0000 : 0xFFFF));

    rfb_pixfmt_r5g6b5(&native);
    n = rfb_encode_hextile(out, fb, 32, 0, 0, 16, 16, &native);
    CHECK(n == sizeof(out));

    {
        uint8_t subenc = out[RFB_RECT_HEADER_LEN];
        CHECK(subenc & HEX_BACKGROUND_SPEC);
        CHECK(subenc & HEX_FOREGROUND_SPEC);
        CHECK(subenc & HEX_ANY_SUBRECTS);
        CHECK(!(subenc & HEX_SUBRECTS_COLOURED));
        CHECK(!(subenc & HEX_RAW));
        /* One run per row on the right half: 16 subrects of width 8. */
        CHECK(out[RFB_RECT_HEADER_LEN + 1 + 2 + 2] == 16);
    }
}

static void test_multi_colour_subencoding(void)
{
    uint8_t fb[16 * 16 * 2];
    rfb_pixfmt native;
    uint8_t out[RFB_RECT_HEADER_LEN + 1 + 2 + 1 + 16 * (2 + 2)];
    uint16_t x, y;
    size_t n;

    /* Three horizontal bands: background, then two more distinct
     * colours -- forces the >2-colour/SubrectsColoured path. */
    for (y = 0; y < 16; y++)
        for (x = 0; x < 16; x++) {
            uint16_t v = 0x0000;
            if (y >= 6 && y < 11) v = 0x1111;
            else if (y >= 11) v = 0x2222;
            set_px(fb, 32, x, y, v);
        }

    rfb_pixfmt_r5g6b5(&native);
    n = rfb_encode_hextile(out, fb, 32, 0, 0, 16, 16, &native);
    CHECK(n < sizeof(out));

    {
        uint8_t subenc = out[RFB_RECT_HEADER_LEN];
        CHECK(subenc & HEX_BACKGROUND_SPEC);
        CHECK(!(subenc & HEX_FOREGROUND_SPEC));
        CHECK(subenc & HEX_ANY_SUBRECTS);
        CHECK(subenc & HEX_SUBRECTS_COLOURED);
    }

    check_roundtrip(fb, 16, 16, "multi-colour");
}

/* A 16x16 tile whose first `runs` pixels after the top-left one are all
 * different (so each is its own subrect) and the rest background. */
static void make_busy_tile(uint8_t *fb, int runs)
{
    int i;

    for (i = 0; i < 256; i++)
        set_px(fb, 32, (uint16_t)(i % 16), (uint16_t)(i / 16),
               i == 0 || i > runs ? (uint16_t)0 : (uint16_t)(i | 0x8000));
}

/* A tile goes out as Raw exactly when its subrects would take more bytes,
 * at every client pixel size, and nothing is written past the documented
 * worst case on the way to finding out (rfb_server.c's strip buffer was
 * once a byte per tile short of that, issue #28). */
static void test_busy_tile_goes_raw(void)
{
    static const uint8_t bpp[] = { 1, 2, 4 };
    uint8_t fb[16 * 16 * 2];
    uint8_t out[RFB_RECT_HEADER_LEN + 2 + 4 + 255 * (4 + 2) + 1];
    size_t i;
    int runs;

    for (i = 0; i < sizeof(bpp); i++) {
        size_t b = bpp[i], raw = 1 + 256 * b;
        size_t room = RFB_RECT_HEADER_LEN + 2 + b + 255 * (b + 2);
        rfb_pixfmt pf;

        rfb_pixfmt_a8r8g8b8(&pf);
        if (b == 2)
            rfb_pixfmt_r5g6b5(&pf);
        if (b == 1) {
            pf.bits_per_pixel = pf.depth = 8;
            pf.red_max = pf.green_max = 7; pf.blue_max = 3;
            pf.red_shift = 0; pf.green_shift = 3; pf.blue_shift = 6;
        }

        for (runs = 2; runs <= 255; runs++) {
            size_t subrects = 1 + b + 1 + (size_t)runs * (b + 2);
            size_t n;

            make_busy_tile(fb, runs);
            out[room] = 0xA5;
            n = rfb_encode_hextile(out, fb, 32, 0, 0, 16, 16, &pf);
            CHECK(n == RFB_RECT_HEADER_LEN + (subrects > raw ? raw : subrects));
            CHECK(out[RFB_RECT_HEADER_LEN] ==
                  (subrects > raw ? HEX_RAW
                                  : (HEX_BACKGROUND_SPEC | HEX_ANY_SUBRECTS |
                                     HEX_SUBRECTS_COLOURED)));
            CHECK(out[room] == 0xA5);
        }
    }

    for (runs = 2; runs <= 255; runs++) {
        make_busy_tile(fb, runs);
        check_roundtrip(fb, 16, 16, "busy-tile");
    }
}

/* issue #74: the num-subrects byte is backpatched after the emit pass
 * (the old separate counting pass is gone). test_busy_tile_goes_raw
 * above already pins its position+value for the SubrectsColoured shape;
 * this pins the two-colour (ForegroundSpecified) shape, where the count
 * byte sits one pixel-field later (after bg AND fg) -- a backpatch
 * offset bug specific to that layout would slip past the other test. */
static void test_two_colour_count_byte_position(void)
{
    uint8_t fb[16 * 16 * 2];
    rfb_pixfmt native;
    uint8_t out[RFB_RECT_HEADER_LEN + 1 + 2 + 2 + 1 + 128 * 2];
    uint16_t x, y;
    size_t n;

    /* bg at even columns, fg at odd: 8 single-pixel fg runs per row,
     * 16 rows -- exactly 128 runs of the one foreground colour. */
    for (y = 0; y < 16; y++)
        for (x = 0; x < 16; x++)
            set_px(fb, 32, x, y, (x & 1) ? (uint16_t)0xF800 : (uint16_t)0x001F);

    rfb_pixfmt_r5g6b5(&native);
    n = rfb_encode_hextile(out, fb, 32, 0, 0, 16, 16, &native);

    {
        uint8_t subenc = out[RFB_RECT_HEADER_LEN];
        CHECK(subenc & HEX_FOREGROUND_SPEC);
        CHECK(!(subenc & HEX_SUBRECTS_COLOURED));
        /* subenc(1) + bg(2) + fg(2), THEN the count byte. */
        CHECK(out[RFB_RECT_HEADER_LEN + 1 + 2 + 2] == 128);
    }
    CHECK(n == RFB_RECT_HEADER_LEN + 1 + 2 + 2 + 1 + 128 * 2);

    check_roundtrip(fb, 16, 16, "two-colour-128-runs");
}

static void test_edge_clamping(void)
{
    /* 20x20: tiles are 16x16, 4x16, 16x4, 4x4 -- exercises every
     * clamped-edge combination in one rect. */
    uint8_t fb[20 * 20 * 2];
    uint16_t x, y;

    for (y = 0; y < 20; y++)
        for (x = 0; x < 20; x++)
            set_px(fb, 40, x, y, (uint16_t)((x ^ y) & 0xFF ? 0xABCD : 0x0000));

    check_roundtrip(fb, 20, 20, "edge-clamped");
}

static void test_full_screen_mixed(void)
{
    /* Coarser mix at real screen scale (800x600): mostly-solid regions
     * with a noisy band, matching a plausible real dirty region rather
     * than a synthetic single-tile pattern. */
    uint8_t *fb = malloc((size_t)800 * 600 * 2);
    uint16_t x, y;

    for (y = 0; y < 600; y++) {
        for (x = 0; x < 800; x++) {
            uint16_t v = 0x39E7; /* Workbench-grey-ish solid background */
            if (y >= 200 && y < 260)
                v = (uint16_t)((x * 7 + y * 13) & 0xFFFF); /* noisy band */
            else if (x >= 100 && x < 300 && y >= 50 && y < 90)
                v = 0x0000; /* a flat "window" rectangle */
            set_px(fb, 1600, x, y, v);
        }
    }

    check_roundtrip(fb, 800, 600, "full-screen-mixed");
    free(fb);
}

static void test_pixfmt_conversion(void)
{
    /* Solid tile through a 32bpp big-endian target: confirms the
     * encoder actually calls rfb_pixfmt_convert_pixel/pack_pixel rather
     * than assuming fb is already in dst's format (unlike rfb_encode_raw). */
    uint8_t fb[16 * 16 * 2];
    rfb_pixfmt a8r8g8b8;
    uint8_t out[RFB_RECT_HEADER_LEN + 1 + 4];
    uint16_t x, y;
    size_t n;
    uint32_t expect;

    for (y = 0; y < 16; y++)
        for (x = 0; x < 16; x++)
            set_px(fb, 32, x, y, 0xF800); /* native red */

    rfb_pixfmt_a8r8g8b8(&a8r8g8b8);
    n = rfb_encode_hextile(out, fb, 32, 0, 0, 16, 16, &a8r8g8b8);
    CHECK(n == sizeof(out));
    CHECK(out[RFB_RECT_HEADER_LEN] == HEX_BACKGROUND_SPEC);

    expect = rfb_pixfmt_convert_pixel(0xF800, &a8r8g8b8);
    CHECK(rfb_get_u32(out + RFB_RECT_HEADER_LEN + 1) == expect);
}

/* The longword solid-tile check must notice a single odd pixel wherever it
 * sits in the tile, at any tile width, and round-trip the result. */
static void test_solid_check_sees_every_pixel(void)
{
    static const uint16_t widths[] = { 16, 14, 7, 2, 1 };
    uint8_t fb[16 * 16 * 2];
    size_t i;

    for (i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
        uint16_t w = widths[i];
        uint16_t x, y, px, py;

        for (py = 0; py < 16; py++)
            for (px = 0; px < w; px++) {
                for (y = 0; y < 16; y++)
                    for (x = 0; x < w; x++)
                        set_px(fb, (size_t)w * 2, x, y, 0x1234);
                set_px(fb, (size_t)w * 2, px, py, 0x1235);
                check_roundtrip(fb, w, 16, "one-odd-pixel");
            }
    }
}

/* Encodes the w*h rect at (x,y) of a CLUT framebuffer and checks the decoded
 * result against the palette. Every pen maps to a distinct r5g6b5 value, so
 * a mixed-up pen can't pass by luck. Returns the encoded size. */
static size_t check_clut_roundtrip(const uint8_t *fb, size_t stride,
                                   uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                   const char *label)
{
    uint8_t clut[256][3];
    uint32_t lut[256];
    rfb_pixfmt native;
    size_t tiles = (size_t)((w + 15) / 16) * ((h + 15) / 16);
    size_t cap = RFB_RECT_HEADER_LEN + tiles * (2 + 2 + 255 * (2 + 2));
    uint8_t *out = malloc(cap);
    uint16_t *decoded = malloc((size_t)w * h * sizeof(uint16_t));
    size_t n, consumed;
    uint16_t row, col;
    int i, mismatches = 0;

    for (i = 0; i < 256; i++) {
        clut[i][0] = (uint8_t)(i & 0xF8);
        clut[i][1] = (uint8_t)((i & 0x07) << 5);
        clut[i][2] = (uint8_t)(0xFF - (i & 0xF8));
    }
    rfb_pixfmt_r5g6b5(&native);
    rfb_pixfmt_build_clut_lut((const uint8_t (*)[3])clut, &native, lut);

    n = rfb_encode_hextile_clut(out, fb, stride, x, y, w, h, &native, lut);
    CHECK(n <= cap);
    CHECK(rfb_get_u16(out + 0) == x && rfb_get_u16(out + 2) == y);
    CHECK(rfb_get_u16(out + 4) == w && rfb_get_u16(out + 6) == h);
    CHECK((int32_t)rfb_get_u32(out + 8) == RFB_ENC_HEXTILE);

    consumed = decode_hextile_native(out + RFB_RECT_HEADER_LEN, w, h, decoded);
    CHECK(RFB_RECT_HEADER_LEN + consumed == n);

    for (row = 0; row < h; row++)
        for (col = 0; col < w; col++)
            if (decoded[row * w + col] != lut[fb[(y + row) * stride + x + col]])
                mismatches++;
    if (mismatches)
        fprintf(stderr, "%s: %d pixel mismatch(es)\n", label, mismatches);
    CHECK(mismatches == 0);

    free(decoded);
    free(out);
    return n;
}

static void test_clut_tiles(void)
{
    uint8_t fb[16 * 16];
    int i;

    memset(fb, 0xA5, sizeof(fb));
    CHECK(check_clut_roundtrip(fb, 16, 0, 0, 16, 16, "clut-solid") ==
          RFB_RECT_HEADER_LEN + 1 + 2);

    /* 16 rows of one 8-pixel run. */
    for (i = 0; i < 256; i++)
        fb[i] = (uint8_t)((i & 15) < 8 ? 0 : 255);
    CHECK(check_clut_roundtrip(fb, 16, 0, 0, 16, 16, "clut-two-colour") ==
          RFB_RECT_HEADER_LEN + 1 + 2 + 2 + 1 + 16 * 2);

    /* Every pen once: the 255-run worst case. */
    for (i = 0; i < 256; i++)
        fb[i] = (uint8_t)i;
    CHECK(check_clut_roundtrip(fb, 16, 0, 0, 16, 16, "clut-worst-case") ==
          RFB_RECT_HEADER_LEN + 1 + 256 * 2);

    for (i = 0; i < 256; i++) {
        memset(fb, 7, sizeof(fb));
        fb[i] = 6;
        check_clut_roundtrip(fb, 16, 0, 0, 16, 16, "clut-one-odd-pixel");
    }
}

static void test_clut_sub_rects(void)
{
    /* Odd origins and sizes inside a larger framebuffer: covers unaligned
     * tile starts and every partial tile width. */
    enum { W = 80, H = 40 };
    static uint8_t fb[W * H];
    uint16_t x, y, w;

    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            fb[y * W + x] = (uint8_t)(x > 30 && x < 60 && y > 9 ? 3 + (x * y) % 5 : 1);

    for (x = 0; x < 4; x++)
        for (w = 1; w <= 70; w++)
            check_clut_roundtrip(fb, W, x, 3, w, 35, "clut-sub-rect");
}

int main(void)
{
    test_solid_tile();
    test_solid_narrow_tile();
    test_late_third_colour();
    test_two_colour_subencoding();
    test_multi_colour_subencoding();
    test_busy_tile_goes_raw();
    test_two_colour_count_byte_position();
    test_edge_clamping();
    test_full_screen_mixed();
    test_pixfmt_conversion();
    test_solid_check_sees_every_pixel();
    test_clut_tiles();
    test_clut_sub_rects();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all Hextile tests passed\n");
    return 0;
}
