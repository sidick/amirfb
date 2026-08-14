/*
 * vdesk -- open an oversized (virtual-desktop/AutoScroll) p96 screen on
 * an explicit DisplayID and hold it open, so the issue #66 wedge (guest
 * freeze when the pointer crosses the visible viewport's edge on an
 * AutoScroll screen) can be reproduced deterministically without driving
 * the ScreenMode Prefs GUI: boot with the flag file set (see
 * tests/emulator/guest/startup.script), wait for this screen to appear,
 * then inject an RFB pointer move past the mode width from the host.
 *
 * Calls p96OpenScreenTagList through a hand-written LVO stub (-0x5A,
 * TagItem* in a0, per pragmas/Picasso96_pragmas.h) because no GCC
 * <inline/Picasso96.h> exists in this toolchain setup.
 *
 * Usage: vdesk <hex-modeid> <width> <height> [hold-ticks, default 30000 = 10min]
 * e.g.:  vdesk 60001102 1024 600
 */
#include <exec/types.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <utility/tagitem.h>
#include <intuition/screens.h>
#include <libraries/Picasso96.h>
#include <stdio.h>
#include <stdlib.h>

struct Library *P96Base;
struct IntuitionBase *IntuitionBase;

static struct Screen *my_p96OpenScreenTagList(struct TagItem *tags)
{
    register struct Screen  *ret  __asm("d0");
    register struct Library *base __asm("a6") = P96Base;
    register struct TagItem *a0   __asm("a0") = tags;
    __asm volatile ("jsr %%a6@(-0x5a:W)"
                    : "=r"(ret)
                    : "r"(base), "r"(a0)
                    : "d1", "a1", "cc", "memory");
    return ret;
}

int main(int argc, char **argv)
{
    ULONG modeid;
    LONG width, height;
    LONG hold_ticks = 30000;
    struct Screen *sc;
    struct TagItem tags[7];

    if (argc < 4) {
        printf("usage: vdesk <hex-modeid> <width> <height> [hold-ticks]\n");
        return 10;
    }
    modeid = strtoul(argv[1], NULL, 16);
    width  = strtol(argv[2], NULL, 10);
    height = strtol(argv[3], NULL, 10);
    if (argc >= 5)
        hold_ticks = strtol(argv[4], NULL, 10);

    P96Base = OpenLibrary((CONST_STRPTR)"Picasso96API.library", 2);
    if (!P96Base) { printf("no Picasso96API.library\n"); return 20; }
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((CONST_STRPTR)"intuition.library", 39);
    if (!IntuitionBase) { printf("no intuition.library\n"); CloseLibrary(P96Base); return 20; }

    tags[0].ti_Tag = P96SA_DisplayID;  tags[0].ti_Data = modeid;
    tags[1].ti_Tag = P96SA_Width;      tags[1].ti_Data = width;
    tags[2].ti_Tag = P96SA_Height;     tags[2].ti_Data = height;
    tags[3].ti_Tag = P96SA_Depth;      tags[3].ti_Data = 16;
    tags[4].ti_Tag = P96SA_AutoScroll; tags[4].ti_Data = TRUE;
    tags[5].ti_Tag = P96SA_Title;      tags[5].ti_Data = (ULONG)"amirfb vdesk (issue #66 repro)";
    tags[6].ti_Tag = TAG_DONE;         tags[6].ti_Data = 0;

    sc = my_p96OpenScreenTagList(tags);
    if (!sc) {
        printf("FAILED: OpenScreen NULL, IoErr=%ld\n", (long)IoErr());
    } else {
        printf("SUCCESS: %dx%d AutoScroll screen open, holding %ld ticks\n",
               sc->Width, sc->Height, hold_ticks);
        fflush(stdout);
        Delay(hold_ticks);
        CloseScreen(sc);
        printf("closed\n");
    }

    CloseLibrary((struct Library *)IntuitionBase);
    CloseLibrary(P96Base);
    return sc ? 0 : 1;
}
