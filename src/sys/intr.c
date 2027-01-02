/**
 * @file intr.c
 * @brief Interrupt management
 */

#ifdef INTR_TRACE
#define TRACE
#endif

#ifdef INTR_DEBUG
#define DEBUG
#endif

#include "intr.h"
#include "trap.h"
#include "riscv.h"
#include "assert.h"
#include "plic.h"
#include "timer.h"
#include "thread.h"

#include <stddef.h>

// EXPORTED GLOBAL VARIABLE DEFINITIONS
// 

/// Set to 1 by intrmgr_init()
char intrmgr_initialized = 0;

// INTERNAL GLOBAL VARIABLE DEFINITIONS
//

/** @brief Interrupt service routine registered for each PLIC source */
static struct {
    void (*isr)(int,void*); ///< isr function, NULL if the source is disabled
    void * isr_aux;         ///< argument passed to the isr
} isrtab[NIRQ];             ///< indexed by source number

// INTERNAL FUNCTION DECLARATIONS
//

/**
 * @brief Dispatches an interrupt by cause: timer or external. Panics on any
 * other cause.
 * @param cause interrupt cause (scause without the interrupt bit)
 */
static void handle_interrupt(unsigned int cause);

/**
 * @brief Claims an external interrupt from the PLIC, runs the ISR registered
 * for its source, and completes it.
 */
static void handle_extern_interrupt(void);

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Initializes the interrupt manager: sets up the PLIC and enables timer and
 * external interrupts in sie. Interrupts stay disabled until
 * enable_interrupts() is called.
 */
void intrmgr_init(void) {
    trace("%s()", __func__);

    disable_interrupts(); // should not be enabled yet
    plic_init();

    // Enable timer and external interrupts
    csrw_sie(RISCV_SIE_SEIE | RISCV_SIE_STIE);

    intrmgr_initialized = 1;
}

/**
 * Registers an ISR for a PLIC source and enables the source.
 *
 * @param srcno source number (1 to NIRQ-1)
 * @param prio PLIC priority, greater than 0
 * @param isr function called with @p srcno and @p isr_aux on each interrupt
 * @param isr_aux argument passed to @p isr
 */
void enable_intr_source (
    int srcno,
    int prio,
    void (*isr)(int srcno, void * aux),
    void * isr_aux)
{
    assert (0 < srcno && srcno < NIRQ);
    assert (0 < prio);

    isrtab[srcno].isr = isr;
    isrtab[srcno].isr_aux = isr_aux;
    plic_enable_source(srcno, prio);
}

/**
 * Disables a PLIC source and forgets its ISR.
 *
 * @param srcno source number
 */
void disable_intr_source(int srcno) {
    plic_disable_source(srcno);
    isrtab[srcno].isr = NULL;
    isrtab[srcno].isr_aux = NULL;
}

/**
 * Handles an interrupt taken while in S-mode (called from the trap entry).
 *
 * @param cause interrupt cause
 */
void handle_smode_interrupt(unsigned int cause) {
    handle_interrupt(cause);
}

/**
 * Handles an interrupt taken while in U-mode, then yields, so a user program
 * cannot keep the CPU (this is the only place threads are preempted).
 *
 * @param cause interrupt cause
 */
void handle_umode_interrupt(unsigned int cause) {
    handle_interrupt(cause);
    thread_yield();
}


// INTERNAL FUNCTION DEFINITIONS
//

void handle_interrupt(unsigned int cause) {
    switch (cause) {
    case RISCV_SCAUSE_STI:
        handle_timer_interrupt();
        break;
    case RISCV_SCAUSE_SEI:
        handle_extern_interrupt();
        break;
    default:
        panic(NULL);
        break;
    }
}

void handle_extern_interrupt(void) {
    int srcno;

    srcno = plic_claim_interrupt();
    assert (0 <= srcno && srcno < NIRQ);
    
    if (srcno == 0)
        return;
    
    if (isrtab[srcno].isr == NULL)
        panic(NULL);
    
    isrtab[srcno].isr(srcno, isrtab[srcno].isr_aux);

    plic_finish_interrupt(srcno);
}