/**
 * @file ls.c
 * @brief List directory contents: ls [-l] [-a] [path...]
 *
 * -l shows type, link count, size, modification time and symlink targets;
 * -a also shows "." and "..".
 */

#include "string.h"
#include "syscall.h"
#include "fsinfo.h"
#include "util.h"

static int long_format = 0;    ///< -l given: print details of each entry
static int show_all = 0;       ///< -a given: also list "." and ".."

/**
 * Prints one entry
 *
 * @param dir Directory holding the entry (for reading symlink targets), or NULL
 * @param info Entry information
 */
static void print_entry(const char * dir, const struct fsinfo * info) {
    char when[20];
    char path[256];
    char target[256];

    if (!long_format) {
        printf("%s%s\n", info->name, info->type == FSINFO_TYPE_DIR ? "/" : "");
        return;
    }

    char kind = info->type == FSINFO_TYPE_DIR ? 'd' : info->type == FSINFO_TYPE_SYMLINK ? 'l' : '-';
    format_time(when, sizeof(when), info->mtime);
    printf("%c %3u %9u %s %s", kind, info->nlink, info->size, when, info->name);

    if (info->type == FSINFO_TYPE_SYMLINK) {
        if (dir)
            snprintf(path, sizeof(path), "%s/%s", dir, info->name);
        else
            snprintf(path, sizeof(path), "%s", info->name);
        if (_fsreadlink(path, target, sizeof(target)) >= 0)
            printf(" -> %s", target);
    }
    printf("\n");
}

/**
 * Lists one path: the entries of a directory, or the file itself
 *
 * @param path Path to list
 * @param heading 1 to print "path:" before a directory's entries
 *
 * @return int: 0 on success, 1 on error
 */
static int list(const char * path, int heading) {
    struct fsinfo info;
    int result = _fsstat(path, &info);
    if (result < 0) {
        printf("ls: %s: %s\n", path, error_message(result));
        return 1;
    }

    if (info.type != FSINFO_TYPE_DIR) {
        snprintf(info.name, sizeof(info.name), "%s", path);
        print_entry(NULL, &info);
        return 0;
    }

    if (heading)
        printf("%s:\n", path);
    for (int i = 0; _fsreaddir(path, i, &info) == 0; i++) {
        if (!show_all && (strcmp(info.name, ".") == 0 || strcmp(info.name, "..") == 0))
            continue;
        print_entry(path, &info);
    }
    return 0;
}

/**
 * Entry point. Reads the options, then lists each named path (the current
 * directory if none is named), with a header per path when there are several.
 *
 * @param argc number of arguments, including the program name
 * @param argv program name followed by options (-l, -a) and paths
 */
void main(int argc, char ** argv) {
    int first = 1;
    int npaths = 0;
    int status = 0;

    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-') {
            for (const char * f = argv[i] + 1; *f; f++) {
                if (*f == 'l') long_format = 1;
                else if (*f == 'a') show_all = 1;
                else printf("ls: unknown option -%c\n", *f);
            }
        } else {
            npaths++;
        }
    }

    if (npaths == 0) {
        list(".", 0);
        return;
    }
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-')
            continue;
        if (!first && npaths > 1)
            printf("\n");
        status |= list(argv[i], npaths > 1);
        first = 0;
    }
}
