# Registries — every number in one place

Quick lookup when decoding a capture or checking an allocation. The authoritative live
registry is IANA's <https://www.iana.org/assignments/rfb/rfb.xml>; the community
specification tracks it closely and is bundled at `source/rfbproto.rst`.

## Contents

- [Security types](#security-types)
- [VeNCrypt subtypes](#vencrypt-subtypes)
- [Client-to-server messages](#client-to-server-messages)
- [Server-to-client messages](#server-to-client-messages)
- [Encodings](#encodings)
- [Pseudo-encodings](#pseudo-encodings)
- [Reserved and vendor ranges](#reserved-and-vendor-ranges)

## Security types

| No. | Name | Documented |
|---|---|---|
| 0 | Invalid (failure; followed by reason string) | RFC 6143 |
| 1 | None | RFC 6143 |
| 2 | VNC Authentication | RFC 6143 |
| 3–4 | RealVNC | — |
| 5 | RSA-AES (RA2) | rfbproto |
| 6 | RSA-AES Unencrypted (RA2ne) | rfbproto |
| 7–8 | RealVNC (SSPI / SSPIne in TigerVNC's table) | — |
| 9–12 | RealVNC | — |
| 13 | RSA-AES Two-step (RA2r) | rfbproto |
| 14–15 | RealVNC | — |
| 16 | Tight | rfbproto |
| 17 | Ultra | — |
| 18 | TLS (anonymous TLS, VeNCrypt's predecessor) | — |
| 19 | VeNCrypt | rfbproto |
| 20 | SASL (GTK-VNC) | rfbproto |
| 21 | MD5 hash authentication | — |
| 22 | xvp Authentication (Colin Dean) | rfbproto |
| 23 | Secure Tunnel | — |
| 24 | Integrated SSH | — |
| 30 | Diffie-Hellman (Apple ARD) | rfbproto |
| 31–35 | Apple Inc. | — |
| 113 | MSLogonII (UltraVNC) | rfbproto |
| 128 | RealVNC | — |
| 129 | RSA-AES-256 (RA2_256) | rfbproto |
| 130 | RSA-AES-256 Unencrypted (RA2ne_256) | rfbproto |
| 131–132 | RealVNC | — |
| 133 | RSA-AES-256 Two-step (RA2r_256) | rfbproto |
| 134–255 | RealVNC | — |

`SecurityResult`: 0 = OK, 1 = failed, 2 = too many attempts (deprecated).

## VeNCrypt subtypes

Sent as `U32` values after VeNCrypt (19) is selected. Any ordinary security type except
VeNCrypt itself may also appear in the list.

| No. | Name | Transport | Authentication |
|---|---|---|---|
| 256 | Plain | none | username + password in clear |
| 257 | TLSNone | TLS, anonymous cert | none |
| 258 | TLSVnc | TLS, anonymous cert | VNC Auth |
| 259 | TLSPlain | TLS, anonymous cert | username + password |
| 260 | X509None | TLS, real X509 cert | none |
| 261 | X509Vnc | TLS, real X509 cert | VNC Auth |
| 262 | X509Plain | TLS, real X509 cert | username + password |
| 263 | TLSSASL | TLS, anonymous cert | SASL |
| 264 | X509SASL | TLS, real X509 cert | SASL |
| 265 | Ident | none | identity string, no password |
| 266 | TLSIdent | TLS, anonymous cert | Ident |
| 267 | X509Ident | TLS, real X509 cert | Ident |

## Client-to-server messages

| No. | Name | Source |
|---|---|---|
| 0 | SetPixelFormat | RFC 6143 |
| 2 | SetEncodings | RFC 6143 |
| 3 | FramebufferUpdateRequest | RFC 6143 |
| 4 | KeyEvent | RFC 6143 |
| 5 | PointerEvent | RFC 6143 |
| 6 | ClientCutText | RFC 6143 |
| 127 | VMware | — |
| 128 | Nokia Terminal Mode | — |
| 150 | EnableContinuousUpdates | rfbproto |
| 248 | ClientFence | rfbproto |
| 249 | OLIVE Call Control | — |
| 250 | xvp Client Message | rfbproto |
| 251 | SetDesktopSize | rfbproto |
| 252 | tight | — |
| 253 | gii Client Message | rfbproto |
| 254 | VMware | — |
| 255 | QEMU Client Message (Anthony Liguori) | rfbproto |

Note 1 is absent — historically FixColourMapEntries, never used.

## Server-to-client messages

| No. | Name | Source |
|---|---|---|
| 0 | FramebufferUpdate | RFC 6143 |
| 1 | SetColourMapEntries | RFC 6143 |
| 2 | Bell | RFC 6143 |
| 3 | ServerCutText | RFC 6143 |
| 127 | VMware | — |
| 128 | Nokia Terminal Mode | — |
| 150 | EndOfContinuousUpdates | rfbproto |
| 248 | ServerFence | rfbproto |
| 249 | OLIVE Call Control | — |
| 250 | xvp Server Message | rfbproto |
| 252 | tight | — |
| 253 | gii Server Message | rfbproto |
| 254 | VMware | — |
| 255 | QEMU Server Message | rfbproto |

## Encodings

True encodings carry pixel data.

| No. | Name | Documented |
|---|---|---|
| 0 | Raw | RFC 6143 |
| 1 | CopyRect | RFC 6143 |
| 2 | RRE | RFC 6143 |
| 4 | CoRRE | rfbproto |
| 5 | Hextile | RFC 6143 |
| 6 | zlib | rfbproto |
| 7 | Tight | rfbproto |
| 8 | zlibhex | rfbproto |
| 9 | Ultra | — (LZO; see libvncserver) |
| 10 | Ultra2 | — |
| 15 | TRLE | **RFC 6143 only** |
| 16 | ZRLE | RFC 6143 |
| 17 | ZYWRLE (Hitachi) | — (see libvncserver) |
| 20 | H.264 | — |
| 21 | JPEG | rfbproto |
| 22 | JRLE | — |
| 50 | Open H.264 | rfbproto |
| -260 | Tight PNG | rfbproto |
| 0x48323634 | VA H.264 | — |
| 1000–1002, 1011, 1100–1105 | Apple Inc. | — |
| 1024–1099 | RealVNC | — |

## Pseudo-encodings

Not pixel data — a client lists these in `SetEncodings` to advertise support.

| No. | Name |
|---|---|
| -23 to -32 | JPEG Quality Level (−32 = lowest … −23 = highest) |
| -223 | DesktopSize |
| -224 | LastRect |
| -239 | Cursor |
| -240 | X Cursor |
| -247 to -256 | Compression Level (−256 = level 0 … −247 = level 9) |
| -257 | QEMU Pointer Motion Change |
| -258 | QEMU Extended Key Event |
| -259 | QEMU Audio |
| -261 | QEMU LED State |
| -305 | gii |
| -307 | DesktopName |
| -308 | ExtendedDesktopSize |
| -309 | xvp |
| -312 | Fence |
| -313 | ContinuousUpdates |
| -314 | Cursor With Alpha |
| -316 | ExtendedMouseButtons |
| -317 | Tight Encoding Without Zlib |
| -412 to -512 | JPEG Fine-Grained Quality Level (TurboVNC) |
| -763 to -768 | JPEG Subsampling Level (TurboVNC) |
| 0x574d5664 | VMware Cursor |
| 0x574d5665 | VMware Cursor State |
| 0x574d5666 | VMware Cursor Position |
| 0x574d5667 | VMware Key Repeat |
| 0x574d5668 | VMware LED State |
| 0x574d5669 | VMware Display Mode Change |
| 0x574d566a | VMware Virtual Machine State |
| 0xc0a1e5ce | Extended Clipboard |

## Reserved and vendor ranges

Do not allocate from these; if you need a number, register with IANA.

| Range | Owner |
|---|---|
| -1 to -22, -33 to -218, -226 to -238, -241 to -246 | Tight options |
| -219 to -222 | historical libVNCServer |
| -225 | PointerPos |
| -262 to -272 | QEMU |
| -273 to -304 | VMware |
| -306 | popa |
| -310 | OLIVE Call Control |
| -311 | ClientRedirect |
| -523 to -528 | Car Connectivity / Nokia Terminal Mode |
| 0x574d5600–0x574d56ff | VMware |
| 0xc0a1e5cf | PluginStreaming |
| 0xfffe0000 | KeyboardLedState |
| 0xfffe0001 | SupportedMessages |
| 0xfffe0002 | SupportedEncodings |
| 0xfffe0003 | ServerIdentity |
| 0xfffe0004–0xfffe00ff | libVNCServer |
| 0xffff0000–0xffff0009 | UltraVNC (Cache, XOR, SolidColor, UltraZip family) |
| 0xffff8000–0xffff8003 | UltraVNC (ServerState, KeepAlive, FTProtocolVersion, Session) |

The UltraVNC `0xffff*` blocks are its cache and XOR-delta extensions. They are
allocated and in use but not publicly specified; treat them as opaque unless you are
deliberately targeting UltraVNC.
