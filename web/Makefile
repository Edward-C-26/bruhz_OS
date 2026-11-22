# web/Makefile - Build and serve the browser version of LUMON OS.
#
#   make qemu    build QEMU for WebAssembly (Docker, slow the first time)
#   make site    build the kernel; copy kernel.elf and a gzipped ktfs.raw into site/
#   make serve   serve site/ on http://localhost:$(PORT)
#
# The local OS (src/sys: make run / make shell) is unaffected by any of this.

SYS  = ../src/sys
SITE = site
PORT ?= 8080

.PHONY: all qemu site serve clean

all: site

qemu: $(SITE)/qemu/qemu-system-riscv64.wasm

$(SITE)/qemu/qemu-system-riscv64.wasm: qemu/QEMU_COMMIT qemu/XTERM_PTY_VERSION $(wildcard qemu/*.patch)
	./qemu/build-wasm.sh

site:
	$(MAKE) -C $(SYS) kernel.elf
	cp $(SYS)/kernel.elf $(SITE)/
	gzip -9 -c $(SYS)/ktfs.raw > $(SITE)/ktfs.raw.gz
	@# Doxygen output (make docs at the repo root) is served at /docs/
	rm -rf $(SITE)/docs
	[ ! -d ../docs/html ] || cp -R ../docs/html $(SITE)/docs
	@[ -f $(SITE)/qemu/qemu-system-riscv64.wasm ] || \
		echo "note: $(SITE)/qemu/ is missing; run 'make qemu' first"

serve: site
	@echo "Web OS: http://localhost:$(PORT)/"
	cd $(SITE) && npx --yes http-server@14.1.1 -p $(PORT) -c-1 --cors

clean:
	rm -rf $(SITE)/kernel.elf $(SITE)/ktfs.raw.gz $(SITE)/docs
