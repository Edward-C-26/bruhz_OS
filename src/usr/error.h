/**
 * @file error.h
 * @brief Error numbers
 */

#ifndef _ERROR_H_
#define _ERROR_H_

#define EINVAL      1
#define EBUSY       2
#define ENOTSUP     3
#define ENODEV      4
#define EIO         5
#define EBADFMT     6
#define ENOENT      7
#define EACCESS     8
#define EBADFD      9
#define EMFILE     10
#define EMPROC     11
#define EMTHR      12
#define ECHILD     13
#define ENOMEM     14
#define EPIPE      15
#define ENODATABLKS  16
#define ENOINODEBLKS 17
#define ENOTDIR    18
#define EISDIR     19
#define EEXIST     20
#define ENOTEMPTY  21
#define ENAMETOOLONG 22
#define ELOOP      23
#define EFAULT     24 ///< Bad address: a system call was given a pointer outside readable (or writable) user memory

#endif // _ERROR_H_