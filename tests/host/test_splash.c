/* Renders the idle splash (issue #62) to a PPM for visual inspection and
 * asserts the basic invariants: right size, a non-black background, and
 * some lit (near-white) text pixels. Run standalone; writes
 * build/splash.ppm. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/rfb/rfb_splash.h"
#include "../../src/rfb/rfb_types.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void)
{
    const uint16_t w = 800, h = 600;
    uint8_t *row = malloc((size_t)w * 2);
    uint8_t *img = malloc((size_t)w * h * 2);
    size_t bg_pixels = 0, bright_pixels = 0;
    uint16_t x, y;
    FILE *f;

    CHECK(row && img);
    if (!row || !img)
        return 1;

    for (y = 0; y < h; y++) {
        rfb_splash_render_row(y, w, h, row);
        memcpy(img + (size_t)y * w * 2, row, (size_t)w * 2);
        for (x = 0; x < w; x++) {
            uint16_t px = rfb_get_u16(row + (size_t)x * 2);
            if (px == 0x2126u)
                bg_pixels++;
            /* near-white title pixels: all channels high */
            if (((px >> 11) & 0x1F) >= 28 && ((px >> 5) & 0x3F) >= 56 &&
                (px & 0x1F) >= 28)
                bright_pixels++;
        }
    }

    /* Background dominates but isn't the whole frame (there's text). */
    CHECK(bg_pixels > (size_t)w * h / 2);
    CHECK(bg_pixels < (size_t)w * h);
    /* The big "AMIRFB" title alone is thousands of white pixels. */
    CHECK(bright_pixels > 1000);

    /* Dump for eyeballing (PPM P6). */
    f = fopen("build/splash.ppm", "wb");
    if (f) {
        fprintf(f, "P6\n%u %u\n255\n", w, h);
        for (y = 0; y < h; y++) {
            for (x = 0; x < w; x++) {
                uint16_t px = rfb_get_u16(img + ((size_t)y * w + x) * 2);
                unsigned r = ((px >> 11) & 0x1F) * 255 / 31;
                unsigned g = ((px >> 5) & 0x3F) * 255 / 63;
                unsigned b = (px & 0x1F) * 255 / 31;
                unsigned char rgb[3] = { (unsigned char)r, (unsigned char)g, (unsigned char)b };
                fwrite(rgb, 1, 3, f);
            }
        }
        fclose(f);
    }

    free(row);
    free(img);
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("splash test passed (bg=%zu bright=%zu), wrote build/splash.ppm\n",
           bg_pixels, bright_pixels);
    return 0;
}
