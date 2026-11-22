Vendored browser dependencies (served same-origin so cross-origin isolation works).

| File | Package | License |
|---|---|---|
| xterm.js, xterm.css | @xterm/xterm 5.5.0 | MIT |
| addon-fit.js | @xterm/addon-fit 0.10.0 | MIT |
| xterm-pty.mjs | xterm-pty 0.12.0 (index.mjs) | MIT |
| ../coi-serviceworker.min.js | coi-serviceworker 0.1.7 | MIT |

The matching Emscripten library (emscripten-pty.js) is downloaded at QEMU build
time by web/qemu/build-wasm.sh using the version in web/qemu/XTERM_PTY_VERSION.
