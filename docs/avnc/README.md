# Avnc study materials (prior art — issue #25)

Source: http://dspach.free.fr/amiga/avnc/ (Denis Spach, 1999–2001; fetched
2026-07-25). Site text: last publicly available release is beta6b; page last
updated 15-Feb-2001. Files here:

- `avnc-beta6b.lha` — the release archive (binary-only: no source included)
- `avnc-doc.txt` — the complete documentation (also inside the archive)

Kept in-repo for study while the repo is private; these are Denis Spach's
copyrighted freeware — do not redistribute in our releases.

## Initial findings (from doc + archive listing; see issue #25)

Archive contents: `Avnc` server binary (33KB), `Libs/p96fb.card` (**5,948
bytes**), monitor drivers `Monitors/P96fb8|16|32` (2,720 bytes each, one per
depth), icons with tooltypes.

Transferable facts:

- **A virtual .card against period P96 is ~6KB.** The card-init surface the
  free rtg.library actually requires must therefore be small — strong
  de-risking signal for our P1.2.
- One monitor file per depth (P96fb8/16/32) rather than one board offering
  all formats — worth understanding why (per-board RGBFormat limits? mode
  enumeration simplicity?) before we commit to a single-board design.
- Monitor tooltypes: `FBWIDTH`/`FBHEIGHT` set framebuffer geometry; icon
  tooltypes on the server: `PORT` (5900+), `BOARD` (multi-framebuffer),
  `PASSWORD`/`EPASSWORD` (plaintext tooltype encrypted to EPASSWORD on
  first WB launch — a neat prefs pattern for our VNC auth).
- Requires P96 **V2** ("Cybergraphics will not work"), install instruction
  says any video driver *except uaegfx* must be installed first, then
  removed from DEVS:Monitors — suggests it needed a full P96 install but
  clashed with uaegfx's board claiming. Our amiberry test setup should
  check for the same interaction.
- Server is a separate relaunching process (survives broken connections,
  AppMenu restart/quit, CTRL-C to stop) — consistent with our execution
  model's driver/server split, though Avnc's server appears user-launched
  rather than driver-spawned.
- Screens on the virtual board are invisible locally ("you won't see it") —
  same headless semantics we target.
- Requirements: WB 3.0+, 68040/060 **with working MMU** (mandatory — the
  restriction our tile-hashing removes), any TCP/IP stack, ports 5900–5999
  often blocked by default in Amiga stacks (documentation point for us).

## Not yet done

- Run beta6b under amiberry (needs 040/060+MMU config — note JIT/MMU
  emulation caveats) to observe its P96 integration live.
- Behavioural comparison once our P1.2 card exists (mode lists, CheckBoards
  output, init order via p96-experiment's probe tools).
- No source is available, and we keep clean-room discipline: observable
  behaviour and documentation only, no disassembly of the binaries.
