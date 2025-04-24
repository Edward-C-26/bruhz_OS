/*! @file syscall.c
    @brief system call handlers 
    @copyright Copyright (c) 2024-2025 University of Illinois
    @license SPDX-License-identifier: NCSA
*/



#ifdef SYSCALL_TRACE
#define TRACE
#endif

#ifdef SYSCALL_DEBUG
#define DEBUG
#endif

#include "conf.h"
#include "assert.h"
#include "scnum.h"
#include "process.h"
#include "memory.h"
#include "io.h"
#include "device.h"
#include "fs.h"
#include "intr.h"
#include "timer.h"
#include "error.h"
#include "thread.h"
#include "process.h"

// EXPORTED FUNCTION DECLARATIONS
//

extern void handle_syscall(struct trap_frame * tfr); // called from excp.c

// INTERNAL FUNCTION DECLARATIONS
//

static int64_t syscall(const struct trap_frame * tfr);

static int sysexit(void);
static int sysexec(int fd, int argc, char ** argv);
static int sysfork(const struct trap_frame * tfr);
static int syswait(int tid);
static int sysprint(const char * msg);
static int sysusleep(unsigned long us);

static int sysdevopen(int fd, const char * name, int instno);
static int sysfsopen(int fd, const char * name);

static int sysclose(int fd);
static long sysread(int fd, void * buf, size_t bufsz);
static long syswrite(int fd, const void * buf, size_t len);
static int sysioctl(int fd, int cmd, void * arg);
static int syspipe(int * wfdptr, int * rfdptr);

static int sysfscreate(const char* name); 
static int sysfsdelete(const char* name);
// EXPORTED FUNCTION DEFINITIONS
//



void handle_syscall(struct trap_frame * tfr) {    
}

// INTERNAL FUNCTION DEFINITIONS
//



int64_t syscall(const struct trap_frame * tfr) {
    return -ENOTSUP;
}




int sysexit(void) {
    process_exit();
    return 0; 
}




int sysexec(int fd, int argc, char ** argv) {
    return 0;
}



int sysfork(const struct trap_frame * tfr) {
    return 0; 
}


int syswait(int tid) {
    return -EINVAL;
}



int sysprint(const char * msg) {
    char buffer[512];
    if (copyinstr((void*) msg, buffer, sizeof(buffer), 0) < 0) {
        return -EINVAL;
    }
    kprintf("%s", buffer);
    return 0;
}


int sysusleep(unsigned long us) {
    return 0;
}



int sysdevopen(int fd, const char * name, int instno) {
    struct process *proc = current_process();
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd]) {
        return -EBADFD;
    }

    char names[512];
    if (copyinstr((void*) name, names, sizeof(names), 0) < 0) {
        return -EMFILE;
    }

    struct io *io;
    int toReturn = open_device(names, instno, &io);
    if (toReturn < 0) return toReturn;

    struct io *fsio;
    toReturn = fsopen(names, &fsio);
    if (toReturn < 0) {
        if (io->intf && io->intf->close) {
            io->intf->close(io);
        }
        return toReturn;
    }

    proc->fd_table[fd] = (struct file*)fsio;
    return 0;
}


int sysfsopen(int fd, const char * name) {
    struct process *proc = current_process();
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd]) {
        return -EBADFD;
    }

    char names[512];
    if (copyinstr((void*) name, names, sizeof(names), 0) < 0) {
        return -EMFILE;
    }

    struct io *fsio;
    int toReturn = fsopen(names, &fsio);
    if (toReturn < 0) {
        return toReturn;
    }

    proc->fd_table[fd] = (struct file*)fsio;
    return 0;
}




int sysclose(int fd) {
    struct process *proc = current_process();
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd]) {
        return -EBADFD;
    }

    struct io *io = proc->iotab[fd];
    int toReturn = 0;
    if (io->intf && io->intf->close) {
        ret = io->intf->close(io);
    }

    proc->fd_table[fd] = NULL;
    return toReturn;
}



long sysread(int fd, void * buf, size_t bufsz) {
    struct process *proc = current_process();
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd]) {
        return -EBADFD;
    }
    if (!buf || bufsz == 0) {
        return -EINVAL;
    }

    struct io *io = proc->fd_table[fd];
    long toReturn = 0;

    char * buffer = kmalloc(bufsz);
    if (!buffer) {
        return -EINVAL;
    }

    if (io->intf && io->intf->readat) {
        toReturn = io->intf->readat(io, io->offset, buffer, bufsz);
        if (ret > 0) io->offset += toReturn;
    } else if (io->intf && io->intf->read) {
        toReturn = io->intf->read(io, buffer, bufsz);
    } else {
        kfree(buffer);
        return -ENOSUP;
    }

    if (toReturn > 0) {
        if (memcpy(buffer, buf, toReturn) == NULL) {
            return -EINVAL;
        }
    } 
    kfree(buffer);
    return toReturn;
}



long syswrite(int fd, const void * buf, size_t len) {
    struct process *proc = current_process();
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd]) {
        return -EBADFD;
    }
    if (!buf || bufsz == 0) {
        return -EINVAL;
    }

    struct io *io = proc->fd_table[fd];
    long toReturn = 0;

    char * buffer = kmalloc(bufsz);
    if (!buffer) {
        return -EINVAL;
    }

    if (memcpy(buffer, buf, toReturn) == NULL) {
        kfree(buffer);
        return -EINVAL;
    }

    if (io->intf && io->intf->writeat) {
        toReturn = io->intf->writeat(io, io->offset, buffer, bufsz);
        if (ret > 0) io->offset += toReturn;
    } else if (io->intf && io->intf->write) {
        toReturn = io->intf->write(io, buffer, bufsz);
    } else {
        kfree(buffer);
        return -ENOSUP;
    }

    kfree(buffer);
    return toReturn;
}


int sysioctl(int fd, int cmd, void * arg) {
    return -ENOTSUP;
}



int syspipe(int * wfdptr, int * rfdptr) {
    return 0;
}



int sysfscreate(const char* name) {
    return 0; 
}




int sysfsdelete(const char* name) {
    return 0; 
}

