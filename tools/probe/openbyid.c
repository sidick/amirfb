/*
 * openbyid -- diagnose why a screen won't open on a given DisplayID.
 * Follow-up to dbenum: our board's auto-registered placeholder mode
 * (0xfff01102, 320x200 R5G6B5) is a real, enumerable DisplayInfo record,
 * but a screen open against it fails. This checks each layer in turn:
 *   1. FindDisplayInfo -- does graphics.library resolve the ID at all?
 *   2. ModeNotAvailable -- graphics.library's own validity opinion
 *      (0 = available; nonzero = reason code, see graphics/modeid.h)
 *   3. Intuition's plain OpenScreenTagList(SA_DisplayID=...), bypassing
 *      the P96SA_ convenience wrapper entirely
 *   4. p96OpenScreenTags, bare and with explicit geometry (as before)
 *
 * Usage: openbyid <hex-modeid>   e.g. openbyid fff01102
 * Writes to stdout; run as `openbyid fff01102 >Source:build/out/x.txt`.
 */
#include <exec/types.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/picasso96.h>
#include <graphics/displayinfo.h>
#include <intuition/screens.h>
#include <stdio.h>
#include <stdlib.h>

struct Library *P96Base;
struct GfxBase *GfxBase;

static void try_open(const char *label, struct Screen *sc)
{
    if (sc) {
        printf("SUCCESS (%s): screen opened, %dx%d via BitMap %08lx\n",
               label, sc->Width, sc->Height,
               (unsigned long)sc->RastPort.BitMap);
        printf("  ViewPort.Modes=%08lx\n", (unsigned long)sc->ViewPort.Modes);
        CloseScreen(sc);
    } else {
        printf("FAILED (%s): NULL, IoErr=%ld\n", label, (long)IoErr());
    }
}

int main(int argc, char **argv)
{
    ULONG modeid;
    DisplayInfoHandle handle;
    LONG notavail;
    struct Screen *sc;

    if (argc < 2) {
        printf("usage: openbyid <hex-modeid>\n");
        return 10;
    }
    modeid = strtoul(argv[1], NULL, 16);
    printf("DisplayID %08lx\n", (unsigned long)modeid);

    GfxBase = (struct GfxBase *)OpenLibrary((CONST_STRPTR)"graphics.library", 39);
    if (!GfxBase) { printf("no graphics.library\n"); return 20; }

    handle = FindDisplayInfo(modeid);
    printf("FindDisplayInfo -> handle=%08lx\n", (unsigned long)handle);

    notavail = ModeNotAvailable(modeid);
    printf("ModeNotAvailable -> %ld (0 = available)\n", (long)notavail);

    P96Base = OpenLibrary((CONST_STRPTR)"Picasso96API.library", 2);
    if (!P96Base) { printf("no Picasso96API.library\n"); goto done_gfx; }

    IntuitionBase = OpenLibrary((CONST_STRPTR)"intuition.library", 39);
    if (!IntuitionBase) { printf("no intuition.library\n"); goto done_p96; }

    /* Plain Intuition, bypassing P96's wrapper entirely. */
    sc = OpenScreenTags(NULL,
                        SA_DisplayID, modeid,
                        SA_Width, 320,
                        SA_Height, 200,
                        SA_Depth, 16,
                        SA_Title, (ULONG)"amirfb openbyid (plain intuition)",
                        TAG_DONE);
    try_open("plain intuition, explicit 320x200x16", sc);

    sc = OpenScreenTags(NULL,
                        SA_DisplayID, modeid,
                        SA_Title, (ULONG)"amirfb openbyid (plain intuition bare)",
                        TAG_DONE);
    try_open("plain intuition, bare", sc);

    /* P96's own wrapper, bare and with explicit geometry. */
    sc = p96OpenScreenTags(P96SA_DisplayID, modeid,
                           P96SA_Title, (ULONG)"amirfb openbyid (p96 bare)",
                           TAG_DONE);
    try_open("p96, bare", sc);

    sc = p96OpenScreenTags(P96SA_DisplayID, modeid,
                           P96SA_Width, 320,
                           P96SA_Height, 200,
                           P96SA_Depth, 16,
                           P96SA_AutoScroll, TRUE,
                           P96SA_Title, (ULONG)"amirfb openbyid (p96 explicit)",
                           TAG_DONE);
    try_open("p96, explicit 320x200x16", sc);

    CloseLibrary(IntuitionBase);
done_p96:
    CloseLibrary(P96Base);
done_gfx:
    CloseLibrary((struct Library *)GfxBase);
    return 0;
}
