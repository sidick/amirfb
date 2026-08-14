/*
 * rfb_session.h -- transport-agnostic RFB server session state machine.
 *
 * Owns the protocol only: version negotiation (3.8 advertised; 3.3/3.7
 * accepted; unknown 3.x treated as 3.8 per docs/proposal.md), security
 * (None in Phase 1; VNC Authentication arrives in Phase 3), ServerInit,
 * and normal-phase client-message parsing. It never touches sockets:
 * the caller feeds received bytes in via rfb_session_input() and supplies
 * a write callback for output, so the same code runs under bsdsocket on
 * the Amiga and plain BSD sockets in the host tests.
 *
 * Framebuffer updates are the caller's job: on_update_request reports what
 * the client asked for, and the caller responds with rfb_encode_* output
 * written through its own transport.
 */
#ifndef AMIRFB_RFB_SESSION_H
#define AMIRFB_RFB_SESSION_H

#include "rfb_types.h"
#include "rfb_pixfmt.h"

#define RFB_SESSION_MAX_ENCODINGS 32

/* Negotiated protocol version */
#define RFB_VER_3_3  33
#define RFB_VER_3_7  37
#define RFB_VER_3_8  38

typedef struct rfb_session_ops {
    /* Required. Return 0 on success, -1 on transport failure. */
    int (*write)(void *ctx, const uint8_t *buf, size_t len);

    /* Optional event callbacks (NULL to ignore). */
    void (*on_update_request)(void *ctx, int incremental, uint16_t x,
                              uint16_t y, uint16_t w, uint16_t h);
    void (*on_key)(void *ctx, int down, uint32_t keysym);
    void (*on_pointer)(void *ctx, uint8_t buttons, uint16_t x, uint16_t y);
    void (*on_set_pixel_format)(void *ctx, const rfb_pixfmt *pf);
    void (*on_encodings)(void *ctx, const int32_t *encodings, size_t count);

    /* Required only if cfg->password is set (VNC Authentication offered):
     * fill buf[0..len) with bytes suitable for an auth challenge. Doesn't
     * need to be cryptographically secure -- VNC Authentication's own
     * ceiling is a password-derived 56-bit DES key -- just not trivially
     * predictable/replayable across connections. */
    void (*fill_random)(void *ctx, uint8_t *buf, size_t len);

    /* issue #79: a complete ClientCutText payload has been collected into
     * cfg->cut_text_buf (raw Latin-1 wire bytes, NOT NUL-terminated --
     * len is the only length authority; RFC 6143 says bare-LF line
     * endings and no NULs, but the callback sees whatever the client
     * really sent). Only ever called when cfg->cut_text_buf is set and
     * the payload fit cfg->cut_text_cap -- oversized payloads are
     * dropped whole (never truncated: a silently-cut-short paste is
     * worse than no paste), and ExtendedClipboard negative-length
     * messages are skipped entirely (we never advertise that
     * pseudo-encoding). NULL to ignore, like every other callback.
     * Declared LAST deliberately: existing positional initializers of
     * this struct (the host tests') stay valid with it defaulting to
     * NULL. */
    void (*on_cut_text)(void *ctx, const uint8_t *text, size_t len);
} rfb_session_ops;

typedef struct rfb_session_cfg {
    uint16_t width, height;
    rfb_pixfmt pixfmt;          /* server-native format for ServerInit */
    const char *name;           /* desktop name; must outlive the session */
    size_t name_len;

    /* NUL-terminated; NULL or "" means "no password configured" -- only
     * None is offered, exactly like before this field existed. Otherwise
     * VNC Authentication (RFC 6143 SS7.2.2) is offered instead of None
     * (never both): only the first 8 bytes matter (DES key length),
     * zero-padded if shorter. Must outlive the session. */
    const char *password;

    /* issue #79: caller-owned buffer ClientCutText payloads are collected
     * into (must outlive the session). NULL/0 restores the old behaviour
     * (payloads discarded). Caller-owned rather than embedded here
     * because rfb_session itself is small enough to live on a ~8KB
     * NP_StackSize process stack (and does, in serve_connection) -- a
     * paste-sized buffer inside the struct would blow that. */
    uint8_t *cut_text_buf;
    size_t cut_text_cap;
} rfb_session_cfg;

typedef struct rfb_session {
    /* -- read-only for the caller -- */
    int state;
    int version;                /* RFB_VER_* once negotiated */
    int shared;                 /* ClientInit shared flag */
    rfb_pixfmt client_pixfmt;   /* starts as server format */
    int32_t encodings[RFB_SESSION_MAX_ENCODINGS];
    size_t num_encodings;
    /* Set once, only on a rejected/accepted VNC Authentication response
     * respectively (both stay 0 on a connection that never attempted
     * auth at all, e.g. no password configured, or that ended for some
     * other protocol reason before an auth response arrived) -- lets the
     * caller rate-limit repeated auth failures across connections (issue
     * #41), resetting specifically on a proven-correct password rather
     * than on any non-failing connection, without rfb_session itself
     * owning any cross-connection state or timing policy. */
    int auth_failed;
    int auth_ok;

    /* -- internal -- */
    rfb_session_cfg cfg;
    const rfb_session_ops *ops;
    void *ctx;
    uint8_t inbuf[64];
    size_t inlen;
    size_t need;
    uint32_t enc_remaining;     /* SetEncodings entries still to consume */
    uint32_t skip_remaining;    /* oversized/unconsumed payload bytes to discard */
    uint32_t cut_remaining;     /* ClientCutText payload bytes still to collect */
    uint32_t cut_total;         /* ...and the payload's full length */
    uint8_t auth_challenge[16]; /* only valid once VNC Auth challenge sent */
} rfb_session;

/* Initialise and send the ProtocolVersion greeting.
 * Returns 0, or -1 if the write callback failed. */
int rfb_session_start(rfb_session *s, const rfb_session_cfg *cfg,
                      const rfb_session_ops *ops, void *ctx);

/* Feed bytes received from the client. Handles partial and coalesced
 * messages. Returns 0 to keep the connection, -1 on protocol error or
 * write failure (caller should close). */
int rfb_session_input(rfb_session *s, const uint8_t *data, size_t len);

/* True once the handshake is complete and client messages flow. */
int rfb_session_established(const rfb_session *s);

/* Notify the session that the framebuffer geometry has genuinely changed
 * (e.g. an Amiga screen-mode switch, issue #13) -- distinct from
 * SetDesktopSize (a CLIENT request, always declined internally, see
 * rfb_session_input). Updates the session's own record of the current
 * size and, if the client advertised ExtendedDesktopSize or DesktopSize
 * in SetEncodings, sends the appropriate pseudo-rectangle (a one-rect
 * FramebufferUpdate) announcing it and returns 0.
 *
 * Per docs/proposal.md: the caller MUST have already flushed/reprimed
 * anything queued against the OLD geometry before calling this, and MUST
 * follow a 0 return with a full-frame update at the new size before
 * sending anything else -- no rectangle at the old geometry may ever
 * follow the announcement.
 *
 * Returns -1 if the client advertised neither pseudo-encoding (there is
 * no way to tell it the size changed) or if sending the announcement
 * itself failed. Either way the caller's response is the same: stop
 * serving this connection so a fresh reconnect gets the correct size via
 * a new ServerInit ("reconnect-after-mode-change", docs/proposal.md). */
int rfb_session_notify_resize(rfb_session *s, uint16_t width, uint16_t height);

#endif /* AMIRFB_RFB_SESSION_H */
