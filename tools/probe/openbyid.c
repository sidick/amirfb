/*
 * openbyid -- open a P96 screen at an EXPLICIT numeric DisplayID, bypassing
 * width/height/depth mode search entirely. Diagnostic for the amirfb
 * ModeList mystery: dbenum found a real DisplayInfo record was created for
 * our board (0xfff01102) even though ModeList/p96AllocModeListTags show no
 * entries -- this checks whether the record is otherwise fully usable
 * (screen opens, renders) despite being invisible to that enumeration path.
 *
 * Usage: openbyid <hex-modeid>   e.g. openbyid fff01102
 * Writes to stdout; run as `openbyid fff01102 >Source:build/out/x.txt`.
 */
#include <exec/types.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/picasso96.h>
#include <intuition/screens.h>
#include <stdio.h>
#include <stdlib.h>

struct Library *P96Base;

int main(int argc, char **argv)
{
    ULONG modeid;
    struct Screen *sc;

    if (argc < 2) {
        printf("usage: openbyid <hex-modeid>\n");
        return 10;
    }
    modeid = strtoul(argv[1], NULL, 16);
    printf("requesting DisplayID %08lx\n", (unsigned long)modeid);

    P96Base = OpenLibrary((CONST_STRPTR)"Picasso96API.library", 2);
    if (!P96Base) { printf("no Picasso96API.library\n"); return 20; }

    IntuitionBase = OpenLibrary((CONST_STRPTR)"intuition.library", 39);
    if (!IntuitionBase) { printf("no intuition.library\n"); goto done; }

    /* First: DisplayID alone, no explicit Width/Height/Depth -- those might
     * conflict with the mode's own registered dimensions and cause
     * rejection independent of anything else. */
    sc = p96OpenScreenTags(P96SA_DisplayID, modeid,
                           P96SA_Title, (ULONG)"amirfb openbyid probe (bare)",
                           TAG_DONE);
    if (sc) {
        printf("SUCCESS (bare): screen opened, %dx%d via BitMap %08lx\n",
               sc->Width, sc->Height, (unsigned long)sc->RastPort.BitMap);
        printf("  ViewPort.Modes=%08lx\n", (unsigned long)sc->ViewPort.Modes);
        CloseScreen(sc);
        goto done_ok;
    }
    printf("FAILED (bare): p96OpenScreenTags returned NULL, IoErr=%ld\n",
           (long)IoErr());

    /* Second: with explicit geometry matching our fixed Phase 1 mode. */
    sc = p96OpenScreenTags(P96SA_DisplayID, modeid,
                           P96SA_Width, 800,
                           P96SA_Height, 600,
                           P96SA_Depth, 16,
                           P96SA_AutoScroll, TRUE,
                           P96SA_Title, (ULONG)"amirfb openbyid probe (explicit)",
                           TAG_DONE);

    if (sc) {
        printf("SUCCESS (explicit): screen opened, %dx%d via BitMap %08lx\n",
               sc->Width, sc->Height, (unsigned long)sc->RastPort.BitMap);
        printf("  ViewPort.Modes=%08lx\n", (unsigned long)sc->ViewPort.Modes);
        CloseScreen(sc);
    } else {
        printf("FAILED (explicit): p96OpenScreenTags returned NULL, IoErr=%ld\n",
               (long)IoErr());
    }
done_ok:

    CloseLibrary(IntuitionBase);
done:
    CloseLibrary(P96Base);
    return 0;
}
