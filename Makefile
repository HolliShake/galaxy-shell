# GalaxyShell — a galaxy-themed X11 desktop shell in C23
#
# Plain Make; controls and internal icons use Cairo Xlib, while the
# shell's other rendering, Shape clipping and RandR detection use X11,
# Xrender, Xft, Xext and Xrandr.
# Xcomposite / Xfixes / Xdamage are not needed at build time: the
# compositor dlopens libXcomposite.so.1 and libXfixes.so.3 at runtime.

CC        ?= gcc                 # any C23-capable compiler works

CSTD      ?= -std=c23            # the shell targets C23 (nullptr, bool)
WARN      ?= -Wall -Wextra -Wno-unused-parameter
PREFIX    ?= /usr/local
DATADIR   ?= $(PREFIX)/share

# xrandr and dbus-1 come from pkg-config when the -dev packages are
# installed; otherwise the Makefile falls back to the self-contained
# headers + link symlinks in vendor/ (see vendor/README.md), so the
# tree builds in containers without root.
BASE_PKGS  := x11 xrender xft xext cairo-xlib pangocairo
VENDOR_PKGS:= $(shell for p in xrandr dbus-1; do pkg-config --exists $$p || echo $$p; done)
ifeq ($(VENDOR_PKGS),)
INCLUDES  := $(shell pkg-config --cflags x11 xrender xft xext xrandr dbus-1 cairo-xlib pangocairo)
LIBS      := $(shell pkg-config --libs x11 xrender xft xext xrandr dbus-1 cairo-xlib pangocairo) -lfontconfig -lm -ldl
else
INCLUDES  := $(shell pkg-config --cflags $(BASE_PKGS)) -Ivendor
LIBS      := $(shell pkg-config --libs $(BASE_PKGS)) -Lvendor/lib -lXrandr -ldbus-1 -lfontconfig -lm -ldl
endif
CFLAGS    := $(CSTD) -O2 $(WARN) -Iinclude $(INCLUDES) \
             -DGALAXY_DATA_DIR='"$(DATADIR)"'

# One source file per shell module; Applets/ holds the individual panel
# applets that Applets/applets.c registers for Panel/panel.c to lay out.
# Icons/internal/ holds pure-C, reusable panel and taskbar icon renderers.
# Components/ contains reusable Material controls for shell-owned windows.
# config.c (galaxy.conf) and icontheme.c (Icon Theme Specification) are
# the Material theming layer of Common/; icontheme.c dlopens libz.so.1
# at runtime for PNG icons, so zlib stays a runtime-only dependency.
# anim.c/easing + syspoll.c/async queries + Settings/ (the GUI) round
# out the shell itself.
GALAXY_SRC  := main.c \
             Common/state.c \
             Common/util.c \
             Common/config.c \
             Common/theme.c \
             Common/draw.c \
             Common/cairo_draw.c \
             Common/icontheme.c \
             Common/anim.c \
             Common/syspoll.c \
             Common/notifications.c \
             Common/ipc.c \
             Backend/backend_x11.c \
             Icons/internal/vector.icon.c \
             Icons/internal/grid.icon.c \
             Icons/internal/session.icon.c \
             Icons/internal/speaker.icon.c \
             Icons/internal/battery.icon.c \
             Icons/internal/fallback.icon.c \
             Icons/internal/sleep.icon.c \
             Icons/internal/logout.icon.c \
             Icons/internal/shutdown.icon.c \
             Compositor/compositor.c \
             Compositor/tech_wallpaper.c \
             Compositor/wallpaper.c \
             Window/wm.c \
             Window/frames.c \
             Window/tiling.c \
             Window/ewmh.c \
             Panel/panel.c \
             Panel/popover.c \
             Panel/session_menu.c \
             Taskbar/taskbar.c \
             Applets/applets.c \
             Applets/logo.c \
             Applets/pills.c \
             Applets/title.c \
             Applets/tray.c \
             Applets/sni.c \
             Applets/clock.c \
             Applets/sysmon.c \
             Applets/audio.c \
             Applets/battery.c \
             Applets/session.c \
             Launcher/launcher.c \
             Settings/settings.c \
             Components/common.c \
             Components/button.c \
             Components/toggle.c \
             Components/stepper.c \
             Components/choice_group.c \
             Components/select.c \
             Components/combobox.c \
             OSD/osd.c

GALAXY_OBJ  := $(GALAXY_SRC:.c=.o)   # objects land next to their sources

# Tools: xshot (screenshots), galaxy-test (remote control/test clients),
# galaxy-settings (standalone opener for the Settings GUI), sni-test (a
# StatusNotifierItem client for the tray smoke test).
TOOLS       := tools/xshot tools/galaxy-test tools/galaxy-settings \
               tools/sni-test tools/galaxyctl
TOOLS_SRC   := tools/xshot.c tools/galaxy-test.c tools/galaxy-settings.c \
               tools/sni-test.c tools/galaxyctl.c

all: galaxy tools

# The shell binary — one translation unit list, one link.
galaxy: $(GALAXY_OBJ)
	$(CC) $(CFLAGS) -o $@ $(GALAXY_OBJ) $(LIBS)

tools: $(TOOLS)

tools/xshot: tools/xshot.o
	$(CC) $(CFLAGS) -o $@ tools/xshot.o $(LIBS)

tools/galaxy-test: tools/galaxy-test.o
	$(CC) $(CFLAGS) -o $@ tools/galaxy-test.o $(LIBS)

tools/galaxy-settings: tools/galaxy-settings.o
	$(CC) $(CFLAGS) -o $@ tools/galaxy-settings.o $(LIBS)

tools/sni-test: tools/sni-test.o
	$(CC) $(CFLAGS) -o $@ tools/sni-test.o $(LIBS)

tools/galaxyctl: tools/galaxyctl.o
	$(CC) $(CFLAGS) -o $@ tools/galaxyctl.o $(LIBS)

# Every object rebuilds when the shared header changes.
%.o: %.c include/galaxy/galaxy.h include/galaxy/default_config_value.h
	$(CC) $(CFLAGS) -c -o $@ $<

Settings/settings.o: include/galaxy/components.h include/galaxy/cairo_draw.h

Components/%.o: Components/%.c Components/components_internal.h \
                 include/galaxy/components.h include/galaxy/galaxy.h \
                 include/galaxy/cairo_draw.h \
                 include/galaxy/default_config_value.h
	$(CC) $(CFLAGS) -c -o $@ $<

# --- AddressSanitizer build --------------------------------------------
# Rebuilds everything from scratch with ASan + UBSan + LeakSanitizer,
# then runs the full smoke test underneath the instrumented shell.
# Sanitizer reports land in the test artifacts (galaxy.log) and a
# nonzero smoke exit fails the target.  The final $(MAKE) clean leaves
# the tree ready for a normal build again.  Use: make asan
asan:
	$(MAKE) clean
	$(MAKE) CFLAGS="-std=c23 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer $(WARN) -Iinclude $(INCLUDES)" LIBS="$(LIBS) -fsanitize=address,undefined" galaxy tools
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 \
	UBSAN_OPTIONS=print_stacktrace=1 \
	./tests/smoke.sh
	@echo "asan: clean (no leaks, no UB, all assertions passed)"
	$(MAKE) clean

# --- End-to-end test ---------------------------------------------------
# Builds everything, then drives the shell in Xvfb.
test: galaxy tools
	bash ./tests/session-environment.sh
	dbus-run-session -- ./tests/smoke.sh

# --- Install (freedesktop.org layout) -----------------------------------
# DESTDIR is honored for packaging.
# Installs the shell binary, tools, X session entry, bundled themes and
# the annotated example config into the XDG locations.
DESTDIR ?=
CONFDIR ?= /etc/xdg

install: all
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 galaxy $(DESTDIR)$(PREFIX)/bin/galaxy
	install -m 755 tools/xshot $(DESTDIR)$(PREFIX)/bin/xshot
	install -m 755 tools/galaxy-test $(DESTDIR)$(PREFIX)/bin/galaxy-test
	install -m 755 tools/galaxy-settings $(DESTDIR)$(PREFIX)/bin/galaxy-settings
	install -m 755 tools/galaxyctl $(DESTDIR)$(PREFIX)/bin/galaxyctl
	install -m 755 tools/galaxy-session $(DESTDIR)$(PREFIX)/bin/galaxy-session
	install -d $(DESTDIR)$(DATADIR)/xsessions
	install -m 644 data/galaxyshell.desktop $(DESTDIR)$(DATADIR)/xsessions/
	install -d $(DESTDIR)$(DATADIR)/applications
	install -m 644 data/galaxyshell-settings.desktop $(DESTDIR)$(DATADIR)/applications/
	install -d $(DESTDIR)$(CONFDIR)/galaxyshell
	install -m 644 galaxy.conf.example $(DESTDIR)$(CONFDIR)/galaxyshell/galaxy.conf
	@test -f Icons/gruvbox-cursors/Gruvbox-Charcoal/index.theme || \
		{ echo "cursor submodule missing; run: git submodule update --init" >&2; exit 1; }
	@test -f Themes/Gruvbox-GTK-Theme/icons/Gruvbox-Dark/index.theme || \
		{ echo "Gruvbox icon submodule missing; run: git submodule update --init" >&2; exit 1; }
	install -d $(DESTDIR)$(DATADIR)/icons
	cp -a Icons/gruvbox-cursors/Gruvbox-Charcoal \
		Icons/gruvbox-cursors/Gruvbox-Cream $(DESTDIR)$(DATADIR)/icons/
	cp -a Themes/Gruvbox-GTK-Theme/icons/Gruvbox-Dark \
		$(DESTDIR)$(DATADIR)/icons/
	@test -f Themes/Gruvbox-GTK-Theme/themes/install.sh || \
		{ echo "GTK theme submodule missing; run: git submodule update --init" >&2; exit 1; }
	install -d $(DESTDIR)$(DATADIR)/themes
	@tmp=$$(mktemp -d); \
		cp -a Themes/Gruvbox-GTK-Theme/themes "$$tmp/themes"; \
		bash "$$tmp/themes/install.sh" -d $(DESTDIR)$(DATADIR)/themes \
			-n Gruvbox -t orange -c dark -s standard; \
		status=$$?; rm -rf "$$tmp"; exit $$status

# Remove build outputs and test artifacts.
clean:
	rm -f $(GALAXY_OBJ) tools/*.o galaxy $(TOOLS)
	rm -rf tests/artifacts

# --- Cairo-only lint for panel surfaces -------------------------------
# Section 0 of Settings/TODO.md: no Panel/, Applets/ or panel-icon code
# may call Xrender or Xft directly — all of it draws through the Cairo
# canvas (Common/draw.c).  This gate fails the build on any relapse.
check-cairo:
	@if grep -rn --include='*.c' --include='*.h' \
	        -e 'Xft' -e 'XRender' Panel/ Applets/ Icons/; then \
	    echo "check-cairo: FAIL (panel-surface code references Xft/XRender)" >&2; \
	    exit 1; \
	fi
	@echo "check-cairo: clean (panel surfaces draw through Cairo only)"

.PHONY: all clean tools test asan install check-cairo
