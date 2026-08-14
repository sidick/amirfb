/*
 * Host unit tests for the RFB session state machine: all three protocol
 * versions, event delivery, and byte-at-a-time (dribble) feeding.
 */
#include <stdio.h>
#include <string.h>

#include "../../src/rfb/rfb_proto.h"
#include "../../src/rfb/rfb_session.h"
#include "../../src/rfb/rfb_encode.h"
#include "../../src/rfb/rfb_des.h"

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        failures++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

/* Sink capturing session output and events. */
static struct {
    uint8_t out[4096];
    size_t outlen;
    int updates, keys, pointers, pixfmts, encsets;
    uint16_t last_x, last_y, last_w, last_h;
    int last_incremental;
    uint32_t last_keysym;
    int last_down;
    size_t last_nenc;
    int32_t last_encs[RFB_SESSION_MAX_ENCODINGS];
} sink;

static int sink_write(void *ctx, const uint8_t *buf, size_t len)
{
    (void)ctx;
    if (sink.outlen + len > sizeof(sink.out))
        return -1;
    memcpy(sink.out + sink.outlen, buf, len);
    sink.outlen += len;
    return 0;
}

static void sink_update(void *ctx, int inc, uint16_t x, uint16_t y,
                        uint16_t w, uint16_t h)
{
    (void)ctx;
    sink.updates++;
    sink.last_incremental = inc;
    sink.last_x = x; sink.last_y = y; sink.last_w = w; sink.last_h = h;
}

static void sink_key(void *ctx, int down, uint32_t keysym)
{
    (void)ctx;
    sink.keys++;
    sink.last_down = down;
    sink.last_keysym = keysym;
}

static void sink_pointer(void *ctx, uint8_t buttons, uint16_t x, uint16_t y)
{
    (void)ctx;
    sink.pointers++;
    sink.last_x = x; sink.last_y = y;
    sink.last_down = buttons;
}

static void sink_pixfmt(void *ctx, const rfb_pixfmt *pf)
{
    (void)ctx; (void)pf;
    sink.pixfmts++;
}

static void sink_encodings(void *ctx, const int32_t *encs, size_t n)
{
    (void)ctx;
    sink.encsets++;
    sink.last_nenc = n;
    memcpy(sink.last_encs, encs, n * sizeof(*encs));
}

/* Deterministic stand-in for real randomness: fine for tests, where the
 * whole point is computing the expected DES response independently and
 * checking the session matches it, not exercising real entropy. */
static void sink_fill_random(void *ctx, uint8_t *buf, size_t len)
{
    size_t i;
    (void)ctx;
    for (i = 0; i < len; i++)
        buf[i] = (uint8_t)(0xA0 + i);
}

static const rfb_session_ops OPS = {
    sink_write, sink_update, sink_key, sink_pointer,
    sink_pixfmt, sink_encodings, sink_fill_random,
    NULL /* on_cut_text: legacy discard behaviour, covered explicitly */
};

static void cfg_800x600(rfb_session_cfg *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->width = 800;
    cfg->height = 600;
    rfb_pixfmt_r5g6b5(&cfg->pixfmt);
    cfg->name = "AmiRFB";
    cfg->name_len = 6;
}

static void reset_sink(void)
{
    memset(&sink, 0, sizeof(sink));
}

/* Feed data either whole or one byte at a time. */
static int feed(rfb_session *s, const void *data, size_t len, int dribble)
{
    const uint8_t *p = data;
    size_t i;
    if (!dribble)
        return rfb_session_input(s, p, len);
    for (i = 0; i < len; i++)
        if (rfb_session_input(s, p + i, 1) < 0)
            return -1;
    return 0;
}

static void test_handshake_38(int dribble)
{
    rfb_session s;
    rfb_session_cfg cfg;
    uint8_t msg[20];

    reset_sink();
    cfg_800x600(&cfg);
    CHECK(rfb_session_start(&s, &cfg, &OPS, NULL) == 0);
    CHECK(sink.outlen == 12);
    CHECK(memcmp(sink.out, RFB_VERSION_STRING_3_8, 12) == 0);

    sink.outlen = 0;
    CHECK(feed(&s, "RFB 003.008\n", 12, dribble) == 0);
    CHECK(s.version == RFB_VER_3_8);
    CHECK(sink.outlen == 2);                        /* security list */
    CHECK(sink.out[0] == 1 && sink.out[1] == RFB_SEC_NONE);

    sink.outlen = 0;
    msg[0] = RFB_SEC_NONE;
    CHECK(feed(&s, msg, 1, dribble) == 0);
    CHECK(sink.outlen == 4);                        /* SecurityResult OK */
    CHECK(rfb_get_u32(sink.out) == RFB_SEC_RESULT_OK);

    sink.outlen = 0;
    msg[0] = 1;                                     /* ClientInit: shared */
    CHECK(feed(&s, msg, 1, dribble) == 0);
    CHECK(s.shared == 1);
    CHECK(rfb_session_established(&s));
    CHECK(sink.outlen == RFB_SERVER_INIT_FIXED_LEN + 6);
    CHECK(rfb_get_u16(sink.out) == 800);
    CHECK(rfb_get_u16(sink.out + 2) == 600);
    CHECK(memcmp(sink.out + RFB_SERVER_INIT_FIXED_LEN, "AmiRFB", 6) == 0);

    /* FramebufferUpdateRequest */
    reset_sink();
    msg[0] = RFB_MSG_FRAMEBUFFER_UPDATE_REQUEST;
    msg[1] = 0;
    rfb_put_u16(msg + 2, 10); rfb_put_u16(msg + 4, 20);
    rfb_put_u16(msg + 6, 640); rfb_put_u16(msg + 8, 480);
    CHECK(feed(&s, msg, 10, dribble) == 0);
    CHECK(sink.updates == 1 && !sink.last_incremental);
    CHECK(sink.last_x == 10 && sink.last_y == 20);
    CHECK(sink.last_w == 640 && sink.last_h == 480);

    /* KeyEvent down for 'A' */
    msg[0] = RFB_MSG_KEY_EVENT;
    msg[1] = 1;
    rfb_put_u16(msg + 2, 0);
    rfb_put_u32(msg + 4, 0x41);
    CHECK(feed(&s, msg, 8, dribble) == 0);
    CHECK(sink.keys == 1 && sink.last_down == 1 && sink.last_keysym == 0x41);

    /* PointerEvent */
    msg[0] = RFB_MSG_POINTER_EVENT;
    msg[1] = 0x01;
    rfb_put_u16(msg + 2, 100); rfb_put_u16(msg + 4, 200);
    CHECK(feed(&s, msg, 6, dribble) == 0);
    CHECK(sink.pointers == 1 && sink.last_x == 100 && sink.last_y == 200);

    /* SetEncodings: Raw, Hextile, Cursor pseudo */
    msg[0] = RFB_MSG_SET_ENCODINGS;
    msg[1] = 0;
    rfb_put_u16(msg + 2, 3);
    rfb_put_s32(msg + 4, RFB_ENC_RAW);
    rfb_put_s32(msg + 8, RFB_ENC_HEXTILE);
    rfb_put_s32(msg + 12, RFB_ENC_PSEUDO_CURSOR);
    CHECK(feed(&s, msg, 16, dribble) == 0);
    CHECK(sink.encsets == 1 && sink.last_nenc == 3);
    CHECK(sink.last_encs[2] == RFB_ENC_PSEUDO_CURSOR);
    CHECK(s.num_encodings == 3);

    /* SetPixelFormat to 32-bit */
    {
        rfb_pixfmt pf32;
        rfb_pixfmt_a8r8g8b8(&pf32);
        msg[0] = RFB_MSG_SET_PIXEL_FORMAT;
        msg[1] = msg[2] = msg[3] = 0;
        rfb_pixfmt_write(&pf32, msg + 4);
        CHECK(feed(&s, msg, 20, dribble) == 0);
        CHECK(sink.pixfmts == 1);
        CHECK(s.client_pixfmt.bits_per_pixel == 32);
    }

    /* ClientCutText payload is skipped, and the next message still parses */
    {
        uint8_t cut[8 + 5 + 6];
        cut[0] = RFB_MSG_CLIENT_CUT_TEXT;
        cut[1] = cut[2] = cut[3] = 0;
        rfb_put_u32(cut + 4, 5);
        memcpy(cut + 8, "hello", 5);
        cut[13] = RFB_MSG_POINTER_EVENT;
        cut[14] = 0;
        rfb_put_u16(cut + 15, 7); rfb_put_u16(cut + 17, 9);
        CHECK(feed(&s, cut, sizeof(cut), dribble) == 0);
        CHECK(sink.pointers == 2 && sink.last_x == 7 && sink.last_y == 9);
    }
}

/* Advances a fresh session through 3.8/None/ClientInit(shared) to
 * established, discarding handshake specifics already covered by
 * test_handshake_38 -- shared setup for the DesktopSize/SetDesktopSize
 * tests below (issue #13). */
static void establish_38_ops(rfb_session *s, rfb_session_cfg *cfg,
                             const rfb_session_ops *ops)
{
    uint8_t b;
    CHECK(rfb_session_start(s, cfg, ops, NULL) == 0);
    CHECK(rfb_session_input(s, (const uint8_t *)"RFB 003.008\n", 12) == 0);
    b = RFB_SEC_NONE;
    CHECK(rfb_session_input(s, &b, 1) == 0);
    b = 1;
    CHECK(rfb_session_input(s, &b, 1) == 0);
    CHECK(rfb_session_established(s));
}

static void establish_38(rfb_session *s, rfb_session_cfg *cfg)
{
    establish_38_ops(s, cfg, &OPS);
}

/* issue #79: ClientCutText collection into a caller-supplied buffer. */
static struct {
    uint8_t text[32];
    size_t len;
    int count;
} cutsink;

static void sink_cut_text(void *ctx, const uint8_t *text, size_t len)
{
    (void)ctx;
    cutsink.count++;
    cutsink.len = len;
    if (len <= sizeof(cutsink.text))
        memcpy(cutsink.text, text, len);
}

static const rfb_session_ops OPS_CUT = {
    sink_write, sink_update, sink_key, sink_pointer,
    sink_pixfmt, sink_encodings, sink_fill_random, sink_cut_text
};

static void test_cut_text_collected(int dribble)
{
    rfb_session s;
    rfb_session_cfg cfg;
    uint8_t cutbuf[16];
    uint8_t msg[8 + 20 + 6];

    reset_sink();
    memset(&cutsink, 0, sizeof(cutsink));
    cfg_800x600(&cfg);
    cfg.cut_text_buf = cutbuf;
    cfg.cut_text_cap = sizeof(cutbuf);
    establish_38_ops(&s, &cfg, &OPS_CUT);

    /* Exact-cap payload delivered, and the following message still
     * parses (proves the collect state hands back cleanly). */
    msg[0] = RFB_MSG_CLIENT_CUT_TEXT;
    msg[1] = msg[2] = msg[3] = 0;
    rfb_put_u32(msg + 4, 16);
    memcpy(msg + 8, "hello amiga clip", 16);
    msg[24] = RFB_MSG_POINTER_EVENT;
    msg[25] = 0;
    rfb_put_u16(msg + 26, 3); rfb_put_u16(msg + 28, 4);
    CHECK(feed(&s, msg, 8 + 16 + 6, dribble) == 0);
    CHECK(cutsink.count == 1);
    CHECK(cutsink.len == 16);
    CHECK(memcmp(cutsink.text, "hello amiga clip", 16) == 0);
    CHECK(sink.pointers == 1 && sink.last_x == 3 && sink.last_y == 4);

    /* One byte over the cap: dropped WHOLE (no callback, no truncated
     * delivery), and the parser stays in sync for the next message. */
    rfb_put_u32(msg + 4, 17);
    memcpy(msg + 8, "hello amiga clip!", 17);
    msg[25] = RFB_MSG_POINTER_EVENT;
    msg[26] = 0;
    rfb_put_u16(msg + 27, 5); rfb_put_u16(msg + 29, 6);
    CHECK(feed(&s, msg, 8 + 17 + 6, dribble) == 0);
    CHECK(cutsink.count == 1);
    CHECK(sink.pointers == 2 && sink.last_x == 5 && sink.last_y == 6);

    /* Negative length -- the ExtendedClipboard escape (|len| gives the
     * byte count). We never advertise the pseudo-encoding, so exactly
     * |len| bytes are skipped and the stream stays in sync -- the old
     * unsigned read would have tried to skip ~4GB here. */
    rfb_put_u32(msg + 4, (uint32_t)-8);
    memset(msg + 8, 0xEE, 8);
    msg[16] = RFB_MSG_POINTER_EVENT;
    msg[17] = 0;
    rfb_put_u16(msg + 18, 7); rfb_put_u16(msg + 20, 8);
    CHECK(feed(&s, msg, 8 + 8 + 6, dribble) == 0);
    CHECK(cutsink.count == 1);
    CHECK(sink.pointers == 3 && sink.last_x == 7 && sink.last_y == 8);

    /* Zero length: no callback, no state disturbance. */
    rfb_put_u32(msg + 4, 0);
    msg[8] = RFB_MSG_POINTER_EVENT;
    msg[9] = 0;
    rfb_put_u16(msg + 10, 9); rfb_put_u16(msg + 12, 10);
    CHECK(feed(&s, msg, 8 + 6, dribble) == 0);
    CHECK(cutsink.count == 1);
    CHECK(sink.pointers == 4 && sink.last_x == 9 && sink.last_y == 10);
}

static void set_encodings(rfb_session *s, const int32_t *encs, size_t n)
{
    uint8_t msg[4 + RFB_SESSION_MAX_ENCODINGS * 4];
    size_t i;
    msg[0] = RFB_MSG_SET_ENCODINGS;
    msg[1] = 0;
    rfb_put_u16(msg + 2, (uint16_t)n);
    for (i = 0; i < n; i++)
        rfb_put_s32(msg + 4 + i * 4, encs[i]);
    CHECK(rfb_session_input(s, msg, 4 + n * 4) == 0);
}

static void test_notify_resize_ext_desktop_size(void)
{
    rfb_session s;
    rfb_session_cfg cfg;
    int32_t encs[] = { RFB_ENC_RAW, RFB_ENC_PSEUDO_EXT_DESKTOP_SIZE };

    reset_sink();
    cfg_800x600(&cfg);
    establish_38(&s, &cfg);
    set_encodings(&s, encs, 2);

    sink.outlen = 0;
    CHECK(rfb_session_notify_resize(&s, 640, 480) == 0);
    CHECK(sink.outlen == 4 + RFB_EXT_DESKTOP_SIZE_LEN);
    CHECK(sink.out[0] == RFB_MSG_FRAMEBUFFER_UPDATE);
    CHECK(rfb_get_u16(sink.out + 2) == 1);   /* nrects */
    {
        const uint8_t *rect = sink.out + 4;
        CHECK((int32_t)rfb_get_u32(rect + 8) == RFB_ENC_PSEUDO_EXT_DESKTOP_SIZE);
        CHECK(rfb_get_u16(rect + 2) == RFB_EXT_DESKTOP_STATUS_OK);
        CHECK(rfb_get_u16(rect + 4) == 640 && rfb_get_u16(rect + 6) == 480);
    }
    CHECK(s.cfg.width == 640 && s.cfg.height == 480);
}

static void test_notify_resize_plain_desktop_size(void)
{
    rfb_session s;
    rfb_session_cfg cfg;
    int32_t encs[] = { RFB_ENC_RAW, RFB_ENC_PSEUDO_DESKTOP_SIZE };

    reset_sink();
    cfg_800x600(&cfg);
    establish_38(&s, &cfg);
    set_encodings(&s, encs, 2);

    sink.outlen = 0;
    CHECK(rfb_session_notify_resize(&s, 1024, 768) == 0);
    CHECK(sink.outlen == 4 + RFB_RECT_HEADER_LEN);
    CHECK(sink.out[0] == RFB_MSG_FRAMEBUFFER_UPDATE);
    {
        const uint8_t *rect = sink.out + 4;
        CHECK(rfb_get_u16(rect + 0) == 0 && rfb_get_u16(rect + 2) == 0); /* x, y ignored */
        CHECK(rfb_get_u16(rect + 4) == 1024 && rfb_get_u16(rect + 6) == 768);
        CHECK((int32_t)rfb_get_u32(rect + 8) == RFB_ENC_PSEUDO_DESKTOP_SIZE);
    }
}

static void test_notify_resize_unsupported_client(void)
{
    rfb_session s;
    rfb_session_cfg cfg;
    int32_t encs[] = { RFB_ENC_RAW, RFB_ENC_HEXTILE };  /* neither DesktopSize variant */

    reset_sink();
    cfg_800x600(&cfg);
    establish_38(&s, &cfg);
    set_encodings(&s, encs, 2);

    sink.outlen = 0;
    CHECK(rfb_session_notify_resize(&s, 1024, 768) == -1);
    CHECK(sink.outlen == 0);    /* nothing sent -- caller must disconnect */
}

/* SetDesktopSize (client message 251, a TigerVNC/RealVNC extension) is
 * always declined -- the request's own width/height/screen-layout content
 * is irrelevant, so this deliberately asks for something other than our
 * current geometry to prove the reply echoes OUR size, not theirs. */
static void test_set_desktop_size_declined(int dribble)
{
    rfb_session s;
    rfb_session_cfg cfg;
    uint8_t msg[8 + RFB_EXT_DESKTOP_SCREEN_LEN];

    reset_sink();
    cfg_800x600(&cfg);
    establish_38(&s, &cfg);

    msg[0] = RFB_MSG_SET_DESKTOP_SIZE;
    msg[1] = 0;
    rfb_put_u16(msg + 2, 1024);
    rfb_put_u16(msg + 4, 768);
    msg[6] = 1;   /* number-of-screens */
    msg[7] = 0;
    rfb_put_u32(msg + 8, 0);
    rfb_put_u16(msg + 12, 0); rfb_put_u16(msg + 14, 0);
    rfb_put_u16(msg + 16, 1024); rfb_put_u16(msg + 18, 768);
    rfb_put_u32(msg + 20, 0);

    sink.outlen = 0;
    CHECK(feed(&s, msg, sizeof(msg), dribble) == 0);
    CHECK(rfb_session_established(&s));       /* declined, not disconnected */
    CHECK(sink.outlen == 4 + RFB_EXT_DESKTOP_SIZE_LEN);
    {
        const uint8_t *rect = sink.out + 4;
        CHECK(rfb_get_u16(rect + 2) == RFB_EXT_DESKTOP_STATUS_PROHIBITED);
        /* Echoes OUR current geometry (800x600), not what the client asked for. */
        CHECK(rfb_get_u16(rect + 4) == 800 && rfb_get_u16(rect + 6) == 600);
    }

    /* Session still parses correctly afterward -- not left mid-message. */
    {
        uint8_t ptr[6];
        ptr[0] = RFB_MSG_POINTER_EVENT;
        ptr[1] = 0;
        rfb_put_u16(ptr + 2, 7); rfb_put_u16(ptr + 4, 9);
        CHECK(feed(&s, ptr, sizeof(ptr), dribble) == 0);
        CHECK(sink.pointers == 1 && sink.last_x == 7 && sink.last_y == 9);
    }
}

static void test_set_desktop_size_zero_screens(void)
{
    rfb_session s;
    rfb_session_cfg cfg;
    uint8_t msg[8];

    reset_sink();
    cfg_800x600(&cfg);
    establish_38(&s, &cfg);

    msg[0] = RFB_MSG_SET_DESKTOP_SIZE;
    msg[1] = 0;
    rfb_put_u16(msg + 2, 640); rfb_put_u16(msg + 4, 480);
    msg[6] = 0;   /* number-of-screens: nothing to skip, decline is immediate */
    msg[7] = 0;

    sink.outlen = 0;
    CHECK(rfb_session_input(&s, msg, sizeof(msg)) == 0);
    CHECK(rfb_session_established(&s));
    CHECK(sink.outlen == 4 + RFB_EXT_DESKTOP_SIZE_LEN);
}

static void test_handshake_33(void)
{
    rfb_session s;
    rfb_session_cfg cfg;
    uint8_t b;

    reset_sink();
    cfg_800x600(&cfg);
    CHECK(rfb_session_start(&s, &cfg, &OPS, NULL) == 0);

    sink.outlen = 0;
    CHECK(rfb_session_input(&s, (const uint8_t *)"RFB 003.003\n", 12) == 0);
    CHECK(s.version == RFB_VER_3_3);
    CHECK(sink.outlen == 4);                    /* u32 security type */
    CHECK(rfb_get_u32(sink.out) == RFB_SEC_NONE);

    sink.outlen = 0;
    b = 0;                                      /* ClientInit: exclusive */
    CHECK(rfb_session_input(&s, &b, 1) == 0);
    CHECK(s.shared == 0);
    CHECK(rfb_session_established(&s));
    CHECK(sink.outlen == RFB_SERVER_INIT_FIXED_LEN + 6);
}

static void test_handshake_37(void)
{
    rfb_session s;
    rfb_session_cfg cfg;
    uint8_t b;

    reset_sink();
    cfg_800x600(&cfg);
    CHECK(rfb_session_start(&s, &cfg, &OPS, NULL) == 0);

    sink.outlen = 0;
    CHECK(rfb_session_input(&s, (const uint8_t *)"RFB 003.007\n", 12) == 0);
    CHECK(s.version == RFB_VER_3_7);
    CHECK(sink.outlen == 2);

    sink.outlen = 0;
    b = RFB_SEC_NONE;
    CHECK(rfb_session_input(&s, &b, 1) == 0);
    CHECK(sink.outlen == 0);        /* 3.7: no SecurityResult for None */

    b = 1;
    CHECK(rfb_session_input(&s, &b, 1) == 0);
    CHECK(rfb_session_established(&s));
    CHECK(sink.outlen == RFB_SERVER_INIT_FIXED_LEN + 6);
}

static void test_apple_389_treated_as_38(void)
{
    rfb_session s;
    rfb_session_cfg cfg;

    reset_sink();
    cfg_800x600(&cfg);
    CHECK(rfb_session_start(&s, &cfg, &OPS, NULL) == 0);
    CHECK(rfb_session_input(&s, (const uint8_t *)"RFB 003.889\n", 12) == 0);
    CHECK(s.version == RFB_VER_3_8);
}

static void test_bad_inputs(void)
{
    rfb_session s;
    rfb_session_cfg cfg;
    uint8_t b;

    /* Garbage greeting */
    reset_sink();
    cfg_800x600(&cfg);
    CHECK(rfb_session_start(&s, &cfg, &OPS, NULL) == 0);
    CHECK(rfb_session_input(&s, (const uint8_t *)"HTTP/1.1 200", 12) == -1);

    /* Wrong security choice under 3.8: failure result then dead */
    reset_sink();
    CHECK(rfb_session_start(&s, &cfg, &OPS, NULL) == 0);
    CHECK(rfb_session_input(&s, (const uint8_t *)"RFB 003.008\n", 12) == 0);
    sink.outlen = 0;
    b = RFB_SEC_VNC_AUTH;
    CHECK(rfb_session_input(&s, &b, 1) == -1);
    CHECK(sink.outlen == 4);
    CHECK(rfb_get_u32(sink.out) == RFB_SEC_RESULT_FAILED);
    CHECK(!rfb_session_established(&s));

    /* Unknown message type in normal phase */
    reset_sink();
    CHECK(rfb_session_start(&s, &cfg, &OPS, NULL) == 0);
    CHECK(rfb_session_input(&s, (const uint8_t *)"RFB 003.008\n", 12) == 0);
    b = RFB_SEC_NONE;
    CHECK(rfb_session_input(&s, &b, 1) == 0);
    b = 1;
    CHECK(rfb_session_input(&s, &b, 1) == 0);
    b = 0xFF;
    CHECK(rfb_session_input(&s, &b, 1) == -1);
}

/* Matches sink_fill_random's fixed 0xA0.. pattern and rfb_des.c's own
 * password->key derivation, so tests can independently compute the
 * "correct" response for a given password rather than needing the
 * session to tell them what it expects. */
static void compute_vnc_auth_response(const char *password, uint8_t response[16])
{
    uint8_t key[8], challenge[16];
    rfb_des_ctx ctx;
    size_t i;

    for (i = 0; i < 16; i++)
        challenge[i] = (uint8_t)(0xA0 + i);
    memset(key, 0, sizeof(key));
    for (i = 0; i < 8 && password[i] != '\0'; i++)
        key[i] = (uint8_t)password[i];

    rfb_des_setkey(&ctx, key, RFB_DES_ENCRYPT);
    rfb_des_crypt(&ctx, challenge, response);
    rfb_des_crypt(&ctx, challenge + 8, response + 8);
}

static void cfg_800x600_with_password(rfb_session_cfg *cfg, const char *password)
{
    cfg_800x600(cfg);
    cfg->password = password;
}

static void test_vnc_auth_success_38(void)
{
    rfb_session s;
    rfb_session_cfg cfg;
    uint8_t msg[20];
    uint8_t expect_challenge[16], expect_response[16];
    size_t i;

    for (i = 0; i < 16; i++)
        expect_challenge[i] = (uint8_t)(0xA0 + i);

    reset_sink();
    cfg_800x600_with_password(&cfg, "secret");
    CHECK(rfb_session_start(&s, &cfg, &OPS, NULL) == 0);

    sink.outlen = 0;
    CHECK(rfb_session_input(&s, (const uint8_t *)"RFB 003.008\n", 12) == 0);
    CHECK(sink.outlen == 2);
    CHECK(sink.out[0] == 1 && sink.out[1] == RFB_SEC_VNC_AUTH);

    sink.outlen = 0;
    msg[0] = RFB_SEC_VNC_AUTH;
    CHECK(rfb_session_input(&s, msg, 1) == 0);
    CHECK(sink.outlen == 16);
    CHECK(memcmp(sink.out, expect_challenge, 16) == 0);

    compute_vnc_auth_response("secret", expect_response);
    sink.outlen = 0;
    CHECK(rfb_session_input(&s, expect_response, 16) == 0);
    CHECK(sink.outlen == 4);
    CHECK(rfb_get_u32(sink.out) == RFB_SEC_RESULT_OK);
    CHECK(!rfb_session_established(&s));   /* still need ClientInit */
    /* issue #41: the caller's rate-limiting signal. */
    CHECK(s.auth_ok && !s.auth_failed);

    sink.outlen = 0;
    msg[0] = 1;                            /* ClientInit: shared */
    CHECK(rfb_session_input(&s, msg, 1) == 0);
    CHECK(rfb_session_established(&s));
    CHECK(sink.outlen == RFB_SERVER_INIT_FIXED_LEN + 6);
}

static void test_vnc_auth_wrong_password_38(void)
{
    rfb_session s;
    rfb_session_cfg cfg;
    uint8_t msg[1];
    uint8_t wrong_response[16];

    reset_sink();
    cfg_800x600_with_password(&cfg, "secret");
    CHECK(rfb_session_start(&s, &cfg, &OPS, NULL) == 0);
    CHECK(rfb_session_input(&s, (const uint8_t *)"RFB 003.008\n", 12) == 0);
    msg[0] = RFB_SEC_VNC_AUTH;
    CHECK(rfb_session_input(&s, msg, 1) == 0);

    compute_vnc_auth_response("not-the-password", wrong_response);
    sink.outlen = 0;
    CHECK(rfb_session_input(&s, wrong_response, 16) == -1);
    /* 4-byte FAILED result + 4-byte zero reason-length (3.8 owes both). */
    CHECK(sink.outlen == 8);
    CHECK(rfb_get_u32(sink.out) == RFB_SEC_RESULT_FAILED);
    CHECK(rfb_get_u32(sink.out + 4) == 0);
    CHECK(!rfb_session_established(&s));
    /* issue #41: the caller's rate-limiting signal. */
    CHECK(s.auth_failed && !s.auth_ok);
}

/* issue #41: a connection that never attempts auth at all (no password
 * configured) must not look like either an auth success or an auth
 * failure to the caller's rate-limiting counter. */
static void test_no_password_no_auth_signal(void)
{
    rfb_session s;
    rfb_session_cfg cfg;

    reset_sink();
    cfg_800x600(&cfg);   /* no password */
    CHECK(rfb_session_start(&s, &cfg, &OPS, NULL) == 0);
    CHECK(rfb_session_input(&s, (const uint8_t *)"RFB 003.008\n", 12) == 0);
    CHECK(!s.auth_ok && !s.auth_failed);
}

static void test_vnc_auth_33(void)
{
    rfb_session s;
    rfb_session_cfg cfg;
    uint8_t response[16];
    uint8_t expect_challenge[16];
    size_t i;

    for (i = 0; i < 16; i++)
        expect_challenge[i] = (uint8_t)(0xA0 + i);

    reset_sink();
    cfg_800x600_with_password(&cfg, "secret");
    CHECK(rfb_session_start(&s, &cfg, &OPS, NULL) == 0);

    sink.outlen = 0;
    CHECK(rfb_session_input(&s, (const uint8_t *)"RFB 003.003\n", 12) == 0);
    CHECK(sink.outlen == 4 + 16);           /* forced type + challenge */
    CHECK(rfb_get_u32(sink.out) == RFB_SEC_VNC_AUTH);
    CHECK(memcmp(sink.out + 4, expect_challenge, 16) == 0);

    compute_vnc_auth_response("secret", response);
    sink.outlen = 0;
    CHECK(rfb_session_input(&s, response, 16) == 0);
    CHECK(sink.outlen == 4);                /* 3.3 auth still gets a result */
    CHECK(rfb_get_u32(sink.out) == RFB_SEC_RESULT_OK);

    {
        uint8_t b = 0;
        CHECK(rfb_session_input(&s, &b, 1) == 0);
        CHECK(rfb_session_established(&s));
    }
}

static void test_no_password_means_none_only(void)
{
    /* Regression check: the zero-initialised default (password == NULL)
     * must behave exactly as it did before this field existed. */
    rfb_session s;
    rfb_session_cfg cfg;

    reset_sink();
    cfg_800x600(&cfg);
    CHECK(cfg.password == NULL);
    CHECK(rfb_session_start(&s, &cfg, &OPS, NULL) == 0);
    sink.outlen = 0;
    CHECK(rfb_session_input(&s, (const uint8_t *)"RFB 003.008\n", 12) == 0);
    CHECK(sink.out[1] == RFB_SEC_NONE);
}

int main(void)
{
    test_handshake_38(0);
    test_handshake_38(1);       /* dribble: one byte at a time */
    test_handshake_33();
    test_handshake_37();
    test_apple_389_treated_as_38();
    test_bad_inputs();
    test_vnc_auth_success_38();
    test_vnc_auth_wrong_password_38();
    test_vnc_auth_33();
    test_no_password_means_none_only();
    test_no_password_no_auth_signal();
    test_notify_resize_ext_desktop_size();
    test_notify_resize_plain_desktop_size();
    test_notify_resize_unsupported_client();
    test_set_desktop_size_declined(0);
    test_set_desktop_size_declined(1);      /* dribble */
    test_set_desktop_size_zero_screens();
    test_cut_text_collected(0);
    test_cut_text_collected(1);

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all RFB session tests passed\n");
    return 0;
}
