#!/usr/bin/env python3
"""run.py - boot LUX OS headless and run a scripted shell session.

Usage: tests/run.py [--qemu PATH] [--size 16M] TEST_FILE...

For each test file a fresh KTFS image is built in a temporary directory (shell,
trek and the /bin programs, like `make disk`), the kernel is booted with the
shell on stdin/stdout, and the script is typed in one command at a time,
waiting for the shell prompt after each one. Afterwards the kernel console must
not contain a PANIC or failed ASSERT and `ktfs.py check` must find the image clean.

Test file format:
  # comment
  $ command                 type command, wait for the next shell prompt
  $ command  ;; until TEXT  type command, wait until TEXT appears instead
  | text                    text must appear in the previous command's output
  ~ text                    text must NOT appear in the previous command's output
"""

import argparse
import os
import re
import select
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KERNEL = os.path.join(ROOT, "src/sys/kernel.elf")
USR_BIN = os.path.join(ROOT, "src/usr/bin")
KTFS = os.path.join(ROOT, "util/ktfs.py")
BIN_PROGS = [
    "ls",
    "cat",
    "cp",
    "mkdir",
    "rmdir",
    "rm",
    "touch",
    "mv",
    "ln",
    "stat",
    "bigfile",
    "badptr",
    "memtest",
    "crash",
    "sharefile",
    "pipetest",
]
PROMPT = re.compile(rb"LUX OS:[^\r\n>]*> $")
# panic() and assert() print "PANIC file:line: ..." / "ASSERT file:line: failed (...)"
# (klprintf in src/sys/console.c), then halt.
KERNEL_HALT = re.compile(r"^(PANIC|ASSERT) \S+:\d+:", re.M)
BOOT_TIMEOUT = 30
COMMAND_TIMEOUT = 120


def parse(path):
    """Return a list of steps: (command, until-text or None, [expected], [unexpected], line)."""
    steps = []
    with open(path) as f:
        for n, raw in enumerate(f, 1):
            line = raw.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            if line.startswith("$ "):
                cmd, _, until = line[2:].partition(";;")
                until = until.strip()
                if until and not until.startswith("until "):
                    raise SystemExit("%s:%d: expected ';; until TEXT'" % (path, n))
                steps.append((cmd.strip(), until[6:] if until else None, [], [], n))
            elif line.startswith("| ") or line.startswith("~ "):
                if not steps:
                    raise SystemExit(
                        "%s:%d: expectation before any command" % (path, n)
                    )
                steps[-1][2 if line[0] == "|" else 3].append(line[2:])
            else:
                raise SystemExit("%s:%d: cannot parse %r" % (path, n, line))
    return steps


class Guest:
    """A running QEMU whose UART1 is connected to pipes."""

    def __init__(self, qemu, image, console_log):
        self.proc = subprocess.Popen(
            [
                qemu,
                "-global",
                "virtio-mmio.force-legacy=false",
                "-machine",
                "virt",
                "-bios",
                "none",
                "-nographic",
                "-m",
                "128M",
                "-object",
                "rng-random,filename=/dev/urandom,id=rng0",
                "-device",
                "virtio-rng-device,rng=rng0",
                "-drive",
                "file=%s,id=blk0,if=none,format=raw" % image,
                "-device",
                "virtio-blk-device,drive=blk0",
                "-monitor",
                "none",
                "-serial",
                "file:" + console_log,
                "-serial",
                "stdio",
                "-serial",
                "null",
                "-kernel",
                KERNEL,
            ],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        self.buf = b""

    def read_until(self, test, timeout):
        """Read output until test(buffer) is true; return everything read."""
        end = time.time() + timeout
        while not test(self.buf):
            left = end - time.time()
            if left <= 0 or self.proc.poll() is not None:
                return None
            ready, _, _ = select.select([self.proc.stdout], [], [], min(left, 0.5))
            if ready:
                chunk = os.read(self.proc.stdout.fileno(), 4096)
                if not chunk:
                    return None
                self.buf += chunk
        out, self.buf = self.buf, b""
        return out

    def send(self, text):
        # type slowly enough for the UART's small receive buffer
        for ch in (text + "\r").encode():
            self.proc.stdin.write(bytes([ch]))
            self.proc.stdin.flush()
            time.sleep(0.002)

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                self.proc.kill()


def build_image(path, size):
    files = ["%s/shell.elf:/shell.elf" % USR_BIN, "%s/trek_cp2:/trek_cp2" % USR_BIN]
    files += ["%s/%s.elf:/bin/%s" % (USR_BIN, p, p) for p in BIN_PROGS]
    subprocess.run(
        [sys.executable, KTFS, "mkfs", "-o", path, "--size", size] + files,
        check=True,
        stdout=subprocess.DEVNULL,
    )


def run_test(test_path, qemu, size):
    name = os.path.basename(test_path)
    steps = parse(test_path)
    failures = []

    with tempfile.TemporaryDirectory() as tmp:
        image = os.path.join(tmp, "disk.raw")
        console = os.path.join(tmp, "console.log")
        build_image(image, size)
        guest = Guest(qemu, image, console)
        try:
            if guest.read_until(lambda b: PROMPT.search(b), BOOT_TIMEOUT) is None:
                failures.append("no shell prompt after boot")
                steps = []
            for cmd, until, expected, unexpected, line in steps:
                guest.send(cmd)
                if until:
                    wanted = until.encode()
                    out = guest.read_until(lambda b: wanted in b, COMMAND_TIMEOUT)
                else:
                    out = guest.read_until(lambda b: PROMPT.search(b), COMMAND_TIMEOUT)
                if out is None:
                    failures.append("line %d: '%s' timed out" % (line, cmd))
                    break
                text = out.decode("utf-8", "replace").replace("\r", "")
                for e in expected:
                    if e not in text:
                        failures.append(
                            "line %d: '%s' output lacks %r\n%s"
                            % (line, cmd, e, indent(text))
                        )
                for u in unexpected:
                    if u in text:
                        failures.append(
                            "line %d: '%s' output contains %r\n%s"
                            % (line, cmd, u, indent(text))
                        )
        finally:
            guest.stop()

        with open(console, errors="replace") as f:
            log = f.read()
        if KERNEL_HALT.search(log):
            failures.append("kernel halted (panic or failed assert):\n" + indent(log))
        check = subprocess.run(
            [sys.executable, KTFS, "check", image], capture_output=True, text=True
        )
        if check.returncode != 0:
            failures.append("image check failed:\n" + indent(check.stdout))

    status = "PASS" if not failures else "FAIL"
    print("%s %s (%d commands)" % (status, name, len(steps)))
    for f in failures:
        print("  - " + f)
    return not failures


def indent(text):
    return "\n".join("      " + l for l in text.strip().splitlines())


def main():
    ap = argparse.ArgumentParser(description="Run scripted LUX OS shell tests.")
    ap.add_argument(
        "--qemu",
        default=os.path.expanduser("~/qemu-uart/build/qemu-system-riscv64-unsigned"),
    )
    ap.add_argument("--size", default="16M", help="test disk size (default 16M)")
    ap.add_argument("tests", nargs="+")
    args = ap.parse_args()
    results = [run_test(t, args.qemu, args.size) for t in args.tests]
    print("%d/%d test files passed" % (sum(results), len(results)))
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
