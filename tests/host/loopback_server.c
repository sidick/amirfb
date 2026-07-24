/*
 * loopback_server -- host-side RFB server harness for interop testing.
 *
 * Serves a deterministic synthetic 800x600 R5G6B5 framebuffer (pixel at
 * (x,y) = (x + 3*y) & 0xFFFF, big-endian) through the portable session
 * core over a real TCP socket, so a genuine RFB client can exercise the
 * handshake and update path. Accepts connections sequentially until
 * killed. Prints "PORT <n>" on stdout once listening.
 *
 * This is test scaffolding: the Amiga server task (Phase 1.3) is the
 * production owner of this wiring.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../../src/rfb/rfb_proto.h"
#include "../../src/rfb/rfb_session.h"
#include "../../src/rfb/rfb_encode.h"

#define FB_W 800
#define FB_H 600
#define FB_BPP 2
#define FB_STRIDE (FB_W * FB_BPP)

static uint8_t fb[FB_H * FB_STRIDE];

struct conn {
    int fd;
    rfb_session sess;
};

static void fill_fb(void)
{
    int x, y;
    for (y = 0; y < FB_H; y++) {
        uint8_t *row = fb + y * FB_STRIDE;
        for (x = 0; x < FB_W; x++) {
            uint16_t v = (uint16_t)((x + 3 * y) & 0xFFFF);
            row[x * 2] = (uint8_t)(v >> 8);
            row[x * 2 + 1] = (uint8_t)v;
        }
    }
}

static int conn_write(void *ctx, const uint8_t *buf, size_t len)
{
    struct conn *c = ctx;
    while (len > 0) {
        ssize_t n = write(c->fd, buf, len);
        if (n <= 0)
            return -1;
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

static void on_update_request(void *ctx, int incremental, uint16_t x,
                              uint16_t y, uint16_t w, uint16_t h)
{
    struct conn *c = ctx;
    static uint8_t out[4 + RFB_RECT_HEADER_LEN + sizeof(fb)];
    size_t n;

    (void)incremental;  /* no dirty tracking here: always send the region */

    if (x >= FB_W || y >= FB_H)
        return;
    if (w > FB_W - x) w = FB_W - x;
    if (h > FB_H - y) h = FB_H - y;

    n = rfb_write_update_header(out, 1);
    n += rfb_encode_raw(out + n, fb, FB_STRIDE, x, y, w, h, FB_BPP);
    conn_write(c, out, n);
}

static void serve(int fd)
{
    struct conn c;
    rfb_session_cfg cfg;
    rfb_session_ops ops;
    uint8_t buf[4096];
    ssize_t n;

    memset(&cfg, 0, sizeof(cfg));
    cfg.width = FB_W;
    cfg.height = FB_H;
    rfb_pixfmt_r5g6b5(&cfg.pixfmt);
    cfg.name = "AmiRFB loopback";
    cfg.name_len = 15;

    memset(&ops, 0, sizeof(ops));
    ops.write = conn_write;
    ops.on_update_request = on_update_request;

    c.fd = fd;
    if (rfb_session_start(&c.sess, &cfg, &ops, &c) < 0)
        return;

    while ((n = read(fd, buf, sizeof(buf))) > 0)
        if (rfb_session_input(&c.sess, buf, (size_t)n) < 0)
            break;
}

int main(void)
{
    int lfd, one = 1;
    struct sockaddr_in sa;
    socklen_t salen = sizeof(sa);

    signal(SIGPIPE, SIG_IGN);
    fill_fb();

    lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) { perror("socket"); return 1; }
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = 0;    /* ephemeral */
    if (bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) < 0 ||
        listen(lfd, 4) < 0 ||
        getsockname(lfd, (struct sockaddr *)&sa, &salen) < 0) {
        perror("bind/listen");
        return 1;
    }

    printf("PORT %d\n", ntohs(sa.sin_port));
    fflush(stdout);

    for (;;) {
        int fd = accept(lfd, NULL, NULL);
        if (fd < 0)
            continue;
        serve(fd);
        close(fd);
    }
}
