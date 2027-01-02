/**
 * @file mv.c
 * @brief Rename or move: mv source target
 *
 * If target is an existing directory, source is moved into it.
 */

#include "string.h"
#include "syscall.h"
#include "fsinfo.h"
#include "util.h"

/**
 * Entry point. Renames source to target (or moves it into target, if it is a
 * directory). Prints a usage line unless given exactly two arguments.
 *
 * @param argc number of arguments, including the program name
 * @param argv program name, source and target
 */
void main(int argc, char ** argv) {
    struct fsinfo info;
    char target[256];

    if (argc != 3) {
        printf("usage: mv source target\n");
        return;
    }

    snprintf(target, sizeof(target), "%s", argv[2]);
    if (_fsstat(argv[2], &info) == 0 && info.type == FSINFO_TYPE_DIR)
        snprintf(target, sizeof(target), "%s/%s", argv[2], path_basename(argv[1]));

    int result = _fsrename(argv[1], target);
    if (result < 0)
        printf("mv: %s -> %s: %s\n", argv[1], target, error_message(result));
}
