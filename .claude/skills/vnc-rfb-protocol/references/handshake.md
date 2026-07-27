# Handshake and initialisation

Everything before the first `FramebufferUpdateRequest`. All multi-byte integers are
**big endian**, except pixel values themselves, whose order is governed by
`big-endian-flag` in the pixel format.

Types used throughout: `U8`/`U16`/`U32` and `S8`/`S16`/`S32`. `PIXEL` is
`bitsPerPixel / 8` bytes.

## Contents

- [Phase 1: ProtocolVersion](#phase-1-protocolversion)
- [Phase 2: security handshake](#phase-2-security-handshake)
- [SecurityResult](#securityresult)
- [Phase 3: ClientInit and ServerInit](#phase-3-clientinit-and-serverinit)
- [PIXEL_FORMAT](#pixel_format)
- [Version differences that matter](#version-differences-that-matter)
- [Ports and reverse connections](#ports-and-reverse-connections)

## Phase 1: ProtocolVersion

The server speaks first: exactly 12 ASCII bytes, `RFB xxx.yyy\n`, zero-padded.

```
RFB 003.008\n     52 46 42 20 30 30 33 2e 30 30 38 0a
```

The client replies with the same 12-byte form giving the version it will actually use.
A client must never request a version higher than the server offered.

Only 3.3, 3.7 and 3.8 are published. **Any other 3.x must be treated as 3.3** — several
products historically advertised private versions to signal features, and the result is
that no compatible 3.9+ can ever exist. Future evolution is reserved for 4.x.

Some UltraVNC and RealVNC servers report versions like `003.006` or `004.001`; fall back
to 3.3 semantics unless you specifically target them.

## Phase 2: security handshake

**3.7 and 3.8.** The server lists what it supports:

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` | number-of-security-types |
| n | `U8` array | security-types |

The client replies with one byte naming its choice. If number-of-security-types is 0 the
connection has failed, and a `U32` length plus that many ASCII bytes give the reason;
the server then closes.

**3.3.** No negotiation — the server sends a single `U32` naming the security type, which
may only be 0 (failed, with reason string), 1 (None) or 2 (VNC Authentication).

After the type is agreed, type-specific data follows. See `security-types.md`. Note that
from this point the channel may be encrypted or otherwise transformed — TLS-based types
tunnel everything that follows.

## SecurityResult

| Bytes | Type | Field |
|---|---|---|
| 4 | `U32` | status: 0 = OK, 1 = failed |

Status 2 ("too many attempts") appears in some implementations and is deprecated.

On failure in 3.8, a `U32` length and reason string follow before the close. **In 3.3 and
3.7 no reason string is sent** — the server just closes. This asymmetry is a common
source of "connection reset" bugs in clients that always try to read the reason.

Also version-dependent: with security type `None`, **3.3 and 3.7 skip `SecurityResult`
entirely** and go straight to initialisation. Only 3.8 sends it. Getting this wrong
desynchronises the stream by four bytes and manifests as a garbled `ServerInit`.

## Phase 3: ClientInit and ServerInit

`ClientInit` is one byte:

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` | shared-flag |

Non-zero asks the server to leave other clients connected; zero asks for exclusive
access, disconnecting others.

`ServerInit`:

| Bytes | Type | Field |
|---|---|---|
| 2 | `U16` | framebuffer-width |
| 2 | `U16` | framebuffer-height |
| 16 | `PIXEL_FORMAT` | server-pixel-format |
| 4 | `U32` | name-length |
| name-length | `U8` array | name-string |

The pixel format here is the server's *natural* format — what it will send unless the
client overrides it with `SetPixelFormat`.

The name string is historically Latin-1 in practice; new implementations should use
UTF-8, and all implementations should tolerate invalid sequences rather than aborting.
The `DesktopName` pseudo-encoding lets the server change it later.

The Tight security type inserts an interaction here — see `security-types.md`.

## PIXEL_FORMAT

Sixteen bytes, appearing in `ServerInit` and `SetPixelFormat`:

| Bytes | Type | Field |
|---|---|---|
| 1 | `U8` | bits-per-pixel (8, 16 or 32) |
| 1 | `U8` | depth (useful bits; ≤ bits-per-pixel) |
| 1 | `U8` | big-endian-flag |
| 1 | `U8` | true-colour-flag |
| 2 | `U16` | red-max |
| 2 | `U16` | green-max |
| 2 | `U16` | blue-max |
| 1 | `U8` | red-shift |
| 1 | `U8` | green-shift |
| 1 | `U8` | blue-shift |
| 3 | | padding |

Each `-max` is `2^N − 1` for an N-bit channel, and is itself big endian. To extract a
channel: byte-swap the pixel per `big-endian-flag` if it disagrees with host order, shift
right by the channel shift, then AND with the channel max.

`depth` is informational — clients do not use it when interpreting pixel data. Do not
rely on it being consistent.

If `true-colour-flag` is zero, pixel values index a colour map that the server populates
with `SetColourMapEntries`. **Immediately after the client sends `SetPixelFormat`, the
colour map is undefined**, even if previously set. Colour map values are always 16-bit
per channel (white is 65535,65535,65535) regardless of hardware.

## Version differences that matter

| | 3.3 | 3.7 | 3.8 |
|---|---|---|---|
| Security negotiation | server dictates, `U32` | client chooses from list | client chooses from list |
| Security types allowed | 0, 1, 2 only | any | any |
| `SecurityResult` after `None` | not sent | not sent | sent |
| Failure reason string | not sent | not sent | sent |

Everything from `ClientInit` onward is identical across all three.

## Ports and reverse connections

- **5900** is the only IANA-assigned RFB port. Server *N* conventionally listens on
  5900+N, by analogy with X on 6000+N.
- **5800** historically served a Java applet client over HTTP. Largely obsolete;
  modern browser clients use WebSocket proxies instead.
- **5500** is the conventional port for *reverse* connections: the client listens, the
  server connects out. Once the TCP connection exists the roles are normal, with the RFB
  server sending `ProtocolVersion` first. Useful through NAT and firewalls.

RFB needs a reliable ordered transport but is not TCP-specific; running it over
WebSocket, TLS or a Unix socket is common and requires no protocol changes.
