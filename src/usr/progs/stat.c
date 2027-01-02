/**
 * @file stat.c
 * @brief Show file information: stat path...
 */

#include "string.h"
#include "syscall.h"
#include "fsinfo.h"
#include "util.h"

/**
 * Entry point. Prints the type, size, inode, link count and times of each named
 * path.
 *
 * @param argc number of arguments, including the program name
 * @param argv program name followed by the paths
 */
void main(int argc, char ** argv) {
    static const char * const types[] = { "file", "directory", "symbolic link" };
    struct fsinfo info;
    char when[20];

    if (argc < 2)
        printf("usage: stat path...\n");
    for (int i = 1; i < argc; i++) {
        int result = _fsstat(argv[i], &info);
        if (result < 0) {
            printf("stat: %s: %s\n", argv[i], error_message(result));
            continue;
        }
        printf("  File: %s\n", argv[i]);
        printf("  Type: %s\n", info.type <= FSINFO_TYPE_SYMLINK ? types[info.type] : "?");
        printf("  Size: %u bytes\n", info.size);
        printf(" Inode: %u\n", info.inode);
        printf(" Links: %u\n", info.nlink);
        format_time(when, sizeof(when), info.ctime);
        printf("Create: %s UTC\n", when);
        format_time(when, sizeof(when), info.mtime);
        printf("Modify: %s UTC\n", when);
    }
}
