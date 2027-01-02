/**
 * @file error.c
 * @brief Error names
 */

#include "error.h"
#include <stddef.h>

/**
 * Returns the name of an error code, such as "EINVAL".
 *
 * @param code error code (positive or negative)
 *
 * @return the name, "(success)" for 0, or "(unknown)" for an unknown code
 */
extern const char * error_name(int code) {
    static const char * const error_names[] = {
        [0] = "(success)",
        [EINVAL] = "EINVAL",
        [EBUSY] = "EBUSY",
        [ENOTSUP] = "ENOTSUP",
        [ENODEV] = "ENODEV",
        [EIO] = "EIO",
        [EBADFMT] = "EBADFMT",
        [ENOENT] = "ENOENT",
        [EACCESS] = "EACCESS",
        [EBADFD] = "EBADFD",
        [EMFILE] = "EMFILE",
        [EMPROC] = "EMPROC",
        [EMTHR] = "EMTHR",
        [ECHILD] = "ECHILD",
        [ENOMEM] = "ENOMEM",
        [EPIPE] = "EPIPE",
        [ENODATABLKS] = "ENODATABLKS",
        [ENOINODEBLKS] = "ENOINODEBLKS",
        [ENOTDIR] = "ENOTDIR",
        [EISDIR] = "EISDIR",
        [EEXIST] = "EEXIST",
        [ENOTEMPTY] = "ENOTEMPTY",
        [ENAMETOOLONG] = "ENAMETOOLONG",
        [ELOOP] = "ELOOP",
        [EFAULT] = "EFAULT"
    };

    const char * name;

    if (code < 0)
        code = -code;
    
    if (code < sizeof(error_names)/sizeof(error_names[0]))
        name = error_names[code];
    else
        name = NULL;
    
    return name ? name : "(unknown)";
}
