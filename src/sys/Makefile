# Makefile
# 

PREFIX=riscv64-unknown-elf-
# Patched QEMU with extra UARTs at 0x10000100 (IRQ 11) and 0x10000200 (IRQ 12)
QEMU=$(HOME)/qemu-uart/build/qemu-system-riscv64-unsigned

CC=$(PREFIX)gcc
AS=$(PREFIX)as
LD=$(PREFIX)ld
OBJCOPY=$(PREFIX)objcopy
OBJDUMP=$(PREFIX)objdump

OBJS = \
	assert.o \
	console.o \
	cache.o \
	thread.o \
	device.o \
	elf.o \
	error.o \
	excp.o \
	heap0.o \
	intr.o \
	io.o \
	plic.o \
	see.o \
	start.o \
	string.o \
	timer.o \
	trap.o \
	ktfs.o \
	thrasm.o \
	memory.o \
	process.o\
	syscall.o \
	dev/viorng.o \
	dev/virtio.o \
	dev/vioblk.o \
	dev/rtc.o \
	dev/uart.o \

	T_OBJS = \
	assert.o \
	console.o \
	thread.o \
	device.o \
	elf.o \
	error.o \
	excp.o \
	heap0.o \
	intr.o \
	io.o \
	plic.o \
	see.o \
	start.o \
	string.o \
	timer.o \
	trap.o \
	thrasm.o \
	dev/viorng.o \
	dev/virtio.o \
	dev/vioblk.o \
	dev/rtc.o \
	dev/uart.o \

KTFS_TEST_OBJS = \
	assert.o \
	console.o \
	cache.o \
	thread.o \
	device.o \
	elf.o \
	error.o \
	excp.o \
	heap0.o \
	intr.o \
	io.o \
	plic.o \
	see.o \
	start.o \
	string.o \
	timer.o \
	trap.o \
	ktfs.o \
	thrasm.o \
	memory.o \
	process.o\
	syscall.o \
	dev/viorng.o \
	dev/virtio.o \
	dev/rtc.o \
	dev/uart.o \
	

CFLAGS = -Wall -Werror=implicit-function-declaration
CFLAGS += -fno-omit-frame-pointer -ggdb3 -gdwarf-2
CFLAGS += -mcmodel=medany -fno-pie -no-pie -march=rv64imazicsr -mabi=lp64
CFLAGS += -fno-common -nostdlib -mno-relax -ffreestanding 
CFLAGS += -fno-asynchronous-unwind-tables -mno-riscv-attribute
CFLAGS += -I.

# RAM size shared by the kernel (conf.h) and QEMU (-m)
RAM_SIZE_MB = 128
CFLAGS += -DRAM_SIZE_MB=$(RAM_SIZE_MB)

#CFLAGS += -DDEBUG -DTRACE # Everything!
#CFLAGS += -DMEMORY_DEBUG -DMEMORY_TRACE
#CFLAGS += -DHEAP_DEBUG -DHEAP_TRACE
#CFLAGS += -DEZFS_DEBUG -DEZFS_TRACE
#CFLAGS += -DLOCK_DEBUG -DLOCK_TRACE
#CFLAGS += -DMAIN_DEBUG -DMAIN_TRACE
#CFLAGS += -DTIMER_DEBUG -DTIMER_TRACE
#CFLAGS += -DCACHE_DEBUG -DCACHE_TRACE
#CFLAGS += -DKTFS_DEBUG -DKTFS_TRACE

ASFLAGS = -march=rv64imazicsr

LDFLAGS = -melf64lriscv

QEMUOPTS = -global virtio-mmio.force-legacy=false
QEMUOPTS += -machine virt -bios none -nographic

# viorng device
QEMUOPTS += -object rng-random,filename=/dev/urandom,id=rng0
QEMUOPTS += -device virtio-rng-device,rng=rng0

# vioblk device
DISK ?= ktfs.raw
QEMUOPTS += -drive file=$(DISK),id=blk0,if=none,format=raw,readonly=false
QEMUOPTS += -device virtio-blk-device,drive=blk0

# serial devices: UART0 = kernel console, UART1/UART2 = user terminals
SERIALOPTS = -serial mon:stdio
SERIALOPTS += -serial pty
SERIALOPTS += -serial pty

# `make shell`: the user shell (UART1) on this terminal, the kernel console
# (UART0) in console.log, QEMU guest errors in qemu.log. Ctrl-A X quits.
SHELL_SERIALOPTS = -monitor none
SHELL_SERIALOPTS += -serial file:console.log
SHELL_SERIALOPTS += -serial mon:stdio
SHELL_SERIALOPTS += -serial pty

all: kernel.elf

kernel.elf: $(OBJS) main.o blob.o
	$(LD) $(LDFLAGS) -T kernel.ld -o $@ $^

run: kernel.elf
	$(QEMU) $(QEMUOPTS) $(SERIALOPTS) -m $(RAM_SIZE_MB)M -d guest_errors,int -D qemu.log -kernel $<

shell: kernel.elf
	@echo "Booting... shell is on this terminal (Ctrl-A X to quit)."
	@echo "Kernel messages: tail -f $(CURDIR)/console.log"
	@$(QEMU) $(QEMUOPTS) $(SHELL_SERIALOPTS) -m $(RAM_SIZE_MB)M \
		-d guest_errors -D qemu.log -kernel $<
	@grep -q PANIC console.log && { echo; echo "Kernel panicked:"; grep PANIC console.log; } || true

debug: kernel.elf
	$(QEMU) $(QEMUOPTS) $(SERIALOPTS) -m $(RAM_SIZE_MB)M -kernel $< -S -s -d guest_errors,unimp 

	
BLOB_OBJCOPY_FLAGS = \
	--add-section .rodata.blob=blob.raw \
	--set-section-flags .rodata.blob=alloc,contents,load,readonly

blob.o:
	echo .end | $(AS) $(ASFLAGS) -o blob.o
	[ ! -f blob.raw ] || $(OBJCOPY) $(BLOB_OBJCOPY_FLAGS) $@

clean:
	rm -rf *.o dev/*.o test/*.o demo/*.o *.elf


kernel_test.elf: $(KTFS_TEST_OBJS) main_ktfs_test.o blob.o
	$(LD) $(LDFLAGS) -T kernel.ld -o $@ $^

run_test: kernel_test.elf
	$(QEMU) $(QEMUOPTS) $(SERIALOPTS) -m $(RAM_SIZE_MB)M -kernel $<

debug_test: kernel_test.elf
	$(QEMU) $(QEMUOPTS) $(SERIALOPTS) -m $(RAM_SIZE_MB)M -kernel $< -S -s
