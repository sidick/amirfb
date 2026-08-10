# tests/emulator/guest — amiberry guest scripts

The scripted regression harness that used to live in this directory
(`run_emulator_test.py`) has moved to `tests/copperline/` — see that
directory's `README.md` for the current `make test-target` workflow, now
built on Copperline 0.15's host-networking support instead of amiberry.

What's left here is guest-side material that's still in active use:

- **`guest/startup.script`** / **`guest/install-hook.script`** — the
  `S:User-Startup` hook that auto-installs `amirfb.card` from `Source:
  build/` and provisions `ENVARC:Sys/ScreenMode.prefs` on boot. Shared by
  both amiberry (interactive dev) and Copperline (`tests/copperline/`) —
  see `tests/copperline/README.md`'s Setup section. Not amiberry-specific
  despite living under this directory name.
- **`guest/avnc-*.script`**, **`guest/p12-*.script`** — Avnc/P96 prior-art
  study scripts, referenced from `docs/avnc/README.md`. Historical
  research artifacts, not part of any automated check.

Interactive development against a live emulator still uses amiberry via
the amiberry MCP tooling in Claude sessions (launch / IPC / screenshots /
log tailing) — see the `amiberry-live-testing` skill. amiberry remains the
right tool for that; Copperline's `tests/copperline/` harness is
specifically for scripted, headless regression checks.
