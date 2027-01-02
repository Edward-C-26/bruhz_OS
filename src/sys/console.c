/**
 * @file console.c
 * @brief Console i/o
 */

#include "assert.h"
#include "console.h"
#include "intr.h"

#include <stdarg.h>
#include <stdint.h>

#include "string.h"

// INTERNAL FUNCTION DECLARATIONS
// 

/**
 * @brief Output function for kvprintf(): writes a character to the console.
 * @param c character to write
 * @param aux unused
 */
static void vprintf_putc(char c, void * aux);

// EXPORTED GLOBAL VARIABLES
//

/// Set to 1 by console_init()
char console_initialized = 0;

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Initializes the console device. Must be called before any other console
 * function.
 */
void console_init(void) {
    console_device_init();
    console_initialized = 1;
}

/**
 * Writes a character to the console, turning line endings into CR LF: a CR
 * is followed by an LF, and an LF not after a CR is preceded by a CR.
 *
 * @param c character to write
 */
void kputc(char c) {
    static char cprev = '\0';

    switch (c) {
    case '\r':
        console_device_putc(c);
        console_device_putc('\n');
        break;
    case '\n':
        if (cprev != '\r')
            console_device_putc('\r');
        // nobreak
    default:
        console_device_putc(c);
        break;
    }

    cprev = c;
}

/**
 * Reads a character from the console, waiting for one. CR, CR LF and LF all
 * read as a single LF (newline).
 *
 * @return the character read
 */
char kgetc(void) {
    static char cprev = '\0';
    char c;

    // Convert \r followed by any number of \n to just \n

    do {
        c = console_device_getc();
    } while (c == '\n' && cprev == '\r');
  
    cprev = c;

    if (c == '\r')
        return '\n';
    else
        return c;
}

/**
 * Writes a string and a newline to the console, with interrupts disabled so
 * the line is not mixed with other output.
 *
 * @param str string to write
 */
void kputs(const char * str) {
    int pie;

    pie = disable_interrupts();

    while (*str != '\0')
        kputc(*str++);
    kputc('\n');

    restore_interrupts(pie);
}

/**
 * Reads a line from the console, echoing it and handling backspace. Rings
 * the bell when the buffer is full. The newline is not stored.
 *
 * @param buf where to put the line (always terminated)
 * @param n size of @p buf
 *
 * @return @p buf
 */
char * kgetsn(char * buf, size_t n) {
	char * p = buf;
	char c;

	for (;;) {
		c = kgetc();

		switch (c) {
		case '\r':
			break;		
		case '\n':
			kputc('\n');
			*p = '\0';
			return buf;
		case '\b':
		case '\177':
			if (p != buf) {
				kputc('\b');
				kputc(' ');
				kputc('\b');

				p -= 1;
				n += 1;
			}
			break;
		default:
			if (n > 1) {
				kputc(c);
				*p++ = c;
				n -= 1;
			} else
				kputc('\a'); // bell
			break;
		}
	}
}

/**
 * Prints formatted text to the console (see vgprintf() for the formats).
 *
 * @param fmt format string
 * @param ... values to format
 */
void kprintf(const char * fmt, ...) {
    va_list ap;

    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
}

/**
 * Prints formatted text to the console, taking the values from a va_list.
 * Interrupts are disabled while printing.
 *
 * @param fmt format string
 * @param ap values to format
 */
void kvprintf(const char * fmt, va_list ap) {
    int pie;

    pie = disable_interrupts();
    vgprintf(vprintf_putc, NULL, fmt, ap);
    restore_interrupts(pie);
}

/**
 * Prints a labeled message as one line: "label file:line: message". Used by
 * the debug, trace and panic macros.
 *
 * @param label label such as "DEBUG" or "PANIC"
 * @param src_flname source file name
 * @param src_lineno source line number
 * @param fmt format string
 * @param ... values to format
 */
void klprintf (
    const char * label,
    const char * src_flname,
    int src_lineno,
    const char * fmt, ...)
{
    va_list ap;
    int pie;

    pie = disable_interrupts();

    kprintf("%s %s:%d: ", label, src_flname, src_lineno);

    va_start(ap, fmt);
    kvprintf(fmt, ap);
    kputc('\n');
    va_end(ap);

    restore_interrupts(pie);
}

// INTERNAL FUNCTION DEFINITIONS
//

void vprintf_putc(char c, void * __attribute__ ((unused)) aux) {
    kputc(c);
}

// DEFAULT CONSOLE FUNCTION DEFINITIONS
//

// The following functions provide default weak-linked console _putc_ and _getc_
// operations: _putc_ discards all characters and _getc_ panics if called. For a
// working console, these should be defined elsewhere. There is an NS16550
// implementation in dev/uart.c; link with dev/uart.o to get a working console.
//
// Doxygen skips these (@cond): they have the same names as the documented
// functions in dev/uart.c, and would be merged with them.

/// @cond WEAK_DEFAULTS

extern void console_device_init(void) __attribute__ ((weak));
extern void console_device_putc(char c) __attribute__ ((weak));
extern char console_device_getc(void) __attribute__ ((weak));

// Default console device initialization (weak): does nothing.
void console_device_init(void) {
    // nothing
}

// Default console output (weak): discards the character.
void console_device_putc(char c __attribute__ ((unused))) {
    // nothing
}

// Default console input (weak): panics, since there is no device to read.
char console_device_getc(void) {
    panic("no getc");
}

/// @endcond