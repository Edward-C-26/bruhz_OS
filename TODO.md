# TODO

Two lists: **Fixes** (things that are broken now) and **Extensions** (new
features). Each is in priority order; do the fixes in a priority before moving
on. `#N` is the item's number from the code review of 2026-12-21.

| Priority | Meaning |
|---|---|
| **P0** | Crashes the kernel or loses data with normal use |
| **P1** | Wrong under load, out of memory or with several programs running |
| **P2** | Edge cases and speed |
| **P3** | Cleanup: no change in behaviour |

---

## Fixes

### P0: crashes and data loss (do first, in this order)

- [ ] #3 `make test` misses assert failures: `tests/run.py:152` only looks for `PANIC`, so an `ASSERT ... failed` halt shows up as a timeout. Also search for `ASSERT` (do this first so the other fixes are tested properly)
- [ ] Regression tests: `cp f f`, and a 40-command `cat f` loop (open-file leak, #1)
- [ ] #2 Deleting a file that is still open hits `ASSERT io.c:218` on the next read/write/close (`cp f f`, `cat < a > a`). `ktfs_release_inode` sets the handle's `intf` to NULL while the seekable wrapper still points at it (`src/sys/ktfs.c:1416`). Fix: keep the inode alive until the last close (see #10), or return `-EBADF` instead of asserting
- [ ] #4 `process_exit` frees `proctab[proc->tid]` instead of `proctab[proc->idx]`: it can free a live process's slot, and writes past the 16-entry table when a thread ID is 16 or more (`src/sys/process.c:302`)
- [ ] #8 `main.c:46` has `result = 1;` right after `open_device("vioblk", ...)`, which discards the error check
- [ ] #9 `syswait` passes the user's thread ID to `thread_join`, which indexes `thrtab[tid]` with no bounds check (`src/sys/thread.c:366`)
- [ ] #5 A failed `exec` leaves the process with no memory: the address space is freed before `elf_load` (`src/sys/process.c:128`). Load first, or exit on failure. Also close `exeio` after loading
- [ ] #6 and #7 together, so a bad program can't take down the kernel:
  - [ ] #6 Syscalls trust user pointers (SUM is always on, `src/sys/memory.c:280`): `_read(fd, <kernel address>, n)` overwrites kernel memory, and an unmapped user page makes the kernel fault and panic. Add a `validate_user_range(ptr, len, writable)` check to each syscall
  - [ ] #7 Any user-mode fault except a store page fault panics the whole OS (`src/sys/excp.c:105`). Print the cause and call `process_exit()` instead; keep the panic for kernel-mode faults

### P1: several programs, out of memory

- [ ] #10 Two handles on the same file keep separate inode copies, and separate seekio `end` values. One grows the file, the other writes the old inode back: data lost, blocks leaked. Use one shared in-memory inode per inode number (also fixes #2)
- [ ] #14 `sysread`/`syswrite` retry a failed call as `readat`/`writeat` at offset 0, which can overwrite the start of a file (`src/sys/syscall.c:487`, `:555`). They also turn every error into `-EINVAL`
- [ ] #15 Out of memory: `alloc_and_map_range` doesn't check for a failed allocation and maps onto physical address 0 (`src/sys/memory.c:517`); unchecked `kmalloc` in `create_cache`, `create_memory_io`, `process_fork` and the vioblk bounce buffer; vioblk leaks the bounce buffer on an I/O error (`src/sys/dev/vioblk.c:443`)
- [ ] #16 `process_fork` cleanup: if cloning the address space fails, the child thread has already been started with no process, and it waits on a condition variable on the parent's stack; the child reads the parent's trap frame in place, which only works without preemption. Do everything that can fail before `thread_spawn`
- [ ] #11 File I/O isn't safe with two processes at once: `readat`/`writeat` take only the per-file lock, the cache returns `-EINVAL` for a block already in use and doesn't reserve a slot before reading on a miss, and `vioblk` has one request structure with no lock
- [ ] #13 Pipes: `rio_read` uses `offsetof(struct pipe, wio)` instead of `rio` (`src/sys/io.c:627`); it returns -1 instead of 0 at end of file, drops buffered data when the writer closes, blocks until the whole buffer is full, and close never wakes a waiting reader or writer (needed before shell pipes, see Extensions)
- [ ] New pages are not zeroed (lazy page faults, ELF padding), so a program can see an earlier process's data

### P2: edge cases and speed

- [ ] #12 The cache is write-through: every dirty release writes to disk right away (`src/sys/cache.c:133`), so `cache_flush` does almost nothing and growing a file is slow. Write back on eviction or flush instead
- [ ] `elf_load`: check `p_filesz <= p_memsz`; reject an entry point outside user memory instead of only warning
- [ ] `ktfs_open` releases the global lock between lookup and reading the inode (a delete can land in between)
- [ ] `ktfs_find_free_block` gives up on the rest of a bitmap block when it hits a free metadata bit
- [ ] `ktfs_mount` error path sets `ktfs_cache = NULL` without freeing the cache
- [ ] `ktfs_stat("/bin/")` returns the name `"/"`

### P3: cleanup

- [ ] Turn on GitHub Pages for the repo (Settings, Pages, Source: GitHub Actions); the deploy job fails with 404 until then
- [ ] `make run` floods the terminal with QEMU interrupt logs: `-d guest_errors,int` in `src/sys/Makefile:151`. Drop `int` or add `-D qemu.log`
- [ ] Stop committing build outputs (`kernel.elf`, `ktfs.raw`, `src/usr/bin/*.elf`, Doom files) and `.DS_Store`; fix the stale `src/kernel/kernel.elf` entry in `.gitignore`
- [ ] Remove dead Makefile parts: `T_OBJS` and `kernel_test.elf` in `src/sys/Makefile`; targets for missing sources (`sysArg_test.c`, `testing.c`) in `src/usr/Makefile`
- [ ] Rename `trekio` in `main.c` (it is the shell's terminal now)
- [ ] Document old code to shrink `.github/doxygen-baseline.txt` (run `make lint`, then `util/doc-lint.sh --update`)

---

## Extensions

### P1: small shell features

- [ ] `wc`, then the other filter programs `grep`, `head`, `sort`
- [ ] `clear` and `sleep N`
- [ ] `date` (RTC) and `random` (RNG)
- [ ] Exit codes, `$?`, `&&` and `||`
- [ ] `sh file` to run a script
- [ ] Line editing and command history
- [ ] A second shell on UART2 (local only)

### P1: pipes (`a | b`)

Today `|` is just a word: `echo word | temp.txt` prints `word | temp.txt`,
because the shell parser (`src/usr/shell.c:147`) only handles `>`, `>>` and
`<`. The kernel already has `_pipe`. Until there are filter programs,
`a | b` gives about the same as `a > tmp` then `b < tmp`.

- [ ] Fix the kernel pipe bugs first (Fix #13), or `echo hi | cat` hangs or prints nothing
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

1. [ ] Shared in-memory inode table with reference counts (Fix #10): open handles point at it and keep only their position; a deleted file is freed at the last close (Fix #2)
2. [ ] Write-back block cache (Fix #12) and a `sync` command; flush on exit and shutdown
3. [ ] Speed: a free-block and free-inode hint in the superblock (no full bitmap scan), and read-ahead of the next block on sequential reads
4. [ ] VFS layer: a mount table and a `struct fs_ops` (lookup, open, readdir, stat, create, unlink...), so `fsopen` etc. call through it instead of straight into `ktfs_*`
5. [ ] `devfs` at `/dev`: `/dev/uart1`, `/dev/rng`, `/dev/null`, opened like files (`cat /dev/rng`, `echo hi > /dev/uart2`)
6. [ ] `procfs` at `/proc`: `/proc/<pid>/status`, `/proc/meminfo`, which `ps` can read instead of a new syscall
7. [ ] `tmpfs` at `/tmp`: files kept in memory, gone at reboot
8. [ ] Crash safety: a write-ahead journal for metadata (inode, bitmap, directory blocks); replay it at mount. Add `ktfs.py check --repair`
9. [ ] Owners and permissions (uid, gid, mode bits in the inode; `chmod`, `chown`); needs users (see Big projects)
10. [ ] Tests for each step in `tests/fs.test`, plus a power-cut test: kill QEMU halfway through writes and check the disk with `make fsck`

### P3: internet in the shell (virtio-net)

Goal: `ping`, `nslookup` and a small `http` client in the shell. Local QEMU
only at first: the Web OS (QEMU in WebAssembly) has no network backend.
QEMU's user-mode network gives the guest a NAT with a gateway at 10.0.2.2, DNS
at 10.0.2.3 and the address 10.0.2.15, so no host setup is needed.

1. [ ] QEMU: add `-netdev user,id=net0 -device virtio-net-device,netdev=net0` to `QEMUOPTS` in `src/sys/Makefile` and `tests/run.py`
2. [ ] Driver `src/sys/dev/vionet.c`: virtio feature negotiation (read the MAC), receive and transmit virtqueues, keep receive buffers posted, interrupt handler; expose it as an io device that reads and writes whole Ethernet frames
3. [ ] Ethernet and ARP: parse frames, answer ARP requests, resolve the gateway's MAC with a small ARP cache
4. [ ] IPv4 and ICMP: headers and checksums, echo request/reply; first milestone is `ping 10.0.2.2`
5. [ ] UDP, then DNS: a resolver that asks 10.0.2.3; `nslookup example.com`. Use the fixed address 10.0.2.15 first, DHCP later
6. [ ] TCP: connection states (SYN, ESTABLISHED, FIN), sequence numbers, retransmit timer (uses the alarm timers), a small receive window. Alternative: port lwIP instead of writing TCP by hand
7. [ ] Socket syscalls: `_socket`, `_connect`, `_bind`/`_listen`/`_accept` later; each socket is an fd, so `_read`, `_write` and `_close` work on it (and it can be redirected)
8. [ ] Shell programs: `ping`, `nslookup`, `http host path` (plain HTTP GET; HTTPS needs TLS, out of scope)
9. [ ] Tests: `ping 10.0.2.2` in a test script; `http` against a `python3 -m http.server` on the host, reached at 10.0.2.2:8000
10. [ ] Later: DHCP client, a tiny server (`httpd` with `hostfwd` so the host can open it in a browser), networking in the Web OS through a WebSocket relay

### Big projects (pick one later)

- [ ] A text editor
- [ ] A graphical display (virtio-gpu)
- [ ] Multi-core support (the PLIC claim/complete is hardwired to hart 0)
- [ ] Users and logins (needed for file permissions)

---

## Done

- Fixes: #1 open-file leak in `ktfs_open` (refcount starts at 0); `FIXME` comments removed from finished code
- Foundations: own shell `src/usr/shell.c`; `make disk`; `make test`; `exit` in the first shell restarts it
- Shell: `help`, `echo`, `ls`, `cat`, `rm`, `touch`, `cp`, `mv`, `ln`, `stat`, `cd`, `pwd`, `<`, `>`, `>>`
- KTFS v2: `util/ktfs.py` (mkfs, ls, add, cat, rm, mkdir, check), inode count and disk size chosen by mkfs, format version in the superblock, 61-character names, created/modified times, files/folders/symlinks, subdirectories, rename, hard and symbolic links, triple-indirect blocks, `make fsck`, tests
- Web OS in the browser (QEMU as WebAssembly) on GitHub Pages, Doxygen docs (`make docs`)
- CI on every push: build, `fs.test`, `big.test`, Doxygen lint (`make lint`)
