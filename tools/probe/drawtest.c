/*
 * drawtest -- open a screen on our board's registered DisplayID and draw
 * a recognizable, unmissable test pattern into it (four colour bands),
 * then hold the screen open indefinitely so an RFB client can connect
 * and read real rendered pixels.
 *
 * Uses p96RectFill (not SetAPen/RectFill) since our mode is truecolor
 * (RGBFB_R5G6B5), matching the P96 SDK's own OpenScreen.c convention for
 * non-CLUT formats.
 *
 * Diagnostic output goes through raw dos.library Open/Write/Close, not
 * stdio -- a backgrounded (Run) process's buffered stdio may never flush
 * to a redirected file before being killed, which stdio alone can't
 * distinguish from "still running, drawing fine".
 *
 * Usage: drawtest <hex-modeid> <output-path>
 *   e.g. drawtest 60001102 Source:build/out/drawtest.log
 */
#include <exec/types.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dos.h>
#include <proto/intuition.h>
#include <proto/picasso96.h>
#include <intuition/screens.h>
#include <stdio.h>
#include <stdlib.h>

struct Library *P96Base;

static BPTR logfh;

/* minimal strlen so we don't depend on stdio buffering at all here */
static long mystrlen(const char *s) { long n = 0; while (s[n]) n++; return n; }

static void wlog(const char *msg)
{
    if (logfh)
        Write(logfh, (APTR)msg, (LONG)mystrlen(msg));
}

static void loghex(ULONG v)
{
    char buf[11];
    int i;
    buf[0] = '0'; buf[1] = 'x';
    for (i = 0; i < 8; i++) {
        int nib = (v >> ((7 - i) * 4)) & 0xF;
        buf[2 + i] = (nib < 10) ? ('0' + nib) : ('A' + nib - 10);
    }
    buf[10] = '\n';
    if (logfh)
        Write(logfh, buf, 11);
}

int main(int argc, char **argv)
{
    ULONG modeid;
    struct Screen *sc;
    struct RastPort *rp;
    UWORD band;
    ULONG bmaddr;

    if (argc < 3) {
        printf("usage: drawtest <hex-modeid> <output-path>\n");
        return 10;
    }
    modeid = strtoul(argv[1], NULL, 16);
    logfh = Open((STRPTR)argv[2], MODE_NEWFILE);

    P96Base = OpenLibrary((CONST_STRPTR)"Picasso96API.library", 2);
    if (!P96Base) { wlog("no Picasso96API.library\n"); goto done; }

    IntuitionBase = (struct IntuitionBase *)OpenLibrary((CONST_STRPTR)"intuition.library", 39);
    if (!IntuitionBase) { wlog("no intuition.library\n"); goto done; }

    sc = p96OpenScreenTags(P96SA_DisplayID, modeid,
                           P96SA_Title, (ULONG)"AmiRFB drawtest",
                           TAG_DONE);
    if (!sc) {
        wlog("p96OpenScreenTags failed\n");
        goto done;
    }
    wlog("screen open\n");

    rp = &sc->RastPort;
    bmaddr = p96GetBitMapAttr(rp->BitMap, P96BMA_MEMORY);
    wlog("bitmap memory address: ");
    loghex(bmaddr);
    wlog("ISONBOARD: ");
    loghex(p96GetBitMapAttr(rp->BitMap, P96BMA_ISONBOARD));
    wlog("BOARDMEMBASE: ");
    loghex(p96GetBitMapAttr(rp->BitMap, P96BMA_BOARDMEMBASE));
    wlog("BYTESPERROW: ");
    loghex(p96GetBitMapAttr(rp->BitMap, P96BMA_BYTESPERROW));

    band = sc->Height / 4;

    p96RectFill(rp, 0,          0,          sc->Width - 1, band - 1,     0xFF0000); /* red    */
    p96RectFill(rp, 0,          band,       sc->Width - 1, band*2 - 1,   0x00FF00); /* green  */
    p96RectFill(rp, 0,          band*2,     sc->Width - 1, band*3 - 1,   0x0000FF); /* blue   */
    p96RectFill(rp, 0,          band*3,     sc->Width - 1, sc->Height-1, 0xFFFFFF); /* white  */

    wlog("drawn: red/green/blue/white bands\n");
    wlog("holding screen open\n");
    if (logfh) { Close(logfh); logfh = 0; }

    for (;;)
        Delay(50);

done:
    if (logfh)
        Close(logfh);
    return 0;
}
