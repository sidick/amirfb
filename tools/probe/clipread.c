/*
 * clipread -- issue #79 live-test companion: dump clipboard.device unit
 * 0's FTXT text content to stdout (raw CHRS bytes, no conversion), so a
 * host-side test can verify that an RFB ClientCutText paste really
 * landed on the Amiga clipboard. Straight from the RKRM Devices
 * clipboard chapter's read pattern: check FORM/<len>/FTXT, walk chunks
 * collecting CHRS, then read to end-of-clip (the mandatory extra read
 * whose io_Actual == 0 -- without it the unit stays busy for every
 * other clipboard user).
 *
 * Prints "NO FTXT" if the clipboard is empty or holds something else.
 */
#include <exec/types.h>
#include <exec/ports.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <devices/clipboard.h>
#include <stdio.h>

static struct MsgPort *mp;
static struct IOClipReq *ior;

static LONG clip_read(void *buf, LONG len)
{
    ior->io_Command = CMD_READ;
    ior->io_Data    = (STRPTR)buf;
    ior->io_Length  = len;
    DoIO((struct IORequest *)ior);
    return ior->io_Error ? -1 : ior->io_Actual;
}

static void read_done(void)
{
    UBYTE sink[256];
    while (clip_read(sink, sizeof(sink)) > 0)
        ;
}

int main(void)
{
    UBYTE hdr[12];
    int rc = 0;

    mp = CreateMsgPort();
    ior = mp ? (struct IOClipReq *)CreateIORequest(mp, sizeof(struct IOClipReq)) : NULL;
    if (!ior || OpenDevice((STRPTR)"clipboard.device", 0,
                           (struct IORequest *)ior, 0) != 0) {
        printf("clipboard.device open failed\n");
        return 20;
    }

    ior->io_Offset = 0;
    ior->io_Error  = 0;
    ior->io_ClipID = 0;

    if (clip_read(hdr, 12) == 12 &&
        hdr[0] == 'F' && hdr[1] == 'O' && hdr[2] == 'R' && hdr[3] == 'M' &&
        hdr[8] == 'F' && hdr[9] == 'T' && hdr[10] == 'X' && hdr[11] == 'T') {
        UBYTE chunk[8];
        while (clip_read(chunk, 8) == 8) {
            ULONG size = ((ULONG)chunk[4] << 24) | ((ULONG)chunk[5] << 16) |
                         ((ULONG)chunk[6] << 8) | (ULONG)chunk[7];
            if (chunk[0] == 'C' && chunk[1] == 'H' &&
                chunk[2] == 'R' && chunk[3] == 'S') {
                static UBYTE text[16384];
                LONG got;
                if (size > sizeof(text))
                    size = sizeof(text);
                got = clip_read(text, (LONG)size);
                if (got > 0)
                    fwrite(text, 1, (size_t)got, stdout);
                if (size & 1)
                    ior->io_Offset += 1;   /* pad byte */
            } else {
                ior->io_Offset += (size + 1) & ~1UL;   /* skip foreign chunk */
            }
        }
    } else {
        printf("NO FTXT\n");
        rc = 5;
    }

    read_done();
    CloseDevice((struct IORequest *)ior);
    DeleteIORequest((struct IORequest *)ior);
    DeleteMsgPort(mp);
    return rc;
}
