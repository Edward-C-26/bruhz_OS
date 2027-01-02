/**
 * @file fib.c
 * @brief CP3 grading program: prints the first 60 Fibonacci numbers
 */

#include "syscall.h"
#include "string.h"

/**
 * @brief Computes a Fibonacci number by plain recursion (slow on purpose,
 * so the program keeps the CPU busy).
 * @param n index
 * @return the nth Fibonacci number (f(0) = 0, f(1) = 1)
 */
static unsigned int fib(unsigned int n);

/**
 * Entry point. Prints f(0) to f(59), one per line, then exits.
 */
void main(void) {
    char linebuf[64];
    unsigned int n;
    for (n = 0; n < 60; n++) {
        snprintf(linebuf, sizeof(linebuf), "f(%u) = %u\n", n, fib(n));
        _print(linebuf);
    }
    _exit();
}

unsigned int fib(unsigned int n) {
    if (n == 0)
        return 0;
    else if (n == 1)
        return 1;
    else
        return fib(n-2) + fib(n-1);
}