/*
 * screens -- enumerate every open Intuition screen: title, dimensions,
 * DisplayID (via GetVPModeID), and whether it's the current default
 * public screen. Empirical check of "what screens in what modes are
 * open" instead of guessing from a screenshot.
 *
 * Writes to stdout; run as `screens >Source:build/out/screens.txt`.
 */
#include <exec/types.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <intuition/screens.h>
#include <graphics/gfxbase.h>
#include <stdio.h>

struct GfxBase *GfxBase;

int main(void)
{
    struct Screen *scr;
    int count = 0;

    IntuitionBase = (struct IntuitionBase *)OpenLibrary((CONST_STRPTR)"intuition.library", 39);
    if (!IntuitionBase) { printf("no intuition.library\n"); return 20; }
    GfxBase = (struct GfxBase *)OpenLibrary((CONST_STRPTR)"graphics.library", 39);
    if (!GfxBase) { printf("no graphics.library\n"); CloseLibrary((struct Library *)IntuitionBase); return 20; }

    LockIBase(0);
    for (scr = IntuitionBase->FirstScreen; scr; scr = scr->NextScreen) {
        ULONG modeid = GetVPModeID(&scr->ViewPort);
        count++;
        printf("Screen %d: \"%s\" %dx%d depth=%d BarHeight=%d DisplayID=%08lx "
               "Flags=%04x%s ViewPort=+%d+%d\n",
               count,
               scr->Title ? (const char *)scr->Title : "(no title)",
               scr->Width, scr->Height, scr->RastPort.BitMap->Depth,
               scr->BarHeight, (unsigned long)modeid,
               (unsigned)(UWORD)scr->Flags,
               (scr->Flags & AUTOSCROLL) ? " [AUTOSCROLL]" : "",
               scr->ViewPort.DxOffset, scr->ViewPort.DyOffset);
    }
    UnlockIBase(0);

    printf("total screens: %d\n", count);
    printf("DefaultPubScreen: %s\n",
           IntuitionBase->ActiveScreen ?
               (const char *)(IntuitionBase->ActiveScreen->Title ?
                              IntuitionBase->ActiveScreen->Title : (UBYTE *)"(no title)")
               : "(none)");

    CloseLibrary((struct Library *)GfxBase);
    CloseLibrary((struct Library *)IntuitionBase);
    return 0;
}
