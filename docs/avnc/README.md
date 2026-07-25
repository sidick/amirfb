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
  de-risking signal for our P1.2. (Corroborated in the dev VM: the stock
  Altais.card is 4,128 bytes.)
- **Avnc's monitor files ARE the stock P96 monitor binary.** The dev VM's
  free-2.1b install puts a 2,720-byte monitor dated 27-May-99 in
  DEVS:Monitors — byte-for-byte the same size and date as Avnc's
  P96fb8/P96fb16/P96fb32. Avnc shipped no monitor code at all: renamed
  stock binaries whose icons carry the tooltypes, with p96fb.card reading
  them. This is *direct prior proof* of our decided architecture (stock
  monitor binary + card-side custom tooltype parsing), including that the
  card can key per-board config off its monitor icon.
- One monitor file per depth (P96fb8/16/32) rather than one board offering
  all formats. Not forced by a tooltype limitation: FBWIDTH/FBHEIGHT are
  custom (non-P96) tooltypes on the monitor icon and demonstrably work —
  the monitor is a program that parses its own icon, P96's vocabulary is
  whatever the parser recognises, and unknown entries are ignored, not
  rejected. Likely reasons for the split: each monitor instance creates one
  board, so per-depth files give a fixed wire format per board (no
  per-screen format switching in the server) and allow multiple
  simultaneous framebuffers (the AvncBoardX icons + BOARD tooltype).
  Conclusion for us (decided 2026-07-25): single board with MAXMEM/MAXDEPTH
  tooltypes, using the **stock P96 monitor binary** for compatibility — the
  monitor icon carries BOARDTYPE=amirfb plus our custom tooltypes, which
  the stock binary ignores and the .card reads for itself: InitCard runs
  synchronously in the monitor's process context, so the card can locate
  and read the icon (GetProgramName/GetProgramDir + icon.library), with
  ENV:AmiRFB/ as fallback/mirror. Verify the context assumptions during
  P1.2. Install pattern follows Avnc's: users duplicate an existing P96
  monitor file (we cannot redistribute iComp's binary).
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
