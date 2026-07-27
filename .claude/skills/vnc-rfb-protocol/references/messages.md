# Protocol messages

Every message in both directions, core and extension. Numbers in `registries.md`.
All messages begin with a `U8` message-type byte.

Padding bytes should be written as zero but **must not be assumed zero on receipt**.

## Contents

- [Client to server: core](#client-to-server-core)
- [Client to server: extensions](#client-to-server-extensions)
- [Server to client: core](#server-to-client-core)
- [Server to client: extensions](#server-to-client-extensions)
- [The update request cycle](#the-update-request-cycle)

## Client to server: core

### SetPixelFormat (0)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [0] | message-type |
| 3 | | padding |
| 16 | `PIXEL_FORMAT` | pixel-format |

Sets the format for all subsequent pixel data. If never sent, the server uses its natural
format from `ServerInit`.

Switching to a colour-map format leaves **the colour map undefined** — previously set
entries are discarded and the server must resend them.

A server that caches the pixel format at connection setup and never re-reads it after a
`SetPixelFormat` will produce colour corruption. This is a common bug.

### SetEncodings (2)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [2] | message-type |
| 1 | | padding |
| 2 | `U16` | number-of-encodings |
| 4×n | `S32` array | encoding-types |

Both real encodings and pseudo-encodings. Order is a **preference hint** — most-preferred
first — that the server may ignore entirely. Raw may always be sent whether listed or not.

May be sent again at any time to change preferences.

### FramebufferUpdateRequest (3)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [3] | message-type |
| 1 | `U8` | incremental |
| 2 | `U16` | x-position |
| 2 | `U16` | y-position |
| 2 | `U16` | width |
| 2 | `U16` | height |

`incremental` = 0 demands the full contents of the region as soon as possible, and the
server **must not** use CopyRect for it. `incremental` = 1 asks for changes only, and may
go unanswered indefinitely if nothing changes.

The server may satisfy several outstanding requests with one update.

### KeyEvent (4)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [4] | message-type |
| 1 | `U8` | down-flag |
| 2 | | padding |
| 4 | `U32` | key (X11 keysym) |

Keysyms are used even when neither end runs X. Common values: BackSpace 0xff08, Tab
0xff09, Return 0xff0d, Escape 0xff1b, Insert 0xff63, Delete 0xffff, Home 0xff50, End
0xff57, PageUp 0xff55, PageDown 0xff56, Left/Up/Right/Down 0xff51–0xff54, F1–F12
0xffbe–0xffc9, Shift 0xffe1/0xffe2, Control 0xffe3/0xffe4, Meta 0xffe7/0xffe8, Alt
0xffe9/0xffea.

The interoperability rules matter more than the table:

- **Shift state is a hint only.** Case in the keysym is authoritative. A server receiving
  uppercase `A` with no shift press must produce `A`, synthesising a local shift if its
  own input layer needs one.
- **Ignore lock keysyms** (CapsLock, NumLock) where possible; interpret each
  character keysym by its own case instead.
- **Control and Alt are genuine modifiers**, unlike Shift. There are no keysyms for ASCII
  control characters — Ctrl-A is a Control press followed by an `a` press.
- Where a client's own modifiers produce a character (Ctrl-Alt-Q giving `@` on a German
  layout), the client must send synthetic *release* events for those modifiers so the
  server doesn't see Ctrl-Alt-@.
- For backward tab, send **shifted Tab**, not ISO_Left_Tab — though servers should accept
  both.
- Unicode keysyms are the codepoint with bit 0x1000000 set. When a key has both a legacy
  and a Unicode keysym, **send the legacy one**.
- Ctrl-Alt-Delete is not special; send the three keys. Many servers accept
  Shift-Ctrl-Alt-Delete as a synonym enterable from a real keyboard.

`QEMU Extended Key Event` adds raw scancodes and is the fix for layout-dependent
ambiguity.

### PointerEvent (5)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [5] | message-type |
| 1 | `U8` | button-mask |
| 2 | `U16` | x-position |
| 2 | `U16` | y-position |

Bits 0–7 of the mask are buttons 1–8; 1 means pressed. Buttons 1–3 are left, middle,
right. **Wheel scrolling is a press-and-release of button 4 (up) or 5 (down)** — there is
no scroll delta in core RFB. Horizontal scroll and additional buttons need
`ExtendedMouseButtons`.

Absolute coordinates by default; `QEMU Pointer Motion Change` switches to relative.

### ClientCutText (6)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [6] | message-type |
| 3 | | padding |
| 4 | `U32` | length |
| length | `U8` array | text |

**ISO 8859-1 only**, with bare newline (0x0a) line endings and no carriage returns. No
way to send anything outside Latin-1 — which is what `Extended Clipboard` exists to fix.
A negative length signals extended-clipboard content.

## Client to server: extensions

### EnableContinuousUpdates (150)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [150] | message-type |
| 1 | `U8` | enable |
| 2 | `U16` | x-position |
| 2 | `U16` | y-position |
| 2 | `U16` | width |
| 2 | `U16` | height |

Requires the `ContinuousUpdates` pseudo-encoding. While enabled for a region, the server
sends updates without waiting for requests. Disabling is confirmed by
`EndOfContinuousUpdates`; the region fields are ignored when disabling.

### ClientFence (248)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [248] | message-type |
| 3 | | padding |
| 4 | `U32` | flags |
| 1 | `U8` | length |
| length | `U8` array | payload |

Flags: `BlockBefore` (1), `BlockAfter` (2), `SyncNext` (4), `Request` (0x80000000).
Payload is at most 64 bytes and is echoed back. Used for round-trip measurement and
ordering guarantees; the basis of adaptive congestion control.

### xvp Client Message (250)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [250] | message-type |
| 1 | | padding |
| 1 | `U8` | version |
| 1 | `U8` | code — 2 shutdown, 3 reboot, 4 reset |

### SetDesktopSize (251)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [251] | message-type |
| 1 | | padding |
| 2 | `U16` | width |
| 2 | `U16` | height |
| 1 | `U8` | number-of-screens |
| 1 | | padding |

Then per screen: `U32` id, `U16` x, y, width, height, `U32` flags.

Client-initiated resize. Requires `ExtendedDesktopSize`. The server replies with an
`ExtendedDesktopSize` rectangle whose x-position is 1 (this client requested it) and
whose y-position carries the result code. Screens must lie entirely within the new
framebuffer.

### gii Client Message (253)

Sub-typed: version, device creation, device destruction, and event injection. Device
creation sends a descriptor (name, vendor and product ids, event mask, button and
valuator counts, per-axis ranges); the server responds with an origin used to tag events.

### QEMU Client Message (255)

Sub-typed by a following `U8`:

- **1 — Extended Key Event**: `U16` down-flag, `U32` keysym, `U32` keycode. The keycode
  is a raw hardware scancode.
- **2 — Audio**: sub-sub-typed into enable, disable, and set-format (`U8` sample format,
  `U8` channels, `U32` frequency).

## Server to client: core

### FramebufferUpdate (0)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [0] | message-type |
| 1 | | padding |
| 2 | `U16` | number-of-rectangles |

Then that many rectangles, each a 12-byte header (`U16` x, y, width, height, `S32`
encoding) plus encoding-specific payload.

A count of **0xFFFF means "unknown"** and the update is terminated by a `LastRect`
pseudo-encoding rectangle.

**Never send unsolicited** — only in response to a `FramebufferUpdateRequest`, unless
continuous updates are enabled.

### SetColourMapEntries (1)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [1] | message-type |
| 1 | | padding |
| 2 | `U16` | first-colour |
| 2 | `U16` | number-of-colours |

Then per colour: `U16` red, green, blue.

Values are always 16-bit regardless of hardware — white is 65535,65535,65535. Only legal
when the agreed format is colour-mapped, and only after the client's first
`FramebufferUpdateRequest`.

### Bell (2)

One byte, no payload.

### ServerCutText (3)

Same layout as `ClientCutText`. Same Latin-1 limitation, same negative-length extension
hook.

## Server to client: extensions

### EndOfContinuousUpdates (150)

One byte. Confirms that continuous updates have stopped. Also sent proactively by some
servers to advertise support.

### ServerFence (248)

Same layout as `ClientFence`. Sent in response to a client fence with the `Request` flag,
echoing the payload, or initiated by the server.

### xvp Server Message (250)

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` [250] | message-type |
| 1 | | padding |
| 1 | `U8` | version |
| 1 | `U8` | code — 0 init, 1 fail |

### gii Server Message (253)

Version negotiation and device-creation responses, mirroring the client message.

### QEMU Server Message (255)

Currently audio only: sub-type 1, then a sub-sub-type of 0 (end), 1 (begin) or 2 (data,
with a `U32` length and that many bytes).

## The update request cycle

The rhythm that governs everything:

1. Client sends `FramebufferUpdateRequest`, usually `incremental = 1` for the whole
   screen.
2. Server waits until something changes, then sends one `FramebufferUpdate` containing
   however many rectangles it likes.
3. Client renders, then requests again.

Consequences worth internalising:

- **A slow client automatically gets fewer frames.** Transient states are skipped because
  the server coalesces changes while waiting for the next request. This is a feature, not
  a limitation to engineer around.
- **A server must track outstanding requests per region** and may satisfy several with
  one update.
- **The round trip per frame is the latency floor** for plain RFB. Continuous updates
  plus fences is the standard fix — the server streams, and the fence tells it how far
  ahead the client is.
- A client that requests again *before* rendering will pipeline better but must be able
  to buffer; one that requests after rendering is simpler and self-throttling.
