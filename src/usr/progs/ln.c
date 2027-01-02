/**
 * @file ln.c
 * @brief Make links: ln [-s] target linkname
 *
 * Without -s a hard link (a second name for the same file) is made; with -s a
 * symbolic link whose contents are the target path. If linkname is an existing
 * directory, the link is created inside it with the target's name.
 */

#include "string.h"
#include "syscall.h"
#include "fsinfo.h"
#include "util.h"

/**
 * Entry point. Makes a hard link, or with -s a symbolic link, named linkname that
 * refers to target. Prints a usage line for the wrong number of arguments.
 *
 * @param argc number of arguments, including the program name
 * @param argv program name, optional -s, target and linkname
 */
void main(int argc, char ** argv) {
    struct fsinfo info;
    char linkname[256];
    int symbolic = 0;
    int first = 1;

    if (argc > 1 && strcmp(argv[1], "-s") == 0) {
        symbolic = 1;
        first = 2;
    }
    if (argc - first != 2) {
        printf("usage: ln [-s] target linkname\n");
        return;
    }

    const char * target = argv[first];
    snprintf(linkname, sizeof(linkname), "%s", argv[first + 1]);
    if (_fsstat(linkname, &info) == 0 && info.type == FSINFO_TYPE_DIR)
        snprintf(linkname, sizeof(linkname), "%s/%s", argv[first + 1], path_basename(target));

    int result = symbolic ? _fssymlink(target, linkname) : _fslink(target, linkname);
    if (result < 0)
        printf("ln: %s: %s\n", linkname, error_message(result));
}
