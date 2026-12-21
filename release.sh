#!/usr/bin/env bash
# release.sh — cut a GalaxyShell release tarball + detached tag.
#
# What it does, in order:
#   1. refuses to run on a dirty tree (the tarball must match the tag)
#   2. runs the full quality gate: make && make test && make asan &&
#      every check-* target — a red suite aborts the release
#   3. regenerates the source archive via archive.sh (binaries stripped
#      by its own filter)
#   4. writes the detached git tag "v<version>" with a generated
#      message from MEMORY.md's top entries
#   5. prints the push + upload commands (nothing is pushed: CI and
#      packagers run on the tagged commit)
#
# Usage: ./release.sh 1.1.0
set -euo pipefail

VERSION="${1:-}"
ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

fail() { echo "release.sh: $*" >&2; exit 1; }

[ -n "$VERSION" ] || fail "usage: ./release.sh <version>"
[[ "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || fail "version must be semver (x.y.z)"
git diff --quiet || fail "dirty tree: commit or stash first"
git diff --cached --quiet || fail "staged changes: commit first"

echo "== building + quality gate =="
make GALAXY_PROTO="${GALAXY_PROTO:-/usr/include}"
make GALAXY_PROTO="${GALAXY_PROTO:-/usr/include}" test
make GALAXY_PROTO="${GALAXY_PROTO:-/usr/include}" asan
for target in check-cairo check-anim check-dirty check-config \
              check-launcher check-gtktheme check-fuzz; do
    make GALAXY_PROTO="${GALAXY_PROTO:-/usr/include}" "$target"
done

echo "== regenerating the archive =="
bash archive.sh

SUMMARY="$(awk '/^## /{seen++} seen==1' MEMORY.md | head -40)"
git tag -a "v$VERSION" -m "GalaxyShell $VERSION

$SUMMARY"

echo
echo "release v$VERSION ready:"
echo "  tarball: $ROOT/galaxy-shell.tar.gz"
echo "next steps (not done by this script):"
echo "  git push origin \"v$VERSION\""
echo "  gh release create \"v$VERSION\" galaxy-shell.tar.gz --title \"GalaxyShell $VERSION\""
