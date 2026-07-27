---
name: vnc-rfb-protocol
description: Implement, extend, debug, or interoperability-test the RFB (Remote Framebuffer) protocol used by VNC — clients, servers, proxies, and packet analysis. Covers the RFC 6143 core plus every publicly documented extension. Security types include None, VNC Auth, Tight, VeNCrypt and its subtypes, SASL, the RSA-AES/RA2 family, xvp, Apple Diffie-Hellman/ARD, MSLogonII, TLS and Ultra. Encodings include Raw, CopyRect, RRE, CoRRE, Hextile, TRLE, ZRLE, ZYWRLE, zlib, zlibhex, Tight, TightPNG, Ultra, JPEG and Open H.264. Pseudo-encodings include Cursor, XCursor, CursorWithAlpha, DesktopSize, ExtendedDesktopSize, LastRect, Fence, ContinuousUpdates, DesktopName, ExtendedMouseButtons, ExtendedClipboard, the QEMU and VMware families, gii, xvp, and the quality and compression knobs. Trigger on casual phrasing too, such as "write a VNC server", "decode this RFB handshake", "why does TigerVNC reject my update", "add Tight encoding", "what is security type 19", or "RFB pixel format byte order".
---

# The RFB protocol (VNC)

RFB is a thin-client remote framebuffer protocol: one graphics primitive ("put this
rectangle of pixels at x,y"), a workstation input model, and an extension system that
has accumulated three decades of encodings, security types and pseudo-encodings on top.

Bundled here: the full IETF specification, the actively maintained community
specification covering every registered extension, and the reference implementations.

## Contents

- [The one-paragraph model](#the-one-paragraph-model)
- [Connection lifecycle](#connection-lifecycle)
- [How the protocol is extended](#how-the-protocol-is-extended)
- [Reference material](#reference-material)
- [What to implement, in order](#what-to-implement-in-order)
- [Traps that bite everyone](#traps-that-bite-everyone)
- [Bundled sources](#bundled-sources)

## The one-paragraph model

The server owns a framebuffer. The client asks for updates; the server replies with a
list of rectangles, each carrying an encoding number and payload. The client is
stateless across connections — reconnecting shows the same desktop. Updates are
**demand-driven**: a server must never send a framebuffer update that no
`FramebufferUpdateRequest` asked for. Input flows the other way as key and pointer
events. Everything else — cursors, resizing, clipboard, audio, authentication — is an
extension negotiated during setup.

## Connection lifecycle

Three phases, in strict order:

1. **Handshake.** Server sends `RFB 003.008\n`; client replies with the version it will
   speak. Then security-type negotiation, the type-specific exchange, and
   `SecurityResult`. Version 3.3 and 3.7 differ here in ways that matter —
   see `references/handshake.md`.
2. **Initialisation.** `ClientInit` (one byte: shared-desktop flag) then `ServerInit`
   (framebuffer dimensions, the server's natural `PIXEL_FORMAT`, desktop name). Some
   security types alter what follows; Tight adds a capability exchange here.
3. **Normal interaction.** Asynchronous both ways. The client typically sends
   `SetPixelFormat`, then `SetEncodings` (which is where every extension is
   advertised), then a stream of `FramebufferUpdateRequest`s.

Default port 5900 (server N on 5900+N). Reverse connections — client listening,
server connecting — conventionally use 5500, and once connected the roles are normal.

## How the protocol is extended

Three mechanisms, and knowing which one applies tells you where to look:

- **New encodings** — a rectangle payload format. Servers ignore requests for encodings
  they don't have; clients never see one they didn't ask for. Safe by construction.
- **Pseudo-encodings** — not pixel data. A client lists one in `SetEncodings` to say
  *"I support extension X"*. A server that doesn't know it ignores it silently. **The
  client must assume the extension is unsupported until the server does something
  extension-specific** — there is no acknowledgement. This is the single most
  misunderstood part of RFB.
- **New security types** — after agreeing one, the two ends can speak anything at all.
  This is how TLS, SASL and RSA-AES get in, and why some security types (Tight,
  VeNCrypt) are really sub-negotiations rather than authentication schemes.

Version numbers are *not* an extension mechanism. Any unrecognised `3.x` must be treated
as 3.3, so 3.9 and above can never be used compatibly; future evolution is reserved for
4.x. Servers advertising odd versions to signal features are a historical mistake, not a
pattern to copy.

## Reference material

Read the file that matches the task rather than everything:

| File | When to read |
|---|---|
| `references/handshake.md` | Version negotiation, security handshake, `SecurityResult`, `ClientInit`/`ServerInit`, `PIXEL_FORMAT`, and the 3.3/3.7/3.8 differences. |
| `references/security-types.md` | Every publicly documented authentication and encryption scheme, wire format included — VNC Auth's DES quirk, Tight, VeNCrypt subtypes, SASL, the RSA-AES family, Apple's DH, MSLogonII, xvp. Includes a security assessment of each. |
| `references/messages.md` | All client-to-server and server-to-client messages, core and extension: fences, continuous updates, `SetDesktopSize`, clipboard, gii, QEMU audio and key events, xvp. |
| `references/encodings.md` | Every true encoding and how its compression works — Raw, CopyRect, RRE, CoRRE, Hextile, TRLE, ZRLE, ZYWRLE, zlib, zlibhex, Tight, TightPNG, Ultra, JPEG, Open H.264. |
| `references/pseudo-encodings.md` | Every pseudo-encoding: cursors, resizing, clipboard, LED state, quality and subsampling knobs, the QEMU and VMware families. |
| `references/registries.md` | The complete number tables — security types, encodings, message types, VeNCrypt subtypes. Quick lookup when decoding a capture. |
| `references/implementation-notes.md` | Interop reality: ordering rules, stream discipline, what real clients actually support, common bugs, and how to test. |

## What to implement, in order

For a server, this order gets you something usable at every step and defers the parts
that are easy to get subtly wrong.

1. **Handshake 3.8, security type `None`, `Raw` encoding.** Any client connects and sees
   a picture. Raw is mandatory anyway — every client must support it and a server may
   always fall back to it.
2. **`CopyRect`.** Cheap to produce, large win for window drags and scrolls.
3. **A compressing encoding.** `Hextile` if you want no dependencies and simple code;
   `ZRLE` or `Tight` if you can link zlib. Tight compresses best on real desktops and is
   the most widely supported.
4. **`Cursor` pseudo-encoding.** Client-side pointer rendering; a large perceived-latency
   improvement on slow links.
5. **`DesktopSize` / `ExtendedDesktopSize`.** Prefer Extended for anything new; plain
   DesktopSize can't express multiple screens or report failure.
6. **Real security.** `VeNCrypt` with X509, or the RSA-AES family. Not VNC Auth alone.
7. **`ContinuousUpdates` + `Fence`.** Together these let you stop round-tripping per
   frame and get congestion control that actually works.

For a client, invert it: handle Raw, CopyRect, and whatever compressed encodings you can
decode, and be liberal about what servers send.

## Traps that bite everyone

- **Pseudo-encodings are never acknowledged.** Requesting one tells you nothing about
  whether it was understood. Design for silence.
- **`SetEncodings` order is a preference hint**, not a constraint. Servers may ignore it,
  and may send Raw regardless.
- **zlib streams are per-connection, not per-rectangle.** ZRLE, zlib, zlibhex and Tight
  all keep persistent zlib state, so rectangles must be encoded and decoded strictly in
  order. Resetting or reordering corrupts every subsequent rectangle, usually with a
  delay that hides the cause.
- **The pixel format is whatever the client last asked for**, including endianness and
  colour-map mode. Reading it once at `ServerInit` and caching it is a classic bug.
- **CPIXEL and TPIXEL are not PIXEL.** TRLE/ZRLE use a 3-byte compressed pixel under
  specific conditions; Tight uses a different 3-byte form under different conditions.
  Getting the condition wrong produces colour corruption that looks like an endianness
  bug.
- **VNC Authentication's DES is bit-reversed** relative to every standard DES library,
  and the password is truncated to 8 characters. Both are load-bearing.
- **Never send an unsolicited framebuffer update** unless `ContinuousUpdates` is active.

## Bundled sources

`references/source/` contains both primary documents verbatim. Its `README.md` has a
section map with verified line numbers, provenance and licensing.

- **`rfc6143.txt`** — the IETF specification. Core protocol only: Raw, CopyRect, RRE,
  Hextile, TRLE, ZRLE, the Cursor and DesktopSize pseudo-encodings, and three security
  types. **The only specification of TRLE that exists**, and the normative source for the
  3.3/3.7/3.8 differences and the keysym interoperability rules.
- **`rfbproto.rst`** — the community specification, actively maintained. Everything else:
  all the extension security types, encodings and pseudo-encodings. The authority for
  anything outside the RFC.

Neither subsumes the other. When a wire-format detail matters, read it out of these
rather than reciting it — the prose in this skill is a guide to them, and the community
document changes more often than any summary of it.
