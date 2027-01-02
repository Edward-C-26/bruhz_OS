/**
 * @file hello.c
 * @brief Minimal user program that prints a greeting to its terminal
 */

#include "io.h"

/**
 * Entry point. Writes "Hello, world!" to the terminal.
 *
 * Important: This program will execute on the UART device, meaning the screen
 * has to be open before the program is ran!! An easy way to do this is by using
 * GDB to start and halt program execution.
 *
 * @param termio terminal to write to
 */
void main(struct io * termio) {
    char buf[15] = "Hello, world!";
    iowrite(termio, buf,  15);
}