/**
 * @file rmdir.c
 * @brief Remove empty directories: rmdir dir...
 */

#include "string.h"
#include "syscall.h"
#include "util.h"

/**
 * Entry point. Removes each named directory, which must be empty.
 *
 * @param argc number of arguments, including the program name
 * @param argv program name followed by the directories
 */
void main(int argc, char ** argv) {
    if (argc < 2)
        printf("usage: rmdir dir...\n");
    for (int i = 1; i < argc; i++) {
        int result = _fsrmdir(argv[i]);
        if (result < 0)
            printf("rmdir: %s: %s\n", argv[i], error_message(result));
    }
}
