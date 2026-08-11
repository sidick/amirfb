/*
 * holdscreen -- open a p96 screen at an explicit DisplayID and hold it
 * open for a few seconds before closing, so a host-side RFB screenshot
 * can confirm it's genuinely, visually correctly rendered (not just that
 * OpenScreen returned non-NULL) -- issue #44's live-test companion to
 * openbyid, which closes immediately after each attempt.
 *
 * Usage: holdscreen <hex-modeid> [hold-ticks, default 500 = 10s]
 */
#include <exec/types.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/Picasso96.h>
#include <intuition/screens.h>
#include <stdio.h>
#include <stdlib.h>

struct Library *P96Base;
struct IntuitionBase *IntuitionBase;

int main(int argc, char **argv)
{
    ULONG modeid;
    LONG hold_ticks = 500;
    struct Screen *sc;

    if (argc < 2) {
        printf("usage: holdscreen <hex-modeid> [hold-ticks]\n");
        return 10;
    }
    modeid = strtoul(argv[1], NULL, 16);
    if (argc >= 3)
        hold_ticks = strtol(argv[2], NULL, 10);

    P96Base = OpenLibrary((CONST_STRPTR)"Picasso96API.library", 2);
    if (!P96Base) { printf("no Picasso96API.library\n"); return 20; }
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((CONST_STRPTR)"intuition.library", 39);
    if (!IntuitionBase) { printf("no intuition.library\n"); CloseLibrary(P96Base); return 20; }

    sc = p96OpenScreenTags(P96SA_DisplayID, modeid,
                           P96SA_Title, (ULONG)"amirfb holdscreen",
                           TAG_DONE);
    if (!sc) {
        printf("FAILED: OpenScreen NULL, IoErr=%ld\n", (long)IoErr());
    } else {
        printf("SUCCESS: %dx%d, holding %ld ticks\n", sc->Width, sc->Height, hold_ticks);
        Delay(hold_ticks);
        CloseScreen(sc);
        printf("closed\n");
    }

    CloseLibrary((struct Library *)IntuitionBase);
    CloseLibrary(P96Base);
    return sc ? 0 : 1;
}
