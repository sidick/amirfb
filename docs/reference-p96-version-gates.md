<!--
Copyright 2026 Simon Dick
SPDX-License-Identifier: Apache-2.0
Internal reference notes on the Picasso96 RTG stack ABI.
-->

# P96 version gates (issue #20)

This driver targets two runtimes: the free Picasso96 2.1b release (`rtg.library`
v40.x) as the baseline, and Simon's licensed iComp P96 3.x line (`rtg.library`
v43.x+) opportunistically. Some `BoardInfo` vector *parameters* only exist from
specific P96/`rtg.library` releases — on an older core the register they'd
arrive in is just uninitialised caller state, not a reliably-absent value, so
reading it unconditionally risks consuming garbage rather than merely missing
a feature. This doc is the enumeration issue #20 asked for: which parameters
need a runtime gate, what they're gated on, and how confident each entry is.

`g_amirfb_rtg_version` (`src/card/amirfb_card.c`) holds `rtg.library`'s
`lib_Version`, captured once in `InitCard` via `FindName` on the Exec library
list (the core is our caller, so it's guaranteed resident). Confirmed live
values: free 2.1b reports **40.3945**; Simon's iComp 3.6.2 install reports
**43.x**. Nothing here has needed `lib_Revision`, just `lib_Version`.

## Gated in this driver today

### `CalculateBytesPerRow`'s `ModeInfo*` (`a1`) / height (`d1`) parameters

**Gate:** `AMIRFB_RTG_VERSION_CBPR_HAS_MODEINFO = 41` (`src/card/amirfb_card.c`).
Below it, `AmirfbCalculateBytesPerRow` never reads `a1`/`d1` at all.

**Confidence: confirmed live on both ends.** Free 40.x: a temporary probe
showed `mi` arriving garbage/unrelated before this gate existed — the original
symptom that poisoned `g_amirfb_active_width/height` to tens-of-thousands-of-
pixels values, caught only by a separate bounds check (see the comment atop
`AmirfbCalculateBytesPerRow`). iComp 43.x (commit `1676e21`, reverted after
confirming): `d1(height)=600 mi->Width=800 Height=600` — exactly the real
active mode, i.e. genuinely trustworthy.

**Open thread:** the exact version/revision boundary is unpinned. The iComp
wiki's own version table says the parameters were added in **P96 3.3.1**; we
only have live confirmation of "absent at 40.x" and "present at 43.x", nothing
in between. Not blocking — gating at 41 (the whole iComp line's floor) is
correct regardless of where exactly within 41+ the real cutover sits, since
misgating *low* (treating an early-41.x core as having the parameter when it
doesn't) is the only direction that would reproduce the original corruption,
and misgating *high* (treating a core that actually has it as not having it)
costs nothing — `amirfb_capture_active_geometry`'s stride-based fallback
works unconditionally on every version. Worth tightening only if someone
lands a P96 3.3.x-adjacent install to test against; not scheduled.

### `SetPanning`'s `d3` parameter

Not actually version-gated (always populated, per issue #65's live trace —
see `docs/reference-rtg-gotchas.md` gotcha #4 and
`.claude/skills/p96-driver-development/references/functions-core.md`), but
listed here because it was *investigated* as a possible gate candidate before
being settled: it's `MaxX` (bitmap width − 1), not height, and carries a real
value on every version tested. No driver code change was needed once this was
understood — the parameter was already unused (renamed `bpr` → `max_x` for
accuracy, not gated on anything).

## Investigated and ruled out (not version drift)

### `bi->BitMapExtra`

A real, documented `BoardInfo` field (`include/p96sdk/boardinfo.h`) that real
`uaegfx` treats as load-bearing for scan-out geometry. Investigated as a
possible alternative geometry/height source (issue #19's FakeNativeModes
work, before width-colliding modes made a signal beyond stride necessary).

**Confidence: ruled out, confirmed on both cores.** Reliably `NULL` at every
render-vector call under free P96 40.x (2026-07-26, an icon click firing
`AmirfbInvertRect` plus several more clicks, never once non-NULL).
**Re-tested against iComp P96 3.6.2 (43.x) specifically to check for version
drift — still NULL.** So this is not a version gate this driver could add;
something about how P96 populates `BitMapExtra` doesn't apply to this board's
architecture at all (single fixed always-resident arena, no per-bitmap
allocation model), on any version tested. See the comment above
`amirfb_capture_active_geometry` in `src/card/amirfb_card.c`.

### `SetGC` reliability

Originally framed (in an old driver comment, since corrected) as possibly
version-dependent — "some other rtg.library build/version might call it
differently." **Confirmed NOT version drift:** `SetGC` never fires as a
geometry signal on *either* free 40.x or iComp 43.x. This turned out to be
unrelated to versioning entirely — see issue #44 (the real fix: geometry
comes from `Devs:Picasso96Settings`-attached mode activation, not
`SetGC`/`ResolutionsList`) and issue #58 (`SetGC` promoted back to the
*primary* geometry source once the settings-file fix made the activation
vector group fire reliably — the earlier "never fires" was itself an
artifact of the missing settings file, not a version or core difference).

### Literal Workbench-boot-onto-board

Originally this issue's opening question (whether booting Workbench directly
onto our board needed iComp-only in-screen-mode-switching, V3.3.0+ per an
early changelog read). **Resolved as unrelated to versioning:** it was a bug
in a hand-built `ScreenMode.prefs` file, not a core capability gap — free
P96 2.1b boots Workbench directly onto the board with zero manual steps once
the prefs file is correctly provisioned. See
`docs/p1.4-workbench-on-board.md`'s "FULL RESOLUTION" section (issue #4).
Nothing to retry against iComp for this specific question.

## Flagged, never followed up (from the iComp wiki version table, unverified)

These came up in issue #20's research pass but haven't been checked against
either live core, and nothing in this driver currently depends on them:

- **`EnableSoftSprite`** — per the wiki, exists only from **V41** (rtg.library
  2.4.0). Potentially relevant to issues #28/#30 (cursor/sprite work) if this
  driver ever calls it rather than relying on the core's own soft-sprite
  path. Not currently called anywhere in `src/card/amirfb_card.c`.
- **`BIB_NEEDSALIGNMENT`** — documented in `boardinfo.h` as
  "obsolete, not supported. Overload allocator" (see
  `include/p96sdk/boardinfo.h`'s `BIB_NEEDSALIGNMENT` comment) despite being
  a real header symbol. Not a version gate so much as a "don't use this at
  all" flag; noted here only because it surfaced in the same research pass.
  Not set by this driver.

If either of these becomes load-bearing for future work, verify against both
installs the same way the entries above were, rather than trusting the wiki
table alone — every "confirmed" entry above needed a live check to actually
settle (see issue #65 for a case where a *disassembly*, not just a wiki page,
turned out to have the wrong answer).
