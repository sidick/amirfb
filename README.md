# AmiRFB

A Picasso96 virtual graphics card driver for classic AmigaOS that exposes the
display as a VNC (RFB) server over TCP/IP. To the Amiga it is an ordinary RTG
board; the "monitor" is any VNC client on any platform. Input events come back
down the same connection — a complete remote desktop for headless machines,
real or emulated.

**Status:** pre-release (0.1 in development), working end-to-end: a
headless boot straight onto the driver serves a live Workbench over VNC
with full mouse/keyboard control and optional VNC password auth. No
formal release yet; ZRLE, clipboard sync, and a prefs editor are still
to come (`make test-lha` builds a shareable test archive meanwhile).

- User documentation: [sidick.github.io/amirfb](https://sidick.github.io/amirfb/)
  (source in [userdocs/](userdocs/); `make guide` builds the on-Amiga
  AmigaGuide version)
- Design: [docs/proposal.md](docs/proposal.md)
- Plan: [docs/implementation-plan.md](docs/implementation-plan.md)
- Licence: [BSD 2-Clause](LICENSE) (third-party attributions in [NOTICE](NOTICE))

## Layout

| Path | Contents |
|---|---|
| `src/rfb/` | Portable RFB (RFC 6143) core — builds and unit-tests on the host |
| `src/card/` | `amirfb.card` P96 driver (m68k only) |
| `src/amiga/` | Server task, input injection, prefs (m68k only) |
| `include/p96sdk/` | Official Picasso96 card SDK headers (CC-BY 4.0 — see NOTICE) |
| `userdocs/` | User documentation — MkDocs site + `make guide` AmigaGuide source |
| `tests/host/` | Host unit tests (`make test`) |
| `tests/copperline/` | Copperline integration harness (`make test-target`) |
| `tests/emulator/` | Guest scripts shared by amiberry (interactive) and Copperline (`tests/copperline/`) testing |

## Building

- `make test` — host unit tests; needs only a C99 compiler.
- `make card` — m68k compile-check with bebbo amiga-gcc on PATH.
- `make card-docker` — the same via Docker (`tools/amigacc`), no local
  toolchain required.
