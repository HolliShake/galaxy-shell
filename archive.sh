#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
ARCHIVE="$ROOT/galaxy-shell.tar.gz"
TMP_ARCHIVE="$(mktemp "${TMPDIR:-/tmp}/galaxy-shell.XXXXXX.tar.gz")"
trap 'rm -f -- "$TMP_ARCHIVE"' EXIT

if ! command -v file >/dev/null 2>&1; then
    echo "archive.sh: the 'file' utility is required to exclude executable binaries" >&2
    exit 1
fi

exclude_args=(
    --exclude='*.git'
    --exclude='*.o'
    --exclude='*.so'
    --exclude='*executable'
    --exclude='./Icons/gruvbox-macos-tahoe-icons'
    --exclude='./Icons/gruvbox-cursors'
    --exclude='./Themes/gruvbox-theme-lite'
    --exclude='./galaxy-shell.tar.gz'
)

while IFS= read -r -d '' path; do
    relative_path="${path#"$ROOT"/}"
    case "$relative_path" in
        *.o|*.so|*executable|galaxy-shell.tar.gz)
            continue
            ;;
    esac

    mime_type="$(file --brief --mime-type -- "$path")"
    case "$mime_type" in
        application/x-executable|application/x-pie-executable|application/vnd.microsoft.portable-executable|application/x-mach-binary)
            exclude_args+=(--exclude="./$relative_path")
            ;;
    esac
done < <(
    find "$ROOT" \
        \( -type d \( \
            -name .git \
            -o -path "$ROOT/Icons/gruvbox-macos-tahoe-icons" \
            -o -path "$ROOT/Icons/gruvbox-cursors" \
            -o -path "$ROOT/Themes/gruvbox-theme-lite" \
        \) -prune \) -o \
        \( -type f -print0 \)
)

tar -czf "$TMP_ARCHIVE" "${exclude_args[@]}" -C "$ROOT" .
mv -- "$TMP_ARCHIVE" "$ARCHIVE"
printf 'Created %s\n' "$ARCHIVE"
