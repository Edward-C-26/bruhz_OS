/**
 * @file crash.c
 * @brief Test program: user programs that fault must be killed, not the kernel (Fix #7)
 *
 * Each case runs in a forked child that does something illegal: a store to its
 * own code, a load or store outside its memory, a jump into memory that is not
 * code, an illegal instruction, a breakpoint, a stack overflow. The kernel must
 * print the fault, kill the child and let this program (the parent) go on. A
 * child that is still running after its fault prints "crash: FAIL ...". The
 * stack overflow runs many times: each one uses 8 MB, more than the machine has
 * in all, so it only passes if a killed process's memory is freed. Prints
 * "crash: done, N failed" at the end.
 */

#include "string.h"
#include "syscall.h"

#include <stdint.h>

#define NO_REGION   ((volatile long *)0xD0000000UL) ///< user memory in no region
#define KERNEL_ADDR ((volatile long *)0x80200000UL) ///< inside the kernel image
#define HEAP_ADDR   0xE0000000UL                    ///< heap: readable and writable, not executable
#define OVERFLOW_RUNS 20                            ///< 20 x 8 MB stack > 128 MB of RAM

static int failures;                ///< number of children that survived their fault
static unsigned int data_code[4];   ///< in the data segment: not executable

static void run(const char * name, void (*bad)(void));
static void store_code(void);
static void load_no_region(void);
static void store_no_region(void);
static void store_kernel(void);
static void jump_heap(void);
static void jump_data(void);
static void illegal_instr(void);
static void breakpoint(void);
static void stack_overflow(void);

/**
 * Entry point. Runs each faulting case in its own child, then prints
 * "crash: done, N failed".
 *
 * @param argc unused
 * @param argv unused
 */
void main(int argc, char ** argv) {
    run("store to code", store_code);
    run("load outside memory", load_no_region);
    run("store outside memory", store_no_region);
    run("store to kernel", store_kernel);
    run("jump into heap", jump_heap);
    run("jump into data", jump_data);
    run("illegal instruction", illegal_instr);
    run("breakpoint", breakpoint);
    for (int i = 0; i < OVERFLOW_RUNS; i++)
        run("stack overflow", stack_overflow);

    // The parent is unharmed: files and system calls still work
    int fd = _fsopen(-1, "/bin/ls");
    if (fd < 0 || _close(fd) != 0) {
        printf("crash: FAIL parent cannot open files after the kills\n");
        failures++;
    }
    printf("crash: done, %d failed\n", failures);
}

/**
 * Runs one bad action in a child process and waits for the kernel to kill it
 *
 * @param name What the child does, for the failure message
 * @param bad The action; it must never return
 */
static void run(const char * name, void (*bad)(void)) {
    int pid = _fork();
    if (pid < 0) {
        printf("crash: FAIL %s: fork returned %d\n", name, pid);
        failures++;
        return;
    }
    if (pid == 0) {
        bad();
        // Only reached if the kernel let the fault go
        printf("crash: FAIL %s: child survived\n", name);
        _exit();
    }
    _wait(pid);
}

/** Stores into the program's own code (mapped read and execute only) */
static void store_code(void) {
    *(volatile unsigned int *)(uintptr_t)main = 0;
}

/** Loads from user memory that belongs to no region */
static void load_no_region(void) {
    long x = *NO_REGION;
    (void)x;
}

/** Stores to user memory that belongs to no region */
static void store_no_region(void) {
    *NO_REGION = 1;
}

/** Stores into the kernel (its pages have no U bit) */
static void store_kernel(void) {
    *KERNEL_ADDR = 1;
}

/** Jumps into the heap, which is not executable */
static void jump_heap(void) {
    ((void (*)(void))HEAP_ADDR)();
}

/** Jumps into the data segment (mapped, but not executable) */
static void jump_data(void) {
    data_code[0] = 0x00008067; // ret: would return if the page were executable
    ((void (*)(void))(uintptr_t)data_code)();
}

/** Runs an instruction that is all zeros: always illegal on RISC-V */
static void illegal_instr(void) {
    __asm__ volatile (".word 0");
}

/** Runs ebreak with no debugger attached */
static void breakpoint(void) {
    __asm__ volatile ("ebreak");
}

/** Grows the stack until it runs past the 8 MB stack region */
static void stack_overflow(void) {
    __asm__ volatile (
        "1: addi sp, sp, -1024\n"
        "   sd   zero, 0(sp)\n"
        "   j    1b\n"
        ::: "memory");
}
