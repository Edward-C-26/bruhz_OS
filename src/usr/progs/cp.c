/**
 * @file cp.c
 * @brief Copy a file byte for byte: cp source target
 *
 * If target is an existing directory, the copy is made inside it.
 */

#include "string.h"
#include "syscall.h"
#include "error.h"
#include "fsinfo.h"
#include "util.h"

/**
 * Entry point. Copies source to target (or into target, if it is a directory).
 * Prints a usage line unless given exactly two arguments.
 *
 * @param argc number of arguments, including the program name
 * @param argv program name, source and target
 */
void main(int argc, char ** argv) {
    struct fsinfo info;
    char target[256];
    char buf[512];
    long n;

    if (argc != 3) {
        printf("usage: cp source target\n");
        return;
    }

    snprintf(target, sizeof(target), "%s", argv[2]);
    if (_fsstat(argv[2], &info) == 0 && info.type == FSINFO_TYPE_DIR)
        snprintf(target, sizeof(target), "%s/%s", argv[2], path_basename(argv[1]));

    int in = _fsopen(-1, argv[1]);
    if (in < 0) {
        printf("cp: %s: %s\n", argv[1], error_message(in));
        return;
    }

    int result = _fsdelete(target);
    if (result < 0 && result != -ENOENT) {
        printf("cp: %s: %s\n", target, error_message(result));
        return;
    }
    result = _fscreate(target);
    int out = (result < 0) ? result : _fsopen(-1, target);
    if (out < 0) {
        printf("cp: %s: %s\n", target, error_message(out));
        return;
    }

    while ((n = _read(in, buf, sizeof(buf))) > 0) {
        if (_write(out, buf, n) != n) {
            printf("cp: %s: write failed\n", target);
            break;
        }
    }
    _close(in);
    _close(out);
}
