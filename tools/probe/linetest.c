/*
 * linetest -- issue #76 live-test companion: open a 16-bit p96 screen,
 * signal readiness, wait for the host to say "draw now", then draw a
 * handful of diagonal lines (graphics.library Draw() -- routed through
 * the DrawLine vector on an RTG screen; solid horizontals/verticals
 * would go via FillRect instead, so every line here is deliberately
 * diagonal) and hold the screen open. The host connects its RFB client
 * and takes its full-frame baseline BEFORE dropping the draw-now flag,
 * so the lines can only reach the client via incremental dirty rects --
 * i.e. this validates AmirfbDrawLine's dirty-bound computation, not
 * just the rendering.
 *
 * Usage: linetest [hex-modeid]   (default 60001102, 800x600 16-bit)
 */
#include <exec/types.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/Picasso96.h>
#include <intuition/screens.h>
#include <stdio.h>
#include <stdlib.h>

struct Library *P96Base;
struct GfxBase *GfxBase;
struct IntuitionBase *IntuitionBase;

static void touch(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

int main(int argc, char **argv)
{
    ULONG modeid = 0x60001102;
    struct Screen *sc;
    struct RastPort *rp;
    int i;

    if (argc >= 2)
        modeid = strtoul(argv[1], NULL, 16);

    P96Base = OpenLibrary((CONST_STRPTR)"Picasso96API.library", 2);
    GfxBase = (struct GfxBase *)OpenLibrary((CONST_STRPTR)"graphics.library", 39);
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((CONST_STRPTR)"intuition.library", 39);
    if (!P96Base || !GfxBase || !IntuitionBase) {
        printf("library opens failed\n");
        return 20;
    }

    sc = p96OpenScreenTags(P96SA_DisplayID, modeid,
                           P96SA_Title, (ULONG)"amirfb linetest",
                           TAG_DONE);
    if (!sc) {
        printf("FAILED: OpenScreen NULL\n");
        return 20;
    }
    rp = &sc->RastPort;

    touch("Source:build/out/linetest-ready.txt", "ready\n");

    /* Wait (bounded) for the host's go signal. */
    for (i = 0; i < 3000; i++) {
        BPTR l = Lock((STRPTR)"Source:build/out/draw-now.flag", ACCESS_READ);
        if (l) {
            UnLock(l);
            break;
        }
        Delay(10);
    }

    SetAPen(rp, 1);
    Move(rp, 100, 100); Draw(rp, 500, 400);   /* down-right, shallow-ish */
    Move(rp, 500, 100); Draw(rp, 100, 400);   /* down-left (negative dX) */
    Move(rp, 400,  50); Draw(rp, 450, 550);   /* steep (vertical major) */
    Move(rp,  50, 300); Draw(rp, 750, 340);   /* very shallow */
    Move(rp, 700, 500); Draw(rp, 650,  60);   /* steep up-left */

    touch("Source:build/out/linetest-drawn.txt", "drawn\n");

    Delay(3000);   /* hold ~60s so the host can finish watching */
    CloseScreen(sc);
    printf("done\n");
    return 0;
}
