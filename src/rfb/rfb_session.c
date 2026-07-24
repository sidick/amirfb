#include <string.h>

#include "rfb_session.h"
#include "rfb_proto.h"

enum {
    ST_WAIT_VERSION,
    ST_WAIT_SEC_CHOICE,     /* 3.7/3.8 only */
    ST_WAIT_CLIENT_INIT,
    ST_MSG_HEADER,          /* collecting the fixed part of a message */
    ST_MSG_ENCODINGS,       /* draining SetEncodings entries */
    ST_MSG_SKIP,            /* discarding ClientCutText payload */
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

static int handle_version(rfb_session *s)
{
    uint8_t out[4];

    s->version = parse_version(s->inbuf);
    if (s->version < 0) {
        s->state = ST_DEAD;
        return -1;
    }

    if (s->version == RFB_VER_3_3) {
        /* Server dictates the security type: u32, no reply, no result. */
        rfb_put_u32(out, RFB_SEC_NONE);
        if (sess_write(s, out, 4) < 0)
            return -1;
        s->state = ST_WAIT_CLIENT_INIT;
        s->need = 1;
    } else {
        /* 3.7/3.8: list of security types, client picks one. */
        out[0] = 1;
        out[1] = RFB_SEC_NONE;
        if (sess_write(s, out, 2) < 0)
            return -1;
        s->state = ST_WAIT_SEC_CHOICE;
        s->need = 1;
    }
    s->inlen = 0;
    return 0;
}

static int handle_sec_choice(rfb_session *s)
{
    uint8_t out[4];

    if (s->inbuf[0] != RFB_SEC_NONE) {
        /* Only None is offered, so any other choice is a protocol error.
         * 3.8 owes the client a failure result; 3.7 just closes. */
        if (s->version == RFB_VER_3_8) {
            rfb_put_u32(out, RFB_SEC_RESULT_FAILED);
            sess_write(s, out, 4);
        }
        s->state = ST_DEAD;
        return -1;
    }

    /* 3.8 sends SecurityResult even for None; 3.7 does not. */
    if (s->version == RFB_VER_3_8) {
        rfb_put_u32(out, RFB_SEC_RESULT_OK);
        if (sess_write(s, out, 4) < 0)
            return -1;
    }
    s->state = ST_WAIT_CLIENT_INIT;
    s->inlen = 0;
    s->need = 1;
    return 0;
}

/* Fixed wire length of each client message, 0 if unknown type. */
static size_t fixed_msg_len(uint8_t type)
{
    switch (type) {
    case RFB_MSG_SET_PIXEL_FORMAT:           return 20;
    case RFB_MSG_SET_ENCODINGS:              return 4;
    case RFB_MSG_FRAMEBUFFER_UPDATE_REQUEST: return 10;
    case RFB_MSG_KEY_EVENT:                  return 8;
    case RFB_MSG_POINTER_EVENT:              return 6;
    case RFB_MSG_CLIENT_CUT_TEXT:            return 8;
    default:                                 return 0;
    }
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
    case RFB_MSG_CLIENT_CUT_TEXT:
        /* Text is discarded until clipboard support (proposal: later). */
        s->skip_remaining = rfb_get_u32(m + 4);
        if (s->skip_remaining) {
            s->state = ST_MSG_SKIP;
            s->inlen = 0;
            s->need = 0;
            return 0;
        }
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

        /* Bulk discard path needs no buffering. */
        if (s->state == ST_MSG_SKIP) {
            take = len < s->skip_remaining ? len : s->skip_remaining;
            data += take;
            len -= take;
            s->skip_remaining -= (uint32_t)take;
            if (s->skip_remaining == 0) {
                s->state = ST_MSG_HEADER;
                s->inlen = 0;
                s->need = 1;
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
