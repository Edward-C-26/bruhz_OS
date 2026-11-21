LUMON OS {#mainpage}
========

A small RISC-V (RV64) teaching kernel that runs on QEMU's `virt` machine.
It boots in M-mode, drops to S-mode, sets up Sv39 paging, mounts a KTFS
filesystem from a virtio block device, and runs a user-mode shell
(`shell.elf`) that can fork/exec programs from that disk.

## Running it

| | Local | Web |
|---|---|---|
| Start | `cd src/sys && make run` (shell on the first pty) or `make shell` (shell on this terminal) | `make -C web serve`, then open <http://localhost:8080>, or the GitHub Pages site |
| QEMU | Native, patched with extra UARTs (`web/qemu/build-native.sh`) | Same patch, compiled to WebAssembly (`web/qemu/build-wasm.sh`) |
| Disk | `src/sys/ktfs.raw`, changes persist | In-memory copy, reset on reload |

At the `LUMON OS>` prompt, type a file name from the disk to run it,
e.g. `trek_cp2`.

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

User-side wrappers are declared in src/usr/syscall.h.

## Source layout

- `src/sys/` — kernel; `src/sys/dev/` — device drivers
- `src/usr/` — user library and programs; `src/usr/bin/` — prebuilt programs
- `src/util/fs/` — `mkfs_ktfs` to build disk images
- `web/` — browser version (QEMU patch, wasm build, site)
