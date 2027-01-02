/**
 * @file excp.c
 * @brief Exception handlers
 */

#include "trap.h"
#include "riscv.h"
#include "memory.h"
#include "thread.h"
#include "intr.h"
#include "console.h"
#include "assert.h"
#include "string.h"
#include "process.h"

#include <stddef.h>

// EXPORTED FUNCTION DECLARATIONS
//

// The following two functions, defined below, are called to handle an exception
// from trap.s.

/**
 * @brief Handles an exception taken in S-mode: always a kernel bug, so it
 * panics with a description of the fault.
 * @param cause exception cause (scause)
 * @param tfr trap frame of the faulting code
 */
extern void handle_smode_exception(unsigned int cause, struct trap_frame * tfr);

/**
 * @brief Handles an exception taken in U-mode: system calls go to
 * handle_syscall(), page faults in lazy regions map a page, and anything else
 * kills the process.
 * @param cause exception cause (scause)
 * @param tfr trap frame of the user program
 */
extern void handle_umode_exception(unsigned int cause, struct trap_frame * tfr);

// IMPORTED FUNCTION DECLARATIONS
//

extern void handle_syscall(struct trap_frame * tfr); // syscall.c

// INTERNAL FUNCTION DECLARATIONS
//

static int page_fault_access(unsigned int cause);
static void excp_message(char * buf, size_t size, unsigned int cause,
    const struct trap_frame * tfr, char mode);

// INTERNAL GLOBAL VARIABLES
//

/// Description of each exception cause, for fault messages
static const char * const excp_names[] = {
	[RISCV_SCAUSE_INSTR_ADDR_MISALIGNED] = "Misaligned instruction address",
	[RISCV_SCAUSE_INSTR_ACCESS_FAULT] = "Instruction access fault",
	[RISCV_SCAUSE_ILLEGAL_INSTR] = "Illegal instruction",
	[RISCV_SCAUSE_BREAKPOINT] = "Breakpoint",
	[RISCV_SCAUSE_LOAD_ADDR_MISALIGNED] = "Misaligned load address",
	[RISCV_SCAUSE_LOAD_ACCESS_FAULT] = "Load access fault",
	[RISCV_SCAUSE_STORE_ADDR_MISALIGNED] = "Misaligned store address",
	[RISCV_SCAUSE_STORE_ACCESS_FAULT] = "Store access fault",
    [RISCV_SCAUSE_ECALL_FROM_UMODE] = "Environment call from U mode",
    [RISCV_SCAUSE_ECALL_FROM_SMODE] = "Environment call from S mode",
    [RISCV_SCAUSE_INSTR_PAGE_FAULT] = "Instruction page fault",
    [RISCV_SCAUSE_LOAD_PAGE_FAULT] = "Load page fault",
    [RISCV_SCAUSE_STORE_PAGE_FAULT] = "Store page fault"
};

// EXPORTED FUNCTION DEFINITIONS
//

void handle_smode_exception(unsigned int cause, struct trap_frame * tfr) {
    char msgbuf[80];

    // Every fault in S mode is a kernel bug. System calls map the user pages
    // they use before touching them (fault_in_user_range), so this includes
    // a fault on user memory.
    excp_message(msgbuf, sizeof(msgbuf), cause, tfr, 'S');
    panic(msgbuf);
}

void handle_umode_exception(unsigned int cause, struct trap_frame * tfr) {
    char msgbuf[80];

    switch (cause) {
    case RISCV_SCAUSE_ECALL_FROM_UMODE:
        handle_syscall(tfr);
        return;
    case RISCV_SCAUSE_STORE_PAGE_FAULT:
    case RISCV_SCAUSE_LOAD_PAGE_FAULT:
    case RISCV_SCAUSE_INSTR_PAGE_FAULT:
        // Heap and stack pages are allocated on first use
        if (handle_user_page_fault((uintptr_t)csrr_stval(), page_fault_access(cause)))
            return;
        break;
    default:
        break;
    }

    // Anything else is the program's fault: kill the process, not the kernel.
    // process_exit() closes its files, frees its memory and wakes a parent
    // waiting in _wait. (It still panics for the main process.)
    excp_message(msgbuf, sizeof(msgbuf), cause, tfr, 'U');
    kprintf("%s: process %d killed\n", msgbuf, current_process()->idx);
    process_exit();
}

// INTERNAL FUNCTION DEFINITIONS
//

/**
 * Turns a page fault cause into the access it needs
 *
 * @param cause scause exception code
 *
 * @return int: PTE_R for a load, PTE_W for a store, PTE_X for an instruction
 *         fetch, 0 if cause is not a page fault
 */
static int page_fault_access(unsigned int cause) {
    switch (cause) {
    case RISCV_SCAUSE_LOAD_PAGE_FAULT:  return PTE_R;
    case RISCV_SCAUSE_STORE_PAGE_FAULT: return PTE_W;
    case RISCV_SCAUSE_INSTR_PAGE_FAULT: return PTE_X;
    default:                            return 0;
    }
}

/**
 * Describes an exception for a panic or kill message
 *
 * @param buf where to write the message
 * @param size size of buf
 * @param cause scause exception code
 * @param tfr trap frame of the exception (for sepc)
 * @param mode 'S' or 'U', the mode the exception came from
 */
static void excp_message(char * buf, size_t size, unsigned int cause,
    const struct trap_frame * tfr, char mode)
{
    const char * name = NULL;

    if (cause < sizeof(excp_names)/sizeof(excp_names[0]))
        name = excp_names[cause];

    if (name == NULL) {
        snprintf(buf, size, "Exception %u at %p in %c mode",
            cause, (void*)tfr->sepc, mode);
        return;
    }

    switch (cause) {
    case RISCV_SCAUSE_LOAD_PAGE_FAULT:
    case RISCV_SCAUSE_STORE_PAGE_FAULT:
    case RISCV_SCAUSE_INSTR_PAGE_FAULT:
    case RISCV_SCAUSE_LOAD_ADDR_MISALIGNED:
    case RISCV_SCAUSE_STORE_ADDR_MISALIGNED:
    case RISCV_SCAUSE_INSTR_ADDR_MISALIGNED:
    case RISCV_SCAUSE_LOAD_ACCESS_FAULT:
    case RISCV_SCAUSE_STORE_ACCESS_FAULT:
    case RISCV_SCAUSE_INSTR_ACCESS_FAULT:
        snprintf(buf, size, "%s at %p for %p in %c mode",
            name, (void*)tfr->sepc, (void*)csrr_stval(), mode);
        break;
    default:
        snprintf(buf, size, "%s at %p in %c mode",
            name, (void*)tfr->sepc, mode);
    }
}
