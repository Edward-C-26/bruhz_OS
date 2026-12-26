#!/usr/bin/env bash
# fetch-qemu.sh - Check out QEMU at the pinned commit and apply our patches.
#
# Usage: fetch-qemu.sh <dir>
#   Creates (or reuses) a QEMU source tree in <dir> at the commit in
#   QEMU_COMMIT with every *.patch in this directory applied. Safe to rerun.

set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
dir="${1:?usage: fetch-qemu.sh <dir>}"
commit="$(cat "$here/QEMU_COMMIT")"
repo="${QEMU_REPO:-https://github.com/qemu/qemu.git}"

if [ ! -e "$dir/.git" ]; then
    git init -q "$dir"
    git -C "$dir" remote add origin "$repo"
fi

if [ "$(git -C "$dir" rev-parse -q --verify HEAD || true)" != "$commit" ]; then
    git -C "$dir" fetch -q --depth 1 origin "$commit"
    git -C "$dir" checkout -q --detach FETCH_HEAD
fi

# Apply each patch unless it is already applied
for p in "$here"/*.patch; do
    if git -C "$dir" apply --check "$p" 2>/dev/null; then
        git -C "$dir" apply "$p"
        echo "applied $(basename "$p")"
    elif git -C "$dir" apply --reverse --check "$p" 2>/dev/null; then
        echo "already applied $(basename "$p")"
    else
        echo "error: $(basename "$p") does not apply to $dir" >&2
        exit 1
    fi
done
