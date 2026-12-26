/**
 * @file rm.c
 * @brief Remove files and symbolic links: rm file...
 */

#include "string.h"
#include "syscall.h"
#include "error.h"
#include "util.h"

void main(int argc, char ** argv) {
    if (argc < 2)
        printf("usage: rm file...\n");
    for (int i = 1; i < argc; i++) {
        int result = _fsdelete(argv[i]);
        if (result == -EISDIR)
            printf("rm: %s: is a directory (use rmdir)\n", argv[i]);
        else if (result < 0)
            printf("rm: %s: %s\n", argv[i], error_message(result));
    }
}
