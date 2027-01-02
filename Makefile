# Makefile - Top-level shortcuts. The real builds live in src/sys and web/.
#
#   make kernel   build src/sys/kernel.elf
#   make run      boot locally (shell on the first pty)
#   make shell    boot locally with the shell on this terminal
#   make web      prepare and serve the Web OS on http://localhost:8080
#   make docs     build Doxygen HTML into docs/html
#   make programs build the shell and file programs in src/usr/bin
#   make disk     rebuild src/sys/ktfs.raw (KTFS v2) with the shell, trek and /bin programs
#   make fsck     check src/sys/ktfs.raw for consistency
#   make test     boot a fresh test disk and run tests/fs.test (needs the patched QEMU)
#   make test-big also write and verify an 18 MB file (triple-indirect blocks)
#   make test-regress run tests/regress.test: known bugs, expected to fail until fixed
#   make lint     strict Doxygen check of src/sys: fail on new documentation warnings

.PHONY: kernel run shell web docs clean-docs programs disk fsck test test-big test-regress lint

DISK = src/sys/ktfs.raw
DISK_SIZE = 16M
DISK_INODES = 256
USR_BIN = src/usr/bin
BIN_PROGS = ls cat cp mkdir rmdir rm touch mv ln stat bigfile badptr memtest crash sharefile pipetest

kernel:
	$(MAKE) -C src/sys kernel.elf

run shell:
	$(MAKE) -C src/sys $@

web:
	$(MAKE) -C web serve

# Uses a local doxygen if installed (brew install doxygen graphviz),
# otherwise runs it in Docker.
docs:
	@mkdir -p docs
	@if command -v doxygen >/dev/null && command -v dot >/dev/null; then \
		doxygen Doxyfile; \
	else \
		docker run --rm -v "$(CURDIR):/src" -w /src debian:trixie-slim sh -c \
			'apt-get update -qq && apt-get install -y -qq doxygen graphviz >/dev/null && doxygen Doxyfile'; \
	fi
	@echo "Docs: $(CURDIR)/docs/html/index.html ($$(wc -l < docs/warnings.log | tr -d ' ') warnings in docs/warnings.log)"

clean-docs:
	rm -rf docs

programs:
	$(MAKE) -C src/usr all

# Overwrites the disk image: files created inside the OS are lost
disk: programs
	python3 util/ktfs.py mkfs -o $(DISK) --size $(DISK_SIZE) --inodes $(DISK_INODES) \
		$(USR_BIN)/shell.elf:/shell.elf $(USR_BIN)/trek_cp2:/trek_cp2 \
		$(foreach p,$(BIN_PROGS),$(USR_BIN)/$(p).elf:/bin/$(p))
	python3 util/ktfs.py check $(DISK)

fsck:
	python3 util/ktfs.py check $(DISK)

test: kernel programs
	python3 tests/run.py tests/fs.test

test-big: kernel programs
	python3 tests/run.py --size 64M tests/big.test

test-regress: kernel programs
	python3 tests/run.py tests/regress.test

lint:
	util/doc-lint.sh
