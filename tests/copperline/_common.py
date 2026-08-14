"""Shared helpers for tests/copperline/*.py -- not a test itself."""
import os
import shutil
import tomllib

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def install_card_from_host(config_path):
    """Writes the freshly-built amirfb.card directly onto the guest disk's
    Libs/Picasso96/ from the host, before Copperline even starts -- rather
    than relying on the guest's own boot-time Copy hook
    (tests/emulator/guest/startup.script) to pick up a fresh build. Not
    just a style choice: Copperline's [[filesys]] handler has a confirmed
    live bug where a guest AmigaDOS Copy/Delete against a file P96's
    rtg.library has LoadSeg'd as a resident AUTOINIT library (which is
    exactly what amirfb.card is) silently no-ops -- the guest-side hook
    can silently keep running a stale build for an entire session. A
    plain host-side file write happens before Copperline (and therefore
    rtg.library) ever touches the file at all, so it can't hit that path.
    Safe to skip (prints a note, doesn't raise) if the config has no
    `Workbench` filesys entry -- the guest hook remains a fallback for
    setups that don't have a host-writable Workbench directory (e.g. a
    real HDF/ADF image instead of a directory-backed one).

    The RFB port this installs is whatever the guest's own monitor icon
    (Devs:Monitors/AmiRFBMon) ToolTypes say (PORT=, issue #66) -- the same
    build works for both the shipped default (5900) and live-testing
    (conventionally 5901, to avoid colliding with a real VNC/Screen
    Sharing server already on the host, since Copperline's
    --hostsocket-net host bridges the guest's listener straight onto a
    real host socket). See tests/copperline/README.md's setup step for
    enabling the PORT tooltype on a local test guest disk once."""
    card_src = os.path.join(REPO_ROOT, "build", "amirfb.card")
    with open(config_path, "rb") as f:
        config = tomllib.load(f)
    workbench_path = next(
        (fs["path"] for fs in config.get("filesys", []) if fs.get("volume") == "Workbench"),
        None)
    if not workbench_path:
        print("NOTE: config has no `Workbench` filesys entry -- skipping the "
              "host-side amirfb.card install, falling back to the guest's own "
              "boot-time Copy hook (see startup.script's own caveat about it)")
        return
    card_dst = os.path.join(workbench_path, "Libs", "Picasso96", "amirfb.card")
    if not os.path.exists(card_src):
        print(f"NOTE: {card_src} not found -- run `make card`/`make card-docker` "
              f"first; skipping host-side install")
        return
    shutil.copy2(card_src, card_dst)
    print(f"installed {card_src} -> {card_dst} from the host")
