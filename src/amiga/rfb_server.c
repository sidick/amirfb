/*
 * rfb_server.c -- Phase 1 RFB server process for amirfb.card.
 *
 * See rfb_server.h. Bridges the portable, transport-agnostic RFB core
 * (src/rfb/) onto bsdsocket.library: one client at a time, always a
 * full-frame Raw update on any FramebufferUpdateRequest. Networking
 * pattern (opportunistic OpenLibrary, dotted-quad/hostname handling
 * where relevant) follows ~/src/amiauth/src/amiga/sntp.c.
 *
 * DOSBase is opened once in amirfb_card.c's InitCard (needed there for
 * CreateNewProcTagList) and shared via the library's data segment, same
 * as SysBase -- this process and InitCard's caller run the same
 * resident code, so no re-opening is needed here.
 */
#include <exec/types.h>
#include <exec/execbase.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/socket.h>
#include <clib/debug_protos.h>

#include <sys/socket.h>
#include <netinet/in.h>

#include <string.h>

#include "rfb_server.h"
#include "../card/amirfb_card.h"
#include "../rfb/rfb_types.h"
#include "../rfb/rfb_proto.h"
#include "../rfb/rfb_pixfmt.h"
#include "../rfb/rfb_encode.h"
#include "../rfb/rfb_session.h"

extern struct ExecBase *SysBase;
/* DOSBase: declared extern by <proto/dos.h> itself, opened once in
 * amirfb_card.c's InitCard, shared via this resident data segment.
 *
 * SocketBase: <proto/bsdsocket.h> (via <proto/socket.h>) also only
 * extern-declares this -- its inline call macros for socket()/bind()/
 * send()/etc. reference the file-scope global by that exact name, so it
 * must be a real definition here, not a local variable inside
 * AmirfbServerTask (a local of the same name would silently NOT be what
 * those macros read, leaving the real global undefined at link time). */
struct Library *SocketBase;

#define AMIRFB_RFB_PORT     5900
#define AMIRFB_BSDSOCKET_RETRIES  30   /* ~30s at 1s/try: stack may not be
                                        * up yet this early in boot */

static UBYTE *g_framebuffer;

void AmirfbServerSetFramebuffer(UBYTE *framebuffer)
{
    g_framebuffer = framebuffer;
}

struct conn {
    int fd;
};

static int sock_write(void *ctx, const uint8_t *buf, size_t len)
{
    struct conn *c = ctx;
    while (len > 0) {
        long n = send(c->fd, (char *)buf, (long)len, 0);
        if (n <= 0)
            return -1;
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

/* Phase 1 has exactly one mode and the arena has no row padding (stride
 * == width * bytespp exactly), so the whole framebuffer is one
 * contiguous blob -- no need to route through rfb_encode_raw()'s
 * per-row loop or a second staging buffer the size of the framebuffer. */
static void on_update_request(void *ctx, int incremental, uint16_t x,
                              uint16_t y, uint16_t w, uint16_t h)
{
    struct conn *c = ctx;
    uint8_t hdr[4 + RFB_RECT_HEADER_LEN];
    size_t n;

    (void)incremental; (void)x; (void)y; (void)w; (void)h;

    n  = rfb_write_update_header(hdr, 1);
    n += rfb_write_rect_header(hdr + n, 0, 0, AMIRFB_FIXED_WIDTH,
                               AMIRFB_FIXED_HEIGHT, RFB_ENC_RAW);
    if (sock_write(c, hdr, n) < 0)
        return;
    sock_write(c, g_framebuffer, AMIRFB_FRAMEBUFFER_SIZE);
}

static void serve_connection(int fd)
{
    struct conn c;
    rfb_session sess;
    rfb_session_cfg cfg;
    rfb_session_ops ops;
    uint8_t buf[256];
    long n;

    memset(&cfg, 0, sizeof(cfg));
    cfg.width  = AMIRFB_FIXED_WIDTH;
    cfg.height = AMIRFB_FIXED_HEIGHT;
    rfb_pixfmt_r5g6b5(&cfg.pixfmt);
    cfg.name     = "AmiRFB";
    cfg.name_len = 6;

    memset(&ops, 0, sizeof(ops));
    ops.write             = sock_write;
    ops.on_update_request = on_update_request;

    c.fd = fd;
    if (rfb_session_start(&sess, &cfg, &ops, &c) < 0) {
        KPrintF((CONST_STRPTR)"amirfb: serve_connection: rfb_session_start failed, fd=%ld\n",
                (LONG)fd);
        return;
    }

    while ((n = recv(fd, (char *)buf, sizeof(buf), 0)) > 0)
        if (rfb_session_input(&sess, buf, (size_t)n) < 0)
            break;
}

void AmirfbServerTask(void)
{
    int lfd = -1;
    int tries;
    int one = 1;
    struct sockaddr_in addr;

    for (tries = 0; tries < AMIRFB_BSDSOCKET_RETRIES && !SocketBase; tries++) {
        SocketBase = OpenLibrary((STRPTR)"bsdsocket.library", 4);
        if (!SocketBase)
            Delay(50);   /* 1 second (50 ticks) */
    }
    if (!SocketBase) {
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: bsdsocket.library never opened\n");
        return;          /* no TCP/IP stack ever came up -- give up quietly */
    }

    lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: socket() failed\n");
        goto done;
    }

    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, (char *)&one, sizeof(one));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(AMIRFB_RFB_PORT);

    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: bind() port %ld failed\n",
                (LONG)AMIRFB_RFB_PORT);
        goto done;
    }
    if (listen(lfd, 1) < 0) {
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: listen() failed\n");
        goto done;
    }

    KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: listening on port %ld\n",
            (LONG)AMIRFB_RFB_PORT);

    for (;;) {
        int fd = accept(lfd, NULL, NULL);
        if (fd < 0)
            continue;
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: client connected, fd=%ld\n",
                (LONG)fd);
        serve_connection(fd);
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: client disconnected, fd=%ld\n",
                (LONG)fd);
        CloseSocket(fd);
    }

done:
    if (lfd >= 0)
        CloseSocket(lfd);
    CloseLibrary(SocketBase);
}
