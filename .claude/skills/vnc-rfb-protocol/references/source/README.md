# Bundled source material

## `rfbproto.rst`

The **community RFB specification**, from <https://github.com/rfbproto/rfbproto>.
Actively maintained (last upstream commit at time of bundling: June 2025) and the
authority for everything outside RFC 6143 — all the extension security types, encodings
and pseudo-encodings.

Originally derived from RealVNC's protocol document, extended by the TightVNC and
TigerVNC communities. Check upstream for changes before treating any detail here as
current.

Structure, for navigation:

| Section | Contents |
|---|---|
| Introduction | display/input model, screen model, extension mechanisms, string encodings |
| Handshaking Messages | ProtocolVersion, Security, SecurityResult |
| Security Types | None, VNC Auth, Tight, VeNCrypt, SASL, RSA-AES family, xvp, DH, MSLogonII |
| Initialisation Messages | ClientInit, ServerInit |
| Client to Server Messages | core six, plus EnableContinuousUpdates, ClientFence, xvp, SetDesktopSize, gii, QEMU |
| Server to Client Messages | core four, plus EndOfContinuousUpdates, ServerFence, xvp, gii, QEMU |
| Encodings | Raw, CopyRect, RRE, CoRRE, Hextile, zlib, Tight, zlibhex, ZRLE, JPEG, Open H.264, Tight PNG |
| Pseudo-encodings | the full set, including QEMU and VMware families and Extended Clipboard |

## `rfc6143.txt`

The IETF specification, March 2011, Richardson & Levine, RealVNC Ltd. Freely
redistributable under BCP 78. Canonical copies:
<https://datatracker.ietf.org/doc/html/rfc6143>,
<https://www.rfc-editor.org/rfc/rfc6143.txt>, <https://www.ietf.org/rfc/rfc6143.txt>.

Section map, for navigation:

| Section | Line | Contents |
|---|---|---|
| 7.1 | 399 | Handshake — ProtocolVersion, Security, SecurityResult |
| 7.2 | 537 | Security types — None, VNC Authentication |
| 7.3 | 585 | ClientInit, ServerInit |
| 7.4 | 637 | PIXEL_FORMAT |
| 7.5 | 698 | Client-to-server messages |
| 7.5.4 | 847 | KeyEvent, incl. the keysym interoperability rules |
| 7.6 | 1071 | Server-to-client messages |
| 7.7.1–7.7.4 | 1239 | Raw, CopyRect, RRE, Hextile |
| **7.7.5** | **1463** | **TRLE — the only specification of this encoding anywhere** |
| 7.7.6 | 1631 | ZRLE |
| 7.8 | 1666 | Cursor and DesktopSize pseudo-encodings |
| 8 | 1723 | IANA registries and registration procedure |
| Appendix A | 2079 | 3.3 and 3.7 differences (normative) |

Line numbers verified against the bundled copy.

## Licensing

`rfbproto.rst` is distributed under the terms in its own repository; see upstream. RFC
6143 is subject to the IETF Trust's Legal Provisions. RFB and VNC are registered
trademarks of RealVNC Ltd.

## Implementations referenced but not bundled

Clone as needed:

- <https://github.com/TigerVNC/tigervnc> — modern reference; `common/rfb/` has the
  security types and encoders
- <https://github.com/LibVNC/libvncserver> — `include/rfb/rfbproto.h` has the widest
  constant list; `src/common/zywrletemplate.c` is the ZYWRLE reference; `src/*/ultra.c`
  is the Ultra/LZO implementation
- <https://github.com/novnc/noVNC> — independent JavaScript decoder
