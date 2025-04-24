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


// Inputs:
//      struct trap_fram * tfr: trap frame when exception handler calls this function
//
// Outputs:
//      None
//
// Description:
//      Updates sepc and calls the internal syscall() function, 
//      stores results in a0 of trap frame
//
// Side Effects:
//      Modifies trap frame and calls syscall()
//
void handle_syscall(struct trap_frame * tfr) {  
    //Continue from next instruction
    tfr->sepc += 4;
    
    //Call the syscall, store its output in a0, and return
    tfr->a0 = syscall(tfr);
    return;
}

// INTERNAL FUNCTION DEFINITIONS
//


// Inputs:
//      struct trap_fram * tfr: trap frame from handle_syscall()
//
// Outputs:
//      int64_t: output of specific syscall or negative if error
//
// Description:
//      Uses a switch statement on a7 from trap frame to call a specific syscall function
//      Uses trap frame entries a0-a6 as inputs and returns the output
//      If the number in a7 is invalid, returns a negative number
//
// Side Effects:
//      Calls a specific syscall function
//
int64_t syscall(const struct trap_frame * tfr) {
    //Switch statement calls syscall function base on number in a7 of trap frame
    //Returns output of the syscall function
    switch(tfr->a7){
        case SYSCALL_EXIT:
            return sysexit();
            break;
        case SYSCALL_EXEC:
            return sysexec((int)tfr->a0, (int)tfr->a1, (char **)tfr->a2);
            break;
        case SYSCALL_FORK:
            return sysfork(tfr);
            break;
        case SYSCALL_WAIT:
            return syswait((int)tfr->a0);
            break;
        case SYSCALL_PRINT: 
            return sysprint((const char *)tfr->a0);
            break;
        case SYSCALL_USLEEP:
            return sysusleep((unsigned long)tfr->a0);
            break;
        case SYSCALL_DEVOPEN:
            return sysdevopen((int)tfr->a0, (const char *)tfr->a1, (int)tfr->a2);
            break;
        case SYSCALL_FSOPEN:
            return sysfsopen((int)tfr->a0, (const char *)tfr->a1);
            break;
        case SYSCALL_CLOSE:
            return sysclose((int)tfr->a0);
            break;
        case SYSCALL_READ:
            return sysread((int)tfr->a0, (void *)tfr->a1, (size_t)tfr->a2);
            break;
        case SYSCALL_WRITE:
            return syswrite((int)tfr->a0, (void *)tfr->a1, (size_t)tfr->a2);
            break;
        case SYSCALL_IOCTL:
            return sysioctl((int)tfr->a0, (int)tfr->a1, (void *)tfr->a2);
            break;
        case SYSCALL_PIPE:
            return syspipe((int *)tfr->a0, (int *)tfr->a1);
            break;
        default:
            return -ENOTSUP;    //If a7 doesn't match supported functions, return error
            break;

    }
}



// Inputs:
//      None
//
// Outputs:
//      None
//
// Description:
//      Exits the current process by calling process_exit()
//
// Side Effects:
//      Exits the current process
//
int sysexit(void) {
    //Exit the current process
    process_exit();
    return 0; 
}




int sysexec(int fd, int argc, char ** argv) {
    return 0;
}



int sysfork(const struct trap_frame * tfr) {
    return 0; 
}

// Inputs:
//      int tid: thread ID of child process to wait for exit
//
// Outputs:
//      int: thread ID of child process exited
//
// Description:
//      Calls thread_join to wait for the child process with specified tid to exit
//      If tid=0 waits for any child of current process to exit, if no children or
//      specified child process DNE then returns error
//
// Side Effects:
//      Calls thread_join() which can yield control of current thread and reclaim
//      exited child threads
//
int syswait(int tid) {
    //Call thread_join() and retun the thread ID of exited child process, 
    //if no child processes or tid is not child return error value
    int rid = thread_join(tid);
    if(rid < 0) return -ECHILD;
    return rid;
}



int sysprint(const char * msg) {
    char buffer[512];
    if (copyinstr((void*) msg, buffer, sizeof(buffer), 0) < 0) {
        return -EINVAL;
    }
    kprintf("%s", buffer);
    return 0;
}

// Inputs:
//      unsigned long us: Number of microseconds to sleep for
//
// Outputs:
//      int: return 0 on completion
//
// Description:
//      If the timer is not already initialized, initialize it
//      Use an alarm to sleep the process for us many microseconds
//
// Side Effects:
//      Will initialize the timer if not already done
//      Creates an alarm and yields control of process to sleep
//
int sysusleep(unsigned long us) {
    //Use an alarm to sleep for us microseconds, initialize the timer if needed
    if(!timer_initialized)
        timer_init();
    sleep_us(us);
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
    struct process *proc = current_process();
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd]) {
        return -EBADFD;
    }
    if (!buf || bufsz == 0) {
        return -EINVAL;
    }

    struct io *io = proc->fd_table[fd];
    int toReturn = 0;

    if (!io || !io->intf || !io->intf->cntl) {
        return -EINVAL;
    }

    void *arg2 = NULL;
    size_t arg_size = 0;

    switch(cmd) {
        case IOCTL_GETBLKSZ:
        case IOCTL_GETPOS:
        case IOCTL_GETEND:
            break;
        case IOCTL_SETPOS:
        case IOCTL_SETEND:
            arg_size = sizeof(unsigned long long);
            break;
        default:
            break;
    }

    if (arg_size > 0) {
        arg2 = kmalloc(arg_size);
        if (!arg2) return -EINVAL;
        if (memcpy(arg, arg2, arg_size)) {
            kfree(arg2);
            return -EINVAL;
        }
    } else {
        arg2 = arg;
    }

    toReturn = io->intf->cntl(io, cmd, arg2);

    if (toReturn >= 0) {
        switch(cmd) {
            case IOCTL_GETBLKSZ:
            case IOCTL_GETPOS:
            case IOCTL_GETEND: 
                if (memcpy(arg2, arg, arg_size)) {
                    ret = -EINVAL;
                }
                break;
        }
    }

    if (arg_size > 0) {
        kfree(arg2);
    }

    return toReturn;
}



int syspipe(int * wfdptr, int * rfdptr) {
    return 0;
}


// Inputs:
//      const char * name: Name of file to create in fs
//
// Outputs:
//      int: return 0 if succesful and negative value if error
//
// Description:
//      Create a new file of size 0 in the filesystem with the specified name
//      If an error occurs, return a negative value
//
// Side Effects:
//      calls ktfs_create()
//
int sysfscreate(const char* name) {
    int res = ktfs_create(name);
    if (res < 0){
        kprintf("sysfscreate: Error");
    }
    return res; 
}



// Inputs:
//      const char * name: Name of file to delete from
//
// Outputs:
//      int: return 0 if succesful and negative value if error
//
// Description:
//      Delete a file in the filesystem with the specified name
//      If an error occurs, return a negative value
//
// Side Effects:
//      calls ktfs_delete()
//
int sysfsdelete(const char* name) {
    int res = ktfs_delete(name);
    if (res < 0){
        kprintf("sysfsdelete: Error");
    }
    return res; 
}

