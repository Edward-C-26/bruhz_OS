/**
 * @file cat.c
 * @brief Print files: cat [file...] (reads standard input, fd 0, without arguments)
 */

#include "string.h"
#include "syscall.h"
#include "util.h"

/**
 * Copies everything readable from fd to the console
 *
 * @param fd File descriptor to read
 */
static void copy_out(int fd) {
    char buf[512];
    long n;

    // putc turns "\n" into "\r\n" for the terminal; files written through printf
    // already hold "\r\n", so drop their '\r' to avoid printing blank lines
    while ((n = _read(fd, buf, sizeof(buf))) > 0) {
        for (long i = 0; i < n; i++) {
            if (buf[i] != '\r')
                putc(buf[i]);
        }
    }
}

/**
 * Entry point. Prints each named file to the console, or standard input (fd 0) when
 * no file is named. A file that cannot be opened is reported and skipped.
 *
 * @param argc number of arguments, including the program name
 * @param argv program name followed by the files to print
 */
void main(int argc, char ** argv) {
    if (argc < 2) {
        copy_out(0);
        return;
    }
    for (int i = 1; i < argc; i++) {
        int fd = _fsopen(-1, argv[i]);
        if (fd < 0) {
            printf("cat: %s: %s\n", argv[i], error_message(fd));
            continue;
        }
        copy_out(fd);
        _close(fd);
    }
}
