# GalaxyShell — a galaxy-themed X11 desktop shell in C23
#
# Plain Make; rendering, Shape clipping and RandR detection use X11,
# Xrender, Xft, Xext and Xrandr.
# Xcomposite / Xfixes / Xdamage are not needed at build time: the
# compositor dlopens libXcomposite.so.1 and libXfixes.so.3 at runtime.

CC        ?= gcc                 # any C23-capable compiler works

CSTD      ?= -std=c23            # the shell targets C23 (nullptr, bool)
WARN      ?= -Wall -Wextra -Wno-unused-parameter
INCLUDES  := $(shell pkg-config --cflags x11 xrender xft xext xrandr)
LIBS      := $(shell pkg-config --libs x11 xrender xft xext xrandr) -lm -ldl
CFLAGS    := $(CSTD) -O2 $(WARN) -Iinclude $(INCLUDES)

# One source file per shell module; Applets/ holds the individual panel
# applets that Applets/applets.c registers for Panel/panel.c to lay out.
# Components/ contains reusable Material controls for shell-owned windows.
# config.c (galaxy.conf) and icontheme.c (Icon Theme Specification) are
# the Material theming layer of Common/; icontheme.c dlopens libz.so.1
# at runtime for PNG icons, so zlib stays a runtime-only dependency.
GALAXY_SRC  := main.c \
             Common/state.c \
             Common/util.c \
             Common/config.c \
             Common/theme.c \
             Common/icontheme.c \
             Compositor/compositor.c \
             Compositor/wallpaper.c \
             Window/wm.c \
             Window/frames.c \
             Window/tiling.c \
             Window/ewmh.c \
             Panel/panel.c \
             Taskbar/taskbar.c \
             Applets/applets.c \
             Applets/logo.c \
             Applets/pills.c \
             Applets/title.c \
             Applets/tray.c \
             Applets/clock.c \
             Launcher/launcher.c \
             Components/common.c \
             Components/button.c \
             Components/select.c \
             Components/combobox.c \
             OSD/osd.c

GALAXY_OBJ  := $(GALAXY_SRC:.c=.o)   # objects land next to their sources

all: galaxy tools

# The shell binary — one translation unit list, one link.
galaxy: $(GALAXY_OBJ)
	$(CC) $(CFLAGS) -o $@ $(GALAXY_OBJ) $(LIBS)

# Test tools: the screenshot dumper and the remote-control harness.
tools: tools/xshot tools/galaxy-test

tools/xshot: tools/xshot.o
	$(CC) $(CFLAGS) -o $@ tools/xshot.o $(LIBS)

tools/galaxy-test: tools/galaxy-test.o
	$(CC) $(CFLAGS) -o $@ tools/galaxy-test.o $(LIBS)

# Every object rebuilds when the shared header changes.
%.o: %.c include/galaxy/galaxy.h include/galaxy/default_config_value.h
	$(CC) $(CFLAGS) -c -o $@ $<

Components/%.o: Components/%.c Components/components_internal.h \
                 include/galaxy/components.h include/galaxy/galaxy.h \
                 include/galaxy/default_config_value.h
	$(CC) $(CFLAGS) -c -o $@ $<

# End-to-end run: builds everything, then drives the shell in Xvfb.
test: galaxy tools
	./tests/smoke.sh

# Remove build outputs and test artifacts.
clean:
	rm -f $(GALAXY_OBJ) Components/components.o tools/*.o galaxy tools/xshot tools/galaxy-test
	rm -rf tests/artifacts

.PHONY: all clean tools test
