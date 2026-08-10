# nondistribution/

Local-only home for assets that can't be committed to this repo for
licensing reasons — Kickstart ROM images, Workbench install directories,
P96 test configs (free 2.1b or Simon's licensed iComp 3.x). Everything
under this directory except this README is gitignored.

This is the reason `make test-target` (`tests/copperline/`) and interactive
amiberry testing both stay local-only, never CI: there's no committable
base image to build a hosted harness from (see
`tests/copperline/README.md`'s "Why local-only, not CI").

Suggested layout (nothing here is enforced by tooling — point your own
`.toml`/`.uae` configs at wherever these actually live):

```
nondistribution/
  roms/            # Kickstart ROM images (e.g. A1200.47.115.rom)
  workbench/        # Directory-backed Workbench install(s)
  p96/               # Free 2.1b / licensed iComp 3.x P96 archives
```

`tests/copperline/copperline.local.toml` and any local `.uae` config are
themselves already gitignored (see `.gitignore`) — they're the natural
place to point at paths under here.
