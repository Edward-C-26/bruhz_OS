// main.js - Boot LUMON OS in the browser.
//
// Loads the kernel and disk image, then starts QEMU (compiled to WebAssembly)
// with the same machine as `make shell` in src/sys/Makefile:
//   UART0 (kernel console) -> /console.log, shown in the "Kernel log" panel
//   UART1 (user shell)     -> stdio, wired to the xterm.js terminal via xterm-pty
//   UART2                  -> unused
// Every page load gets a fresh in-memory copy of ktfs.raw.

import { openpty } from "./vendor/xterm-pty.mjs";

const RAM_MB = 128; // keep in sync with RAM_SIZE_MB in src/sys/Makefile

const $ = (id) => document.getElementById(id);
const ui = {
  dot: $("status-dot"),
  status: $("status"),
  overlay: $("overlay"),
  overlayText: $("overlay-text"),
  progress: $("progress"),
  log: $("log"),
  logPanel: $("log-panel"),
  toggleLog: $("toggle-log"),
};

function setStatus(text, state) {
  ui.status.textContent = text;
  ui.dot.className = "dot" + (state ? " " + state : "");
}

function showError(text) {
  setStatus("Error", "bad");
  ui.overlay.hidden = false;
  ui.overlay.querySelector(".overlay-box").classList.add("error");
  ui.overlayText.textContent = text;
}

// Fetch binary files, reporting combined progress across the downloads.
// Files ending in .gz are gunzipped after download.
async function fetchAll(urls) {
  const totals = new Map();
  const loaded = new Map();
  const update = () => {
    const t = [...totals.values()].reduce((a, b) => a + b, 0);
    const l = [...loaded.values()].reduce((a, b) => a + b, 0);
    if (t > 0) ui.progress.value = l / t;
    ui.overlayText.textContent = `Downloading… ${(l / 1048576).toFixed(1)} MB`;
  };

  return Promise.all(urls.map(async (url) => {
    const res = await fetch(url);
    if (!res.ok) throw new Error(`${url}: HTTP ${res.status}`);
    totals.set(url, Number(res.headers.get("Content-Length")) || 0);
    const reader = res.body.getReader();
    const chunks = [];
    let n = 0;
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      chunks.push(value);
      n += value.length;
      loaded.set(url, n);
      update();
    }
    const out = new Uint8Array(n);
    let off = 0;
    for (const c of chunks) { out.set(c, off); off += c.length; }
    if (!url.endsWith(".gz")) return out;
    const unzipped = new Blob([out]).stream().pipeThrough(new DecompressionStream("gzip"));
    return new Uint8Array(await new Response(unzipped).arrayBuffer());
  }));
}

function renderLog(text) {
  ui.log.replaceChildren(...text.split("\n").map((line) => {
    const span = document.createElement("span");
    span.textContent = line + "\n";
    if (line.includes("PANIC")) span.className = "panic";
    return span;
  }));
  ui.log.scrollTop = ui.log.scrollHeight;
}

async function main() {
  if (!window.crossOriginIsolated) {
    // coi-serviceworker reloads the page once it is installed; if we are still
    // not isolated after that, the browser does not support it.
    setStatus("Waiting for cross-origin isolation…");
    if (sessionStorage.getItem("coi-tried")) {
      showError("This browser can't enable SharedArrayBuffer (cross-origin isolation), which QEMU needs. Try a recent Chrome, Edge or Firefox.");
      return;
    }
    try { sessionStorage.setItem("coi-tried", "1"); } catch { /* private mode */ }
    return;
  }
  try { sessionStorage.removeItem("coi-tried"); } catch { /* private mode */ }

  const term = new Terminal({
    fontFamily: 'ui-monospace, "SF Mono", Menlo, Consolas, monospace',
    fontSize: 14,
    cursorBlink: true,
    convertEol: false,
    theme: { background: "#0b0f14", foreground: "#d6dde6", cursor: "#5ec8a8" },
  });
  const fit = new FitAddon.FitAddon();
  term.loadAddon(fit);
  term.open($("terminal"));
  fit.fit();
  new ResizeObserver(() => fit.fit()).observe($("terminal"));

  const { master, slave } = openpty();
  term.loadAddon(master);

  setStatus("Downloading…");
  const [kernel, disk] = await fetchAll(["kernel.elf", "ktfs.raw.gz"]);

  ui.overlayText.textContent = "Starting QEMU…";
  ui.progress.removeAttribute("value"); // indeterminate
  setStatus("Booting (this can take a few seconds)…");

  // First output on the shell terminal means the OS is up
  const firstOutput = term.onWriteParsed(() => {
    firstOutput.dispose();
    ui.overlay.hidden = true;
    setStatus("Running", "ok");
    term.focus();
  });

  const { default: initQemu } = await import("./qemu/qemu-system-riscv64.js");
  const qemu = {
    pty: slave,
    arguments: [
      "-machine", "virt", "-bios", "none", "-nographic", "-m", `${RAM_MB}M`,
      "-global", "virtio-mmio.force-legacy=false",
      "-object", "rng-random,filename=/dev/urandom,id=rng0",
      "-device", "virtio-rng-device,rng=rng0",
      "-drive", "file=/ktfs.raw,id=blk0,if=none,format=raw",
      "-device", "virtio-blk-device,drive=blk0",
      "-monitor", "none",
      "-serial", "file:/console.log",
      "-serial", "stdio",
      "-serial", "null",
      "-kernel", "/kernel.elf",
    ],
    locateFile: (path) => new URL(`qemu/${path}`, import.meta.url).href,
    preRun: [() => {
      qemu.FS.writeFile("/kernel.elf", kernel);
      qemu.FS.writeFile("/ktfs.raw", disk);
      qemu.FS.writeFile("/console.log", "");
    }],
    print: (s) => console.log(s),
    printErr: (s) => console.warn(s),
    onAbort: (what) => showError(`QEMU stopped: ${what}`),
  };
  await initQemu(qemu);

  // Mirror the kernel console (UART0) into the log panel
  let lastLen = -1;
  setInterval(() => {
    let text;
    try { text = qemu.FS.readFile("/console.log", { encoding: "utf8" }); } catch { return; }
    if (text.length === lastLen) return;
    lastLen = text.length;
    renderLog(text);
    if (text.includes("PANIC")) {
      setStatus("Kernel panic — see Kernel log, then Restart", "bad");
      if (ui.logPanel.hidden) ui.toggleLog.click();
    }
  }, 1000);
}

ui.toggleLog.addEventListener("click", () => {
  ui.logPanel.hidden = !ui.logPanel.hidden;
  ui.toggleLog.setAttribute("aria-expanded", String(!ui.logPanel.hidden));
  window.dispatchEvent(new Event("resize"));
});
$("restart").addEventListener("click", () => location.reload());

main().catch((err) => {
  console.error(err);
  showError(String(err.message || err));
});
