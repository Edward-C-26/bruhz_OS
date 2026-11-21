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

static int sysiodup(int oldfd, int newfd);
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
        case SYSCALL_FSCREATE:
            return sysfscreate((const char *)tfr->a0);
            break;
        case SYSCALL_FSDELETE:
            return sysfsdelete((const char *)tfr->a0);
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
        case SYSCALL_IODUP:
            return sysiodup((int)tfr->a0, (int)tfr->a1);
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



// Inputs:
//      int fd: file descriptor containing io of elf executable to call process_exec on
//      int argc: number of arguments passed to process
//      char** argv: pointer to argument strings to process
//
// Outputs:
//      int: returns possible error code of process_exec
//
// Description:
//      Performs validity checks on fd and argv, removes io at fd from iotable
//      Calls process exec on arguments passed into this function
//
// Side Effects:
//      Calls process_exec and edits the iotable
//
int sysexec(int fd, int argc, char ** argv) {
    struct process * proc = current_process();
    //Ensure that fd is valid and contains an io endpoint in the iotab
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd] == NULL) {
        kprintf("sysexec: Error invalid fd\n");
        return -EBADFD;
    }
    if(argc != 0 && argv == NULL){
        kprintf("sysexec: bad argv\n");
        return -EBADFD;
    }

    //Close io object in iotab before calling process_exec
    struct io * exeio = proc->iotab[fd];
    proc->iotab[fd] = 0;

    //Call process_exec on the with the io endpoint and passed arguments as args
    int result = process_exec(exeio, argc, argv);

    //Return the result of process_exec
    return result;
}



int sysfork(const struct trap_frame * tfr) {
    if(!tfr) return -EINVAL;

    int child_pid = process_fork(tfr);

    return child_pid;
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

//Returns error if msg is not NULL-terminated, returnes 0 if it is
int help_valid_str(const char * msg){
    if(msg == NULL){
        return 0;
    }
    int valid = 0;
    for (int i = 0; i < 512; i++){
        if(msg[i] == '\0'){
            valid = 1;
            break;
        }
    }
    if (valid == 0){
        return -EINVAL;
    }
    return 0;
}


int sysprint(const char * msg) {
    //Loop through msg to check if msg is null-terminated, return an error if not
    int res = help_valid_str(msg);
    if(res < 0){
        kprintf("sysprint: Error name is not NULL-terminated\n");
        return -EINVAL;
    }
    kprintf("Thread <%s:%d> %s", thread_name(running_thread()), running_thread(), msg);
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


/**
 * @brief Opens unique device instance for current process.
 * 
 * @param fd: the file descriptor number
 * @param name: string name of device
 * @param instno: instance number of virtualized device
 * @return int: fd number if successful, else return error that occured. -EMFILE, if there are no available fds, or -EBADFD, if the fd is not valid or unused
 */
int sysdevopen(int fd, const char * name, int instno) {
    struct process *proc = current_process();

    //If fd == -1, allocate valid and unused file descriptor
    if(fd == -1){
        //Loop through io table and find the first free spot
        for(int i = 0; i < PROCESS_IOMAX; i++){
            if(!proc->iotab[i]){
                fd = i;
                break;
            }
        }
        //If no free spot was found, return an error
        if(fd == -1){
            kprintf("sysdevopen: Error io table full\n");
            return -EMFILE;
        } 
    }
    //Ensure fd index is within the table and available
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd]) {
        return -EBADFD;
    }

    //Ensure name is a NULL terminated string
    int res = help_valid_str(name);
    if(res < 0){
        kprintf("sysdevopen: Error name is not NULL-terminated\n");
        return -EINVAL;
    }

    //Open an io device and add it to the io table
    struct io *io;
    int toReturn = open_device(name, instno, &io);
    if (toReturn < 0) {
        kprintf("sysdevopen: Unsuccesful device open\n");
        return toReturn;
    }

    proc->iotab[fd] = (struct io*)io;
    return fd;
}

/**
 * @brief Opens file in filesystem for current process. Will allocate a valid and unused file descriptor if fd = -1. 
 *        Otherwise, it will use the file descriptor given, if it is valid and unused.
 * 
 * @param fd: file descriptor number
 * @param name: string name of file
 * @return int: fd number if successful, else return error that occured. -EMFILE, if there are no available fds, or -EBADFD, if the fd is not valid or unused.
 */
int sysfsopen(int fd, const char * name) {
    struct process *proc = current_process();

    //If fd == -1, allocate valid and unused file descriptor
    if(fd == -1){
        //Loop through io table and find the first free spot
        for(int i = 0; i < PROCESS_IOMAX; i++){
            if(proc->iotab[i] == NULL){
                fd = i;
                break;
            }
        }
        //If no free spot was found, return an error
        if(fd == -1){
            kprintf("sysfsopen: Error io table full\n");
            return -EMFILE;
        } 
    }
    //Ensure fd index is within the table and available
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd]) {
        return -EBADFD;
    }

    //Ensure name is a NULL terminated string
    int res = help_valid_str(name);
    if(res < 0){
        kprintf("sysfsopen: Error name is not NULL-terminated\n");
        return -EINVAL;
    }

    //Open an io file and add it to the io table
    struct io *fsio;
    int toReturn = fsopen(name, &fsio);
    if (toReturn < 0) {
        kprintf("sysfsopen: Unsuccesful file open\n");
        return toReturn;
    }

    proc->iotab[fd] = (struct io*)fsio;
    return fd;
}



/**
 * @brief Closes the file or device associated with the provided fd.
 * 
 * @param fd: file descriptor 
 * @return int: 0 on success, -EBADFD on invalid file descriptor or if no file/device is associated with the provided fd
 */
int sysclose(int fd) {
    struct process *proc = current_process();
    //Ensure fd is valid and contains an io endpoint
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd] == NULL) {
        kprintf("sysclose: Error invalid fd: %d\n", fd);
        return -EBADFD;
    }

    //Close an io device and remove it from the io table
    struct io *io = proc->iotab[fd];
    ioclose(io);
    proc->iotab[fd] = NULL;

    return 0;
}


/**
 * @brief Reads from the file/device associated with fd into the given buffer (buf). This function must make sure that at most bufsz number of bytes is 
 *        read into buf, among other validity checks.
 * 
 * @param fd: file descriptor
 * @param buf: buffer to be read into
 * @param bufsz: the size of the buffer
 * @return long: the length of the data read
 */
long sysread(int fd, void * buf, size_t bufsz) {
    struct process *proc = current_process();
    //Ensure fd and buf are valid
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd] == NULL) {
        kprintf("sysread: Error bad fd\n");
        return -EBADFD;
    }
    if (!buf) {
        kprintf("sysread: Error Null buffer\n");
        return -EINVAL;
    }
    if(bufsz == 0){
        return 0;
    }

    struct io *io = proc->iotab[fd];
    long toReturn = 0;

    //Removed since no access to heap0
    /*
    //Buffer ensures that only bufsz char will be transfered
    char * buffer = kmalloc(bufsz);
    if(!buffer){
        kprintf("sysread: Error read buffer allocation fail\n");
        return -EINVAL;
    }
    */

    //Try ioread and readat to the buffer
    toReturn = ioread(io, buf, bufsz);
    if(toReturn < 0){
        toReturn = ioreadat(io, 0, buf, bufsz);
    }
    if(toReturn < 0){
        kprintf("sysread: Error io read and readat unsuccesful\n");
        //kfree(buffer);
        return -EINVAL;
    }
    //Removed since no access to heap0
    /*
    //Copy data from our buffer to the provided buffer
    if(toReturn > 0){
        if(memcpy(buffer, buf, toReturn) == NULL){
            kprintf("sysread: Error memcpy unsuccesful\n");
            return -EINVAL;
        }
    }
    kfree(buffer);
    */
    return toReturn;
}


/**
 * @brief Writes to the file/device from the provided buffer (buf)
 * 
 * @param fd: file descriptor
 * @param buf: buffer to write from
 * @param len: the length of the buffer to write to
 * @return long: the length of char that was transferred
 */
long syswrite(int fd, const void * buf, size_t len) {
    struct process *proc = current_process();
    //Ensure fd and buf are valid
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd] == NULL) {
        kprintf("syswrite: Error bad fd\n");
        return -EBADFD;
    }
    if (!buf) {
        kprintf("syswrite: Error Null buffer\n");
        return -EINVAL;
    }
    if(len == 0){
        return 0;
    }

    struct io *io = proc->iotab[fd];
    long toReturn = 0;

    //Removed since no access to heap0
    /*
    //Buffer ensures that only len char will be transfered
    char * buffer = kmalloc(len);
    if(!buffer){
        kprintf("syswrite: Error write buffer allocation fail\n");
        return -EINVAL;
    }
    

    //Copy data from the provided buffer to our buffer
    if(memcpy(buf, buffer, len) < len){
        kprintf("syswrite: Error memcpy unsuccesful\n");
        return -EINVAL;
    }
    */

    //Try iowrite and writeat to the buffer
    toReturn = iowrite(io, buf, len);
    if(toReturn <= 0){
        toReturn = iowriteat(io, 0, buf, len);
    }
    if(toReturn <= 0){
        kprintf("syswrite: Error io write and writeat unsuccesful\n");
        //kfree(buffer);
        return -EINVAL;
    }
    
    //kfree(buffer);
    return toReturn;
}


int sysioctl(int fd, int cmd, void * arg) {
    struct process *proc = current_process();
    //Ensure that fd is valid and return an error if not
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd] == NULL) {
        kprintf("sysioctl: Error bad fd\n");
        return -EBADFD;
    }

    //Return an error if arg is NULL and cmd != GETBLKSZ which would ignore it
    if(arg == NULL && cmd != IOCTL_GETBLKSZ){
        kprintf("sysioctl: Error NULL arg\n");
        return -EINVAL;
    }

    //Return an ENOTSUP error if cmd is invalid
    if(cmd < IOCTL_GETBLKSZ || cmd > IOCTL_SETPOS || cmd == 1){
        kprintf("sysioctl: Error unsupported cmd\n");
        return -ENOTSUP;
    }

    //Call iocntl on the iotab entry and return its return value
    struct io *io = proc->iotab[fd];
    int toReturn = 0;

    toReturn = ioctl(io, cmd, arg);
    if(toReturn < 0){
        kprintf("sysioctl: Error unsuccesful iocntl\n");
    }
    return toReturn;
}


// Inputs:
//      int * wfdptr: pointer to fd to assign writeable io to, if negative find a valid one
//      int * rfdptr: pointer to fd to assign readable io to, if negative find a valid one
//
// Outputs:
//      int: return 0 if succesful, -EBADFD if fd error, and -EMFILE if no fd left in iotab
//
// Description:
//      If wfdptr or rfdptr are negative, find a free fd in the table for them
//      Call create_pipeline and assign the wio and rio to wfdptr and rfdptr in the io table
//
// Side Effects:
//      Modifies the io table of the current process and creates a pipe
//
int syspipe(int * wfdptr, int * rfdptr) {
    //Check for NULL fd pointers, return error if either is NULL
    if(wfdptr == NULL || rfdptr == NULL){
        kprintf("syspipe(): Error NULL pointer input");
        return -EBADFD;
    }

    struct process *proc = current_process();
    //If *wfdptr is negative, find a free fd in iotab and assign it to *wfdptr
    if(*wfdptr < 0){
        for(int i = 0; i < PROCESS_IOMAX; i++){
            if(proc->iotab[i] == NULL){
                *wfdptr = i;
            }
        }
        if(*wfdptr < 0){
            kprintf("syspipe(): Error no free fd in iotab for *wfdptr");
            return -EMFILE;
        }
    }

    //If *rfdptr is negative, find a free fd in iotab and assign it to *rfdptr
    if(*rfdptr < 0){
        for(int i = 0; i < PROCESS_IOMAX; i++){
            if(proc->iotab[i] == NULL){
                *rfdptr = i;
            }
        }
        if(*rfdptr < 0){
            kprintf("syspipe(): Error no free fd in iotab for *rfdptr");
            return -EMFILE;
        }
    }

    //Check to ensure that provided or found fd are valid
    if(*rfdptr == *wfdptr || *rfdptr >= PROCESS_IOMAX || * wfdptr >= PROCESS_IOMAX){
        kprintf("syspipe(): Error invalid fd");
        return -EBADFD;
    }
    if(proc->iotab[*rfdptr] != NULL || proc->iotab[*wfdptr] != NULL){
        kprintf("syspipe(): Error provided fd is occupied in iotab");
        return -EBADFD;
    }

    //Create the pipe and store its read and write io pointers to *rfdptr and *wfdptr in iotab
    struct io * wio = NULL;
    struct io * rio = NULL;
    create_pipe(&wio, &rio);

    proc->iotab[*wfdptr] = wio;
    proc->iotab[*rfdptr] = rio;

    return 0;   //Succesful syspipe run, wfdptr points to fd of wio and rfdptr points to fd of rio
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
    int res = fscreate(name);
    if (res < 0){
        kprintf("sysfscreate: Error\n");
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
    int res = fsdelete(name);
    if (res < 0){
        kprintf("sysfsdelete: Error\n");
    }
    return res; 
}


// Inputs:
//      int oldfd: file descriptor that is index to io pointer to duplicate in iotab
//      int newfd: file descriptor that is index in iotab where duplicate is stored
//
// Outputs:
//      int: fd of new reference to duplicated io pointer
//
// Description:
//      Ensures that oldfd is valid and full and new fd is valid. If newfd is
//      already open, it is closed first (dup2 semantics). Adds a reference to
//      io ptr in oldref, increments refcnt, and stores it in newref
//
// Side Effects:
//      Modifies iotab and increments refcnt of io object
//
int sysiodup(int oldfd, int newfd){
    struct process *proc = current_process();
    //Ensure that old fd is valid and return an error if not
    if (oldfd < 0 || oldfd >= PROCESS_IOMAX || proc->iotab[oldfd] == NULL) {
        kprintf("sysiodup: Error bad or empty old fd, %d\n", oldfd);
        return -EBADFD;
    }

    //Ensure that new fd is valid and return an error if not
    if (newfd < 0 || newfd >= PROCESS_IOMAX) {
        kprintf("sysiodup: Error bad new fd, %d\n", newfd);
        return -EBADFD;
    }

    //Duplicating an fd onto itself is a no-op
    if (oldfd == newfd)
        return newfd;

    //Close whatever newfd currently refers to before replacing it
    if (proc->iotab[newfd] != NULL)
        ioclose(proc->iotab[newfd]);

    //Increment the reference count of io ptr in old fd and store new io ptr in new fd
    proc->iotab[newfd] = ioaddref(proc->iotab[oldfd]);

    return newfd;   //Return fd of new reference to the io ptr
}

