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

int main(void)
{
    test_wire_helpers();
    test_pixfmt_serialise();
    test_pixfmt_convert();
    test_server_init();
    test_raw_encode();
    test_copyrect_and_update_header();
    test_rre_solid_encode();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all RFB host tests passed\n");
    return 0;
}
