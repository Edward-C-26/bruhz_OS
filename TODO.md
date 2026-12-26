# TODO

## Code review fixes (review of 2026-12-21)

Suggested order: 1, 3, 2, then 4, 8, 9, then 6 and 7 together.

### Critical (reproduced in QEMU)

- [X] 1. Every file open leaks a KTFS slot: after ~30 commands everything fails with "Too many open files". `ktfs_open` sets `refcnt = 1` and `create_seekable_io` adds one more, so `ktfs_close` never runs (`src/sys/ktfs.c:843`). Fix: start the count at 0 (`ioinit0`)
- [ ] 2. Deleting a file that is still open hits `ASSERT io.c:218` on the next read/write/close (`cp f f`, `cat < a > a`). `ktfs_release_inode` sets the handle's `intf` to NULL while the seekable wrapper still points at it (`src/sys/ktfs.c:1416`). Fix: keep the inode alive until the last close, or return `-EBADF` instead of asserting
- [ ] 3. `make test` misses assert failures: `tests/run.py:152` only looks for `PANIC`, so an `ASSERT ... failed` halt shows up as a timeout. Also search for `ASSERT`
- [ ] Add regression tests: `cp f f`, and a 40-command `cat f` loop (open-file leak)

### High

- [ ] 4. `process_exit` frees `proctab[proc->tid]` instead of `proctab[proc->idx]`: it can free a live process's slot, and writes past the 16-entry table when a thread ID is 16 or more (`src/sys/process.c:302`)
- [ ] 5. A failed `exec` leaves the process with no memory: the address space is freed before `elf_load` (`src/sys/process.c:128`). Load first, or exit on failure. Also close `exeio` after loading
- [ ] 6. Syscalls trust user pointers (SUM is always on, `src/sys/memory.c:280`): `_read(fd, <kernel address>, n)` overwrites kernel memory, and an unmapped user page makes the kernel fault and panic. Add a `validate_user_range(ptr, len, writable)` check to each syscall
- [ ] 7. Any user-mode fault except a store page fault panics the whole OS (`src/sys/excp.c:105`). Call `process_exit()` instead (same as "crashing program" under Foundations)
- [ ] 8. `main.c:46` has `result = 1;` right after `open_device("vioblk", ...)`, which discards the error check
- [ ] 9. `syswait` passes the user's thread ID to `thread_join`, which indexes `thrtab[tid]` with no bounds check (`src/sys/thread.c:366`)

### Medium

- [ ] 10. Two handles on the same file keep separate inode copies, and separate seekio `end` values. One grows the file, the other writes the old inode back: data lost, blocks leaked. Use one shared in-memory inode per inode number (also fixes 2)
- [ ] 11. File I/O isn't safe with two processes at once: `readat`/`writeat` take only the per-file lock, the cache returns `-EINVAL` for a block already in use and doesn't reserve a slot before reading on a miss, and `vioblk` has one request structure with no lock
- [ ] 12. The cache is write-through: every dirty release writes to disk right away (`src/sys/cache.c:133`), so `cache_flush` does almost nothing and growing a file is slow. Write back on eviction or flush instead
- [ ] 13. Pipes: `rio_read` uses `offsetof(struct pipe, wio)` instead of `rio` (`src/sys/io.c:627`); it returns -1 instead of 0 at end of file, drops buffered data when the writer closes, blocks until the whole buffer is full, and close never wakes a waiting reader or writer
- [ ] 14. `sysread`/`syswrite` retry a failed call as `readat`/`writeat` at offset 0, which can overwrite the start of a file (`src/sys/syscall.c:487`, `:555`). They also turn every error into `-EINVAL`
- [ ] 15. Out of memory: `alloc_and_map_range` doesn't check for a failed allocation and maps onto physical address 0 (`src/sys/memory.c:517`); unchecked `kmalloc` in `create_cache`, `create_memory_io`, `process_fork` and the vioblk bounce buffer; vioblk leaks the bounce buffer on an I/O error (`src/sys/dev/vioblk.c:443`)
- [ ] 16. `process_fork` cleanup: if cloning the address space fails, the child thread has already been started with no process; the child reads the parent's trap frame in place, which only works without preemption

### Low and cleanup

- [ ] New pages are not zeroed (lazy page faults, ELF padding), so a program can see an earlier process's data
- [ ] `elf_load`: check `p_filesz <= p_memsz`; reject an entry point outside user memory instead of only warning
- [ ] `ktfs_mount` error path sets `ktfs_cache = NULL` without freeing the cache
- [ ] `ktfs_stat("/bin/")` returns the name `"/"`
- [ ] `ktfs_find_free_block` gives up on the rest of a bitmap block when it hits a free metadata bit
- [ ] `ktfs_open` releases the global lock between lookup and reading the inode (a delete can land in between)
- [ ] Stop committing build outputs (`kernel.elf`, `ktfs.raw`, `src/usr/bin/*.elf`, Doom files) and `.DS_Store`; fix the stale `src/kernel/kernel.elf` entry in `.gitignore`
- [ ] Remove dead Makefile parts: `T_OBJS` and `kernel_test.elf` in `src/sys/Makefile`; targets for missing sources (`sysArg_test.c`, `testing.c`) in `src/usr/Makefile`
- [ ] Naming leftovers: `trekio` in `main.c` for the shell; `// FIX ME` comments on finished code

## Foundations

- [x] Write our own shell, `src/usr/shell.c`, to replace the prebuilt `shell.elf` (no source in repo): prompt, run programs by name with arguments, `>` redirect, `exit`
- [x] Add a disk builder (`make disk`) that packs programs into `ktfs.raw`
- [x] Add `make test`: scripted QEMU runs on a copy of the disk that check output and fail on any kernel panic
- [ ] Make a crashing program end only that program, instead of panicking the whole OS
- [x] Make `exit` in the first shell restart it instead of panicking
- [ ] Make `fork` fail cleanly when memory runs out

## Shell commands (easy)

- [ ] `help`, `clear`, `echo`, `sleep N` (help and echo done; clear and sleep still to do)
- [x] `ls` (needs a new syscall to list the directory)
- [ ] `cat`, `rm`, `touch`, `cp`, `wc` (all but `wc` done)
- [x] `<` input redirect and `>>` append
- [ ] `date` (RTC) and `random` (RNG)
- [ ] `sh file` to run a script
- [ ] Line editing and command history
- [ ] A second shell on UART2 (local only)

## Real-OS behaviour (medium)

- [ ] Time slicing, so busy programs share the CPU
- [ ] Pipes: `a | b`
- [ ] Exit codes, `$?`, `&&` and `||`
- [ ] Background jobs with `&`, plus `jobs` and `wait`
- [ ] `ps` and `kill`
- [ ] Ctrl-C to stop the running program
- [ ] Copy-on-write `fork`

## KTFS improvements (KTFS v2)

- [x] Disk image tool `util/ktfs.py` (`mkfs`, `ls`, `add`, `cat`, `rm`, `mkdir`) and `make disk`
- [x] More files (inode count chosen by mkfs)
- [x] Format version (magic number + version in the superblock; kernel refuses other formats)
- [x] Longer names (64-byte directory entries, up to 61 characters)
- [x] Dates (created/modified time from the RTC, 64-byte inodes)
- [x] File types (file / folder / symlink)
- [x] Subdirectories (`mkdir`, `rmdir`, `cd`, `pwd`, paths like `/bin/ls`)
- [x] `ls` (readdir and stat syscalls)
- [x] Rename / move (`mv`)
- [x] Hard links and symbolic links (`ln`, `ln -s`)
- [x] Bigger files and disks (triple-indirect pointer, disk size chosen by mkfs)
- [x] Checker tool (`ktfs.py check`, `make fsck`)
- [x] New shell `src/usr/shell.c` with `cd`/`pwd` and file programs in `/bin`
- [x] `make test` covering the new filesystem features
- Not now: speed (free-block hint, read-ahead), owners and permissions, journaling

## Big projects (pick one later)

- [x] Subdirectories (`mkdir`, `cd`, paths) — covered by KTFS v2 above
- [ ] A text editor
- [ ] A graphical display (virtio-gpu)
- [ ] Networking (virtio-net)
- [ ] Multi-core support
- [ ] Users, permissions and timestamps

---

## Previous plan (Web OS + Doxygen, done)

 Plan: Local OS + separate Web OS (browser-hosted) + Doxygen docs                                               │
│                                                                                                                │
│ Context                                                                                                        │
│                                                                                                                │
│ Today the OS only runs on your Mac: make run starts the patched QEMU                                           │
│ (~/qemu-uart, which adds UART1 and UART2). You want three things:                                              │
│ 1. A local version that stays as it is and can be tested across sessions.                                      │
│ 2. A separate Web OS that anyone can open in a browser. Each visitor gets an                                   │
│    independent VM with a fresh disk.                                                                           │
│ 3. Doxygen docs so the code is easier to read.                                                                 │
│                                                                                                                │
│ Decisions so far:                                                                                              │
│ - Where the web OS runs: in the visitor's browser, with QEMU compiled to                                       │
│   WebAssembly.                                                                                                 │
│ - Disk: reset on every visit.                                                                                  │
│ - Kernel source: one tree, shared by the local and web builds.                                                 │
│ - Comments: convert them to Doxygen syntax.                                                                    │
│ - Docs: built locally and also published on the web site.                                                      │
│ - Commits: authored as you only (Edward C 2026 <ec34@illinois.edu>), with no                                   │
│   co-author trailer.                                                                                           │
│                                                                                                                │
│ What this change means for you (plain terms)                                                                   │
│                                                                                                                │
│ ┌─────────────┬──────────────────────────────────────────────┬──────────────────────────────────────────────────┐                                                                                                            │
│ │             │        Local OS (unchanged workflow)         │                   Web OS (new)                   │                                                                                                             │
│ ├─────────────┼──────────────────────────────────────────────┼──────────────────────────────────────────────────┤                                                                                                            │
│ │ Where it    │ Your Mac, native QEMU (~/qemu-uart)          │ Visitor's browser tab, QEMU as WebAssembly       │                                                                                                             │
│ │ runs        │                                              │                                                  │                                                                                                             │
│ ├─────────────┼──────────────────────────────────────────────┼──────────────────────────────────────────────────┤                                                                                                            │
│ │ How to      │ cd src/sys && make run or make shell         │ Open <https://edward-c-26.github.io/UNIX_OS/>      │                                                                                                             │
│ │ start       │                                              │                                                  │                                                                                                             │
│ ├─────────────┼──────────────────────────────────────────────┼──────────────────────────────────────────────────┤                                                                                                            │
│ │ Kernel      │ src/sys/*│ Same src/sys/*, built by web/Makefile            │                                                                                                             │
│ │ source      │                                              │                                                  │                                                                                                             │
│ ├─────────────┼──────────────────────────────────────────────┼──────────────────────────────────────────────────┤                                                                                                            │
│ │ Disk        │ Your src/sys/ktfs.raw; changes persist       │ In-memory copy of ktfs.raw; reset on every page  │                                                                                                             │
│ │             │ between sessions                             │ load                                             │                                                                                                             │
│ ├─────────────┼──────────────────────────────────────────────┼──────────────────────────────────────────────────┤                                                                                                            │
│ │ Isolation   │ One VM per make run                          │ One VM per browser tab; visitors never share     │                                                                                                             │
│ │             │                                              │ anything                                         │                                                                                                             │
│ ├─────────────┼──────────────────────────────────────────────┼──────────────────────────────────────────────────┤                                                                                                            │
│ │ Server      │ None                                         │ None (static files on GitHub Pages)              │                                                                                                             │
│ └─────────────┴──────────────────────────────────────────────┴──────────────────────────────────────────────────┘                                                                                                            │
│                                                                                                                │
│ - Local testing across sessions: you work exactly as today. make run and                                       │
│   make shell are unchanged and keep using your ktfs.raw, so files you create                                   │
│   are still there next time. You can also test the web build locally with                                      │
│   make -C web serve and open <http://localhost:8080>. That runs the same thing                                   │
│   visitors get, without deploying.                                                                             │
│ - Independent web sessions: each tab downloads the kernel and disk image and                                   │
│   runs its own private QEMU inside the browser. Nothing runs on a server, so                                   │
│   there is nothing to share, overload or break. Closing or reloading the tab                                   │
│   throws that VM away.                                                                                         │
│ - What you're changing in the repo: you're mostly adding files: a web/                                         │
│   folder, a Doxyfile, a GitHub Actions workflow, and the QEMU patch. Existing                                  │
│   kernel .c/.h files change in comments only (Doxygen conversion). The                                         │
│   only code changes are the bug fixes from this session, which get their own                                   │
│   commit first.                                                                                                │
│                                                                                                                │
│ Commits (branch web-os, author = you, no trailer)                                                              │
│                                                                                                                │
│ 1. Fix PLIC init, UART2 base, syscall fd handling, KTFS inode allocation, RAM size                             │
│    - The work already done this session: src/sys/main.c, plic.c,                                               │
│      syscall.c, ktfs.c, Makefile, .gitignore.                                                                  │
│ 2. Add patched QEMU (extra UARTs) as a reproducible patch                                                      │
│    - web/qemu/*.                                                                                               │
│ 3. Add browser-hosted Web OS                                                                                   │
│    - web/site/*, web/Makefile, web/qemu/build-wasm.sh.                                                         │
│ 4. Deploy Web OS and docs to GitHub Pages                                                                      │
│    - .github/workflows/pages.yml.                                                                              │
│ 5. Add Doxygen config and make docs target                                                                     │
│    - Doxyfile, src/docs/mainpage.md.                                                                           │
│ 6. Convert function comments to Doxygen format                                                                 │
│    - Comments only. One commit, or split per subsystem if it's large.                                          │
│                                                                                                                │
│ Nothing is pushed or deployed without asking you first.                                                        │
│                                                                                                                │
│ Approach                                                                                                       │
│                                                                                                                │
│ A. QEMU patch in the repo (web/qemu/)                                                                          │
│                                                                                                                │
│ - 0001-virt-extra-uarts.patch: saved from git -C ~/qemu-uart diff. It adds                                     │
│   UART1 at 0x10000100 (IRQ 11) and UART2 at 0x10000200 (IRQ 12), and moves                                     │
│   RTC_IRQ to 13.                                                                                               │
│ - QEMU_COMMIT: records the base commit, 667e1fff87.                                                            │
│ - build-native.sh: clones QEMU at that commit, applies the patch and builds                                    │
│   riscv64-softmmu. This reproduces ~/qemu-uart and removes the dependency on                                   │
│   the iCloud copy.                                                                                             │
│                                                                                                                │
│ B. WebAssembly QEMU (web/qemu/build-wasm.sh)                                                                   │
│                                                                                                                │
│ - The patched tree already has upstream Emscripten support                                                     │
│   (tests/docker/dockerfiles/emsdk-wasm32-cross.docker, and host_os 'emscripten' in meson.build). It uses the TCI interpreter as the CPU backend.                                                                          │
│ - Build steps:                                                                                                 │
│   - docker build -t qemu-wasm-build - < tests/docker/dockerfiles/emsdk-wasm32-cross.docker                     │
│   - In the container: emconfigure ./configure --static --disable-tools --target-list=riscv64-softmmu && emmake make -j                                                                                                    │
│ - Output: qemu-system-riscv64.js and .wasm (plus the worker file, if one                                       │
│   is emitted) go to web/site/qemu/. They're git-ignored and built by CI.                                       │
│ - On Apple Silicon this may need --platform linux/amd64, which is slow but                                     │
│   works.                                                                                                       │
│                                                                                                                │
│ C. Web page (web/site/)                                                                                        │
│                                                                                                                │
│ - index.html + main.js:                                                                                        │
│   - Terminal: xterm.js plus xterm-pty, which gives an Emscripten program a                                     │
│     TTY. Versions are pinned on a CDN.                                                                         │
│   - Startup: Module.preRun fetches kernel.elf and ktfs.raw into MEMFS,                                         │
│     so each load gets a fresh disk.                                                                            │
│ - QEMU arguments: the same as QEMUOPTS in src/sys/Makefile, with the                                           │
│   serial layout of the make shell target:                                                                      │
│   - -monitor none -serial file:/console.log -serial stdio -serial null                                         │
│   - Disk: -drive file=/ktfs.raw,…                                                                              │
│   - RAM: -m 128M                                                                                               │
│   - Kernel: -kernel /kernel.elf                                                                                │
│ - Kernel log panel: polls FS.readFile('/console.log') and highlights                                           │
│   PANIC lines.                                                                                                 │
│ - Restart button: reloads the page, which gives a fresh VM.                                                    │
│ - Help line: "type trek_cp2 to play, xxx to quit". A link points to                                            │
│   /docs/.                                                                                                      │
│ - coi-serviceworker.js: provides the COOP/COEP headers that                                                    │
│   SharedArrayBuffer and pthreads need. GitHub Pages can't set headers itself.                                  │
│ - web/Makefile:                                                                                                │
│   - site: builds src/sys/kernel.elf and copies it and ktfs.raw into                                            │
│     web/site/.                                                                                                 │
│   - serve: runs npx http-server web/site -p 8080.                                                              │
│                                                                                                                │
│ D. Doxygen                                                                                                     │
│                                                                                                                │
│ - Doxyfile at repo root:                                                                                       │
│   - Inputs: INPUT = src/sys src/usr src/docs/mainpage.md, with RECURSIVE                                       │
│     on.                                                                                                        │
│   - Extraction: EXTRACT_ALL, EXTRACT_STATIC, SOURCE_BROWSER,                                                   │
│     OPTIMIZE_OUTPUT_FOR_C.                                                                                     │
│   - Graphs: HAVE_DOT with call and caller graphs.                                                              │
│   - Output: OUTPUT_DIRECTORY = docs, git-ignored.                                                              │
│ - src/docs/mainpage.md: an architecture overview covering:                                                     │
│   - The boot path: start.s → main() → procmgr/memory_init → process_exec(shell.elf).                           │
│   - The memory map from conf.h.                                                                                │
│   - The device list.                                                                                           │
│   - The syscall table from scnum.h.                                                                            │
│   - How to run locally and on the web.                                                                         │
│ - make docs: a target in a new top-level Makefile, or in src/sys/Makefile.                                     │
│   It needs brew install doxygen graphviz; I'll ask before installing.                                          │
│ - Comment conversion (syntax only, wording kept):                                                              │
│   - The // Inputs: / Outputs: / Description: / Side Effects: blocks (in 10                                     │
│     files, e.g. ktfs.c, plic.c, dev/uart.c) become                                                             │
│     /** @brief … @param … @return … @note side effects */.                                                     │
│   - Existing /** @brief*/ blocks (e.g. syscall.c) are kept.                                                   │
│   - Each file gets an @file header.                                                                            │
│ - Check: doxygen runs with WARN_IF_UNDOCUMENTED so missing docs show up                                        │
│   as a list. The build is confirmed unchanged, i.e. kernel.elf is the same                                     │
│   apart from debug info.                                                                                       │
│                                                                                                                │
│ E. Hosting (.github/workflows/pages.yml)                                                                       │
│                                                                                                                │
│ - QEMU-wasm job: cached on the hash of QEMU_COMMIT and the patch.                                              │
│ - Kernel job: Ubuntu gcc-riscv64-unknown-elf, then make -C src/sys kernel.elf.                                 │
│ - Docs job: apt install doxygen graphviz, then doxygen.                                                        │
│ - Publish: web/site/ at / and docs/html at /docs/, via                                                         │
│   actions/upload-pages-artifact and actions/deploy-pages.                                                      │
│ - Push: you push the branch when ready, and Pages has to be enabled in the                                     │
│   repo settings.                                                                                               │
│                                                                                                                │
│ Limits                                                                                                         │
│                                                                                                                │
│ - Speed: the web OS runs on an interpreter, so it's slower than local. Boot                                    │
│   may take several seconds; trek is text-only and should still be playable.                                    │
│ - Terminals: web v1 has one terminal (UART1). UART2 is unused there, while                                     │
│   local still has both ptys.                                                                                   │
│                                                                                                                │
│ Verification                                                                                                   │
│                                                                                                                │
│ 1. Bug-fix commit: make clean && make kernel.elf, then a scripted                                              │
│    make shell DISK=<copy> run. Expect three nested shell.elf, trek_cp2,                                        │
│    xxx returning to the prompt, and no PANIC in console.log.                                                   │
│ 2. build-native.sh: its QEMU boots the same way, and info mtree shows                                          │
│    three serial regions.                                                                                       │
│ 3. Wasm in Node: run qemu-system-riscv64.js with the same arguments and                                        │
│    pipe in trek_cp2\r. The output should show Starting 391 Shell and the trek                                  │
│    banner.                                                                                                     │
│ 4. Browser: make -C web site serve, then in Chrome and Firefox check:                                          │
│    - crossOriginIsolated === true.                                                                             │
│    - The prompt appears and trek_cp2 runs.                                                                     │
│    - The log panel shows 128 MB.                                                                               │
│    - Two tabs run independently, and reloading resets the disk.                                                │
│ 5. Docs: make docs and open docs/html/index.html. The main page,                                               │
│    per-function @param/@return, and call graphs should render, and the                                         │
│    undocumented-warning list should be reviewed.                                                               │
│ 6. After you push: repeat steps 4 and 5 on the GitHub Pages URL.
