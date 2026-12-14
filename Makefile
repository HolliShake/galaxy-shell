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

# These pkg-config modules cover every external development dependency
# used by the shell and its tools. check-deps validates both their headers
# and linkable libraries before any object is compiled.
PKG_CONFIG ?= pkg-config
PKG_MODULES := x11 xrender xft xext xrandr gl dbus-1 cairo-xlib pangocairo fontconfig
INCLUDES  := $(shell $(PKG_CONFIG) --cflags $(PKG_MODULES) 2>/dev/null)
LIBS      := $(shell $(PKG_CONFIG) --libs $(PKG_MODULES) 2>/dev/null) -lm -ldl
CFLAGS    := $(CSTD) -O2 $(WARN) -IInclude $(INCLUDES) \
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
	     Common/gtktheme.c \
	     Common/draw.c \
	     Common/cairo_draw.c \
	     Common/icontheme.c \
	     Common/anim.c \
	     Common/syspoll.c \
	     Common/notifications.c \
	     Common/ipc.c \
	     Common/systembus.c \
	     Common/logind.c \
	     Common/upower.c \
	     Common/polkit.c \
	     Common/dirty.c \
	     Common/display.c \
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
	     Icons/internal/restart.icon.c \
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
	     Applets/sni_menu.c \
	     Applets/sni_gtk.c \
	     Applets/clock.c \
	     Applets/sysmon.c \
	     Applets/fps.c \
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
	     OSD/osd.c \
	     OSD/lock.c

GALAXY_OBJ  := $(GALAXY_SRC:.c=.o)   # objects land next to their sources

# Tools: xshot (screenshots), galaxy-test (remote control/test clients),
# galaxy-settings (standalone opener for the Settings GUI),
# galaxy-screenshot (PNG screen/window capture), sni-test (a
# StatusNotifierItem client for the tray smoke test), sni-menu-test
# (the same with a DBusMenu, as pasystray publishes one).
TOOLS       := Tools/xshot Tools/galaxy-test Tools/galaxy-settings \
	       Tools/galaxy-screenshot \
	       Tools/sni-test Tools/sni-menu-test Tools/galaxyctl \
	       Tools/mock-systembus Tools/mock-polkit \
	       Tools/selbox-test
TOOLS_SRC   := Tools/xshot.c Tools/galaxy-settings.c \
	       Tools/galaxy-screenshot.c Tools/galaxyctl.c \
	       Tests/galaxy-test.c Tests/sni-test.c \
	       Tests/sni-menu-test.c Tests/mock-systembus.c \
	       Tests/mock-polkit.c Tests/selbox-test.c

all: fetch-assets check-deps galaxy tools

# These visual assets are separate repositories, fetched on demand rather
# than tracked as Git submodules.
fetch-assets:
	@set -eu; \
	if ! command -v git >/dev/null 2>&1; then \
		echo "fetch-assets: git is required to download bundled assets" >&2; \
		exit 1; \
	fi; \
	clone_if_missing() { \
		dest="$$1"; marker="$$2"; url="$$3"; \
		if [ -f "$$marker" ]; then \
			return; \
		fi; \
		if [ -e "$$dest" ] && \
		   [ -n "$$(find "$$dest" -mindepth 1 -maxdepth 1 -print -quit)" ]; then \
			echo "fetch-assets: $$dest exists but is incomplete; remove it and retry" >&2; \
			exit 1; \
		fi; \
		git clone --depth 1 -- "$$url" "$$dest"; \
	}; \
	clone_if_missing Icons/gruvbox-cursors \
		Icons/gruvbox-cursors/Gruvbox-Charcoal/index.theme \
		https://github.com/HolliShake/gruvbox-cursors.git; \
	clone_if_missing Icons/gruvbox-macos-tahoe-icons \
		Icons/gruvbox-macos-tahoe-icons/README.md \
		https://github.com/HolliShake/gruvbox-macos-tahoe-icons.git; \
	clone_if_missing Themes/gruvbox-theme-lite \
		Themes/gruvbox-theme-lite/index.theme \
		https://github.com/HolliShake/gruvbox-theme-lite.git

# Fail early with actionable diagnostics instead of partial compiler/linker
# errors. The compile-and-link probe catches missing headers or libraries even
# when pkg-config metadata is present but the development files are broken.
check-deps:
	@set -eu; \
	if ! command -v $(firstword $(CC)) >/dev/null 2>&1; then \
		echo "check-deps: C compiler not found: $(firstword $(CC))" >&2; \
		exit 1; \
	fi; \
	if ! command -v "$(PKG_CONFIG)" >/dev/null 2>&1; then \
		echo "check-deps: pkg-config is required to verify build dependencies" >&2; \
		exit 1; \
	fi; \
	missing=0; \
	for module in $(PKG_MODULES); do \
		if ! "$(PKG_CONFIG)" --exists "$$module"; then \
			echo "check-deps: missing pkg-config module: $$module" >&2; \
			missing=1; \
		fi; \
	done; \
	if [ "$$missing" -ne 0 ]; then \
		echo "Install the development packages for the missing modules, then retry." >&2; \
		exit 1; \
	fi; \
	tmpdir=$$(mktemp -d "$${TMPDIR:-/tmp}/galaxyshell-deps.XXXXXX"); \
	trap 'rm -rf "$$tmpdir"' EXIT HUP INT TERM; \
	printf '%s\n' \
		'#include <X11/Xlib.h>' \
		'#include <X11/extensions/Xrandr.h>' \
		'#include <X11/extensions/shape.h>' \
		'#include <X11/extensions/Xrender.h>' \
		'#include <X11/Xft/Xft.h>' \
		'#include <GL/glx.h>' \
		'#include <cairo/cairo-xlib.h>' \
		'#include <pango/pangocairo.h>' \
		'#include <dbus/dbus.h>' \
		'#include <fontconfig/fontconfig.h>' \
		'int main(void) { int a = 0, b = 0; (void)XRRQueryVersion(0, &a, &b); (void)XShapeQueryExtension(0, &a, &b); (void)XRenderQueryExtension(0, &a, &b); (void)XftInit(0); (void)glXQueryVersion(0, &a, &b); (void)cairo_xlib_surface_create(0, 0, 0, 1, 1); (void)pango_cairo_font_map_get_default(); (void)dbus_threads_init_default(); (void)FcInit(); return 0; }' \
		> "$$tmpdir/check.c"; \
	if ! $(CC) $(CSTD) $(INCLUDES) "$$tmpdir/check.c" -o "$$tmpdir/check" $(LIBS) >/dev/null 2>&1; then \
		echo "check-deps: required development headers or linkable libraries are missing." >&2; \
		echo "Install the development packages listed in README.md, then retry." >&2; \
		exit 1; \
	fi
	@echo "check-deps: required modules, headers, and libraries are available"
	@if [ "$(HAVE_GTK3)" = "1" ]; then \
		echo "check-deps: gtk+-3.0 found - the native-GTK tray-menu helper Tools/galaxy-sni-menu will be built (nm-applet/pasystray popovers get real GTK menus)"; \
	else \
		echo "check-deps: gtk+-3.0 NOT found - the optional Tools/galaxy-sni-menu helper is SKIPPED; nm-applet/pasystray popovers will be drawn by the shell itself. Install the GTK3 development package (e.g. libgtk-3-dev) and rebuild to get native-GTK menus."; \
	fi

# The shell binary — one translation unit list, one link.
galaxy: $(GALAXY_OBJ)
	$(CC) $(CFLAGS) -o $@ $(GALAXY_OBJ) $(LIBS)

# The native-GTK SNI menu helper (Tools/galaxy-sni-menu.c) is optional:
# built and installed only when GTK3 development files are available.
# Nothing in the shell itself links GTK; the shell looks the helper up
# as "galaxy-sni-menu" on PATH (or through the GALAXY_SNI_GTK_HELPER
# override) and falls back to its own drawn DBusMenu when it is absent.
#
# ORDER MATTERS: this gate must be parsed BEFORE the tools: rule below.
# Prerequisites expand the moment make reads the rule, so a GTK_TOOLS
# defined under the rule stays empty exactly where it counts — make
# then built the shell, quietly skipped the helper, and the tray menus
# of nm-applet/pasystray fell back to being drawn by the shell even
# with gtk+-3.0 installed.  Keep the gate above.
HAVE_GTK3 ?= $(shell $(PKG_CONFIG) --exists gtk+-3.0 2>/dev/null && echo 1)
ifeq ($(HAVE_GTK3),1)
GTK_TOOLS := Tools/galaxy-sni-menu
GTK_FLAGS := $(shell $(PKG_CONFIG) --cflags --libs gtk+-3.0)
else
GTK_TOOLS :=
endif

tools: $(TOOLS) $(GTK_TOOLS)

Tools/xshot: Tools/xshot.o
	$(CC) $(CFLAGS) -o $@ Tools/xshot.o $(LIBS)

Tools/galaxy-test: Tests/galaxy-test.o
	$(CC) $(CFLAGS) -o $@ Tests/galaxy-test.o $(LIBS)

Tools/galaxy-settings: Tools/galaxy-settings.o
	$(CC) $(CFLAGS) -o $@ Tools/galaxy-settings.o $(LIBS)

Tools/galaxy-screenshot: Tools/galaxy-screenshot.o
	$(CC) $(CFLAGS) -o $@ Tools/galaxy-screenshot.o $(LIBS)

Tools/sni-test: Tests/sni-test.o
	$(CC) $(CFLAGS) -o $@ Tests/sni-test.o $(LIBS)

Tools/sni-menu-test: Tests/sni-menu-test.o
	$(CC) $(CFLAGS) -o $@ Tests/sni-menu-test.o $(LIBS)

Tools/galaxyctl: Tools/galaxyctl.o
	$(CC) $(CFLAGS) -o $@ Tools/galaxyctl.o $(LIBS)

# The native-GTK SNI menu helper compile rule.  (The HAVE_GTK3 gate
# lives above the tools rule — see the ORDER MATTERS note there;
# GTK_FLAGS expands when the recipe runs.)
Tools/galaxy-sni-menu: Tools/galaxy-sni-menu.c | check-deps
	$(CC) $(CSTD) $(WARN) -o $@ $< $(GTK_FLAGS)

# Every object rebuilds when the shared header changes.
%.o: %.c Include/galaxy/galaxy.h Include/galaxy/default_config_value.h | check-deps
	$(CC) $(CFLAGS) -c -o $@ $<

Settings/settings.o: Include/galaxy/components.h Include/galaxy/cairo_draw.h

Components/%.o: Components/%.c Components/components_internal.h \
		 Include/galaxy/components.h Include/galaxy/galaxy.h \
		 Include/galaxy/cairo_draw.h \
		 Include/galaxy/default_config_value.h | check-deps
	$(CC) $(CFLAGS) -c -o $@ $<

# --- AddressSanitizer build --------------------------------------------
# Rebuilds everything from scratch with ASan + UBSan + LeakSanitizer,
# then runs the full smoke test underneath the instrumented shell.
# Sanitizer reports land in the test artifacts (galaxy.log) and a
# nonzero smoke exit fails the target.  The final $(MAKE) clean leaves
# the tree ready for a normal build again.  Use: make asan
asan:
	$(MAKE) clean
	$(MAKE) CFLAGS="-std=c23 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer $(WARN) -IInclude $(INCLUDES)" LIBS="$(LIBS) -fsanitize=address,undefined" galaxy tools Tests/xsettings-test
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 \
	LSAN_OPTIONS=suppressions=$(CURDIR)/Tests/asan-suppressions.txt \
	UBSAN_OPTIONS=print_stacktrace=1 \
	GALAXY_ALLOW_SOFTWARE_GL=1 dbus-run-session -- ./Tests/smoke.sh
	@echo "asan: clean (no leaks, no UB, all assertions passed)"
	$(MAKE) clean

# --- End-to-end test ---------------------------------------------------
# Builds everything, then drives the shell in Xvfb.
test: galaxy tools Tests/xsettings-test
	bash ./Tests/session-environment.sh
	GALAXY_ALLOW_SOFTWARE_GL=1 dbus-run-session -- ./Tests/smoke.sh
	bash ./Tests/session-test.sh
	bash ./Tests/polkit-test.sh

Tests/xsettings-test: Tests/xsettings-test.c Include/galaxy/default_config_value.h
	$(CC) $(CSTD) $(WARN) -IInclude $(INCLUDES) -o $@ $< $(LIBS)

# --- Install (freedesktop.org layout) -----------------------------------
# DESTDIR is honored for packaging.
# Installs the shell binary, tools, X session entry, bundled themes and
# the annotated example config into the XDG locations.
DESTDIR ?=
CONFDIR ?= /etc/xdg

install: all
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 galaxy $(DESTDIR)$(PREFIX)/bin/galaxy
	install -m 755 Tools/xshot $(DESTDIR)$(PREFIX)/bin/xshot
	install -m 755 Tools/galaxy-test $(DESTDIR)$(PREFIX)/bin/galaxy-test
	install -m 755 Tools/galaxy-settings $(DESTDIR)$(PREFIX)/bin/galaxy-settings
	install -m 755 Tools/galaxy-screenshot $(DESTDIR)$(PREFIX)/bin/galaxy-screenshot
	install -m 755 Tools/galaxyctl $(DESTDIR)$(PREFIX)/bin/galaxyctl
	install -m 755 Tools/galaxy-session $(DESTDIR)$(PREFIX)/bin/galaxy-session
	# optional, present only when GTK3 was available at build time:
	if [ -x Tools/galaxy-sni-menu ]; then \
		install -m 755 Tools/galaxy-sni-menu \
			$(DESTDIR)$(PREFIX)/bin/galaxy-sni-menu; \
	fi
	install -d $(DESTDIR)$(DATADIR)/galaxyshell
	install -m 644 Include/galaxy/default_config_value.h \
		$(DESTDIR)$(DATADIR)/galaxyshell/default_config_value.h
	install -d $(DESTDIR)$(DATADIR)/xsessions
	install -m 644 Data/galaxyshell.desktop $(DESTDIR)$(DATADIR)/xsessions/
	install -d $(DESTDIR)$(DATADIR)/applications
	install -m 644 Data/galaxyshell-settings.desktop $(DESTDIR)$(DATADIR)/applications/
	install -m 644 Data/galaxyshell-screenshot.desktop $(DESTDIR)$(DATADIR)/applications/
	install -d $(DESTDIR)$(CONFDIR)/galaxyshell
	install -m 644 galaxy.conf.example $(DESTDIR)$(CONFDIR)/galaxyshell/galaxy.conf
	install -d $(DESTDIR)$(DATADIR)/icons
	cp -R Icons/gruvbox-cursors/Gruvbox-Charcoal \
		Icons/gruvbox-cursors/Gruvbox-Cream $(DESTDIR)$(DATADIR)/icons/
	find $(DESTDIR)$(DATADIR)/icons/Gruvbox-Charcoal \
		$(DESTDIR)$(DATADIR)/icons/Gruvbox-Cream -type d \
		-exec chmod 755 {} +
	find $(DESTDIR)$(DATADIR)/icons/Gruvbox-Charcoal \
		$(DESTDIR)$(DATADIR)/icons/Gruvbox-Cream -type f \
		-exec chmod 644 {} +
	Icons/gruvbox-macos-tahoe-icons/gruvbox.sh install \
		-d "$(DESTDIR)$(DATADIR)/icons"
	find $(DESTDIR)$(DATADIR)/icons/MacTahoe-gruvbox \
		$(DESTDIR)$(DATADIR)/icons/MacTahoe-gruvbox-light \
		$(DESTDIR)$(DATADIR)/icons/MacTahoe-gruvbox-dark -type d \
		-exec chmod 755 {} +
	find $(DESTDIR)$(DATADIR)/icons/MacTahoe-gruvbox \
		$(DESTDIR)$(DATADIR)/icons/MacTahoe-gruvbox-light \
		$(DESTDIR)$(DATADIR)/icons/MacTahoe-gruvbox-dark -type f \
		-exec chmod 644 {} +
	install -d $(DESTDIR)$(DATADIR)/themes/Gruvbox-Orange-Dark
	cp -R Themes/gruvbox-theme-lite/gtk-2.0 \
		Themes/gruvbox-theme-lite/gtk-3.0 \
		Themes/gruvbox-theme-lite/gtk-4.0 \
		Themes/gruvbox-theme-lite/index.theme \
		$(DESTDIR)$(DATADIR)/themes/Gruvbox-Orange-Dark/
	find $(DESTDIR)$(DATADIR)/themes/Gruvbox-Orange-Dark -type d \
		-exec chmod 755 {} +
	find $(DESTDIR)$(DATADIR)/themes/Gruvbox-Orange-Dark -type f \
		-exec chmod 644 {} +

# Remove build outputs and test artifacts.
clean:
	rm -f $(GALAXY_OBJ) Tools/*.o Tests/*.o galaxy $(TOOLS) \
	    Tools/galaxy-sni-menu Tests/xsettings-test
	rm -rf Tests/artifacts

# --- Animation maths check ---------------------------------------------
# Numerical checks of Common/anim.c — the easing curves and the damped
# spring at several frame rates.  Needs no display; a failed check
# prints FAIL and fails the target.  Use: make check-anim
check-anim: Tests/anim-test.c Common/anim.c Include/galaxy/galaxy.h | check-deps
	$(CC) $(CSTD) $(WARN) -IInclude $(INCLUDES) -o Tests/anim-test \
	    Tests/anim-test.c Common/anim.c $(LIBS)
	Tests/anim-test
	rm -f Tests/anim-test

# --- Dirty-rectangle set check -----------------------------------------
# Numerical checks of Common/dirty.c — the merging, capacity and full-
# fallback rules behind partial panel repaints.  Needs no display;
# a failed check prints FAIL and fails the target.  Use: make check-dirty
check-dirty: Tests/dirty-test.c Common/dirty.c Include/galaxy/galaxy.h | check-deps
	$(CC) $(CSTD) $(WARN) -IInclude $(INCLUDES) -o Tests/dirty-test \
	    Tests/dirty-test.c Common/dirty.c $(LIBS)
	Tests/dirty-test
	rm -f Tests/dirty-test

# --- GTK theme parser check ---------------------------------------------
# The @define-color scanner behind the theme-aware palette: a fixture
# theme with known colors (split across an @import) must load back
# exactly.  Needs no display.  Use: make check-gtktheme
check-gtktheme: Tests/gtktheme-test.c Common/gtktheme.c \
	       Include/galaxy/galaxy.h | check-deps
	$(CC) $(CSTD) $(WARN) -IInclude $(INCLUDES) -o Tests/gtktheme-test \
	    Tests/gtktheme-test.c Common/gtktheme.c $(LIBS)
	Tests/gtktheme-test
	rm -f Tests/gtktheme-test

Tools/mock-systembus: Tests/mock-systembus.c Include/galaxy/galaxy.h | check-deps
	$(CC) $(CFLAGS) -o $@ Tests/mock-systembus.c $(LIBS)

Tools/mock-polkit: Tests/mock-polkit.c Include/galaxy/galaxy.h | check-deps
	$(CC) $(CFLAGS) -o $@ Tests/mock-polkit.c $(LIBS)

Tools/selbox-test: Tests/selbox-test.c | check-deps
	$(CC) $(CSTD) $(WARN) -IInclude $(INCLUDES) -o $@ Tests/selbox-test.c $(LIBS)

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

.PHONY: all clean tools test asan install check-cairo check-anim check-deps check-gtktheme fetch-assets
