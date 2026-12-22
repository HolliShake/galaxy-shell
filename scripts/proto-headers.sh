#!/usr/bin/env bash
# proto-headers.sh — resolve or generate the Wayland protocol headers that
# wlroots' own headers #include ("xdg-shell-protocol.h" & friends).
#
# Debian and Ubuntu ship libwlroots WITHOUT the generated -protocol.h
# files, so the build needs them pointed at through GALAXY_PROTO.  This
# script removes the manual step:
#
#   detect <root>  prints the directory make should point -I at
#                  (.build/wayland-protocols > the legacy ./proto >
#                  /usr/include; when none has the headers yet it prints
#                  .build/wayland-protocols, which `fetch` fills)
#   fetch  <root>  generates the missing headers with wayland-scanner
#                  from the installed wayland-protocols XMLs into
#                  .build/wayland-protocols (no-op when they exist)
#
# `make` calls both (check-deps depends on fetch-protos), so a plain
#   make && sudo make install
# works on Debian/Ubuntu with no GALAXY_PROTO override.  XMLs missing from
# the installed wayland-protocols release are skipped quietly; the probe in
# check-deps still fails loudly if something required is absent.
set -euo pipefail

MODE="${1:-detect}"
ROOT="${2:-$(pwd)}"
BUILD="$ROOT/.build/wayland-protocols"
LEGACY="$ROOT/proto"                  # the README's old manual dir
SYSTEM="/usr/include"

# The protocols wlroots 0.18 headers pull in.  Extra ones are harmless on
# the -I path; missing XMLs are skipped, so one list fits every distro.
PROTOCOLS="
stable/xdg-shell/xdg-shell
staging/tearing-control/tearing-control-v1
staging/content-type/content-type-v1
staging/cursor-shape/cursor-shape-v1
unstable/tablet/tablet-unstable-v2
unstable/pointer-constraints/pointer-constraints-unstable-v1
unstable/fullscreen-shell/fullscreen-shell-unstable-v1
staging/fractional-scale/fractional-scale-v1
staging/xdg-activation/xdg-activation-v1
stable/presentation-time/presentation-time
unstable/xdg-output/xdg-output-unstable-v1
stable/viewporter/viewporter
unstable/linux-dmabuf/linux-dmabuf-unstable-v1
staging/single-pixel-buffer/single-pixel-buffer-v1
staging/ext-transient-seat-v1/ext-transient-seat-v1
"

die() { echo "proto-headers: $*" >&2; exit 1; }

have_headers() { [ -f "$1/xdg-shell-protocol.h" ]; }

case "$MODE" in
detect)
    # .build first (what `fetch` writes), then the README's manual `proto`,
    # then the distro include path, else the dir `fetch` will fill.
    if have_headers "$BUILD"; then echo "$BUILD"; exit 0; fi
    if have_headers "$LEGACY"; then echo "$LEGACY"; exit 0; fi
    if have_headers "$SYSTEM"; then echo "$SYSTEM"; exit 0; fi
    echo "$BUILD"
    ;;
fetch)
    # only generate when NO usable header set exists anywhere: an existing
    # .build (previous run), a manual ./proto, or the distro include path
    # all satisfy the build without touching wayland-scanner.
    if have_headers "$BUILD"; then exit 0; fi
    if have_headers "$LEGACY" || have_headers "$SYSTEM"; then exit 0; fi
    command -v wayland-scanner >/dev/null 2>&1 \
        || die "wayland-scanner not found — install libwayland-dev/libwayland-bin (see README.md), then retry"
    SRC="${WAYLAND_PROTOCOLS_DIR:-/usr/share/wayland-protocols}"
    [ -d "$SRC" ] || die "no $SRC — install the wayland-protocols package, then retry"
    mkdir -p "$BUILD"
    made=0
    for xml in $PROTOCOLS; do
        f="$SRC/$xml.xml"
        [ -f "$f" ] || continue          # older/newer wayland-protocols: skip
        name="$(basename "$xml")-protocol.h"
        wayland-scanner server-header "$f" "$BUILD/$name"
        echo "  generated $name"
        made=$((made + 1))
    done
    have_headers "$BUILD" || die "generated $made headers but xdg-shell-protocol.h is still missing — check the wayland-protocols install"
    echo "proto-headers: $made protocol headers ready in $BUILD (GALAXY_PROTO)"
    ;;
*)
    die "usage: proto-headers.sh {detect|fetch} <project-root>"
    ;;
esac
