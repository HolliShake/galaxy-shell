#!/usr/bin/env bash
#
# ci.sh — one-shot CI for GalaxyShell (Workflow/, section 11).
#
# Runs everything a merge should survive, in dependency order, and
# fails at the first broken step:
#
#   1. make            — build the shell + tools (check-deps included)
#   2. unit checks     — anim / dirty / gtktheme / config / launcher
#                        (no display needed)
#   3. make test       — the full end-to-end suite in Xvfb + D-Bus
#   4. make asan       — the AddressSanitizer/UBSAN build of the same
#                        end-to-end suite
#   5. make stress     — lock/SNI/config/notification storms
#
# Compiler matrix: set CC=clang before calling to also verify the tree
# builds with clang (the shell targets C23; both compilers must take
# it).  With no arguments the script uses whatever CC is in the
# environment, defaulting to gcc.
#
# Usage:  bash Workflow/ci.sh          (from the project root)
#         CC=clang bash Workflow/ci.sh
set -euo pipefail
cd "$(dirname "$0")/.."

CC="${CC:-gcc}"
echo "== GalaxyShell CI — CC=$CC =="
command -v "$CC" >/dev/null || { echo "ci: compiler $CC not found" >&2; exit 2; }

echo
echo "== [1/5] build (shell + tools) =="
make clean >/dev/null
make -j"$(nproc 2>/dev/null || echo 1)"

echo
echo "== [2/5] unit checks (no display) =="
make check-anim
make check-dirty
make check-gtktheme
make check-config
make check-launcher

echo
echo "== [3/5] end-to-end suite (Xvfb + D-Bus) =="
make test

echo
echo "== [4/5] sanitizer suite (ASan + UBSan) =="
make asan

echo
echo "== [5/5] stress suite =="
make stress

echo
echo "== CI PASSED: build, units, e2e, asan, stress (CC=$CC) =="
