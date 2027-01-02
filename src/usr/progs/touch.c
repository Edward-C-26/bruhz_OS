/**
 * @file touch.c
 * @brief Create empty files: touch file... (existing files are left alone)
 */

#include "string.h"
#include "syscall.h"
#include "error.h"
#include "util.h"

/**
 * Entry point. Creates each named file if it does not exist; existing files are
 * left alone.
 *
 * @param argc number of arguments, including the program name
 * @param argv program name followed by the files
 */
void main(int argc, char ** argv) {
    if (argc < 2)
        printf("usage: touch file...\n");
    for (int i = 1; i < argc; i++) {
        int result = _fscreate(argv[i]);
        if (result < 0 && result != -EEXIST)
            printf("touch: %s: %s\n", argv[i], error_message(result));
    }
}
