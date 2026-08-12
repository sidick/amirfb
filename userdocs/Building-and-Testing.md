# Building and Testing

You only need this page if you want to build AmiRFB from source or run
its test suites. If you just want to use it, see
[Installation](Installation.md).

## Requirements

- **Host tests:** any C99 compiler and Python 3. No emulator, no
  cross-toolchain, no Docker.
- **The card itself:** the bebbo `m68k-amigaos-gcc` cross-toolchain on
  your PATH — or Docker, in which case you need nothing else installed.

## Targets

| Command | What it does |
|---------|--------------|
| `make test` | Host unit tests plus a loopback interop test of the portable RFB core |
| `make card` | Builds `build/amirfb.card` with a local `m68k-amigaos-gcc` |
| `make card-docker` | The same build via the pinned Docker toolchain (`tools/amigacc`) — no local cross-compiler needed |
| `make test-lha` | Packages `build/AmiRFB-test.lha`: the card, a ready-made `Picasso96Settings`, a boot-onto-the-driver ScreenMode prefs file, an install script, and a plain-text README |
| `make test-target` | Local-only integration test against the Copperline emulator (needs a developer-local Copperline 0.15+ install and OS image; skips cleanly when unconfigured — see `tests/copperline/README.md`) |
| `make guide` | Converts these pages into `build/AmiRFB.guide` for on-Amiga reading with MultiView |

## The portable core

`src/rfb/` is portable C99 — the same RFB protocol code compiles and
unit-tests on your desktop and links into the m68k card. Run `make test`
for every change there; it takes seconds and catches wire-format and
endianness mistakes without going anywhere near an Amiga.

`src/card/` and `src/amiga/` are m68k-only (P96 driver entry points,
server process, input injection) and only build with the cross-toolchain.

## Notes for driver hackers

- Never add `-malign-int`: the Picasso96 BoardInfo ABI requires the
  default 2-byte m68k struct alignment. The build already targets
  `-mcpu=68020 -noixemul` (the P96 floor is a 68020 and OS 3.0).
- The card is an Exec AUTOINIT library built with `-nostdlib`: there is
  no C runtime, no stdio, and `SysBase`/`DOSBase`/`SocketBase` are
  defined by the driver itself.
- Design background lives in the repository's `docs/` directory
  (`proposal.md` is the design authority); those are developer notes and
  deliberately not part of this site.

## This documentation

The pages you are reading live in `userdocs/` — the single source of
truth for user documentation. They are published as this website (MkDocs
Material, see `mkdocs.yml`) and converted by `make guide` into a single
hyperlinked AmigaGuide file for reading on the Amiga itself.
