/**
 * @file fs.h
 * @brief File system interface
 */

#ifndef _FS_H_
#define _FS_H_

#include "device.h"
#include "io.h"
#include "fsinfo.h"

#define FILE_OPENED (1<<0)

extern char fs_initialized;

extern int fsmount(struct io * io);
extern int fsopen(const char * name, struct io ** ioptr);
extern int fsflush(void);
extern int fscreate(const char* name);
extern int fsdelete(const char* name);

// Folders, links and file information (KTFS v2). Paths are absolute.
extern int fsmkdir(const char * path);
extern int fsrmdir(const char * path);
extern int fsrename(const char * oldpath, const char * newpath);
extern int fslink(const char * oldpath, const char * newpath);
extern int fssymlink(const char * target, const char * linkpath);
extern int fsreaddir(const char * path, int index, struct fsinfo * info);
extern int fsstat(const char * path, struct fsinfo * info);
extern long fsreadlink(const char * path, char * buf, long bufsz);

#endif // _FS_H_
