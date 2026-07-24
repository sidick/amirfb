#include <string.h>

#include "rfb_pixfmt.h"
#include "rfb_proto.h"

void rfb_pixfmt_r5g6b5(rfb_pixfmt *pf)
{
    memset(pf, 0, sizeof(*pf));
    pf->bits_per_pixel = 16;
    pf->depth = 16;
    pf->big_endian = 1;
    pf->true_colour = 1;
    pf->red_max = 31;  pf->green_max = 63;  pf->blue_max = 31;
    pf->red_shift = 11; pf->green_shift = 5; pf->blue_shift = 0;
}

void rfb_pixfmt_a8r8g8b8(rfb_pixfmt *pf)
{
    memset(pf, 0, sizeof(*pf));
    pf->bits_per_pixel = 32;
    pf->depth = 24;
    pf->big_endian = 1;
    pf->true_colour = 1;
    pf->red_max = 255;  pf->green_max = 255;  pf->blue_max = 255;
    pf->red_shift = 16; pf->green_shift = 8;  pf->blue_shift = 0;
}

void rfb_pixfmt_clut8(rfb_pixfmt *pf)
{
    memset(pf, 0, sizeof(*pf));
    pf->bits_per_pixel = 8;
    pf->depth = 8;
    pf->big_endian = 1;
    pf->true_colour = 0;
}

size_t rfb_pixfmt_write(const rfb_pixfmt *pf, uint8_t *out)
{
    memset(out, 0, RFB_PIXEL_FORMAT_LEN);
    rfb_put_u8(out + 0, pf->bits_per_pixel);
    rfb_put_u8(out + 1, pf->depth);
    rfb_put_u8(out + 2, pf->big_endian);
    rfb_put_u8(out + 3, pf->true_colour);
    rfb_put_u16(out + 4, pf->red_max);
    rfb_put_u16(out + 6, pf->green_max);
    rfb_put_u16(out + 8, pf->blue_max);
    rfb_put_u8(out + 10, pf->red_shift);
    rfb_put_u8(out + 11, pf->green_shift);
    rfb_put_u8(out + 12, pf->blue_shift);
    /* bytes 13..15 padding, already zero */
    return RFB_PIXEL_FORMAT_LEN;
}

int rfb_pixfmt_read(rfb_pixfmt *pf, const uint8_t *in)
{
    memset(pf, 0, sizeof(*pf));
    pf->bits_per_pixel = in[0];
    pf->depth          = in[1];
    pf->big_endian     = in[2] ? 1 : 0;
    pf->true_colour    = in[3] ? 1 : 0;
    pf->red_max     = rfb_get_u16(in + 4);
    pf->green_max   = rfb_get_u16(in + 6);
    pf->blue_max    = rfb_get_u16(in + 8);
    pf->red_shift   = in[10];
    pf->green_shift = in[11];
    pf->blue_shift  = in[12];

    if (pf->bits_per_pixel != 8 && pf->bits_per_pixel != 16 &&
        pf->bits_per_pixel != 32)
        return -1;
    return 0;
}

size_t rfb_pixfmt_bytespp(const rfb_pixfmt *pf)
{
    return pf->bits_per_pixel / 8;
}

size_t rfb_write_server_init(uint8_t *out, uint16_t width, uint16_t height,
                             const rfb_pixfmt *pf,
                             const char *name, size_t name_len)
{
    rfb_put_u16(out + 0, width);
    rfb_put_u16(out + 2, height);
    rfb_pixfmt_write(pf, out + 4);
    rfb_put_u32(out + 4 + RFB_PIXEL_FORMAT_LEN, (uint32_t)name_len);
    memcpy(out + RFB_SERVER_INIT_FIXED_LEN, name, name_len);
    return RFB_SERVER_INIT_FIXED_LEN + name_len;
}
