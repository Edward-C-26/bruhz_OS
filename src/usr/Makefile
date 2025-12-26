# Based on xv6-riscv Makefile; see LICENSE.

TOOLPREFIX=riscv64-unknown-elf-
QEMU=qemu-system-riscv64

CC=$(TOOLPREFIX)gcc
AS=$(TOOLPREFIX)as
LD=$(TOOLPREFIX)ld
OBJCOPY=$(TOOLPREFIX)objcopy
OBJDUMP=$(TOOLPREFIX)objdump

UMODE := 1

ULIB_OBJS = \
	io.o \
	string.o \
	syscall.o \
	heap.o

ULIB_LD = umode.ld

ifeq ($(UMODE), 1)
	ULIB_OBJS += start.o
	ULIB_LD = umode.ld
endif

ALL_TARGETS = \
	hello 

CFLAGS = -Wall -fno-omit-frame-pointer -ggdb3 -gdwarf-2
CFLAGS += -mcmodel=medany -fno-pie -no-pie -march=rv64g -mabi=lp64d
CFLAGS += -ffreestanding -fno-common -nostdlib -mno-relax
CFLAGS += -fno-asynchronous-unwind-tables
CFLAGS += -I.

ifeq ($(UMODE), 1)
	CFLAGS += -DUMODE
endif


all: $(ALL_TARGETS)

hello.elf: $(ULIB_OBJS) hello.o | bin
	$(LD) -T $(ULIB_LD) -o bin/$@ $^

wrapper.elf: $(ULIB_OBJS) bin/CP3Grading/Trek_wrapper.o | bin
	$(LD) -T $(ULIB_LD) -o bin/$@ $^

fib.elf: $(ULIB_OBJS) bin/CP3Grading/fib.o | bin
	$(LD) -T $(ULIB_LD) -o bin/$@ $^

trekfibls.elf: $(ULIB_OBJS) bin/CP3Grading/trekfib.o | bin
	$(LD) -T $(ULIB_LD) -o bin/$@ $^

stest.elf: $(ULIB_OBJS) sysArg_test.o
	$(LD) -T $(ULIB_LD) -o $@ $^

bin: 
	mkdir $@

clean:
	rm -rf *.o *.elf *.asm

testing: $(ULIB_OBJS) testing.o | bin
	$(LD) -T $(ULIB_LD) -o bin/$@ $^
