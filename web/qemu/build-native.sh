#!/usr/bin/env bash
# build-native.sh - Build the patched QEMU (extra UARTs) for this machine.
#
# Usage: build-native.sh [dir]     (default dir: ~/qemu-uart)
#   The binary ends up in <dir>/build/qemu-system-riscv64-unsigned on macOS
#   or <dir>/build/qemu-system-riscv64 on Linux. src/sys/Makefile expects
#   the macOS path under ~/qemu-uart; override with `make QEMU=...`.

set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
dir="${1:-$HOME/qemu-uart}"

"$here/fetch-qemu.sh" "$dir"

mkdir -p "$dir/build"
cd "$dir/build"
[ -f build.ninja ] || ../configure --target-list=riscv64-softmmu --disable-docs --disable-werror
make -j"$(getconf _NPROCESSORS_ONLN)"

ls -1 "$dir"/build/qemu-system-riscv64*
