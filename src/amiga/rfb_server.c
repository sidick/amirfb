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
#include <exec/io.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/socket.h>
#include <proto/intuition.h>
#include <proto/keymap.h>
#include <clib/debug_protos.h>
#include <intuition/intuitionbase.h>
#include <devices/input.h>
#include <devices/inputevent.h>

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

/* IntuitionBase: same story as DOSBase/SocketBase above -- <proto/intuition.h>
 * only extern-declares it. Opened once in AmirfbServerTask, used to read
 * the current pointer position (IntuitionBase->MouseX/Y, screen-independent
 * and absolute across the whole View -- no version gate, present since the
 * earliest Intuition) as the reference point for injected relative deltas. */
struct IntuitionBase *IntuitionBase;

/* KeymapBase: same story again -- <proto/keymap.h> only extern-declares
 * it; MapANSI()'s inline call macro reads this exact global. Opened
 * once in AmirfbServerTask, used by the keyboard "automatic layer"
 * (issue #8) to invert a printable character through the active Amiga
 * keymap into the rawkey+qualifier combo that produces it. */
struct Library *KeymapBase;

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
    rfb_pixfmt pixfmt;   /* client's negotiated format, via on_set_pixel_format */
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

static void on_set_pixel_format(void *ctx, const rfb_pixfmt *pf)
{
    struct conn *c = ctx;
    c->pixfmt = *pf;
}

/* Phase 1 has exactly one mode and the arena has no row padding (stride
 * == width * bytespp exactly), so the whole framebuffer is one
 * contiguous blob. When the client's negotiated format is wire-identical
 * to our native R5G6B5 (the common case if it just accepts ServerInit's
 * declared format), that blob can go straight to the socket with zero
 * conversion -- no need to route through rfb_encode_raw()'s per-row loop
 * or a staging buffer at all.
 *
 * Real clients commonly negotiate their own preferred format instead
 * (e.g. TigerVNC defaults to 32bpp RGB888) -- RFC 6143 makes SetPixelFormat
 * client-authoritative for all subsequent updates, so sending native bytes
 * regardless would silently corrupt the image on any such client (found
 * live: a real TigerVNC connection showed a tiled, wrong-colour mess before
 * this path existed). For that case, convert one row at a time into a
 * small static staging buffer -- not a whole-frame buffer, which at worst
 * case (32bpp) would be 800*600*4 = 1.92MB, eating most of the proposal's
 * stated 4MB-fast-minimum floor for nothing. */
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

    if (rfb_pixfmt_is_r5g6b5(&c->pixfmt)) {
        sock_write(c, g_framebuffer, AMIRFB_FRAMEBUFFER_SIZE);
    } else {
        static uint8_t row_buf[AMIRFB_FIXED_WIDTH * 4];
        size_t row;
        size_t stride = (size_t)AMIRFB_FIXED_WIDTH * AMIRFB_BYTESPERPIXEL;

        for (row = 0; row < AMIRFB_FIXED_HEIGHT; row++) {
            rfb_pixfmt_convert_row(g_framebuffer + row * stride,
                                  AMIRFB_FIXED_WIDTH, &c->pixfmt, row_buf);
            if (sock_write(c, row_buf,
                          AMIRFB_FIXED_WIDTH * rfb_pixfmt_bytespp(&c->pixfmt)) < 0)
                return;
        }
    }
}

/* ---- input.device: pointer injection (P2, issue #7) ---------------------
 *
 * input.device's documented synthetic-injection path (IND_WRITEEVENT) only
 * accepts IECLASS_RAWKEY/IECLASS_RAWMOUSE (autodocs are explicit about
 * this), and RAWMOUSE motion is relative-delta only -- there is no
 * absolute-position injection command. IECLASS_NEWPOINTERPOS/IESUBCLASS_
 * PIXEL looks tailor-made (it even carries a Screen* and pixel X/Y) but
 * it's an *input handler chain* event type, not something IND_WRITEEVENT
 * accepts as a command payload -- a driver could emit it as a real
 * hardware input source, but not inject it as a synthetic client event.
 *
 * So: read IntuitionBase->MouseX/MouseY (screen-independent, absolute
 * across the whole View, present since the earliest Intuition -- no
 * version gate) as ground truth each time, compute the relative delta to
 * the client's requested absolute position, and inject exactly one
 * RAWMOUSE event. Re-reading the authoritative position on every event
 * (rather than accumulating our own dead-reckoning across the session)
 * avoids drift entirely. Phase 2 scope: our board's screen is assumed to
 * be the frontmost/only screen, so RFB (x,y) maps directly onto View
 * coordinates with no per-screen offset.
 *
 * Button qualifier bits reflect full current state on every event (per
 * <devices/inputevent.h>); ie_Code flags a transition on this specific
 * event (down/up), or IECODE_NOBUTTON for a pure-motion event. RFB's
 * button mask: bit0 left, bit1 middle, bit2 right (standard RFB
 * convention) -- bits 3/4 (wheel) are deliberately not handled: there is
 * no NDK-documented wheel convention (it's a de facto, driver-specific
 * thing on real Amigas), so inventing one here would be unfounded
 * guessing rather than a real standard. */
static struct MsgPort *g_input_port;
static struct IOStdReq *g_input_req;

static void amirfb_input_open(void)
{
    if (!IntuitionBase)
        IntuitionBase = (struct IntuitionBase *)OpenLibrary((STRPTR)"intuition.library", 37);
    if (!IntuitionBase) {
        KPrintF((CONST_STRPTR)"amirfb: amirfb_input_open: intuition.library open failed\n");
        return;
    }

    g_input_port = CreateMsgPort();
    if (!g_input_port) {
        KPrintF((CONST_STRPTR)"amirfb: amirfb_input_open: CreateMsgPort failed\n");
        return;
    }
    g_input_req = (struct IOStdReq *)CreateIORequest(g_input_port, sizeof(struct IOStdReq));
    if (!g_input_req) {
        KPrintF((CONST_STRPTR)"amirfb: amirfb_input_open: CreateIORequest failed\n");
        return;
    }
    if (OpenDevice((STRPTR)"input.device", 0, (struct IORequest *)g_input_req, 0) != 0) {
        KPrintF((CONST_STRPTR)"amirfb: amirfb_input_open: OpenDevice(input.device) failed\n");
        DeleteIORequest((struct IORequest *)g_input_req);
        g_input_req = NULL;
        return;
    }
}

static void amirfb_send_rawmouse(WORD dx, WORD dy, UWORD qualifier, UWORD code)
{
    struct InputEvent ie;

    if (!g_input_req)
        return;

    memset(&ie, 0, sizeof(ie));
    ie.ie_Class     = IECLASS_RAWMOUSE;
    ie.ie_Qualifier = qualifier;
    ie.ie_Code      = code;
    ie.ie_X         = dx;
    ie.ie_Y         = dy;

    g_input_req->io_Command = IND_WRITEEVENT;
    g_input_req->io_Length  = sizeof(ie);
    g_input_req->io_Data    = (APTR)&ie;
    DoIO((struct IORequest *)g_input_req);
    if (g_input_req->io_Error)
        KPrintF((CONST_STRPTR)"amirfb: amirfb_send_rawmouse: io_Error=%ld dx=%ld dy=%ld q=%lx code=%lx\n",
                (LONG)g_input_req->io_Error, (LONG)dx, (LONG)dy, (LONG)qualifier, (LONG)code);
}

/* Per-connection: reset in serve_connection for each new client so a
 * fresh session doesn't inherit a stale button-transition baseline. */
static UBYTE g_last_buttons;

static void on_pointer(void *ctx, uint8_t buttons, uint16_t x, uint16_t y)
{
    UWORD qualifier = 0;
    WORD dx = 0, dy = 0;
    UBYTE changed;

    (void)ctx;

    if (!g_input_req)
        return;

    if (buttons & 0x01) qualifier |= IEQUALIFIER_LEFTBUTTON;
    if (buttons & 0x02) qualifier |= IEQUALIFIER_MIDBUTTON;
    if (buttons & 0x04) qualifier |= IEQUALIFIER_RBUTTON;

    if (IntuitionBase) {
        LONG lock = LockIBase(0);
        dx = (WORD)((WORD)x - IntuitionBase->MouseX);
        dy = (WORD)((WORD)y - IntuitionBase->MouseY);
        UnlockIBase(lock);
    }

    changed = buttons ^ g_last_buttons;
    if (!changed) {
        if (dx || dy)
            amirfb_send_rawmouse(dx, dy, qualifier, IECODE_NOBUTTON);
        return;
    }

    /* One event per transitioning button, each carrying the final
     * qualifier state; the position delta is only applied once (on the
     * first emitted event) to avoid moving the pointer multiple times
     * for a single PointerEvent that changed both position and buttons. */
    if (changed & 0x01) {
        amirfb_send_rawmouse(dx, dy, qualifier,
            (buttons & 0x01) ? IECODE_LBUTTON : (IECODE_LBUTTON | IECODE_UP_PREFIX));
        dx = dy = 0;
    }
    if (changed & 0x02) {
        amirfb_send_rawmouse(dx, dy, qualifier,
            (buttons & 0x02) ? IECODE_MBUTTON : (IECODE_MBUTTON | IECODE_UP_PREFIX));
        dx = dy = 0;
    }
    if (changed & 0x04) {
        amirfb_send_rawmouse(dx, dy, qualifier,
            (buttons & 0x04) ? IECODE_RBUTTON : (IECODE_RBUTTON | IECODE_UP_PREFIX));
        dx = dy = 0;
    }

    g_last_buttons = buttons;
}

/* ---- keyboard injection: the "automatic" + "fixed" layers (P2, issue #8)
 *
 * Per docs/proposal.md "Keyboard translation and remapping": RFB KeyEvent
 * carries an X11 keysym (already processed through the client OS's
 * layout), which a fixed keysym->rawkey table can't handle for printable
 * characters -- it'd break whenever the client's layout and the Amiga's
 * active keymap disagree. So:
 *
 *   1. automatic layer: printable keysyms (<= 0xFF, matching Latin-1 1:1
 *      per X11 convention) go through keymap.library's MapANSI(), which
 *      inverts a character into the rawkey+qualifier pairs that produce
 *      it under whatever keymap is actually active -- self-adapting,
 *      confirmed real (V36+, well within our floor) and confirmed to work
 *      in exactly this direction (the opposite of MapRawKey()).
 *   2. fixed layer: non-printables (cursor keys, F-keys, Return/Esc/Tab/
 *      Delete/BackSpace, Help) and the modifier keys themselves have a
 *      static keysym->rawkey table -- these are keymap-independent by
 *      construction (Amiga raw keycodes are physical-position codes, not
 *      character codes), so no MapANSI() lookup applies.
 *
 * The user remap table (proposal's third layer, consulted first) is not
 * implemented yet -- its file format is a Phase 2/8 design question with
 * no consumer until the Phase 4 capture-mode editor exists to write one,
 * so building the runtime now would just be dead code. Not a regression:
 * every keysym this layer would need to override already works via 1/2.
 *
 * Client Super_L/Super_R (0xFFEB/0xFFEC) fold into the fixed table as
 * left/right Amiga -- proposal describes this as a remap-table default,
 * but with no remap table yet, a real keyboard has no other way to reach
 * the Amiga key at all, so it's pulled forward here rather than dropped.
 *
 * Real down/up semantics, not a synthesized instant tap: a client
 * KeyDown presses the qualifier(s) MapANSI/the fixed table says are
 * needed (refcounted, since e.g. two different held keys could both
 * want Shift) plus the main rawkey, and holds them; auto-repeat (the
 * client re-sending KeyDown without a KeyUp between) just re-sends the
 * main rawkey-down, since the qualifiers are already down. KeyUp releases
 * the main rawkey and decrements the qualifier refcounts, only actually
 * releasing a qualifier once nothing else held still needs it.
 */

/* Amiga raw keycodes (devices/keymap.h) for keys with no character --
 * keymap-independent by construction, confirmed against real NDK headers. */
#define AMIGA_RAWKEY_BACKSPACE  0x41
#define AMIGA_RAWKEY_TAB        0x42
#define AMIGA_RAWKEY_RETURN     0x44
#define AMIGA_RAWKEY_ESCAPE     0x45
#define AMIGA_RAWKEY_DELETE     0x46
#define AMIGA_RAWKEY_UP         0x4C
#define AMIGA_RAWKEY_DOWN       0x4D
#define AMIGA_RAWKEY_RIGHT      0x4E
#define AMIGA_RAWKEY_LEFT       0x4F
#define AMIGA_RAWKEY_F1         0x50   /* F1..F10 contiguous through 0x59 */
#define AMIGA_RAWKEY_HELP       0x5F
#define AMIGA_RAWKEY_LSHIFT     0x60
#define AMIGA_RAWKEY_RSHIFT     0x61
#define AMIGA_RAWKEY_CAPSLOCK   0x62
#define AMIGA_RAWKEY_CTRL       0x63   /* left and right Ctrl share this code */
#define AMIGA_RAWKEY_LALT       0x64
#define AMIGA_RAWKEY_RALT       0x65
#define AMIGA_RAWKEY_LAMIGA     0x66
#define AMIGA_RAWKEY_RAMIGA     0x67

/* X11 keysyms (keysymdef.h) this fixed table handles -- verified against
 * the real header, not recalled from memory. */
#define XK_BackSpace  0xFF08u
#define XK_Tab        0xFF09u
#define XK_Return     0xFF0Du
#define XK_Escape     0xFF1Bu
#define XK_Delete     0xFFFFu
#define XK_Left       0xFF51u
#define XK_Up         0xFF52u
#define XK_Right      0xFF53u
#define XK_Down       0xFF54u
#define XK_F1         0xFFBEu  /* F1..F10 contiguous through 0xFFC7 */
#define XK_F10        0xFFC7u
#define XK_Help       0xFF6Au
#define XK_Shift_L    0xFFE1u
#define XK_Shift_R    0xFFE2u
#define XK_Control_L  0xFFE3u
#define XK_Control_R  0xFFE4u
#define XK_Caps_Lock  0xFFE5u
#define XK_Alt_L      0xFFE9u
#define XK_Alt_R      0xFFEAu
#define XK_Super_L    0xFFEBu
#define XK_Super_R    0xFFECu

struct fixed_key_map { uint32_t keysym; UBYTE rawkey; };
static const struct fixed_key_map g_fixed_keys[] = {
    { XK_BackSpace,  AMIGA_RAWKEY_BACKSPACE },
    { XK_Tab,        AMIGA_RAWKEY_TAB       },
    { XK_Return,     AMIGA_RAWKEY_RETURN    },
    { XK_Escape,     AMIGA_RAWKEY_ESCAPE    },
    { XK_Delete,     AMIGA_RAWKEY_DELETE    },
    { XK_Left,       AMIGA_RAWKEY_LEFT      },
    { XK_Up,         AMIGA_RAWKEY_UP        },
    { XK_Right,      AMIGA_RAWKEY_RIGHT     },
    { XK_Down,       AMIGA_RAWKEY_DOWN      },
    { XK_Help,       AMIGA_RAWKEY_HELP      },
    { XK_Shift_L,    AMIGA_RAWKEY_LSHIFT    },
    { XK_Shift_R,    AMIGA_RAWKEY_RSHIFT    },
    { XK_Control_L,  AMIGA_RAWKEY_CTRL      },
    { XK_Control_R,  AMIGA_RAWKEY_CTRL      },
    { XK_Caps_Lock,  AMIGA_RAWKEY_CAPSLOCK  },
    { XK_Alt_L,      AMIGA_RAWKEY_LALT      },
    { XK_Alt_R,      AMIGA_RAWKEY_RALT      },
    { XK_Super_L,    AMIGA_RAWKEY_LAMIGA    },
    { XK_Super_R,    AMIGA_RAWKEY_RAMIGA    },
};

/* Qualifier bits MapANSI() can ask us to synthesize, and the rawkey that
 * produces each. CAPSLOCK is a toggle read from the keymap, not something
 * a driver presses per-character, so it's deliberately not here. */
static const struct { UWORD bit; UBYTE rawkey; } g_qualifier_keys[] = {
    { IEQUALIFIER_LSHIFT,   AMIGA_RAWKEY_LSHIFT },
    { IEQUALIFIER_RSHIFT,   AMIGA_RAWKEY_RSHIFT },
    { IEQUALIFIER_CONTROL,  AMIGA_RAWKEY_CTRL   },
    { IEQUALIFIER_LALT,     AMIGA_RAWKEY_LALT   },
    { IEQUALIFIER_RALT,     AMIGA_RAWKEY_RALT   },
    { IEQUALIFIER_LCOMMAND, AMIGA_RAWKEY_LAMIGA },
    { IEQUALIFIER_RCOMMAND, AMIGA_RAWKEY_RAMIGA },
};
#define AMIRFB_NUM_QUALIFIER_KEYS \
    (sizeof(g_qualifier_keys) / sizeof(g_qualifier_keys[0]))

static UBYTE g_qualifier_holds[AMIRFB_NUM_QUALIFIER_KEYS]; /* refcounts */

#define AMIRFB_MAX_HELD_KEYS 16
#define AMIRFB_MAX_PAIRS_PER_KEY 3  /* MapANSI: up to 2 dead-key prefixes + final */

struct held_key {
    uint32_t keysym;
    int in_use;
    int npairs;
    UBYTE codes[AMIRFB_MAX_PAIRS_PER_KEY];
    UWORD quals[AMIRFB_MAX_PAIRS_PER_KEY];
};
static struct held_key g_held_keys[AMIRFB_MAX_HELD_KEYS];

/* Current combined state of every qualifier we've pressed and not yet
 * released, kept in sync by amirfb_qualifier_hold/_release below. Every
 * injected event -- including the qualifier presses themselves -- must
 * carry this in ie_Qualifier: a synthetic key event's qualifier field is
 * how the OS knows a modifier was held *at the moment of that keypress*
 * (e.g. MapRawKey/console translation reads it to decide upper- vs
 * lower-case), not just whatever we happen to pass as an argument.
 * Leaving it at 0 unconditionally was a real bug caught live: injecting
 * Shift-down then 'e'-down with ie_Qualifier=0 on both typed a lowercase
 * "echo" instead of "ECHO", since nothing told the OS Shift was down
 * during the 'e' keypress itself. */
static UWORD g_current_qualifier_mask;

static void amirfb_send_rawkey(UBYTE code, UBYTE up)
{
    struct InputEvent ie;

    if (!g_input_req)
        return;

    memset(&ie, 0, sizeof(ie));
    ie.ie_Class     = IECLASS_RAWKEY;
    ie.ie_Code      = up ? (code | IECODE_UP_PREFIX) : code;
    ie.ie_Qualifier = g_current_qualifier_mask;

    g_input_req->io_Command = IND_WRITEEVENT;
    g_input_req->io_Length  = sizeof(ie);
    g_input_req->io_Data    = (APTR)&ie;
    DoIO((struct IORequest *)g_input_req);
    if (g_input_req->io_Error)
        KPrintF((CONST_STRPTR)"amirfb: amirfb_send_rawkey: io_Error=%ld code=%lx up=%ld\n",
                (LONG)g_input_req->io_Error, (LONG)code, (LONG)up);
}

static void amirfb_qualifier_hold(UWORD qualifier)
{
    size_t i;
    for (i = 0; i < AMIRFB_NUM_QUALIFIER_KEYS; i++) {
        if (!(qualifier & g_qualifier_keys[i].bit))
            continue;
        if (g_qualifier_holds[i]++ == 0) {
            g_current_qualifier_mask |= g_qualifier_keys[i].bit;
            amirfb_send_rawkey(g_qualifier_keys[i].rawkey, 0);
        }
    }
}

static void amirfb_qualifier_release(UWORD qualifier)
{
    size_t i;
    for (i = 0; i < AMIRFB_NUM_QUALIFIER_KEYS; i++) {
        if (!(qualifier & g_qualifier_keys[i].bit))
            continue;
        if (g_qualifier_holds[i] > 0 && --g_qualifier_holds[i] == 0) {
            amirfb_send_rawkey(g_qualifier_keys[i].rawkey, 1);
            g_current_qualifier_mask &= (UWORD)~g_qualifier_keys[i].bit;
        }
    }
}

static struct held_key *amirfb_find_held(uint32_t keysym)
{
    int i;
    for (i = 0; i < AMIRFB_MAX_HELD_KEYS; i++)
        if (g_held_keys[i].in_use && g_held_keys[i].keysym == keysym)
            return &g_held_keys[i];
    return NULL;
}

static struct held_key *amirfb_alloc_held(uint32_t keysym)
{
    int i;
    for (i = 0; i < AMIRFB_MAX_HELD_KEYS; i++) {
        if (!g_held_keys[i].in_use) {
            g_held_keys[i].in_use = 1;
            g_held_keys[i].keysym = keysym;
            g_held_keys[i].npairs = 0;
            return &g_held_keys[i];
        }
    }
    return NULL;   /* more distinct keys held at once than we track -- drop */
}

static void on_key(void *ctx, int down, uint32_t keysym)
{
    struct held_key *hk;
    size_t i;

    (void)ctx;

    if (!g_input_req)
        return;

    hk = amirfb_find_held(keysym);

    if (down) {
        if (hk) {
            /* Auto-repeat: qualifiers already held, just re-strike each
             * pair's main rawkey (proposal: pass repeat through as
             * repeated key-down events, don't layer our own repeat). */
            for (i = 0; i < (size_t)hk->npairs; i++)
                amirfb_send_rawkey(hk->codes[i], 0);
            return;
        }

        hk = amirfb_alloc_held(keysym);
        if (!hk)
            return;

        {
            const struct fixed_key_map *fixed = NULL;
            size_t j;

            for (j = 0; j < sizeof(g_fixed_keys) / sizeof(g_fixed_keys[0]); j++) {
                if (g_fixed_keys[j].keysym == keysym) {
                    fixed = &g_fixed_keys[j];
                    break;
                }
            }

            if (fixed) {
                hk->codes[0] = fixed->rawkey;
                hk->quals[0] = 0;
                hk->npairs = 1;
            } else if (keysym <= 0xFFu && KeymapBase) {
                UBYTE ansi = (UBYTE)keysym;
                UBYTE pairs[AMIRFB_MAX_PAIRS_PER_KEY * 2];
                LONG n = MapANSI((CONST_STRPTR)&ansi, 1, (STRPTR)pairs,
                                 sizeof(pairs), NULL);
                LONG p;

                if (n <= 0) {
                    /* Ungeneratable under the current keymap -- drop
                     * (proposal: optional screen flash, not yet done). */
                    hk->in_use = 0;
                    return;
                }
                if (n > AMIRFB_MAX_PAIRS_PER_KEY)
                    n = AMIRFB_MAX_PAIRS_PER_KEY;
                for (p = 0; p < n; p++) {
                    hk->codes[p] = pairs[p * 2];
                    hk->quals[p] = pairs[p * 2 + 1];
                }
                hk->npairs = (int)n;
            } else {
                /* No fixed mapping, not in the printable range, and no
                 * remap table yet -- nothing we can do with it. */
                hk->in_use = 0;
                return;
            }
        }

        for (i = 0; i < (size_t)hk->npairs; i++) {
            amirfb_qualifier_hold(hk->quals[i]);
            amirfb_send_rawkey(hk->codes[i], 0);
        }
    } else {
        if (!hk)
            return;   /* up with no matching down -- nothing to release */

        for (i = 0; i < (size_t)hk->npairs; i++) {
            amirfb_send_rawkey(hk->codes[i], 1);
            amirfb_qualifier_release(hk->quals[i]);
        }
        hk->in_use = 0;
    }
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
    ops.write               = sock_write;
    ops.on_update_request   = on_update_request;
    ops.on_pointer          = on_pointer;
    ops.on_set_pixel_format = on_set_pixel_format;
    ops.on_key              = on_key;

    g_last_buttons = 0;
    memset(g_held_keys, 0, sizeof(g_held_keys));
    memset(g_qualifier_holds, 0, sizeof(g_qualifier_holds));
    g_current_qualifier_mask = 0;

    c.fd = fd;
    rfb_pixfmt_r5g6b5(&c.pixfmt);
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

    /* Non-fatal if this fails: pointer injection just won't do anything
     * (on_pointer no-ops without g_input_req), everything else still works. */
    amirfb_input_open();

    /* Non-fatal if this fails: on_key's MapANSI() path treats a NULL
     * KeymapBase as "ungeneratable" and drops the character (fixed-table
     * non-printables don't need MapANSI at all, so those still work). */
    if (!KeymapBase)
        KeymapBase = OpenLibrary((STRPTR)"keymap.library", 37);
    if (!KeymapBase)
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: keymap.library open failed\n");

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
