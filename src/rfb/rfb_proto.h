/*
 * rfb_proto.h -- RFB protocol constants, per RFC 6143 (RFB 3.8).
 *
 * Scope per docs/proposal.md "Protocol scope": 3.8 advertised, 3.3/3.7
 * accepted; unknown 3.x treated as 3.8 (accommodates Apple's "3.889").
 */
#ifndef AMIRFB_RFB_PROTO_H
#define AMIRFB_RFB_PROTO_H

#define RFB_VERSION_STRING_3_3  "RFB 003.003\n"
#define RFB_VERSION_STRING_3_7  "RFB 003.007\n"
#define RFB_VERSION_STRING_3_8  "RFB 003.008\n"
#define RFB_VERSION_STRING_LEN  12

/* Security types (§7.1.2) */
#define RFB_SEC_INVALID         0
#define RFB_SEC_NONE            1
#define RFB_SEC_VNC_AUTH        2

/* SecurityResult (§7.1.3) */
#define RFB_SEC_RESULT_OK       0
#define RFB_SEC_RESULT_FAILED   1

/* Client -> server message types (§7.5) */
#define RFB_MSG_SET_PIXEL_FORMAT            0
#define RFB_MSG_SET_ENCODINGS               2
#define RFB_MSG_FRAMEBUFFER_UPDATE_REQUEST  3
#define RFB_MSG_KEY_EVENT                   4
#define RFB_MSG_POINTER_EVENT               5
#define RFB_MSG_CLIENT_CUT_TEXT             6
/* Not in RFC 6143 itself -- the TigerVNC/RealVNC ExtendedDesktopSize
 * extension's client->server request, paired with the -308 pseudo-encoding
 * below (issue #13). Always declined: see rfb_session_notify_resize's and
 * the ExtendedDesktopSize status codes' doc comments. */
#define RFB_MSG_SET_DESKTOP_SIZE           251

/* Server -> client message types (§7.6) */
#define RFB_MSG_FRAMEBUFFER_UPDATE          0
#define RFB_MSG_SET_COLOUR_MAP_ENTRIES      1
#define RFB_MSG_BELL                        2
#define RFB_MSG_SERVER_CUT_TEXT             3

/* Encodings (§7.7), plus the pseudo-encodings we commit to */
#define RFB_ENC_RAW             0
#define RFB_ENC_COPYRECT        1
#define RFB_ENC_RRE             2
#define RFB_ENC_HEXTILE         5
#define RFB_ENC_ZRLE            16
#define RFB_ENC_PSEUDO_CURSOR        (-239)
#define RFB_ENC_PSEUDO_DESKTOP_SIZE  (-223)
#define RFB_ENC_PSEUDO_LAST_RECT     (-224)
/* Not in RFC 6143 itself -- the TigerVNC/RealVNC extension (issue #13):
 * a superset of DesktopSize that also carries a per-screen layout and a
 * status code, and is what a SetDesktopSize (client message 251) reply
 * uses. We only ever emit the single-screen form (one Amiga screen). */
#define RFB_ENC_PSEUDO_EXT_DESKTOP_SIZE (-308)

/* ExtendedDesktopSize status codes (the extension's spec) -- only the two
 * this driver ever sends are named; others exist (out-of-resources,
 * invalid-layout, etc.) but are never produced here. */
#define RFB_EXT_DESKTOP_STATUS_OK          0  /* server-initiated notification */
#define RFB_EXT_DESKTOP_STATUS_PROHIBITED  1  /* reply to a declined SetDesktopSize */

/* Wire sizes */
#define RFB_PIXEL_FORMAT_LEN    16
#define RFB_RECT_HEADER_LEN     12  /* x,y,w,h (u16 each) + s32 encoding */
#define RFB_SERVER_INIT_FIXED_LEN (2 + 2 + RFB_PIXEL_FORMAT_LEN + 4)

#endif /* AMIRFB_RFB_PROTO_H */
