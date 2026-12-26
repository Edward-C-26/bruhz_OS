/**
 * @file scnum.h
 * @brief System call numbers
 */

#ifndef _SCNUM_H_
#define _SCNUM_H_

#define SYSCALL_EXIT    0   // terminate current process
#define SYSCALL_EXEC    1   // load a new executable image
#define SYSCALL_FORK    2   // create a child process
#define SYSCALL_WAIT    3   // wait for a child to exit
#define SYSCALL_PRINT   4   // print a message to the console
#define SYSCALL_USLEEP  5   // sleep for some number of microseconds

#define SYSCALL_DEVOPEN 10  // open a device
#define SYSCALL_FSOPEN  11  // open a file
#define SYSCALL_FSCREATE 12
#define SYSCALL_FSDELETE 13

#define SYSCALL_CLOSE   16  // close fd
#define SYSCALL_READ    17  // read from fd
#define SYSCALL_WRITE   18  // write to fd
#define SYSCALL_IOCTL   19  // issue ioctl on fd
#define SYSCALL_PIPE    20  // create a pipe

#define SYSCALL_IODUP   21  //MP 3.3: Duplicates an IO pointer

// Folders, links and file information (KTFS v2). Relative paths are taken
// from the calling process's current directory.
#define SYSCALL_FSRENAME   22 // rename or move a file/directory
#define SYSCALL_FSMKDIR    23 // create a directory
#define SYSCALL_FSRMDIR    24 // remove an empty directory
#define SYSCALL_FSCHDIR    25 // change the current directory
#define SYSCALL_FSGETCWD   26 // get the current directory
#define SYSCALL_FSREADDIR  27 // get the n-th entry of a directory
#define SYSCALL_FSSTAT     28 // get information about a path
#define SYSCALL_FSLINK     29 // create a hard link
#define SYSCALL_FSSYMLINK  30 // create a symbolic link
#define SYSCALL_FSREADLINK 31 // read a symbolic link's target

#endif // _SCNUM_H_