/**
 * @file bigfile.c
 * @brief Write or verify a large patterned file: bigfile write name MB | bigfile check name
 *
 * Used by `make test` to exercise KTFS's triple-indirect blocks (files over ~16.8 MB).
 * Every byte depends on its position, so a block stored in the wrong place is caught.
 */

#include "string.h"
#include "syscall.h"
#include "error.h"
#include "io.h"
#include "util.h"

#define CHUNK 4096  ///< bytes written or checked per system call

/**
 * @param pos Byte position in the file
 * @return char: Expected byte at pos
 */
static char pattern(unsigned long pos) {
    return (char)((pos ^ (pos >> 9) ^ (pos >> 17)) & 0xFF);
}

/**
 * Entry point. "write name MB" (re)creates the file with MB megabytes of the
 * pattern; "check name" reads it back and reports the first wrong byte.
 *
 * @param argc number of arguments, including the program name
 * @param argv program name, "write" or "check", the file name, and for write
 *        the size in megabytes
 */
void main(int argc, char ** argv) {
    static char buf[CHUNK];

    if (argc == 4 && strcmp(argv[1], "write") == 0) {
        unsigned long total = strtoul(argv[3], NULL, 10) * 1024 * 1024;
        _fsdelete(argv[2]);
        int result = _fscreate(argv[2]);
        int fd = (result < 0) ? result : _fsopen(-1, argv[2]);
        if (fd < 0) {
            printf("bigfile: %s: %s\n", argv[2], error_message(fd));
            return;
        }
        for (unsigned long pos = 0; pos < total; pos += CHUNK) {
            for (int i = 0; i < CHUNK; i++)
                buf[i] = pattern(pos + i);
            long n = _write(fd, buf, CHUNK);
            if (n != CHUNK) {
                printf("bigfile: write failed at %u: %s\n", (unsigned)pos, error_message((int)n));
                _close(fd);
                return;
            }
        }
        _close(fd);
        printf("bigfile: wrote %u bytes\n", (unsigned)total);
        return;
    }

    if (argc == 3 && strcmp(argv[1], "check") == 0) {
        int fd = _fsopen(-1, argv[2]);
        if (fd < 0) {
            printf("bigfile: %s: %s\n", argv[2], error_message(fd));
            return;
        }
        unsigned long pos = 0;
        long n;
        while ((n = _read(fd, buf, CHUNK)) > 0) {
            for (long i = 0; i < n; i++) {
                if (buf[i] != pattern(pos + i)) {
                    printf("bigfile: MISMATCH at byte %u\n", (unsigned)(pos + i));
                    _close(fd);
                    return;
                }
            }
            pos += n;
        }
        _close(fd);
        printf("bigfile: %u bytes OK\n", (unsigned)pos);
        return;
    }

    printf("usage: bigfile write name MB | bigfile check name\n");
}
