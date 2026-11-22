#!/usr/bin/env bash
# build-wasm.sh - Build the patched QEMU as 64-bit WebAssembly (wasm64) for the Web OS.
#
# Usage: build-wasm.sh [src-dir] [out-dir]
#   src-dir: QEMU tree to create/reuse (default: web/qemu/.src)
#   out-dir: where qemu-system-riscv64.{js,wasm} go (default: web/site/qemu)
#
# Uses QEMU's own Emscripten cross-build container
# (tests/docker/dockerfiles/emsdk-wasm64-cross.docker) and links in
# xterm-pty's Emscripten library so QEMU's stdio serial port can drive an
# xterm.js terminal in the browser. wasm64 is required: QEMU does not run
# 64-bit guests (RV64) on 32-bit hosts such as wasm32. The 32-bit address
# limit lowers the output to 32-bit memory so it runs in every browser.

set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
src="${1:-$here/.src}"
out="${2:-$here/../site/qemu}"
image="unix-os-qemu-wasm"
xterm_pty_version="$(cat "$here/XTERM_PTY_VERSION")"

"$here/fetch-qemu.sh" "$src"
src="$(cd "$src" && pwd)"

# xterm-pty's Emscripten library replaces the TTY/poll/read implementation
mkdir -p "$src/web-extra"
curl -fsSL "https://cdn.jsdelivr.net/npm/xterm-pty@${xterm_pty_version}/emscripten-pty.js" \
    -o "$src/web-extra/emscripten-pty.js"

# Fix poll() for QEMU. With this Emscripten, xterm-pty's poll() only wakes
# up on terminal input: its terminal handler throws when there is no input,
# which aborts the whole poll() and hides QEMU's other file descriptors (e.g.
# the pipe that signals a finished disk read), so the guest hangs waiting for
# its first disk interrupt.
#  1. The terminal handler no longer throws; it just reports its state.
#  2. poll() checks every descriptor without blocking and, while nothing is
#     ready, sleeps in 1 ms steps on QEMU's own thread until the timeout.
#     Sleeping there instead of on the page's main thread keeps the page
#     responsive and lets disk completions wake QEMU promptly.
pty="$src/web-extra/emscripten-pty.js"
perl -pi -e 's/^(\s*)PTY_askToWaitAgain\(timeout\);/${1}PTY_pollTimeout = 10;/' "$pty"
perl -pi -e "s/^Lib\.\\\$TTY__deps\.push\('\\\$PTY', '\\\$PTY_askToWaitAgain'\);/Lib.\\\$TTY__deps.push('\\\$PTY', '\\\$PTY_askToWaitAgain', '\\\$PTY_pollTimeout');/" "$pty"
POLL_IMPL='$PTY_sleepCell: '"'"'new Int32Array(new SharedArrayBuffer(4))'"'"',
        __syscall_poll__deps: ['"'"'$xterm_pty_old_poll'"'"', '"'"'$PTY_sleepCell'"'"'],
        __syscall_poll: (fds, nfds, timeout) => {
            const deadline = timeout < 0 ? Infinity : performance.now() + timeout;
            for (;;) {
                const ready = xterm_pty_old_poll(fds, nfds, 0);
                if (ready !== 0) return ready;
                const left = deadline - performance.now();
                if (left <= 0) return 0;
                Atomics.wait(PTY_sleepCell, 0, 0, Math.min(left, 1));
            }
        },
' perl -0pi -e 's/__syscall_poll__deps: \[[^\]]*\],\n\s*__syscall_poll: [^\n]*\n/$ENV{POLL_IMPL}/' "$pty"
grep -q "PTY_pollTimeout = 10;" "$pty"
grep -q "'\$PTY_askToWaitAgain', '\$PTY_pollTimeout'" "$pty"
grep -q "Atomics.wait(PTY_sleepCell, 0, 0, Math.min(left, 1));" "$pty"

# zlib.net only hosts the latest release, so fetch zlib from its GitHub
# releases instead of the URL in QEMU's Dockerfile
sed -E 's|https://zlib.net/zlib-\$ZLIB_VERSION.tar.xz|https://github.com/madler/zlib/releases/download/v$ZLIB_VERSION/zlib-$ZLIB_VERSION.tar.xz|' \
    "$src/tests/docker/dockerfiles/emsdk-wasm64-cross.docker" > "$src/web-extra/Dockerfile"
grep -q "github.com/madler/zlib" "$src/web-extra/Dockerfile"

docker build ${DOCKER_PLATFORM:+--platform "$DOCKER_PLATFORM"} -t "$image" \
    - < "$src/web-extra/Dockerfile"

docker run --rm ${DOCKER_PLATFORM:+--platform "$DOCKER_PLATFORM"} \
    -v "$src:/qemu" -w /qemu "$image" bash -c '
    set -e
    # configs/meson/emscripten.txt sets c_link_args and overrides
    # --extra-ldflags, so add the xterm-pty library to that list directly
    lib="--js-library=/qemu/web-extra/emscripten-pty.js"
    grep -q -- "$lib" configs/meson/emscripten.txt || \
        sed -i -E "s|^(c(pp)?_link_args = \[)|\1'"'"'$lib'"'"',|" configs/meson/emscripten.txt
    grep -q -- "$lib" configs/meson/emscripten.txt
    mkdir -p build-wasm && cd build-wasm
    if [ ! -f build.ninja ]; then
        emconfigure ../configure --static --cpu=wasm64 --wasm64-32bit-address-limit \
            --disable-tools --disable-docs --disable-sdl --audio-drv-list= \
            --enable-tcg-interpreter --target-list=riscv64-softmmu
    fi
    # The JS libraries are not tracked as link dependencies; force a relink
    rm -f qemu-system-riscv64.js qemu-system-riscv64.wasm
    emmake make -j"$(nproc)"
'
# Fail if the xterm-pty glue did not make it into the link
grep -q "PTY_sleepCell" "$src/build-wasm/qemu-system-riscv64.js" || {
    echo "error: xterm-pty library missing from qemu-system-riscv64.js" >&2; exit 1; }

mkdir -p "$out"
cp "$src"/build-wasm/qemu-system-riscv64.js "$src"/build-wasm/qemu-system-riscv64.wasm "$out"/
# Older Emscripten versions emit a separate pthread worker script
[ -f "$src/build-wasm/qemu-system-riscv64.worker.js" ] && \
    cp "$src/build-wasm/qemu-system-riscv64.worker.js" "$out"/
ls -lh "$out"
