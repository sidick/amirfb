# Emulator integration tests (amiberry)

Planned harness for Phase 1.4 — nothing runnable here yet.

**amiberry only.** Copperline has no network support yet, and this driver is
nothing but networking. amiberry's bsdsocket.library emulation maps guest
sockets onto host sockets, so the guest-side RFB listener is reachable from
the host with no network configuration.

Planned shape (adapted from `~/src/amiauth/tests/gui/` docker-compose harness
and the golden-test discipline of `~/src/os-replacement-wip/tools/golden.py`):

1. Test HDF: OS 3.2 + free Picasso96 2.1b + TCP stack + `amirfb.card` +
   monitor driver, built by script from a pristine base image (never mutated
   in place).
2. Boot amiberry headless with that HDF; wait for the RFB port to open.
3. Drive it with a Python RFB client (handshake assertions, full-frame
   request, screenshot capture, key/pointer injection in Phase 2+).
4. Screenshot-based regression against reference images; byte-exact
   assertions on protocol traffic where deterministic.

Interactive development uses the amiberry MCP tooling available in Claude
sessions (launch_amiberry / IPC / runtime_screenshot / log tailing) instead
of the scripted harness.
