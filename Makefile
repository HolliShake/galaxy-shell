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
	     Window/rules.c \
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
	     Applets/calendar.c \
	     Applets/notify.c \
	     Applets/kbd.c \
	     Applets/status.c \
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
	       Tools/mock-networkmanager \
	       Tools/selbox-test
TOOLS_SRC   := Tools/xshot.c Tools/galaxy-settings.c \
	       Tools/galaxy-screenshot.c Tools/galaxyctl.c \
	       Tests/galaxy-test.c Tests/sni-test.c \
	       Tests/sni-menu-test.c Tests/mock-systembus.c \
	       Tests/mock-networkmanager.c \
	       Tests/mock-polkit.c Tests/selbox-test.c

all: fetch-assets check-deps check-runtime galaxy tools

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
galaxy: check-runtime $(GALAXY_OBJ)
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
GTK_FLAGS := $(shell $(PKG_CONFIG) --cflags --libs gtk+-3.0) \
             $(shell $(PKG_CONFIG) --libs x11)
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

# --- End-to-end stabilization suite -----------------------------------
# The 100%-pass suite TODO section 11 asks for: real nm-applet +
# pasystray popovers (GTK-rendered with the configured theme, not
# shell-drawn), clicks on every tray item, logout/login cycles,
# tiling/animation/polkit stress and 20 lock/unlock cycles.
# Use: make stabilize
stabilize: galaxy tools
	bash ./Tests/stabilize.sh

# --- End-to-end test ---------------------------------------------------
# Builds everything, then drives the shell in Xvfb.
test: galaxy tools Tests/xsettings-test
	bash ./Tests/session-environment.sh
	GALAXY_ALLOW_SOFTWARE_GL=1 dbus-run-session -- ./Tests/smoke.sh
	bash ./Tests/session-test.sh
	bash ./Tests/polkit-test.sh
	bash ./Tests/fdconf-test.sh
	bash ./Tests/dri3-test.sh

# --- freedesktop.org conformance suite ---------------------------------
# EWMH/ICCCM assertions against a live shell in Xvfb: root hints a pager
# may read, the WM_CHANGE_STATE lifecycle, _NET_WM_STATE messages,
# _NET_RESTACK_WINDOW and _NET_WM_STRUT_PARTIAL.  The audit itself is
# Docs/FREEDESKTOP-CONFORMANCE.md.  Use: make check-fdconf
check-fdconf: galaxy tools
	bash ./Tests/fdconf-test.sh

# --- transmission-gtk / DRI3 verification ------------------------------
# Runs the REAL transmission-gtk under the galaxy-session environment
# in a no-DRI3 (llvmpipe) session and asserts it maps, paints and
# stays alive — the live reproduction the section-6 analysis called
# for.  Skips cleanly when the app is not installed.
# Use: make check-dri3
check-dri3: galaxy tools
	bash ./Tests/dri3-test.sh

# --- Stress tests (production readiness) -------------------------------
# Lock retry storms, SNI registration floods, config reload bursts
# and notification storms against a live shell in Xvfb.
# Use: make stress
stress: galaxy tools Tests/xsettings-test
	GALAXY_ALLOW_SOFTWARE_GL=1 dbus-run-session -- ./Tests/stress.sh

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

# --- Config parser check --------------------------------------------------
# Unit checks of Common/config.c — the INI grammar (sections, comments,
# whitespace, malformed lines), the XDG override order, the typed
# getters with clamping, config_set_value and the 128-key store
# capacity.  Needs no display.  Use: make check-config
check-config: Tests/config-test.c Common/config.c \
	      Include/galaxy/galaxy.h | check-deps
	$(CC) $(CSTD) $(WARN) -IInclude $(INCLUDES) -o Tests/config-test \
	    Tests/config-test.c Common/config.c $(LIBS)
	Tests/config-test
	rm -f Tests/config-test

# --- Launcher matcher check -----------------------------------------------
# Unit checks of the launcher's pure matching maths
# (Include/galaxy/launcher_match.h — the same inline code
# Launcher/launcher.c compiles): case-insensitive substring matching,
# the frecency decay formula and the row ordering.  Needs no display.
# Use: make check-launcher
check-launcher: Tests/launcher-test.c Include/galaxy/launcher_match.h
	$(CC) $(CSTD) $(WARN) -IInclude -o Tests/launcher-test \
	    Tests/launcher-test.c -lm
	Tests/launcher-test
	rm -f Tests/launcher-test

Tools/mock-networkmanager: Tests/mock-networkmanager.c \
                    Include/galaxy/galaxy.h | check-deps
	$(CC) $(CFLAGS) -o $@ Tests/mock-networkmanager.c $(LIBS)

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

# --- Runtime library prerequisite list ---------------------------------
# Every library the shell and its helpers need at RUN time, on a
# Debian/Ubuntu machine, and the package that provides it.  Two kinds:
#
#   LINKED   — resolved by the dynamic linker at process start; a
#              missing one means "galaxy: command not found"-style
#              loader errors and the session dies instantly.
#              (= what $(LIBS) pulls in through pkg-config)
#   DLOPENED — loaded lazily by the shell itself (compositor, icons,
#              idle, cursor); a missing one degrades a feature
#              (no compositing, no SVG icons, no idle timer...).
#
# HELPER BINS are external programs the shell execs at runtime:
#   /usr/sbin/unix_chkpwd            screen-lock password verification
#   /usr/lib/polkit-1/polkit-agent-helper-1   polkit authentication
#   nm-applet, pasystray             supervised tray applets (optional)
#
# check-runtime verifies each DLOPENED soname is loadable and each
# helper binary exists (helpers missing only WARN — a lock without a
# checker refuses to lock rather than locking the user out, and polkit
# goes dormant gracefully — while a missing library FAILS the build,
# because the binary would not run).
RUNTIME_LINK_LIBS := libX11.so.6 libXrender.so.1 libXft.so.2 \
		     libXext.so.6 libXrandr.so.2 libGL.so.1 \
		     libdbus-1.so.3 libcairo.so.2 libpangocairo-1.0.so.0 \
		     libpango-1.0.so.0 libgobject-2.0.so.0 libglib-2.0.so.0 \
		     libfontconfig.so.1 libfreetype.so.6 libharfbuzz.so.0
RUNTIME_DLOPEN_LIBS := libXcomposite.so.1 libXdamage.so.1 \
		       libXfixes.so.3 libXss.so.1 libXcursor.so.1 \
		       libz.so.1 libgdk_pixbuf-2.0.so.0
RUNTIME_HELPER_BINS := /usr/sbin/unix_chkpwd \
		       /usr/lib/polkit-1/polkit-agent-helper-1

# The apt packages behind the lists above (Debian/Ubuntu 24.04+ names;
# the t64 suffix on some arm builds aside, these are stable):
#   build+linked:  libx11-dev libxrender-dev libxft-dev libxext-dev
#                  libxrandr-dev libgl-dev libdbus-1-dev
#                  libcairo2-dev libpango1.0-dev libfontconfig-dev
#                  libfreetype-dev libharfbuzz-dev
#   dlopen'd:      libxcomposite1 libxdamage1 libxfixes3 libxss1
#                  libxcursor1 zlib1g libgdk-pixbuf-2.0-0
#   helper bins:   libpam-modules-bin polkitd
#   optional:      libgtk-3-dev (native-GTK tray menus: Tools/galaxy-sni-menu)
#                  network-manager-gnome (nm-applet) pasystray
# One-shot install line:
#   sudo apt install build-essential pkg-config git \
#     libx11-dev libxrender-dev libxft-dev libxext-dev libxrandr-dev \
#     libgl-dev libdbus-1-dev libcairo2-dev libpango1.0-dev \
#     libfontconfig-dev libfreetype-dev libharfbuzz-dev \
#     libxcomposite1 libxdamage1 libxfixes3 libxss1 libxcursor1 \
#     zlib1g libgdk-pixbuf-2.0-0 libpam-modules-bin polkitd \
#     libgtk-3-dev network-manager-gnome pasystray
RUNTIME_PKGBRIEF := "libx11-dev libxrender-dev libxft-dev libxext-dev libxrandr-dev libgl-dev libdbus-1-dev libcairo2-dev libpango1.0-dev libfontconfig-dev libfreetype-dev libharfbuzz-dev libxcomposite1 libxdamage1 libxfixes3 libxss1 libxcursor1 zlib1g libgdk-pixbuf-2.0-0 libpam-modules-bin polkitd libgtk-3-dev"

check-runtime:
	@set -eu; \
	missing=0; \
	for lib in $(RUNTIME_LINK_LIBS) $(RUNTIME_DLOPEN_LIBS); do \
		if ! ldconfig -p 2>/dev/null | grep -q "$$lib"; then \
			echo "check-runtime: MISSING runtime library: $$lib" >&2; \
			missing=1; \
		fi; \
	done; \
	if [ "$$missing" -ne 0 ]; then \
		echo "check-runtime: install the runtime packages above, then retry." >&2; \
		echo "check-runtime: apt install $(RUNTIME_PKGBRIEF)" >&2; \
		exit 1; \
	fi; \
	for bin in $(RUNTIME_HELPER_BINS); do \
		if [ ! -x "$$bin" ]; then \
			case "$$bin" in \
			*unix_chkpwd*) \
				echo "check-runtime: WARNING: $$bin not found — the screen lock will REFUSE to lock (install libpam-modules-bin)" >&2 ;; \
			*polkit*) \
				echo "check-runtime: note: $$bin not found — polkit authentication dialogs stay dormant (install polkitd)" >&2 ;; \
			esac; \
		fi; \
	done
	@echo "check-runtime: all $(words $(RUNTIME_LINK_LIBS)) linked + $(words $(RUNTIME_DLOPEN_LIBS)) dlopen'd libraries present"

.PHONY: all clean tools test stress stabilize asan install check-cairo check-anim check-config check-launcher \
	check-deps check-gtktheme check-runtime check-fdconf check-dri3 fetch-assets
