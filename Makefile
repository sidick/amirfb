# AmiRFB — P96 network display driver (VNC/RFB server)
#
# Host targets need only a C99 cc. m68k targets use bebbo amiga-gcc,
# either on PATH (make card) or via Docker (make card-docker).

BUILD := build

# --- Host toolchain (portable RFB core + unit tests) ---
CC      ?= cc
CFLAGS  ?= -std=c99 -O2 -Wall -Wextra

# --- m68k cross toolchain ---
# 68020 is the P96 floor. Never add -malign-int: the BoardInfo ABI
# requires default 2-byte m68k struct alignment.
M68K_CC     ?= m68k-amigaos-gcc
# -DRFB_NATIVE_BIG_ENDIAN (issue #74): m68k is natively big-endian, so
# the rfb_put/get wire helpers collapse to direct loads/stores there --
# see rfb_types.h. Host builds stay byte-wise so `make test` validates
# the portable arithmetic.
# -fomit-frame-pointer (issue #76): frees a5/a6-relative frame setup in
# every small hot function; nothing here needs frame-pointer backtraces.
# After ANY flag change, re-verify the SetMemoryMode/SetWriteMask/
# SetClearMask/SetReadPlane register-preservation property (they must
# compile to a bare rts -- see the WARNING comment in amirfb_card.c):
#   tools/amigacc m68k-amigaos-objdump -d build/amirfb_card.o
M68K_CFLAGS ?= -std=c99 -O2 -Wall -mcpu=68020 -noixemul -fomit-frame-pointer -DRFB_NATIVE_BIG_ENDIAN -Iinclude/p96sdk -Isrc/rfb -I$(BUILD)

# The three per-pixel/per-byte hot files (issue #76) get -O3 plus loop
# unrolling on top -- measurably tighter inner loops on 68k gcc, at a
# code-size cost only paid where the cycles actually go. Everything else
# stays -O2 (protocol/control-path code gains nothing from the bloat).
M68K_HOT_CFLAGS = $(M68K_CFLAGS) -O3 -funroll-loops

# --- $VER: version string (AmigaOS convention: scanned straight out of the
# binary by the Version/what commands, and doubles as the AUTOINIT
# library's rt_IdString). dd.mm.yy per that same convention. Not a
# formal release yet, so trace every build back to its commit; pass
# RELEASE=1 to omit that suffix once a real release process exists. ---
AMIRFB_VERSION := 0.1

RFB_SRCS  := src/rfb/rfb_pixfmt.c src/rfb/rfb_encode.c src/rfb/rfb_session.c \
             src/rfb/dirty_queue.c src/rfb/tile_hash.c src/rfb/rfb_des.c \
             src/rfb/rfb_splash.c
CARD_SRCS := src/card/libstart.S src/card/amirfb_card.c src/amiga/rfb_server.c \
             src/card/libc_compat.c

# amirfb.card is an Exec AUTOINIT library, not a program: no C runtime.
LIBLDFLAGS := -noixemul -mcpu=68020 -nostartfiles -nostdlib

DOCKER      ?= docker
DOCKER_USER := --user "$(shell id -u):$(shell id -g)"
AMIGA_GCC_IMAGE ?= ghcr.io/sidick/amiga-dev:1

.PHONY: all test card card-docker test-lha version-header clean build test-host test-target test-volamos lint guide

all: test

# --- Verb contract (sidick/amiga-workflows' build-test.yml) ---------------
# ci.yml calls these names; the named targets below (test/card/...) stay as
# the documented local entry points. test-target has a real local target
# now (below) but still has no CI job (see ci.yml's run-test-target: false
# and tests/copperline/README.md's "Why local-only, not CI"). lint has
# neither a target nor a CI job yet - add one here once there's something
# real to call.
build: card
test-host: test

# A marker file, not $(BUILD) itself: BUILD's value is literally the string
# "build", so a target named $(BUILD) would collide with the verb-contract
# `build:` target above (Make merges prerequisites across every rule
# sharing one target name) - every `| $(BUILD)/.dir` order-only
# prerequisite below would silently gain build's own `card` prerequisite,
# breaking e.g. `make test` on a host with no cross-compiler. Same bug
# caught for real in sana2loop/amiauth (Phases 3/4) - fixed proactively
# here instead.
$(BUILD)/.dir:
	@mkdir -p $(BUILD)/.dir

# --- Host unit tests + loopback interop test: no emulator, no Docker ---
test: | $(BUILD)/.dir
	$(CC) $(CFLAGS) $(RFB_SRCS) tests/host/test_rfb.c -o $(BUILD)/test_rfb
	$(CC) $(CFLAGS) $(RFB_SRCS) tests/host/test_session.c -o $(BUILD)/test_session
	$(CC) $(CFLAGS) $(RFB_SRCS) tests/host/test_dirty_queue.c -o $(BUILD)/test_dirty_queue
	$(CC) $(CFLAGS) $(RFB_SRCS) tests/host/test_tile_hash.c -o $(BUILD)/test_tile_hash
	$(CC) $(CFLAGS) $(RFB_SRCS) tests/host/test_des.c -o $(BUILD)/test_des
	$(CC) $(CFLAGS) $(RFB_SRCS) tests/host/test_hextile.c -o $(BUILD)/test_hextile
	$(CC) $(CFLAGS) $(RFB_SRCS) tests/host/test_splash.c -o $(BUILD)/test_splash
	$(CC) $(CFLAGS) $(RFB_SRCS) tests/host/loopback_server.c -o $(BUILD)/loopback_server
	$(BUILD)/test_rfb
	$(BUILD)/test_session
	$(BUILD)/test_dirty_queue
	$(BUILD)/test_tile_hash
	$(BUILD)/test_des
	$(BUILD)/test_hextile
	$(BUILD)/test_splash
	python3 tests/host/loopback_test.py $(BUILD)/loopback_server

# --- Local-only Copperline integration test (P1.4, issue #4) ---
# Needs a developer-local Copperline install + .toml config
# (AMIRFB_COPPERLINE_CONFIG); skips cleanly (exit 0) when unset. See
# tests/copperline/README.md.
test-target:
	python3 tests/copperline/run_copperline_test.py

# --- volamos-hosted server test (no emulator/ROM needed) ---
# Cross-compiles the real RFB server task into a plain CLI harness and runs
# it under volamos --net=loopback, driven by tools/rfb_client.py. Needs
# m68k-amigaos-gcc (or `tools/amigacc make test-volamos` to build only) and
# volamos >= 0.26 on PATH (VOLAMOS=... overrides); skips cleanly if absent.
# See tests/volamos/README.md.
VOLAMOS ?= volamos
VOLAMOS_OBJS := $(addprefix $(BUILD)/volamos/,rfb_server.o server_harness.o \
	rfb_pixfmt.o rfb_encode.o rfb_session.o dirty_queue.o tile_hash.o \
	rfb_des.o rfb_splash.o)

$(BUILD)/volamos/%.o: src/amiga/%.c | $(BUILD)/.dir
	@mkdir -p $(BUILD)/volamos
	$(M68K_CC) $(M68K_CFLAGS) -c $< -o $@
$(BUILD)/volamos/server_harness.o: tests/volamos/server_harness.c | $(BUILD)/.dir
	@mkdir -p $(BUILD)/volamos
	$(M68K_CC) $(M68K_CFLAGS) -c $< -o $@
$(BUILD)/volamos/%.o: src/rfb/%.c | $(BUILD)/.dir
	@mkdir -p $(BUILD)/volamos
	$(M68K_CC) $(M68K_HOT_CFLAGS) -c $< -o $@

$(BUILD)/volamos/server_harness: $(VOLAMOS_OBJS)
	$(M68K_CC) -noixemul -mcpu=68020 -o $@ $(VOLAMOS_OBJS) -ldebug

test-volamos: $(BUILD)/volamos/server_harness
	@if command -v $(VOLAMOS) >/dev/null 2>&1; then \
		python3 tests/volamos/run_volamos_test.py $< $(VOLAMOS); \
	else echo "SKIP test-volamos: volamos not on PATH"; fi

# Regenerated unconditionally (no tracked input file -- the git commit can
# change between builds without anything else changing), so this is a
# .PHONY recipe rather than a real file-existence-checked prerequisite.
version-header: | $(BUILD)/.dir
	@if [ "$(RELEASE)" = "1" ]; then \
		trace=""; \
	else \
		trace=" git:$$(git rev-parse --short HEAD 2>/dev/null || echo unknown)"; \
	fi; \
	printf '#define AMIRFB_VERSTRING "$$VER: amirfb.card %s (%s)%s"\n' \
		"$(AMIRFB_VERSION)" "$$(date +%d.%m.%y)" "$$trace" \
		> $(BUILD)/version.h

# --- m68k: build the real amirfb.card AUTOINIT library ---
# Links in the portable RFB core + the server task: the server process
# spawned from InitCard shares this same resident code/data segment.
card: version-header | $(BUILD)/.dir
	$(M68K_CC) $(M68K_CFLAGS) -c src/card/amirfb_card.c -o $(BUILD)/amirfb_card.o
	$(M68K_CC) $(M68K_CFLAGS) -c src/card/libstart.S -o $(BUILD)/libstart.o
	$(M68K_CC) $(M68K_CFLAGS) -c src/amiga/rfb_server.c -o $(BUILD)/rfb_server.o
	$(M68K_CC) $(M68K_CFLAGS) -fno-tree-loop-distribute-patterns -c src/card/libc_compat.c -o $(BUILD)/libc_compat.o
	$(M68K_CC) $(M68K_HOT_CFLAGS) -c src/rfb/rfb_pixfmt.c -o $(BUILD)/rfb_pixfmt.o
	$(M68K_CC) $(M68K_HOT_CFLAGS) -c src/rfb/rfb_encode.c -o $(BUILD)/rfb_encode.o
	$(M68K_CC) $(M68K_CFLAGS) -c src/rfb/rfb_session.c -o $(BUILD)/rfb_session.o
	$(M68K_CC) $(M68K_CFLAGS) -c src/rfb/dirty_queue.c -o $(BUILD)/dirty_queue.o
	$(M68K_CC) $(M68K_HOT_CFLAGS) -c src/rfb/tile_hash.c -o $(BUILD)/tile_hash.o
	$(M68K_CC) $(M68K_CFLAGS) -c src/rfb/rfb_des.c -o $(BUILD)/rfb_des.o
	$(M68K_CC) $(M68K_CFLAGS) -c src/rfb/rfb_splash.c -o $(BUILD)/rfb_splash.o
	$(M68K_CC) $(LIBLDFLAGS) -Iinclude/p96sdk -o $(BUILD)/amirfb.card \
		$(BUILD)/libstart.o $(BUILD)/amirfb_card.o $(BUILD)/rfb_server.o \
		$(BUILD)/rfb_pixfmt.o $(BUILD)/rfb_encode.o $(BUILD)/rfb_session.o \
		$(BUILD)/dirty_queue.o $(BUILD)/tile_hash.o $(BUILD)/rfb_des.o \
		$(BUILD)/rfb_splash.o $(BUILD)/libc_compat.o -ldebug
	python3 tools/check_romtag.py $(BUILD)/amirfb.card

# --- Same, via the pinned Docker toolchain (no local install needed) ---
card-docker:
	tools/amigacc make card

# --- Package amirfb.card + a boot-onto-the-driver prefs template + a
# plain-English README into a shareable .lha, for handing to a technical
# friend to test with -- not an Aminet release (no installer, no icons:
# whoever's testing it can sort icons out on the Amiga side themselves).
# Uses card-docker (not plain `card`) so the .lha is reproducible without
# needing a local m68k toolchain; the same Docker image also carries a
# real archive-creating `lha` (the Homebrew one on macOS is Lhasa, which
# is extract/list-only).
DIST_DIR := $(BUILD)/AmiRFB-test
DIST_LHA := $(BUILD)/AmiRFB-test.lha

test-lha: card-docker
	rm -rf $(DIST_DIR) $(DIST_LHA)
	mkdir -p $(DIST_DIR)
	cp $(BUILD)/amirfb.card $(DIST_DIR)/amirfb.card
	cp tools/screenmode-amirfb-800x600-16bit.prefs $(DIST_DIR)/ScreenMode.prefs
	python3 tools/make_settings.py $(DIST_DIR)/Picasso96Settings AmiRFB
	cp tools/dist-README.txt $(DIST_DIR)/README.txt
	cp tools/install-amirfb-test.script $(DIST_DIR)/Install
	python3 tools/make_monitor_info.py $(DIST_DIR)/AmiRFBMon.info
	tools/amigacc bash -c "cd $(BUILD) && lha a -q2 AmiRFB-test.lha \
		AmiRFB-test/amirfb.card AmiRFB-test/ScreenMode.prefs \
		AmiRFB-test/Picasso96Settings AmiRFB-test/README.txt \
		AmiRFB-test/Install AmiRFB-test/AmiRFBMon.info"
	@echo "Wrote $(DIST_LHA)"

# --- guide: AmigaGuide user documentation, generated from userdocs/ -------
# userdocs/ is the single source of truth for user docs (built as the
# MkDocs site, see mkdocs.yml); this converts it for on-Amiga reading
# (MultiView/AmigaGuide). Same method as sibling project amipilot.
guide: | $(BUILD)/.dir
	python3 tools/docs2guide.py userdocs $(BUILD)/AmiRFB.guide

clean:
	rm -rf $(BUILD)
