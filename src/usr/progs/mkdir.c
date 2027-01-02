/**
 * @file mkdir.c
 * @brief Create directories: mkdir [-p] dir...
 *
 * -p also creates missing parent directories and ignores existing ones.
 */

#include "string.h"
#include "syscall.h"
#include "error.h"
#include "util.h"

/**
 * Entry point. Creates each named directory; with -p, also creates missing parents
 * and ignores directories that already exist.
 *
 * @param argc number of arguments, including the program name
 * @param argv program name followed by optional -p and the directories
 */
void main(int argc, char ** argv) {
    int parents = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0) {
            parents = 1;
            continue;
        }

        if (parents) {
            // create each prefix of the path in turn
            char path[256];
            snprintf(path, sizeof(path), "%s", argv[i]);
            for (char * p = path + 1; ; p++) {
                if (*p == '/' || *p == '\0') {
                    char saved = *p;
                    *p = '\0';
                    int result = _fsmkdir(path);
                    if (result < 0 && result != -EEXIST) {
                        printf("mkdir: %s: %s\n", path, error_message(result));
                        break;
                    }
                    *p = saved;
                    if (saved == '\0')
                        break;
                }
            }
            continue;
        }

        int result = _fsmkdir(argv[i]);
        if (result < 0)
            printf("mkdir: %s: %s\n", argv[i], error_message(result));
    }
    if (argc < 2)
        printf("usage: mkdir [-p] dir...\n");
}
