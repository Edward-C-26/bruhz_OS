/**
 * @file fsinfo.h
 * @brief File information returned by the fsstat and fsreaddir system calls
 *
 * Shared by the kernel (src/sys) and user programs (src/usr); keep both copies identical.
 */

#ifndef _FSINFO_H_
#define _FSINFO_H_

#include <stdint.h>

#define FSINFO_TYPE_FILE    0
#define FSINFO_TYPE_DIR     1
#define FSINFO_TYPE_SYMLINK 2

#define FSINFO_NAME_MAX     62 // longest name plus null terminator

struct fsinfo {
    uint32_t inode;                 // inode number
    uint32_t type;                  // FSINFO_TYPE_*
    uint32_t size;                  // size in bytes
    uint32_t nlink;                 // number of directory entries naming the file
    uint32_t ctime;                 // creation time, seconds since 1970
    uint32_t mtime;                 // last modification time, seconds since 1970
    char name[FSINFO_NAME_MAX];     // entry name (fsreaddir) or last path component (fsstat)
};

#endif // _FSINFO_H_
