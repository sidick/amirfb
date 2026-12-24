# volamos-hosted server test

Runs the **real m68k RFB server task** (`src/amiga/rfb_server.c` plus the
portable `src/rfb/` core, cross-compiled) under
[volamos](https://github.com/sidick/volamos) with `--net=loopback`, and
drives it from the host with `tools/rfb_client.py`. No emulator, Kickstart
ROM, HDF or Picasso96 involved, so — unlike `tests/copperline/` — it can run
in hosted CI.

```
make test-volamos        # needs m68k-amigaos-gcc and volamos >= 0.26
tools/amigacc make test-volamos   # the same via Docker; the image includes volamos
```

`server_harness.c` stands in for `amirfb_card.c`: it defines the shared
globals the server reads, fills a deterministic 320x200 R5G6B5 framebuffer,
and spawns a mutator task that flips two regions between colours — one
announced through `AmirfbServerPushDirty` (the card-hook path), one written
directly so only the tile-hash scan can find it. It also announces one fill
and one blit that are drawn over before the server can look, which must not
show up on the client. The test then repeats with
an 8-bit CLUT framebuffer, whose palette also changes mid-session.

## Covers

Real m68k codegen of the server and encoders; bsdsocket accept/recv/send
and `WaitSelect` with the dirty signal; RFB handshake, ServerInit, Hextile
full frame (pixel-exact), incremental updates from both change paths as
Hextile, RRE and CopyRect, on R5G6B5 and CLUT screens, and a CLUT palette
change; that an unchanged part of the screen is not sent again.

## Does not cover

The card itself (BoardInfo, rtg.library, P96 hooks, mode switching),
pointer/key injection (needs `input.device`/Intuition — the server logs
that open failing and carries on) and clipboard (`clipboard.device`).
Those stay on Copperline (`make test-target`).
