# Progress {#progress}

This page tracks what is done and what is left to do (it replaces the old
`TODO.md`). There are two lists: **Fixes** (things that are broken now) and
**Extensions** (new features). Each is in priority order; do the fixes in a
priority before moving on. `#N` is the item's number from the code review of
2026-12-21.

| Priority | Meaning |
| --- | --- |
| **P0** | Crashes the kernel or loses data with normal use |
| **P1** | Wrong under load, out of memory or with several programs running |
| **P2** | Edge cases and speed |
| **P3** | Cleanup: no change in behaviour |

**Updating this page:** edit `src/docs/progress.md`. Tick an item by changing
`- [ ]` to `- [X]` in the same commit as the fix, and add it to
[Done](#progress_done). Keep checklists as `-` bullets: Doxygen draws
checkboxes only in bullet lists, not in numbered ones, so steps that must go in
order carry their number in bold (`- [ ] **3.** ...`). Run `make docs` to see
the result.

---

## Fixes {#progress_fixes}

### P0: crashes and data loss (do first, in this order)

- [X] #3 `make test` misses assert failures: `tests/run.py:152` only looks for `PANIC`, so an `ASSERT ... failed` halt shows up as a timeout. Also search for `ASSERT` (do this first so the other fixes are tested properly)
- [X] Regression tests: a 40-command `cat f` loop in `fs.test` (open-file leak, #1); `cp f f` and `cat < a > a` in `tests/regress.test` (`make test-regress`)
- [X] #2 Deleting a file that is still open hit `ASSERT io.c:142` on the next read/write/close (`cp f f`, `cat < a > a`). Fixed: `ktfs_drop_link` keeps an inode that is still open as an orphan (nlink 0), and the last `ktfs_close` frees it (`ktfs_open_node_count`). Still to do: free orphans left by a crash at mount, and have `ktfs.py check` call them orphans instead of leaks
- [X] #4 `process_exit` freed `proctab[proc->tid]` instead of `proctab[proc->idx]`: it could free a live process's slot, and wrote past the 16-entry table when a thread ID was 16 or more. Fixed: it clears `proctab[proc->idx]`, after the main-process check (`src/sys/process.c`)
- [X] #8 `main.c:46` has `result = 1;` right after `open_device("vioblk", ...)`, which discards the error check
- [X] #9 `syswait` passes the user's thread ID to `thread_join`, which indexes `thrtab[tid]` with no bounds check (`src/sys/thread.c:366`)
- [X] #5 A failed `exec` leaves the process with no memory: the address space is freed before `elf_load` (`src/sys/process.c:128`). Load first, or exit on failure. Also close `exeio` after loading
- [X] #6 and #7 together, so a bad program can't take down the kernel:
  - [X] #6 Syscalls trusted user pointers (SUM is always on, `src/sys/memory.c:280`): `_read(fd, <kernel address>, n)` overwrote kernel memory, and an unmapped user page made the kernel fault and panic. Fixed: each process has a table of memory regions (program segments from `elf_load`, a lazy heap and a lazy 8 MB stack, set by `exec`, copied by `fork`). Every syscall that takes a pointer checks it against the regions with `validate_user_range` or `validate_user_string` (`src/sys/memory.c`) and returns `-EFAULT`. Heap and stack pages are mapped (zeroed) on first use: by the U-mode fault handler for the program (`handle_user_page_fault`), and by the syscall itself before the kernel touches a buffer (`fault_in_user_range`, or `prepare_user_range` for small buffers; strings as `validate_user_string` scans them; `_read`/`_write` in 64 KB chunks so only the pages the data reaches use RAM). So the kernel never faults on user memory (any S-mode fault panics again), and running out of memory during a syscall returns `-ENOMEM` (or a short count) instead of panicking. This needed the physical page allocator fixed too (see Done). Tested by `badptr` and `memtest` in `fs.test`
  - [X] #7 Any user-mode fault that was not a heap or stack page used for the first time panicked the whole OS (`src/sys/excp.c`): a store outside the process's regions, a store to code, a bad instruction. Fixed: `handle_umode_exception` prints the cause ("... in U mode: process N killed") and calls `process_exit()`, which closes the files, frees the memory and wakes the parent's `_wait`. Kernel-mode faults still panic, and so does a fault in the main process (the shell), which has nothing to return to. Tested by `crash` in `fs.test` (store to code, load/store outside memory, store to the kernel, jumps into the heap and data, illegal instruction, `ebreak`, and a stack overflow 20 times to show the memory is freed)

### P1: several programs, out of memory

- [X] #10 Two handles on the same file kept separate inode copies, and separate seekio `end` values. One grew the file, the other wrote the old inode back: data lost, blocks leaked. Fixed: open handles share one in-memory inode per inode number (`struct ktfs_node` in `src/sys/ktfs.c`, with a reference count and a lock); each `ktfs_file` keeps only its position. While an inode is open its node is the authoritative copy: `ktfs_read_inode` returns it and `ktfs_write_inode` updates it before writing to disk, so a link, delete or rename done while the file is open keeps its link count (the old `ktfs_sync_nlink` is gone). `ktfs_open_node_count` is the node's reference count, and the last close frees an orphan. `seekio` no longer keeps `end`: it asks the file each time, so a handle opened before the file grew sees the new size, and a write that another handle already covered does not try to shrink the file. Tested by `sharefile` in `fs.test` (handles opened before a write, a stale write at offset 0, alternating appends, link/delete/rename while open, a child appending, 8 handles closed in mixed order; `ktfs.py check` finds nothing leaked)
- [ ] #14 `sysread`/`syswrite` retry a failed call as `readat`/`writeat` at offset 0, which can overwrite the start of a file (`src/sys/syscall.c:487`, `:555`). They also turn every error into `-EINVAL`
- [ ] #15 Out of memory: `alloc_and_map_range` doesn't check for a failed allocation and maps onto physical address 0 (`src/sys/memory.c:517`); unchecked `kmalloc` in `create_cache`, `create_memory_io`, `process_fork` and the vioblk bounce buffer; vioblk leaks the bounce buffer on an I/O error (`src/sys/dev/vioblk.c:443`)
- [ ] #16 `process_fork` cleanup: if cloning the address space fails, the child thread has already been started with no process, and it waits on a condition variable on the parent's stack; the child reads the parent's trap frame in place, which only works without preemption. Do everything that can fail before `thread_spawn`
- [ ] #17 Every process that exits or is killed leaks its page tables: `discard_active_mspace` → `reset_active_mspace` → `unmap_and_free_range` frees only the leaf pages, never the L1/L0 tables for user memory or the root table `clone_active_mspace` made (`src/sys/memory.c`). That is a few pages per fork (more for a big heap or stack). Free them when the memory space is discarded
- [ ] #11 File I/O isn't safe with two processes at once: `readat`/`writeat` take only the inode's lock (handles on the same file are serialized since #10, different files are not), the cache returns `-EINVAL` for a block already in use and doesn't reserve a slot before reading on a miss, and `vioblk` has one request structure with no lock
- [X] #13 Pipes: `rio_read` used `offsetof(struct pipe, wio)` instead of `rio`; it returned -1 instead of 0 at end of file, dropped buffered data when the writer closed, blocked until the whole buffer was full, and close never woke a waiting reader or writer (needed before shell pipes, see Extensions). Fixed (`src/sys/io.c`): `rio_read` finds the pipe from `rio` (the old offset made `rbuf_getc` read a garbage buffer pointer, so any read from a pipe panicked the kernel), waits only while the pipe is empty and the writer is open, returns the bytes there (up to the buffer size), and returns 0 once the pipe is empty and the writer closed, so bytes written before the close are still read. `wio_close` and `rio_close` broadcast the other end's condition, so a blocked reader sees end of file and a blocked writer gets `-EPIPE` (or the count written so far). Also: `_pipe` with both fds negative always failed with `-EBADFD`, since both searches picked the same (last) free fd; `syspipe` now takes the lowest free fd, a different one for the read end, and writes the fds back only once the pipe exists. `create_pipe` returns `-ENOMEM` instead of using a NULL buffer page. A write after the reader closed still reaches user code as `-EINVAL`, not `-EPIPE` (#14). Tested by `pipetest` in `fs.test`
- [ ] ELF segment pages are not fully zeroed (padding before the segment start and after its end), so a program can see an earlier process's data. Lazy heap and stack pages are zeroed since #6

### P2: edge cases and speed

- [ ] #12 The cache is write-through: every dirty release writes to disk right away (`src/sys/cache.c:133`), so `cache_flush` does almost nothing and growing a file is slow. Write back on eviction or flush instead
- [ ] `elf_load`: check `p_filesz <= p_memsz`; reject an entry point outside user memory instead of only warning
- [X] `ktfs_open` released the global lock between lookup and reading the inode (a delete could land in between). Fixed with #10: it holds the lock until the handle holds its node
- [ ] `ktfs_find_free_block` gives up on the rest of a bitmap block when it hits a free metadata bit
- [ ] `ktfs_mount` error path sets `ktfs_cache = NULL` without freeing the cache
- [ ] `ktfs_stat("/bin/")` returns the name `"/"`
- [ ] Orphan inodes left by a crash (open and deleted when the power went) are not freed at mount, and `ktfs.py check` reports them as leaks (follow-up to #2)
- [ ] #18 A fault in the shell still panics the kernel: `main.c` runs the shell as process 0 (`process_exec` in the main process), and `process_exit` panics for process 0, so #7's kill path cannot be used for it. Start an init process that runs the shell as its child (and restarts it), so the shell can be killed like any other program

### P3: cleanup

- [ ] Turn on GitHub Pages for the repo (Settings, Pages, Source: GitHub Actions); the deploy job fails with 404 until then
- [ ] `make run` floods the terminal with QEMU interrupt logs: `-d guest_errors,int` in `src/sys/Makefile:151`. Drop `int` or add `-D qemu.log`
- [ ] Stop committing build outputs (`kernel.elf`, `ktfs.raw`, `src/usr/bin/*.elf`, Doom files) and `.DS_Store`; fix the stale `src/kernel/kernel.elf` entry in `.gitignore`
- [ ] Remove dead Makefile parts: `T_OBJS` and `kernel_test.elf` in `src/sys/Makefile`; targets for missing sources (`sysArg_test.c`, `testing.c`) in `src/usr/Makefile`
- [ ] Rename `trekio` in `main.c` (it is the shell's terminal now)
- [ ] Document old code to shrink `.github/doxygen-baseline.txt` (run `make lint`, then `util/doc-lint.sh --update`). Every `.c` file is done (1079 warnings down to 476, none in `.c` files); what is left is in the headers, mostly `dev/virtio.h` (146), `riscv.h` (53), `ktfs.h` (44), `trap.h` and `conf.h` (37 each)
- [ ] The Makefiles do not track header dependencies: after changing a header (for example `struct process` in `process.h`) the objects that include it are not rebuilt, and the kernel can run with mismatched structs. Add `-MMD -MP` and include the `.d` files (until then, `make -C src/sys clean` after a header change)

---

## Extensions {#progress_extensions}

Suggested order once the P0 and P1 fixes are done: shell features and pipes,
then the file system (shared inodes, write-back cache, VFS, `/dev`), users and
permissions, networking up to `ping` and then TCP, and the firewall last.

### P1: small shell features

- [ ] `wc`, then the other filter programs `grep`, `head`, `sort`
- [ ] `clear` and `sleep N`
- [ ] `date` (RTC) and `random` (RNG)
- [ ] Exit codes, `$?`, `&&` and `||`
- [ ] `sh file` to run a script
- [ ] Line editing and command history
- [ ] A second shell on UART2 (local only)

### P1: pipes (a | b)

Today `|` is just a word: `echo word | temp.txt` prints `word | temp.txt`,
because the shell parser (`src/usr/shell.c:147`) only handles `>`, `>>` and
`<`. The kernel already has `_pipe`. Until there are filter programs,
`a | b` gives about the same as `a > tmp` then `b < tmp`.

- [X] Fix the kernel pipe bugs first (Fix #13), or `echo hi | cat` hangs or prints nothing
- [ ] Shell: split the line at `|`, call `_pipe`, fork each side, `dup` the write end onto fd 1 on the left and the read end onto fd 0 on the right, close the unused ends everywhere (or the reader never sees end of file), wait for both
- [ ] Test: `echo hi | cat`, `ls /bin | wc`, a pipe whose writer exits before the reader starts

### P2: real-OS process features

- [ ] Time slicing, so busy programs share the CPU (needs Fix #16 first)
- [ ] Background jobs with `&`, plus `jobs` and `wait`
- [ ] `ps` and `kill`
- [ ] Ctrl-C to stop the running program
- [ ] Copy-on-write `fork`

### P2: file system (KTFS v3)

Builds on KTFS v2. Steps 1 and 2 are the P1 fixes #10 and #12; do those
first, since everything below assumes one in-memory inode per file and a
write-back cache.

- [X] **1.** Shared in-memory inode table with reference counts (Fix #10): open handles point at it and keep only their position; the orphan count from Fix #2 becomes its reference count
- [ ] **2.** Write-back block cache (Fix #12) and a `sync` command; flush on exit and shutdown
- [ ] **3.** Speed: a free-block and free-inode hint in the superblock (no full bitmap scan), and read-ahead of the next block on sequential reads
- [ ] **4.** VFS layer: a mount table and a `struct fs_ops` (lookup, open, readdir, stat, create, unlink...), so `fsopen` etc. call through it instead of straight into `ktfs_*`
- [ ] **5.** `devfs` at `/dev`: `/dev/uart1`, `/dev/rng`, `/dev/null`, opened like files (`cat /dev/rng`, `echo hi > /dev/uart2`)
- [ ] **6.** `procfs` at `/proc`: `/proc/<pid>/status`, `/proc/meminfo`, which `ps` can read instead of a new syscall
- [ ] **7.** `tmpfs` at `/tmp`: files kept in memory, gone at reboot
- [ ] **8.** Crash safety: a write-ahead journal for metadata (inode, bitmap, directory blocks); replay it at mount. Add `ktfs.py check --repair`
- [ ] **9.** Owners and permissions in the inode (uid, gid, mode bits); the checks and commands are under "Users and permissions" below
- [ ] **10.** Tests for each step in `tests/fs.test`, plus a power-cut test: kill QEMU halfway through writes and check the disk with `make fsck`

### P2: users and permissions (Unix-style)

Needs Fix #6 first: while a program can write kernel memory it can also
change its own uid, so permissions would mean nothing.

- [ ] **1.** Each process has a uid and gid; `fork` copies them, `exec` keeps them. uid 0 is root
- [ ] **2.** Syscalls `_getuid`, `_setuid` (root only), and a `whoami` program
- [ ] **3.** Inode fields: owner uid, gid and mode bits (`rwxr-xr-x`), set at create from the process; `ktfs.py` and `make fsck` learn the new fields (format version bump)
- [ ] **4.** Permission checks in the kernel, not in the filesystem: `open` (read/write), `exec` (x bit), creating or deleting in a folder (w on the folder), `cd` (x on the folder); root skips them
- [ ] **5.** `chmod` and `chown` (root only), and `ls -l` showing mode, owner and size
- [ ] **6.** `/etc/passwd` (name, uid, gid, home, shell) and `/etc/group` on the default disk, made by `make disk`
- [ ] **7.** `login` program: asks for a name and password, checks a hashed password in `/etc/shadow`, then `setuid` and runs the user's shell in their home folder. The first shell becomes `login`
- [ ] **8.** Standard layout on the default disk: `/bin`, `/etc`, `/home/<user>`, `/tmp` (world-writable), `/dev`
- [ ] **9.** Tests: a normal user can't read a `600` file, write into `/bin` or run a file without x; root can

### P3: internet in the shell (virtio-net)

Goal: `ping`, `nslookup` and a small `http` client in the shell. Local QEMU
only at first: the Web OS (QEMU in WebAssembly) has no network backend.
QEMU's user-mode network gives the guest a NAT with a gateway at 10.0.2.2, DNS
at 10.0.2.3 and the address 10.0.2.15, so no host setup is needed.

- [ ] **1.** QEMU: add `-netdev user,id=net0 -device virtio-net-device,netdev=net0` to `QEMUOPTS` in `src/sys/Makefile` and `tests/run.py`
- [ ] **2.** Driver `src/sys/dev/vionet.c`: virtio feature negotiation (read the MAC), receive and transmit virtqueues, keep receive buffers posted, interrupt handler; expose it as an io device that reads and writes whole Ethernet frames
- [ ] **3.** Ethernet and ARP: parse frames, answer ARP requests, resolve the gateway's MAC with a small ARP cache
- [ ] **4.** IPv4 and ICMP: headers and checksums, echo request/reply; first milestone is `ping 10.0.2.2`
- [ ] **5.** UDP, then DNS: a resolver that asks 10.0.2.3; `nslookup example.com`. Use the fixed address 10.0.2.15 first, DHCP later
- [ ] **6.** TCP: connection states (SYN, ESTABLISHED, FIN), sequence numbers, retransmit timer (uses the alarm timers), a small receive window. Alternative: port lwIP instead of writing TCP by hand
- [ ] **7.** Socket syscalls: `_socket`, `_connect`, `_bind`/`_listen`/`_accept` later; each socket is an fd, so `_read`, `_write` and `_close` work on it (and it can be redirected)
- [ ] **8.** Shell programs: `ping`, `nslookup`, `http host path` (plain HTTP GET; HTTPS needs TLS, out of scope)
- [ ] **9.** Tests: `ping 10.0.2.2` in a test script; `http` against a `python3 -m http.server` on the host, reached at 10.0.2.2:8000
- [ ] **10.** Later: DHCP client, a tiny server (`httpd` with `hostfwd` so the host can open it in a browser), networking in the Web OS through a WebSocket relay

### P3: firewall

Needs the network stack above (at least IPv4, step 4; ports need UDP/TCP).
Build the hooks in from the start: `ip_input()` and `ip_output()` each call
`fw_check(pkt, direction)`, so the firewall never changes the stack.

- [ ] **1.** Stateless packet filter: an ordered rule list (direction, protocol, address/mask, port range, allow/drop), first match wins, then a default policy; a drop counter per rule
- [ ] **2.** `fw` shell command: `fw add in drop tcp 23`, `fw list`, `fw del 2`, `fw policy in drop`, through a syscall or a `/proc/firewall` file (root only once users exist)
- [ ] **3.** Stateful firewall: a connection table (addresses, ports, protocol, TCP state) filled by outgoing packets; with `fw policy in drop`, replies to our own connections still get in. Entries expire on a timer
- [ ] **4.** Logging: `fw add ... log` prints dropped packets to the kernel console
- [ ] **5.** Tests: block ICMP and check `ping` fails; block incoming TCP and check `http` (outgoing) still works only with the stateful table
- [ ] **6.** Later, if ever useful: per-program rules (only `http` may connect), NAT/forwarding between two network cards

### P3: package store (Nix-style, added alongside /bin)

An add-on, not a rewrite: `/bin`, `make disk` and the existing programs stay
as they are. Extra programs (or newer versions of `/bin` ones) are installed
read-only in folders named by a hash of their contents, and a profile of
symlinks picks which ones are active. Versions sit side by side, and an
install can be rolled back. With no packages installed the OS behaves exactly
as today. Uses what KTFS v2 already has (folders, long names, symlinks).

- [ ] **1.** Store layout: `/store/<hash>-<name>/bin/<name>` (hash of the file, e.g. the first 12 hex digits of SHA-256); `ktfs.py add --store` can put packages there when building a disk
- [ ] **2.** Profiles: `/profiles/1`, `/profiles/2`, ... each a folder of symlinks into the store, and `/pkg` a symlink to the current one (profile 0 is empty: plain `/bin` only)
- [ ] **3.** Shell lookup: try `/pkg/bin/<name>` first, then `/bin/<name>` as today (`src/usr/shell.c:222`), so a package can add a new program or override one in `/bin`; `help` lists both
- [ ] **4.** Read-only store: a read-only flag in the inode (or a read-only mount once the VFS exists), so nothing in `/store` can change after install
- [ ] **5.** `pkg` program: `pkg list`, `pkg install <file>` (copy into the store, make a new profile from the current one plus the new link, switch `/pkg`), `pkg remove <name>`, `pkg rollback` (switch `/pkg` back to the previous profile), `pkg gc` (delete store folders no profile uses)
- [ ] **6.** Tests: install a new program and run it; install a second `cat`, check it is used over `/bin/cat`; roll back and check `/bin/cat` is used again; `/bin` is unchanged throughout
- [ ] **7.** Not planned: recipes that build packages from source and track dependencies (full Nix), or moving `/bin` itself into the store

### Big projects (pick one later)

- [ ] A text editor
- [ ] A graphical display (virtio-gpu)
- [ ] Multi-core support (the PLIC claim/complete is hardwired to hart 0)

---

## Done {#progress_done}

| Area | What works |
| --- | --- |
| Kernel | M-mode boot into S-mode, Sv39 paging, threads, processes with `fork`/`exec`/`wait`, the system calls listed on the \ref mainpage "main page", virtio block and RNG, UART and RTC drivers |
| Shell | Own shell (`src/usr/shell.c`) with `help`, `echo`, `cd`, `pwd`, `exit` (the first shell restarts), `<`, `>`, `>>`; programs `ls`, `cat`, `rm`, `touch`, `cp`, `mv`, `ln`, `stat`, `mkdir`, `rmdir` in `/bin` |
| KTFS v2 | Folders, hard and symbolic links, rename, created/modified times, 61-character names, triple-indirect blocks, inode count and disk size chosen by mkfs, format version in the superblock; a file deleted while open stays readable until its last close; several handles on one file share one in-memory inode |
| Tools | `util/ktfs.py` (mkfs, ls, add, cat, rm, mkdir, check), `make disk`, `make fsck` |
| Testing | `make test`, `make test-big`, `make test-regress`; a kernel panic or failed assert fails the test; CI builds and tests every push (`fs.test`, `big.test`), plus a Doxygen lint (`make lint`) |
| Web | The OS runs in the browser (QEMU as WebAssembly) on GitHub Pages, with these Doxygen docs (`make docs`) |
| Fixed bugs | #1 open-file leak in `ktfs_open` (refcount starts at 0); #2 deleting a file that is still open (orphan inodes freed at the last close); #3 `make test` missed failed asserts; #4 `process_exit` freed the wrong process slot; #6 system calls trusted user pointers (they now return `-EFAULT`); #7 a fault in a user program panicked the kernel (it now kills the process); #10 two handles on one file kept separate inode copies and lost data (they share one inode now); #13 pipes (reading one panicked the kernel, no end of file, no wake-up on close, `_pipe` could not choose fds); the user library's `iowrite` sent the start of the buffer again after a short write; `kfree(NULL)` panicked (it is a no-op now, so `kfree(kmalloc(0))` works); `ktfs_open` could race a delete between lookup and reading the inode; the physical page allocator never merged freed pages (its free list was sorted by size, so after a process freed many pages every allocation and free scanned thousands of one-page chunks), and `free_phys_page_count` had its loop condition inverted; `FIXME` comments removed from finished code |
