#include <string.h>

#include "rfb_session.h"
#include "rfb_proto.h"
#include "rfb_encode.h"
#include "rfb_des.h"

enum {
    ST_WAIT_VERSION,
    ST_WAIT_SEC_CHOICE,     /* 3.7/3.8 only */
    ST_WAIT_AUTH_RESPONSE,  /* VNC Authentication challenge outstanding */
    ST_WAIT_CLIENT_INIT,
    ST_MSG_HEADER,          /* collecting the fixed part of a message */
    ST_MSG_ENCODINGS,       /* draining SetEncodings entries */
    ST_MSG_SKIP,            /* discarding an unconsumed/oversized payload */
    ST_MSG_CUT_TEXT,        /* collecting ClientCutText into cfg.cut_text_buf */
    ST_MSG_SKIP_DESKTOP_SIZE, /* discarding SetDesktopSize's screen array,
                               * then declining it (issue #13) */
    ST_DEAD
};

static int sess_write(rfb_session *s, const uint8_t *buf, size_t len)
{
    if (s->ops->write(s->ctx, buf, len) < 0) {
        s->state = ST_DEAD;
        return -1;
    }
    return 0;
}

int rfb_session_start(rfb_session *s, const rfb_session_cfg *cfg,
                      const rfb_session_ops *ops, void *ctx)
{
    memset(s, 0, sizeof(*s));
    s->cfg = *cfg;
    s->ops = ops;
    s->ctx = ctx;
    s->client_pixfmt = cfg->pixfmt;
    s->state = ST_WAIT_VERSION;
    s->need = RFB_VERSION_STRING_LEN;
    return sess_write(s, (const uint8_t *)RFB_VERSION_STRING_3_8,
                      RFB_VERSION_STRING_LEN);
}

int rfb_session_established(const rfb_session *s)
{
    return s->state >= ST_MSG_HEADER && s->state != ST_DEAD;
}

/* "RFB xxx.yyy\n" -> RFB_VER_*. Unknown 3.x (and higher majors, e.g.
 * Apple's 3.889) negotiate as 3.8; pre-3.7 minors as 3.3 (RFC 6143 A.1). */
static int parse_version(const uint8_t *v)
{
    unsigned major, minor;
    if (memcmp(v, "RFB ", 4) != 0 || v[7] != '.' || v[11] != '\n')
        return -1;
    major = (v[4] - '0') * 100 + (v[5] - '0') * 10 + (v[6] - '0');
    minor = (v[8] - '0') * 100 + (v[9] - '0') * 10 + (v[10] - '0');
    if (major < 3)
        return -1;
    if (major == 3 && minor < 7)
        return RFB_VER_3_3;
    if (major == 3 && minor == 7)
        return RFB_VER_3_7;
    return RFB_VER_3_8;
}

static int send_server_init(rfb_session *s)
{
    uint8_t msg[RFB_SERVER_INIT_FIXED_LEN + 64];
    size_t name_len = s->cfg.name_len;
    size_t n;

    if (name_len > 64)
        name_len = 64;
    n = rfb_write_server_init(msg, s->cfg.width, s->cfg.height,
                              &s->cfg.pixfmt, s->cfg.name, name_len);
    if (sess_write(s, msg, n) < 0)
        return -1;
    s->state = ST_MSG_HEADER;
    s->inlen = 0;
    s->need = 1;    /* message-type byte */
    return 0;
}

static int has_password(const rfb_session *s)
{
    return s->cfg.password && s->cfg.password[0] != '\0';
}

/* First 8 bytes of the password become the DES key verbatim (zero-padded
 * if shorter) -- rfb_des.c's bytebit[] patch is what applies the classic
 * "VNC reverses each key byte's bits" behaviour, so no separate
 * reversal step belongs here. Stops at the password's NUL rather than
 * reading past it even when shorter than 8 bytes. */
static void password_to_key(const char *password, uint8_t key[8])
{
    size_t i;
    int ended = 0;

    for (i = 0; i < 8; i++) {
        if (!ended && password && password[i] != '\0') {
            key[i] = (uint8_t)password[i];
        } else {
            key[i] = 0;
            ended = 1;
        }
    }
}

/* Sends the 16-byte random challenge and waits for the client's DES
 * response. Common to both the 3.3 (server-dictated) and 3.7/3.8
 * (client-chosen) paths once VNC Authentication is the security type in
 * play. */
static int start_vnc_auth(rfb_session *s)
{
    s->ops->fill_random(s->ctx, s->auth_challenge, 16);
    if (sess_write(s, s->auth_challenge, 16) < 0)
        return -1;
    s->state = ST_WAIT_AUTH_RESPONSE;
    s->inlen = 0;
    s->need = 16;
    return 0;
}

static int handle_version(rfb_session *s)
{
    uint8_t out[4];

    s->version = parse_version(s->inbuf);
    if (s->version < 0) {
        s->state = ST_DEAD;
        return -1;
    }

    if (s->version == RFB_VER_3_3) {
        /* Server dictates the security type: u32, no reply (except VNC
         * Authentication's own challenge/response, started below). */
        rfb_put_u32(out, has_password(s) ? RFB_SEC_VNC_AUTH : RFB_SEC_NONE);
        if (sess_write(s, out, 4) < 0)
            return -1;
        s->inlen = 0;
        if (has_password(s))
            return start_vnc_auth(s);
        s->state = ST_WAIT_CLIENT_INIT;
        s->need = 1;
        return 0;
    }

    /* 3.7/3.8: list of security types, client picks one. Only ever one
     * entry -- None or VNC Authentication, never both -- so there's no
     * partial-auth ambiguity to negotiate. */
    out[0] = 1;
    out[1] = has_password(s) ? RFB_SEC_VNC_AUTH : RFB_SEC_NONE;
    if (sess_write(s, out, 2) < 0)
        return -1;
    s->state = ST_WAIT_SEC_CHOICE;
    s->inlen = 0;
    s->need = 1;
    return 0;
}

static int handle_sec_choice(rfb_session *s)
{
    uint8_t out[4];
    uint8_t expected = (uint8_t)(has_password(s) ? RFB_SEC_VNC_AUTH : RFB_SEC_NONE);

    if (s->inbuf[0] != expected) {
        /* Only one type was offered, so any other choice is a protocol
         * error. 3.8 owes the client a failure result; 3.7 just closes. */
        if (s->version == RFB_VER_3_8) {
            rfb_put_u32(out, RFB_SEC_RESULT_FAILED);
            sess_write(s, out, 4);
        }
        s->state = ST_DEAD;
        return -1;
    }

    s->inlen = 0;
    if (has_password(s))
        return start_vnc_auth(s);

    /* 3.8 sends SecurityResult even for None; 3.7 does not. */
    if (s->version == RFB_VER_3_8) {
        rfb_put_u32(out, RFB_SEC_RESULT_OK);
        if (sess_write(s, out, 4) < 0)
            return -1;
    }
    s->state = ST_WAIT_CLIENT_INIT;
    s->need = 1;
    return 0;
}

/* VNC Authentication's challenge/response (RFC 6143 SS7.2.2): the server
 * encrypts its own copy of the challenge with the password-derived key
 * and compares against what the client sent back -- both sides always
 * run DES in the *encrypt* direction (there's no decrypt step; proving
 * knowledge of the password just means computing the same ciphertext).
 * SecurityResult is sent for every protocol version here (unlike None's
 * 3.3/3.7 shortcut), since this is the only way the client learns
 * whether its password was accepted. */
static int handle_auth_response(rfb_session *s)
{
    uint8_t key[8], expect[16], out[4];
    rfb_des_ctx ctx;
    int ok;

    password_to_key(s->cfg.password, key);
    rfb_des_setkey(&ctx, key, RFB_DES_ENCRYPT);
    rfb_des_crypt(&ctx, s->auth_challenge, expect);
    rfb_des_crypt(&ctx, s->auth_challenge + 8, expect + 8);

    ok = (memcmp(s->inbuf, expect, 16) == 0);

    rfb_put_u32(out, ok ? RFB_SEC_RESULT_OK : RFB_SEC_RESULT_FAILED);
    if (sess_write(s, out, 4) < 0)
        return -1;

    if (!ok) {
        s->auth_failed = 1;
        if (s->version == RFB_VER_3_8) {
            /* Reason-length only; an empty reason string is fine. */
            uint8_t zero_len[4] = { 0, 0, 0, 0 };
            sess_write(s, zero_len, 4);
        }
        s->state = ST_DEAD;
        return -1;
    }

    s->auth_ok = 1;
    s->state = ST_WAIT_CLIENT_INIT;
    s->inlen = 0;
    s->need = 1;
    return 0;
}

/* Fixed wire length of each client message, 0 if unknown type. For
 * SET_DESKTOP_SIZE this is only the fixed part before its variable-length
 * screen array (padding(1) + width(2) + height(2) + num-screens(1) +
 * padding(1) = 8), same pattern as SET_ENCODINGS's entry count. */
static size_t fixed_msg_len(uint8_t type)
{
    switch (type) {
    case RFB_MSG_SET_PIXEL_FORMAT:           return 20;
    case RFB_MSG_SET_ENCODINGS:              return 4;
    case RFB_MSG_FRAMEBUFFER_UPDATE_REQUEST: return 10;
    case RFB_MSG_KEY_EVENT:                  return 8;
    case RFB_MSG_POINTER_EVENT:              return 6;
    case RFB_MSG_CLIENT_CUT_TEXT:            return 8;
    case RFB_MSG_SET_DESKTOP_SIZE:           return 8;
    default:                                 return 0;
    }
}

static int has_encoding(const rfb_session *s, int32_t enc)
{
    size_t i;
    for (i = 0; i < s->num_encodings; i++)
        if (s->encodings[i] == enc)
            return 1;
    return 0;
}

/* RFC 6143 has no client-resize mechanism at all; SetDesktopSize is a
 * TigerVNC/RealVNC extension (issue #13). docs/proposal.md: the Amiga
 * owns its modes, so every such request is declined -- reply with status
 * PROHIBITED and the session's actual current geometry, unchanged. */
static int decline_set_desktop_size(rfb_session *s)
{
    uint8_t hdr[4];
    uint8_t rect[RFB_EXT_DESKTOP_SIZE_LEN];
    size_t n;

    if (sess_write(s, hdr, rfb_write_update_header(hdr, 1)) < 0)
        return -1;
    n = rfb_encode_ext_desktop_size(rect, RFB_EXT_DESKTOP_STATUS_PROHIBITED,
                                    s->cfg.width, s->cfg.height);
    return sess_write(s, rect, n);
}

static int dispatch_msg(rfb_session *s)
{
    const uint8_t *m = s->inbuf;

    switch (m[0]) {
    case RFB_MSG_SET_PIXEL_FORMAT: {
        rfb_pixfmt pf;
        if (rfb_pixfmt_read(&pf, m + 4) < 0) {
            s->state = ST_DEAD;
            return -1;
        }
        s->client_pixfmt = pf;
        if (s->ops->on_set_pixel_format)
            s->ops->on_set_pixel_format(s->ctx, &pf);
        break;
    }
    case RFB_MSG_SET_ENCODINGS:
        s->num_encodings = 0;
        s->enc_remaining = rfb_get_u16(m + 2);
        if (s->enc_remaining) {
            s->state = ST_MSG_ENCODINGS;
            s->inlen = 0;
            s->need = 4;
            return 0;
        }
        if (s->ops->on_encodings)
            s->ops->on_encodings(s->ctx, s->encodings, 0);
        break;
    case RFB_MSG_FRAMEBUFFER_UPDATE_REQUEST:
        if (s->ops->on_update_request)
            s->ops->on_update_request(s->ctx, m[1],
                                      rfb_get_u16(m + 2), rfb_get_u16(m + 4),
                                      rfb_get_u16(m + 6), rfb_get_u16(m + 8));
        break;
    case RFB_MSG_KEY_EVENT:
        if (s->ops->on_key)
            s->ops->on_key(s->ctx, m[1], rfb_get_u32(m + 4));
        break;
    case RFB_MSG_POINTER_EVENT:
        if (s->ops->on_pointer)
            s->ops->on_pointer(s->ctx, m[1],
                               rfb_get_u16(m + 2), rfb_get_u16(m + 4));
        break;
    case RFB_MSG_CLIENT_CUT_TEXT: {
        uint32_t len32 = rfb_get_u32(m + 4);

        /* issue #79: a NEGATIVE length is the ExtendedClipboard escape
         * (the absolute value is the byte count of the extension
         * payload). We never advertise that pseudo-encoding, so no
         * conformant client should send one -- but reading it as an
         * unsigned skip length (the old behaviour) would wedge the
         * session in a ~4GB discard; skip exactly |len| instead. */
        if (len32 & 0x80000000u) {
            s->skip_remaining = (uint32_t)(-(int32_t)len32);
            if (s->skip_remaining) {
                s->state = ST_MSG_SKIP;
                s->inlen = 0;
                s->need = 0;
                return 0;
            }
            break;
        }

        /* Collect only when a consumer exists AND the payload fits --
         * an oversized paste is dropped whole (see on_cut_text's doc
         * comment: never truncated), same discard path as before
         * clipboard support existed. */
        if (len32 > 0 && len32 <= s->cfg.cut_text_cap &&
            s->cfg.cut_text_buf && s->ops->on_cut_text) {
            s->cut_total = len32;
            s->cut_remaining = len32;
            s->state = ST_MSG_CUT_TEXT;
            s->inlen = 0;
            s->need = 0;
            return 0;
        }

        s->skip_remaining = len32;
        if (s->skip_remaining) {
            s->state = ST_MSG_SKIP;
            s->inlen = 0;
            s->need = 0;
            return 0;
        }
        break;
    }
    case RFB_MSG_SET_DESKTOP_SIZE:
        /* Always declined (see decline_set_desktop_size) -- the request's
         * own requested width/height/screen-layout is irrelevant, so it's
         * discarded rather than parsed for content, same shape as
         * ClientCutText's payload skip. */
        s->skip_remaining = (uint32_t)m[6] * RFB_EXT_DESKTOP_SCREEN_LEN;
        if (s->skip_remaining) {
            s->state = ST_MSG_SKIP_DESKTOP_SIZE;
            s->inlen = 0;
            s->need = 0;
            return 0;
        }
        if (decline_set_desktop_size(s) < 0)
            return -1;
        break;
    default:
        s->state = ST_DEAD;
        return -1;
    }

    s->state = ST_MSG_HEADER;
    s->inlen = 0;
    s->need = 1;
    return 0;
}

int rfb_session_input(rfb_session *s, const uint8_t *data, size_t len)
{
    while (len > 0 || (s->state == ST_MSG_HEADER && s->inlen >= s->need)) {
        size_t take;

        if (s->state == ST_DEAD)
            return -1;

        /* Bulk discard path needs no buffering. ST_MSG_SKIP_DESKTOP_SIZE
         * additionally declines the request once its payload is fully
         * drained (state is reset to ST_MSG_HEADER first so sess_write's
         * own ST_DEAD-on-failure path, if it fires, is the final word). */
        /* Bulk-collect path for ClientCutText (issue #79): straight into
         * the caller's buffer, no inbuf involvement (payloads routinely
         * exceed inbuf), same shape as the skip path below. The callback
         * fires only once the whole payload has arrived, with the state
         * already reset -- so a callback that itself feeds more input or
         * errors leaves the machine coherent. */
        if (s->state == ST_MSG_CUT_TEXT) {
            take = len < s->cut_remaining ? len : s->cut_remaining;
            memcpy(s->cfg.cut_text_buf + (s->cut_total - s->cut_remaining),
                   data, take);
            data += take;
            len -= take;
            s->cut_remaining -= (uint32_t)take;
            if (s->cut_remaining == 0) {
                s->state = ST_MSG_HEADER;
                s->inlen = 0;
                s->need = 1;
                if (s->ops->on_cut_text)
                    s->ops->on_cut_text(s->ctx, s->cfg.cut_text_buf,
                                        (size_t)s->cut_total);
            }
            continue;
        }

        if (s->state == ST_MSG_SKIP || s->state == ST_MSG_SKIP_DESKTOP_SIZE) {
            int is_desktop_size = (s->state == ST_MSG_SKIP_DESKTOP_SIZE);

            take = len < s->skip_remaining ? len : s->skip_remaining;
            data += take;
            len -= take;
            s->skip_remaining -= (uint32_t)take;
            if (s->skip_remaining == 0) {
                s->state = ST_MSG_HEADER;
                s->inlen = 0;
                s->need = 1;
                if (is_desktop_size && decline_set_desktop_size(s) < 0)
                    return -1;
            }
            continue;
        }

        /* Accumulate until the current unit is complete. */
        if (s->inlen < s->need) {
            take = s->need - s->inlen;
            if (take > len)
                take = len;
            memcpy(s->inbuf + s->inlen, data, take);
            s->inlen += take;
            data += take;
            len -= take;
            if (s->inlen < s->need)
                return 0;
        }

        switch (s->state) {
        case ST_WAIT_VERSION:
            if (handle_version(s) < 0)
                return -1;
            break;
        case ST_WAIT_SEC_CHOICE:
            if (handle_sec_choice(s) < 0)
                return -1;
            break;
        case ST_WAIT_AUTH_RESPONSE:
            if (handle_auth_response(s) < 0)
                return -1;
            break;
        case ST_WAIT_CLIENT_INIT:
            s->shared = s->inbuf[0] ? 1 : 0;
            if (send_server_init(s) < 0)
                return -1;
            break;
        case ST_MSG_HEADER: {
            size_t total = fixed_msg_len(s->inbuf[0]);
            if (total == 0) {
                s->state = ST_DEAD;
                return -1;
            }
            if (s->need < total) {
                s->need = total;        /* keep collecting this message */
                break;
            }
            if (dispatch_msg(s) < 0)
                return -1;
            break;
        }
        case ST_MSG_ENCODINGS: {
            int32_t enc = (int32_t)rfb_get_u32(s->inbuf);
            if (s->num_encodings < RFB_SESSION_MAX_ENCODINGS)
                s->encodings[s->num_encodings++] = enc;
            s->enc_remaining--;
            s->inlen = 0;
            if (s->enc_remaining == 0) {
                if (s->ops->on_encodings)
                    s->ops->on_encodings(s->ctx, s->encodings,
                                         s->num_encodings);
                s->state = ST_MSG_HEADER;
                s->need = 1;
            }
            break;
        }
        default:
            s->state = ST_DEAD;
            return -1;
        }
    }
    return 0;
}

int rfb_session_notify_resize(rfb_session *s, uint16_t width, uint16_t height)
{
    uint8_t hdr[4];
    uint8_t rect[RFB_EXT_DESKTOP_SIZE_LEN];
    size_t n;

    s->cfg.width  = width;
    s->cfg.height = height;

    if (has_encoding(s, RFB_ENC_PSEUDO_EXT_DESKTOP_SIZE)) {
        if (sess_write(s, hdr, rfb_write_update_header(hdr, 1)) < 0)
            return -1;
        n = rfb_encode_ext_desktop_size(rect, RFB_EXT_DESKTOP_STATUS_OK,
                                        width, height);
        return sess_write(s, rect, n);
    }
    if (has_encoding(s, RFB_ENC_PSEUDO_DESKTOP_SIZE)) {
        if (sess_write(s, hdr, rfb_write_update_header(hdr, 1)) < 0)
            return -1;
        n = rfb_write_rect_header(rect, 0, 0, width, height,
                                  RFB_ENC_PSEUDO_DESKTOP_SIZE);
        return sess_write(s, rect, n);
    }
    return -1;   /* client can't be told -- caller must disconnect */
}
