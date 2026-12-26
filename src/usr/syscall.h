/**
 * @file syscall.h
 * @brief System call function headers
 */

#ifndef _SYSCALL_H_
#define _SYSCALL_H_

#include <stddef.h>


extern void __attribute__ ((noreturn)) _exit(void);
extern int _exec(int fd, int argc, char ** argv);
extern int _fork(void);
extern int _wait(int tid);
extern void _print(const char * msg);
extern int _usleep(unsigned long us);
extern int _devopen(int fd, const char * name, int instno);
extern int _fsopen(int fd, const char * name);
extern int _close(int fd);
extern long _read(int fd, void * buf, size_t bufsz);
extern long _write(int fd, const void * buf, size_t len);
extern int _ioctl(int fd, const int cmd, void * arg);
extern int _fscreate(const char * name);
extern int _fsdelete(const char * name);
extern int _pipe(int * wfdptr, int * rfdptr);
extern int _iodup(int oldfd, int newfd);

// Folders, links and file information (KTFS v2). Relative paths start at the
// current directory. All return 0 (or a length) on success, -error on failure.
struct fsinfo;
extern int _fsrename(const char * oldpath, const char * newpath);
extern int _fsmkdir(const char * path);
extern int _fsrmdir(const char * path);
extern int _fschdir(const char * path);
extern int _fsgetcwd(char * buf, size_t bufsz);
extern int _fsreaddir(const char * path, int index, struct fsinfo * info);
extern int _fsstat(const char * path, struct fsinfo * info);
extern int _fslink(const char * oldpath, const char * newpath);
extern int _fssymlink(const char * target, const char * linkpath);
extern long _fsreadlink(const char * path, char * buf, size_t bufsz);

#endif // _SYSCALL_H_