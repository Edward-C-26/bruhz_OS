/**
 * @file util.c
 * @brief Small helpers shared by the shell and the file programs
 */

#include "util.h"
#include "error.h"
#include "string.h"

/**
 * Returns a human-readable message for an error code
 *
 * @param code Error code, negative (as returned by system calls) or positive
 *
 * @return const char*: Message text
 */
const char * error_message(int code) {
    static const char * const messages[] = {
        [0] = "Success",
        [EINVAL] = "Invalid argument",
        [EBUSY] = "Busy",
        [ENOTSUP] = "Not supported",
        [ENODEV] = "No such device",
        [EIO] = "I/O error",
        [EBADFMT] = "Bad format",
        [ENOENT] = "No such file or directory",
        [EACCESS] = "Access denied",
        [EBADFD] = "Bad file descriptor",
        [EMFILE] = "Too many open files",
        [EMPROC] = "Too many processes",
        [EMTHR] = "Too many threads",
        [ECHILD] = "No child process",
        [ENOMEM] = "Out of memory",
        [EPIPE] = "Broken pipe",
        [ENODATABLKS] = "Disk full",
        [ENOINODEBLKS] = "No free inodes",
        [ENOTDIR] = "Not a directory",
        [EISDIR] = "Is a directory",
        [EEXIST] = "File exists",
        [ENOTEMPTY] = "Directory not empty",
        [ENAMETOOLONG] = "Name too long",
        [ELOOP] = "Too many levels of symbolic links",
        [EFAULT] = "Bad address",
    };

    if (code < 0)
        code = -code;
    if ((size_t)code < sizeof(messages) / sizeof(messages[0]) && messages[code])
        return messages[code];
    return "Unknown error";
}

/**
 * Formats a timestamp as "YYYY-MM-DD HH:MM" in UTC
 *
 * @param buf Output buffer (17 bytes are enough)
 * @param bufsz Size of buf
 * @param t Seconds since 1970-01-01 00:00 UTC
 */
void format_time(char * buf, size_t bufsz, uint32_t t) {
    uint32_t days = t / 86400;
    uint32_t secs = t % 86400;

    // civil date from days since 1970 (Howard Hinnant's algorithm)
    long z = (long)days + 719468;
    long era = z / 146097;
    unsigned long doe = (unsigned long)(z - era * 146097);
    unsigned long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long year = (long)yoe + era * 400;
    unsigned long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned long mp = (5 * doy + 2) / 153;
    unsigned long day = doy - (153 * mp + 2) / 5 + 1;
    unsigned long month = mp < 10 ? mp + 3 : mp - 9;
    if (month <= 2)
        year += 1;

    snprintf(buf, bufsz, "%d-%02d-%02d %02d:%02d", (int)year, (int)month, (int)day,
             (int)(secs / 3600), (int)(secs / 60 % 60));
}

/**
 * Returns the last component of a path
 *
 * @param path Path such as "a/b/c"
 *
 * @return const char*: Pointer to the last component inside path
 */
const char * path_basename(const char * path) {
    const char * slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}
