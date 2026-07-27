# Pseudo-encodings

A pseudo-encoding is a capability advertisement, not pixel data. The client lists it in
`SetEncodings`; a server that doesn't recognise it ignores it silently.

**There is no acknowledgement.** The client must assume the extension is unsupported
until the server does something extension-specific — sends a rectangle with that
pseudo-encoding, or a message the extension defines. Design for silence.

Some pseudo-encodings are delivered *as* rectangles in a `FramebufferUpdate`, using the
rectangle header fields to carry their payload. Those are marked below.

## Contents

- [Cursors](#cursors)
- [Screen size and layout](#screen-size-and-layout)
- [Update control](#update-control)
- [Quality and compression knobs](#quality-and-compression-knobs)
- [Clipboard](#clipboard)
- [QEMU family](#qemu-family)
- [VMware family](#vmware-family)
- [Input extensions](#input-extensions)
- [Other](#other)

## Cursors

### Cursor (−239) — *sent as a rectangle*

Client-side pointer rendering. A large perceived-latency win: the pointer moves at local
speed instead of at network round-trip speed.

The rectangle header carries the metadata: **x,y are the hotspot**, width and height the
cursor size. Payload:

| Bytes | Type | Field |
|---|---|---|
| width×height×bytesPerPixel | `PIXEL` array | cursor-pixels |
| div(width+7,8)×height | `U8` array | bitmask |

The bitmask is one bit per pixel, rows padded to whole bytes, most-significant bit
leftmost. A set bit means the pixel is drawn.

A zero-width, zero-height rectangle means "no cursor" — hide the local pointer.

### X Cursor (−240) — *sent as a rectangle*

Monochrome cursor in X11 style: a foreground RGB triple, a background RGB triple, then
two bitmaps (image and mask) of `div(width+7,8)×height` bytes each. Cheaper than Cursor
and sufficient for classic X pointers. Servers usually offer both and let the client's
preference order decide.

### Cursor With Alpha (−314) — *sent as a rectangle*

Full alpha-channel cursors. The payload is a `U32` encoding number followed by cursor
data encoded that way, with the alpha channel included — so the cursor image itself can be
Raw or Tight-compressed. Necessary for the anti-aliased pointers modern desktops use;
without it, alpha-blended cursors get hard edges or halos.

### VMware Cursor (0x574d5664) and friends

VMware's parallel cursor system: `VMware Cursor` carries the shape (with an explicit
cursor type — classic two-bitmap or alpha), `VMware Cursor State` (0x574d5665) toggles
visibility, and `VMware Cursor Position` (0x574d5666) lets the *server* move the client's
pointer, which plain RFB cannot do. Implement if you target VMware products; otherwise
prefer Cursor With Alpha.

## Screen size and layout

### DesktopSize (−223) — *sent as a rectangle*

The original resize mechanism. Must be the **last rectangle in an update**. x and y are
ignored; **width and height are the new framebuffer size**, and there is no payload.

After a resize the server must assume the client has lost the framebuffer contents,
normally triggering a full update. For maximum interoperability the client should
preserve the top-left region common to both sizes.

Limitations: cannot express multiple screens, cannot be initiated by the client, and
cannot report failure. Prefer ExtendedDesktopSize for anything new; offer both for
compatibility.

### ExtendedDesktopSize (−308) — *sent as a rectangle*

The modern replacement, and the counterpart to the `SetDesktopSize` client message.

The rectangle header carries the outcome: **width and height are the new framebuffer
size**, **x-position is the reason** and **y-position is the result status**.

Reason codes: 0 = server-initiated (some other cause), 1 = this client requested it,
2 = another client caused it.

Result codes (meaningful only when the reason is 1): 0 = success, 1 = prohibited,
2 = out of resources, 3 = invalid layout.

Payload is a screen list: a `U8` count, 3 bytes padding, then per screen a `U32` id,
`U16` x, y, width, height and a `U32` flags field. Up to 255 screens, each fully contained
within the framebuffer.

A server supporting this **must** send one immediately after the first
`FramebufferUpdateRequest`, even if nothing has changed — that initial rectangle is how
the client learns the extension is supported and what the current layout is.

### DesktopName (−307) — *sent as a rectangle*

Server changes the desktop name after `ServerInit`. Payload is a `U32` length and that
many bytes; UTF-8 for new implementations, historically Latin-1.

## Update control

### LastRect (−224) — *sent as a rectangle*

Lets a server start a `FramebufferUpdate` without knowing how many rectangles it will
contain. The server writes 0xFFFF as the rectangle count and terminates the update with a
LastRect rectangle. Width, height and payload are ignored.

Essential for any server that streams rectangles as it discovers them rather than
buffering a whole update.

### ContinuousUpdates (−313)

Advertises support for the `EnableContinuousUpdates` client message and
`EndOfContinuousUpdates` server message. Once enabled, the server may send updates for a
region **without a matching `FramebufferUpdateRequest`** — the one exception to the
demand-driven rule.

Removes a round trip per frame. Pair with Fence for flow control, or a fast server will
overrun a slow client and the buffering shows up as latency.

### Fence (−312)

Advertises support for `ClientFence` and `ServerFence`. A fence is a synchronisation
barrier with a payload that comes back to the sender, letting either side measure
round-trip time and order operations relative to the data stream. This is what makes
useful congestion control possible; TigerVNC's adaptive quality relies on it.

## Quality and compression knobs

These are advisory hints, applying to encodings that can act on them (Tight's JPEG mode,
ZYWRLE, zlib levels). They persist until changed.

| Range | Meaning |
|---|---|
| −23 to −32 | **JPEG Quality Level** — −32 is lowest quality, −23 is highest |
| −247 to −256 | **Compression Level** — −256 is level 0 (fastest), −247 is level 9 (smallest) |
| −412 to −512 | **JPEG Fine-Grained Quality Level** (TurboVNC) — 1–100 scale |
| −763 to −768 | **JPEG Subsampling Level** (TurboVNC) — 1X, 4X, 2X, grayscale, 8X, 16X |

Advertising a JPEG quality level is also the **precondition for a server using Tight's
JpegCompression or the standalone JPEG encoding at all** — without it, JPEG is not legal
on the wire.

### Tight Encoding Without Zlib (−317)

Permits Tight's `BasicCompression Without Zlib` methods (compression-control high nibble
1010 and 1110). For transports that already compress, or servers too slow to run zlib.

## Clipboard

### Extended Clipboard (0xc0a1e5ce)

Replaces the Latin-1-only, one-format `ClientCutText`/`ServerCutText` pair. Adds UTF-8,
multiple simultaneous formats, size limits, and a request/provide handshake so large
clipboards transfer only when actually needed.

Negotiated through the existing cut-text messages: a message with a **negative length**
signals extended-clipboard content, with the absolute value giving the byte count. The
body is a `U32` flags word whose low bits are format flags (text, RTF, HTML, DIB, files)
and whose high bits are action flags (Caps, Request, Peek, Notify, Provide), optionally
followed by zlib-compressed data.

Both sides exchange a `Caps` message stating supported formats and maximum sizes. The
usual flow is `Notify` ("my clipboard changed, these formats are available") then
`Request` then `Provide`, so nothing large moves unless the other end wants it.

## QEMU family

### QEMU Pointer Motion Change (−257)

Switches pointer events between absolute and relative coordinates. Essential for
capturing a guest's mouse in a VM, where relative motion is what the guest OS expects.

### QEMU Extended Key Event (−258)

Adds a **hardware keyscan code** alongside the X11 keysym in key events. Solves the
long-standing problem that keysyms lose information — with layouts that differ between
client and server, or applications reading raw scancodes (games, BIOS screens, some
installers), keysym-only events are ambiguous or wrong. If you are implementing a client
for VM consoles, this is close to mandatory.

### QEMU Audio (−259)

Audio streaming from server to client. The client sends `QEMU Audio Client Message`
sub-messages to enable/disable and to set format (sample format, channel count, frequency);
the server replies with `QEMU Audio Server Message` sub-messages carrying begin, data and
end markers.

### QEMU LED State (−261) — *sent as a rectangle*

Keyboard LED state (Caps/Num/Scroll) as a single byte, so the client can reflect the
server's actual lock state. Distinct from the earlier `KeyboardLedState`
(0xfffe0000) and from VMware's LED pseudo-encoding.

## VMware family

Beyond the cursor entries above:

- **VMware Key Repeat (0x574d5667)** — control over key auto-repeat behaviour.
- **VMware LED State (0x574d5668)** — LED state, VMware's variant.
- **VMware Display Mode Change (0x574d5669)** — display mode change notification.
- **VMware Virtual Machine State (0x574d566a)** — VM power state changes, so a viewer can
  react to the guest suspending or powering off.

The whole `0x574d5600`–`0x574d56ff` block is VMware's. Implement only when targeting
their products.

## Input extensions

### ExtendedMouseButtons (−316)

Extends the pointer button mask beyond the original 8 bits, adding horizontal scroll and
the back/forward side buttons. Without it, buttons past the 8th are unreachable and
horizontal scrolling is impossible.

### gii (−305)

*General Input Interface* — arbitrary input devices beyond keyboard and pointer: joysticks,
tablets, multi-axis controllers. The client creates a device with a descriptor giving its
name, vendor and product ids, event mask, button count and per-axis ranges; the server
returns a device origin used to tag subsequent events. Events are valuator (absolute or
relative axis movement) and button press/release.

Rarely implemented, but the only standard route for non-standard input hardware.

## Other

### xvp (−309)

Xen VNC Proxy VM control. Once advertised, the client may send `xvp Client Message` with
a shutdown, reboot or reset code, and the server replies with an init/fail/success code.
Pairs with xvp authentication (security type 22) and the xvp messages.

### Historical and vendor-specific

`PointerPos` (−225) let a server move the client's pointer, predating the VMware
equivalent. `KeyboardLedState` (0xfffe0000), `SupportedMessages` (0xfffe0001),
`SupportedEncodings` (0xfffe0002) and `ServerIdentity` (0xfffe0003) are libVNCServer
capability-reporting extensions. UltraVNC's `0xffff*` block covers its cache and XOR-delta
schemes. None have reliable public specifications; treat them as opaque.
