/**
 * @file assert.c
 * @brief Assertion statements and panic function
 */

#include "assert.h"
#include "see.h"

// Define a weak kprintf() so that panic() and assert() still work even
// if the kernel is built without console.o.
/// @cond WEAK_DEFAULTS
extern void kprintf(const char * fmt, ...) __attribute__ ((weak));
/// @endcond

/**
 * Prints a panic message with its source location and halts the machine.
 * Called through the panic() macro.
 *
 * @param srcfile source file of the panic
 * @param srcline source line of the panic
 * @param msg message, or NULL or "" for none
 */
void panic_actual(const char * srcfile, int srcline, const char * msg) {    
    if (msg != NULL && *msg != '\0')
        klprintf("PANIC", srcfile, srcline, "%s\n", msg);
    else
        klprintf("PANIC", srcfile, srcline, "\n");

    halt_failure();
}

/**
 * Prints a failed assertion with its source location and halts the machine.
 * Called through the assert() macro.
 *
 * @param srcfile source file of the assertion
 * @param srcline source line of the assertion
 * @param stmt text of the condition that was false
 */
void assert_failed(const char * srcfile, int srcline, const char * stmt) {
    klprintf("ASSERT", srcfile, srcline, "failed (%s)\n", stmt);
    halt_failure();
}

// Default (weak) kprintf, used when console.o is not linked in: prints
// nothing. Doxygen skips it (@cond): the documented kprintf is in console.c.
/// @cond WEAK_DEFAULTS
void kprintf(const char * fmt, ...) {
    // nothing
}
/// @endcond