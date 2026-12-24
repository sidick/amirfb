/*
 * server_harness.c -- hosts the real RFB server task (src/amiga/rfb_server.c)
 * as a plain AmigaOS CLI program, so it can run under volamos
 * (`volamos --net=loopback`) with no emulator, Kickstart or P96.
 *
 * Supplies what amirfb_card.c normally owns (the shared globals declared
 * in amirfb_card.h) and a deterministic synthetic framebuffer. The
 * pattern is defined by harness_pixel() below and mirrored in
 * tests/volamos/run_volamos_test.py -- change both together.
 *
 * Usage: server_harness [port] [clut]   (default 5901, R5G6B5)
 *
 * "clut" serves an 8-bit CLUT screen instead: pens are the low byte of the
 * same pattern, and the palette (harness_palette) changes along with the
 * regions.
 */
#include <exec/types.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dostags.h>
#include <stdlib.h>

#include "../../src/amiga/rfb_server.h"
#include "../../src/card/amirfb_card.h"

#define HARNESS_W 320
#define HARNESS_H 200

/* Globals amirfb_card.c owns on a real board. */
ULONG g_amirfb_active_geometry = AMIRFB_PACK_GEOMETRY(HARNESS_W, HARNESS_H, 2);
UWORD g_amirfb_board_active = 1;
UBYTE * volatile g_amirfb_active_fb;
char  g_amirfb_password[AMIRFB_PASSWORD_MAXLEN + 1];
UWORD g_amirfb_rfb_port = 5901;
const char LibName[] = "amirfb-harness.library";

static UWORD g_fb[HARNESS_W * HARNESS_H];
static BOOL g_clut;

static UWORD harness_pixel(int x, int y)
{
    return (UWORD)(((x * 257) ^ (y * 131)) & 0xFFFF);
}

/* Two regions that flip between two colours every half second once a
 * client has been served its first frame (g_amirfb_vsync_generation
 * leaves 0). Region A is announced through the hook path
 * (AmirfbServerPushDirty); region B is a direct framebuffer write nothing
 * announces, so only the tile-hash scan can notice it -- the two ways
 * real screen changes reach the server. */
#define REGION_A_X 16
#define REGION_A_Y 32
#define REGION_B_X 192   /* whole 32x32 tiles, so it can go out as RRE */
#define REGION_B_Y 96
#define REGION_W   64
#define REGION_H   32

/* Two more that are drawn once through the hook path, then put back to the
 * pattern before the server gets to run -- so what the records describe is
 * already gone, and the client must end up with the pattern. Region C is
 * filled, region D is blitted from COPY_SRC. */
#define REGION_C_X 16
#define REGION_C_Y 150
#define REGION_D_X 200
#define REGION_D_Y 150
#define COPY_SRC_X 100
#define COPY_SRC_Y 10

static void put_pixel(int x, int y, UWORD v)
{
    if (g_clut)
        ((UBYTE *)g_fb)[y * HARNESS_W + x] = (UBYTE)v;
    else
        g_fb[y * HARNESS_W + x] = v;
}

/* Every pen gets a distinct colour; `blue` tells the two palettes apart. */
static void harness_palette(UBYTE blue)
{
    static UBYTE rgb[256 * 3];
    int i;

    for (i = 0; i < 256; i++) {
        rgb[i * 3 + 0] = (UBYTE)i;
        rgb[i * 3 + 1] = (UBYTE)(255 - i);
        rgb[i * 3 + 2] = blue;
    }
    AmirfbServerUpdateClut(0, 256, rgb);
}

static void fill_region(int rx, int ry, UWORD colour)
{
    int x, y;

    for (y = ry; y < ry + REGION_H; y++)
        for (x = rx; x < rx + REGION_W; x++)
            put_pixel(x, y, colour);
}

/* Copies a region's worth of pattern from (sx, sy). */
static void pattern_region(int rx, int ry, int sx, int sy)
{
    int x, y;

    for (y = 0; y < REGION_H; y++)
        for (x = 0; x < REGION_W; x++)
            put_pixel(rx + x, ry + y, harness_pixel(sx + x, sy + y));
}

static void undone_ops(void)
{
    dirty_rec rec;

    rec.w = REGION_W;    rec.h = REGION_H;
    rec.src_x = COPY_SRC_X;
    rec.src_y = COPY_SRC_Y;
    rec.color = 0xF800;

    Forbid();
    fill_region(REGION_C_X, REGION_C_Y, 0xF800);
    rec.x = REGION_C_X;  rec.y = REGION_C_Y;
    rec.op = DIRTY_OP_FILLRECT;
    AmirfbServerPushDirty(&rec);
    pattern_region(REGION_C_X, REGION_C_Y, REGION_C_X, REGION_C_Y);

    pattern_region(REGION_D_X, REGION_D_Y, COPY_SRC_X, COPY_SRC_Y);
    rec.x = REGION_D_X;  rec.y = REGION_D_Y;
    rec.op = DIRTY_OP_COPYRECT;
    AmirfbServerPushDirty(&rec);
    pattern_region(REGION_D_X, REGION_D_Y, REGION_D_X, REGION_D_Y);
    Permit();
}

static void mutator(void)
{
    static const UWORD colour_a[2] = { 0xF800, 0x07E0 };
    static const UWORD colour_b[2] = { 0x001F, 0xFFFF };
    int state = 0;
    BOOL palette_changed = FALSE, undone = FALSE;

    while (g_amirfb_vsync_generation == 0)
        Delay(5);
    for (;;) {
        dirty_rec rec;

        Delay(25);
        fill_region(REGION_A_X, REGION_A_Y, colour_a[state]);
        fill_region(REGION_B_X, REGION_B_Y, colour_b[state]);
        rec.x = REGION_A_X;  rec.y = REGION_A_Y;
        rec.w = REGION_W;    rec.h = REGION_H;
        rec.op = DIRTY_OP_FILLRECT;
        rec.src_x = rec.src_y = 0;
        rec.color = colour_a[state];
        AmirfbServerPushDirty(&rec);
        if (g_clut && !palette_changed) {
            palette_changed = TRUE;
            harness_palette(255);
            rec.x = rec.y = 0;
            rec.w = HARNESS_W;  rec.h = HARNESS_H;
            rec.op = DIRTY_OP_PALETTE;
            AmirfbServerPushDirty(&rec);
        }
        /* Not in the palette's cycle: that sends a full frame, which would
         * hide a record sent wrongly. */
        if (state == 1 && !undone) {
            undone = TRUE;
            undone_ops();
        }
        state ^= 1;
    }
}

int main(int argc, char **argv)
{
    int x, y;

    if (argc > 1)
        g_amirfb_rfb_port = (UWORD)atoi(argv[1]);
    if (argc > 2) {
        g_clut = TRUE;
        g_amirfb_active_geometry = AMIRFB_PACK_GEOMETRY(HARNESS_W, HARNESS_H, 1);
        harness_palette(0);
    }

    for (y = 0; y < HARNESS_H; y++)
        for (x = 0; x < HARNESS_W; x++)
            put_pixel(x, y, harness_pixel(x, y));

    g_amirfb_active_fb = (UBYTE *)g_fb;
    AmirfbServerSetFramebuffer((UBYTE *)g_fb, sizeof(g_fb));

    CreateNewProcTags(NP_Entry, (ULONG)mutator, NP_Name, (ULONG)"harness mutator",
                      NP_StackSize, 8192, TAG_DONE);

    AmirfbServerTask();   /* never returns unless bind/listen fails */
    return 20;
}
