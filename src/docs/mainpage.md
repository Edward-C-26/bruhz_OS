LUX OS {#mainpage}
========

A small RISC-V (RV64) teaching kernel that runs on QEMU's `virt` machine.
It boots in M-mode, drops to S-mode, sets up Sv39 paging, mounts a KTFS
filesystem from a virtio block device, and runs a user-mode shell
(`shell.elf`) that can fork/exec programs from that disk.

## Status {#status}

A summary of `TODO.md` in the repository root, which has the details, the
file and line of each bug, and the order to work in. `#N` is an item's number
from the code review of 2026-12-21.

### Implemented

| Area | What works |
|---|---|
| Kernel | M-mode boot into S-mode, Sv39 paging, threads, processes with `fork`/`exec`/`wait`, the system calls listed below, virtio block and RNG, UART and RTC drivers |
| Shell | Own shell (shell.c) with `help`, `echo`, `cd`, `pwd`, `exit` (the first shell restarts), `<`, `>`, `>>`; programs `ls`, `cat`, `rm`, `touch`, `cp`, `mv`, `ln`, `stat`, `mkdir`, `rmdir` in `/bin` |
| KTFS v2 | Folders, hard and symbolic links, rename, created/modified times, 61-character names, triple-indirect blocks; a file deleted while open stays readable until its last close |
| Tools | `util/ktfs.py` (mkfs, ls, add, cat, rm, mkdir, check), `make disk`, `make fsck` |
| Testing | `make test`, `make test-big`, `make test-regress`; a kernel panic or failed assert fails the test; CI builds and tests every push, plus a Doxygen lint (`make lint`) |
| Web | The OS runs in the browser (QEMU as WebAssembly) on GitHub Pages |
| Fixed bugs | #1 open-file leak in `ktfs_open`; #2 deleting a file that is still open; #3 `make test` missed failed asserts |

### Not implemented yet

**Fixes**, most urgent first:

| Priority | Open items |
|---|---|
| P0: crashes, data loss | #4 `process_exit` frees the wrong process slot; #8 `main.c` discards the vioblk open error; #9 `syswait` does not bounds-check the thread ID; #5 a failed `exec` leaves the process with no memory; #6 system calls trust user pointers; #7 any user-mode fault panics the kernel |
| P1: several programs, out of memory | #10 each open handle has its own inode copy; #14 `sysread`/`syswrite` retry at offset 0; #15 failed allocations not checked; #16 `process_fork` cleanup on failure; #11 file I/O not safe with two processes at once; #13 pipe bugs; new pages are not zeroed |
| P2: edge cases, speed | #12 write-through block cache; `elf_load` checks; a race between lookup and inode read in `ktfs_open`; free-block search skips part of the bitmap; `ktfs_mount` error path leaks the cache; `ktfs_stat("/bin/")` name; orphans left by a crash are not freed at mount |
| P3: cleanup | Enable GitHub Pages; quieter `make run`; stop committing build outputs; dead Makefile parts; rename `trekio`; document old code (shrink the lint baseline) |

**Extensions**, in the suggested order:

| Priority | Planned |
|---|---|
| P1 | Shell features (`wc`, `grep`, `head`, `sort`, `clear`, `sleep`, `date`, `random`, exit codes with `&&` and `\|\|`, scripts, line editing and history, a second shell on UART2); pipes (`a \| b`) |
| P2 | Process features (time slicing, background jobs, `ps`, `kill`, Ctrl-C, copy-on-write `fork`); KTFS v3 (shared in-memory inodes, write-back cache, VFS, `/dev`, `/proc`, `/tmp`, a metadata journal); users and permissions (uid/gid, mode bits, `chmod`, `chown`, `login`) |
| P3 | Networking over virtio-net (`ping`, `nslookup`, a small `http` client, then TCP and sockets); a firewall; a Nix-style package store beside `/bin` |
| Later | A text editor, a graphical display (virtio-gpu) or multi-core support |

## System overview

\dot "LUX OS architecture: user space, trap path, kernel subsystems, drivers and QEMU hardware"
digraph lux {
  graph [rankdir=TB, bgcolor="transparent", compound=true, newrank=true,
         nodesep=0.35, ranksep=0.55, fontname="Helvetica", fontsize=13,
         fontcolor="#e5e7eb", labeljust=l, pad=0.2];
  node  [shape=box, style="rounded,filled", fontname="Helvetica", fontsize=11,
         fontcolor="#f3f4f6", color="#4b5563", fillcolor="#1f2937", penwidth=1.2,
         margin="0.18,0.07"];
  edge  [color="#9ca3af", fontcolor="#d1d5db", fontname="Helvetica", fontsize=9,
         arrowsize=0.7, penwidth=1.1];

  subgraph cluster_user {
    label="User space (U-mode, 0xC0000000 – 0x100000000)";
    style="rounded,dashed"; color="#a78bfa"; fontcolor="#c4b5fd";
    shell  [label="shell.elf\nshell.c", URL="\ref shell.c", fillcolor="#2e1065", color="#a78bfa"];
    progs  [label="Utilities  (src/usr/progs)\nls  cat  cp  mv  rm  ln\nmkdir  rmdir  stat  touch  bigfile", fillcolor="#2e1065", color="#a78bfa"];
    ulib   [label="User library\nio.c  heap.c  string.c  util.c", fillcolor="#2e1065", color="#a78bfa"];
    usys   [label="syscall.S\necall, a7 = number", fillcolor="#2e1065", color="#a78bfa"];
  }

  subgraph cluster_trap {
    label="Trap path (U → S)";
    style="rounded"; color="#f59e0b"; fontcolor="#fcd34d";
    trap   [label="trap.s\nsave trap frame", fillcolor="#451a03", color="#f59e0b"];
    excp   [label="excp.c\nexception dispatch", URL="\ref excp.c", fillcolor="#451a03", color="#f59e0b"];
    sysc   [label="syscall.c\nhandle_syscall()", URL="\ref syscall.c", fillcolor="#451a03", color="#f59e0b"];
  }

  subgraph cluster_kernel {
    label="Kernel core (S-mode)";
    style="rounded"; color="#38bdf8"; fontcolor="#7dd3fc";
    proc   [label="process.c\nfork / exec / wait / fd table", URL="\ref process.c", fillcolor="#082f49", color="#38bdf8"];
    elf    [label="elf.c\nELF loader", URL="\ref elf.c", fillcolor="#082f49", color="#38bdf8"];
    thread [label="thread.c + thrasm.s\nthreads, conditions, locks", URL="\ref thread.c", fillcolor="#082f49", color="#38bdf8"];
    timer  [label="timer.c\nalarms / usleep", URL="\ref timer.c", fillcolor="#082f49", color="#38bdf8"];
    mem    [label="memory.c\nSv39 paging, page alloc", URL="\ref memory.c", fillcolor="#082f49", color="#38bdf8"];
    heap   [label="heap0.c\nkernel heap", URL="\ref heap0.c", fillcolor="#082f49", color="#38bdf8"];
    io     [label="io.c\nuniform I/O endpoints, pipes", URL="\ref io.c", fillcolor="#082f49", color="#38bdf8"];
  }

  subgraph cluster_fs {
    label="Filesystem";
    style="rounded"; color="#34d399"; fontcolor="#6ee7b7";
    fs     [label="fs.h\nfsmount / fsopen / fscreate / ...", URL="\ref fs.h", fillcolor="#022c22", color="#34d399"];
    ktfs   [label="ktfs.c\nKTFS v2: inodes, dirs, links", URL="\ref ktfs.c", fillcolor="#022c22", color="#34d399"];
    cache  [label="cache.c\nblock cache", URL="\ref cache.c", fillcolor="#022c22", color="#34d399"];
  }

  subgraph cluster_dev {
    label="Device layer";
    style="rounded"; color="#f472b6"; fontcolor="#f9a8d4";
    devmgr [label="device.c\ndevice manager (devopen)", URL="\ref device.c", fillcolor="#500724", color="#f472b6"];
    console[label="console.c\nkernel console", URL="\ref console.c", fillcolor="#500724", color="#f472b6"];
    intr   [label="intr.c + plic.c\ninterrupt routing", URL="\ref intr.c", fillcolor="#500724", color="#f472b6"];
    uart   [label="dev/uart.c", URL="\ref uart.c", fillcolor="#500724", color="#f472b6"];
    rtc    [label="dev/rtc.c", URL="\ref rtc.c", fillcolor="#500724", color="#f472b6"];
    virtio [label="dev/virtio.c\nmmio probe", URL="\ref virtio.c", fillcolor="#500724", color="#f472b6"];
    vioblk [label="dev/vioblk.c\nblock device", URL="\ref vioblk.c", fillcolor="#500724", color="#f472b6"];
    viorng [label="dev/viorng.c\nentropy", URL="\ref viorng.c", fillcolor="#500724", color="#f472b6"];
  }

  subgraph cluster_hw {
    label="QEMU virt machine (RV64)";
    style="rounded,filled"; color="#6b7280"; fillcolor="#111827"; fontcolor="#d1d5db";
    node [shape=box3d, style="filled", fillcolor="#374151", color="#9ca3af"];
    h_uart [label="UART0–2\n0x10000000"];
    h_rtc  [label="Goldfish RTC\n0x00101000"];
    h_plic [label="PLIC\n0x0C000000"];
    h_clint[label="CLINT timer\nmtime / stimecmp"];
    h_vio  [label="virtio-mmio 0–7\n0x10001000"];
    h_disk [label="ktfs.raw", shape=cylinder];
    h_ram  [label="RAM\n0x80000000"];
    { rank=same; h_ram; h_clint; h_plic; h_uart; h_rtc; h_vio; h_disk; }
  }

  boot [label="start.s → main.c\nM-mode PMP + delegation → S-mode init", URL="\ref main.c",
        shape=box, style="rounded,filled", fillcolor="#3f3f46", color="#e5e7eb"];

  // User space
  shell -> ulib; progs -> ulib; ulib -> usys;
  shell -> progs [label=" fork/exec", style=dashed];

  // Trap path
  usys -> trap [label=" ecall", color="#f59e0b", penwidth=1.6];
  trap -> excp -> sysc [color="#f59e0b"];

  // Syscall fan-out
  sysc -> proc;
  sysc -> io;
  sysc -> fs;
  sysc -> devmgr;
  sysc -> timer [label=" usleep"];

  // Kernel internals
  proc -> elf; proc -> mem; proc -> thread; proc -> io;
  elf -> io [style=dashed];
  timer -> thread [label=" wake", style=dashed, constraint=false];
  mem -> heap [style=dashed];

  // Filesystem
  fs -> ktfs -> cache -> vioblk;
  ktfs -> rtc [label=" timestamps", style=dashed];

  // Devices
  devmgr -> uart; devmgr -> rtc; devmgr -> viorng; devmgr -> vioblk;
  virtio -> vioblk; virtio -> viorng;
  console -> uart;

  // Hardware
  uart -> h_uart; rtc -> h_rtc; virtio -> h_vio; vioblk -> h_vio;
  h_vio -> h_disk [arrowhead=none, constraint=false];
  intr -> h_plic; timer -> h_clint; mem -> h_ram;
  h_plic -> intr [label=" IRQ", style=dashed, color="#f472b6", constraint=false];

  // Boot
  boot -> console [style=dotted, color="#a1a1aa"];
  boot -> intr    [style=dotted, color="#a1a1aa"];
  boot -> mem     [style=dotted, color="#a1a1aa"];
  boot -> fs      [label=" fsmount", style=dotted, color="#a1a1aa"];
  boot -> proc    [label=" exec shell.elf", style=dotted, color="#a1a1aa"];

  { rank=same; boot; shell; }

  // Layout only: stack kernel above filesystem/devices above hardware
  edge [style=invis, constraint=true];
  io -> fs; heap -> devmgr; timer -> intr;
  cache -> h_vio; viorng -> h_vio; console -> h_uart;
}
\enddot

Solid arrows are calls/dependencies, dashed arrows are indirect use or
interrupts, dotted arrows are the boot sequence. Boxes link to their source.

## Running it

| | Local | Web |
|---|---|---|
| Start | `cd src/sys && make run` (shell on the first pty) or `make shell` (shell on this terminal) | `make -C web serve`, then open <http://localhost:8080>, or the GitHub Pages site |
| QEMU | Native, patched with extra UARTs (`web/qemu/build-native.sh`) | Same patch, compiled to WebAssembly (`web/qemu/build-wasm.sh`) |
| Disk | `src/sys/ktfs.raw`, changes persist | In-memory copy, reset on reload |

At the `LUX OS:/>` prompt, type `help`. Programs are found in the current
directory, then in `/bin` (`ls`, `cat`, `cp`, `mv`, `rm`, `ln`, `mkdir`, `rmdir`,
`stat`, `touch`). The shell has `cd`, `pwd`, `echo`, `exit` and `>`, `>>`, `<`
redirection. `trek_cp2` in `/` runs Super Star Trek.

| Command | Does |
|---|---|
| `make disk` | Rebuild `src/sys/ktfs.raw` from `src/usr/bin` (files created in the OS are lost) |
| `make fsck` | Check `src/sys/ktfs.raw` for consistency |
| `make test` | Boot a fresh disk and run the scripted shell tests in `tests/fs.test` |
| `make test-big` | Write and verify an 18 MB file (KTFS triple-indirect blocks) |
| `make test-regress` | Run `tests/regress.test`: cases for bugs found in review |

## KTFS v2 (ktfs.h)

512-byte blocks: superblock (magic `KTF2`, version 2), block bitmap, inode
table, then data. 64-byte inodes hold size, type flags, link count, created and
modified times, 7 direct pointers, one indirect, two doubly-indirect and one
triply-indirect pointer (files up to about 1 GB). Directories are packed arrays
of 64-byte entries (names up to 61 characters) starting with `.` and `..`.
Symbolic links store their target path as data. `util/ktfs.py` builds, edits and
checks images with the same rules.

## Boot path

1. `start.s` — QEMU jumps to `0x80000000`. M-mode code configures PMP,
   delegates traps, and enters S-mode at `main()`.
2. main.c `main()` — initializes, in order: console (console.c),
   device manager (device.c), interrupts and PLIC (intr.c, plic.c),
   threads (thread.c), virtual memory (memory.c), and processes (process.c).
3. Devices are attached: three UARTs (dev/uart.c), the RTC (dev/rtc.c),
   and eight virtio-mmio slots probed by dev/virtio.c, which attaches
   dev/vioblk.c and dev/viorng.c.
4. `fsmount()` mounts KTFS (ktfs.c, block cache in cache.c), then
   `process_exec()` loads `shell.elf` (elf.c) into user memory and jumps
   to U-mode.
5. User programs enter the kernel through `ecall`: trap.s saves the trap
   frame, excp.c dispatches it, and `handle_syscall()` in syscall.c runs
   the call selected by register `a7`.

## Memory map (conf.h)

| Region | Address | Notes |
|---|---|---|
| RTC | `0x00101000` | goldfish RTC, polled |
| PLIC | `0x0C000000` | 96 sources, 2 contexts (hart 0 M/S) |
| UART0 / UART1 / UART2 | `0x10000000` / `0x10000100` / `0x10000200` | IRQ 10 / 11 / 12; UART0 is the kernel console |
| virtio-mmio 0–7 | `0x10001000` + `n * 0x1000` | IRQ 1–8 |
| RAM | `0x80000000` – `+RAM_SIZE_MB` | Set in src/sys/Makefile (128 MB); start.s PMP allows up to 128 MB |
| User memory | `0xC0000000` – `0x100000000` | `UMEM_START` / `UMEM_END` |

## System calls (scnum.h)

| # | Call | Kernel function |
|---|---|---|
| 0 | exit | `sysexit()` |
| 1 | exec | `sysexec()` |
| 2 | fork | `sysfork()` |
| 3 | wait | `syswait()` |
| 4 | print | `sysprint()` |
| 5 | usleep | `sysusleep()` |
| 10 | devopen | `sysdevopen()` |
| 11 | fsopen | `sysfsopen()` |
| 12 | fscreate | `sysfscreate()` |
| 13 | fsdelete | `sysfsdelete()` |
| 16 | close | `sysclose()` |
| 17 | read | `sysread()` |
| 18 | write | `syswrite()` |
| 19 | ioctl | `sysioctl()` |
| 20 | pipe | `syspipe()` |
| 21 | iodup | `sysiodup()` (dup2 semantics) |
| 22 | fsrename | `sysfsrename()` |
| 23 | fsmkdir | `sysfsmkdir()` |
| 24 | fsrmdir | `sysfsrmdir()` |
| 25 | fschdir | `sysfschdir()` |
| 26 | fsgetcwd | `sysfsgetcwd()` |
| 27 | fsreaddir | `sysfsreaddir()` |
| 28 | fsstat | `sysfsstat()` |
| 29 | fslink | `sysfslink()` |
| 30 | fssymlink | `sysfssymlink()` |
| 31 | fsreadlink | `sysfsreadlink()` |

File-system calls take paths relative to the calling process's current
directory; `make_abs_path()` in syscall.c turns them into absolute paths.

User-side wrappers are declared in src/usr/syscall.h.

## Source layout

- `src/sys/` — kernel; `src/sys/dev/` — device drivers
- `src/usr/` — user library and the shell (`shell.c`); `src/usr/progs/` — file
  programs; `src/usr/bin/` — built programs and prebuilt `trek_cp2`
- `util/ktfs.py` — build, inspect, edit and check KTFS v2 disk images
- `tests/` — scripted shell tests (`tests/run.py`)
- `web/` — browser version (QEMU patch, wasm build, site)
