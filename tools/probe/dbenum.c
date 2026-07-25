/*
 * dbenum -- generically enumerate every ModeID graphics.library knows
 * about (native + P96-injected), independent of any hardcoded ModeID
 * guesses. Companion to p96-experiment's dbdump.c (which dumps specific,
 * hardcoded uaegfx-scheme IDs) -- this is a plain NextDisplayInfo() walk,
 * so it works against any board including ones with an unknown ModeID
 * scheme (ours).
 *
 * For each entry: ModeID, DIMS (Nominal width/height, per
 * docs/reference-rtg-gotchas.md #6 -- GetDisplayInfoData divides the
 * stored ticks by Resolution for us, no manual tick math needed) and
 * NAME. Purpose: confirm whether ANY record/monitor-node was created for
 * board "amirfb" at all, vs one existing but filtered out of
 * p96AllocModeListTags's view.
 *
 * Output: SYS:P96Test/dbenum.txt (SYS:P96Test must exist; matches
 * dbdump.c's convention).
 */
#include <exec/types.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <graphics/displayinfo.h>
#include <stdio.h>

struct GfxBase *GfxBase;

int main(void)
{
    FILE *f = stdout;
    ULONG id;
    int count = 0;

    GfxBase = (struct GfxBase *)OpenLibrary((CONST_STRPTR)"graphics.library", 39);
    if (!GfxBase) { fprintf(f, "no graphics.library\n"); return 20; }

    id = INVALID_ID;
    while ((id = NextDisplayInfo(id)) != INVALID_ID) {
        struct DisplayInfo dinfo;
        struct DimensionInfo dims;
        struct NameInfo name;
        LONG got_dinfo, got_dims, got_name;

        count++;
        fprintf(f, "ModeID %08lx:", (unsigned long)id);

        got_dinfo = GetDisplayInfoData(NULL, (UBYTE *)&dinfo, sizeof(dinfo),
                                       DTAG_DISP, id);
        got_dims  = GetDisplayInfoData(NULL, (UBYTE *)&dims, sizeof(dims),
                                       DTAG_DIMS, id);
        got_name  = GetDisplayInfoData(NULL, (UBYTE *)&name, sizeof(name),
                                       DTAG_NAME, id);

        if (got_dims > 0)
            fprintf(f, " %ux%u",
                    (unsigned)dims.Nominal.MaxX + 1 - dims.Nominal.MinX,
                    (unsigned)dims.Nominal.MaxY + 1 - dims.Nominal.MinY);
        if (got_dinfo > 0)
            fprintf(f, " PropertyFlags=%08lx RedBits=%d GreenBits=%d BlueBits=%d",
                    (unsigned long)dinfo.PropertyFlags,
                    dinfo.RedBits, dinfo.GreenBits, dinfo.BlueBits);
        if (got_name > 0)
            fprintf(f, " \"%s\"", name.Name);
        fprintf(f, "\n");
    }

    fprintf(f, "\ntotal ModeIDs enumerated: %d\n", count);

    CloseLibrary((struct Library *)GfxBase);
    return 0;
}
