/*! @file syscall.c
    @brief system call handlers 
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
#include "heap.h"
#include "string.h"
#include "fsinfo.h"

#define USER_IO_CHUNK ((long)(16 * PAGE_SIZE)) ///< Most bytes _read and _write map and move at a time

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

static int sysfsrename(const char * oldpath, const char * newpath);
static int sysfsmkdir(const char * path);
static int sysfsrmdir(const char * path);
static int sysfschdir(const char * path);
static int sysfsgetcwd(char * buf, size_t bufsz);
static int sysfsreaddir(const char * path, int index, struct fsinfo * info);
static int sysfsstat(const char * path, struct fsinfo * info);
static int sysfslink(const char * oldpath, const char * newpath);
static int sysfssymlink(const char * target, const char * linkpath);
static long sysfsreadlink(const char * path, char * buf, size_t bufsz);

static int make_abs_path(const char * path, char * out);
// EXPORTED FUNCTION DEFINITIONS
//


/**
 * Updates sepc and calls the internal syscall() function,
 * stores results in a0 of trap frame
 *
 * @param tfr trap frame when exception handler calls this function
 *
 * @note Side effects: Modifies trap frame and calls syscall()
 */
void handle_syscall(struct trap_frame * tfr) {  
    //Continue from next instruction
    tfr->sepc += 4;
    
    //Call the syscall, store its output in a0, and return
    tfr->a0 = syscall(tfr);
    return;
}

// INTERNAL FUNCTION DEFINITIONS
//


/**
 * Uses a switch statement on a7 from trap frame to call a specific syscall function
 * Uses trap frame entries a0-a6 as inputs and returns the output
 * If the number in a7 is invalid, returns a negative number
 *
 * @param tfr trap frame from handle_syscall()
 *
 * @return int64_t: output of specific syscall or negative if error
 *
 * @note Side effects: Calls a specific syscall function
 */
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
        case SYSCALL_FSRENAME:
            return sysfsrename((const char *)tfr->a0, (const char *)tfr->a1);
        case SYSCALL_FSMKDIR:
            return sysfsmkdir((const char *)tfr->a0);
        case SYSCALL_FSRMDIR:
            return sysfsrmdir((const char *)tfr->a0);
        case SYSCALL_FSCHDIR:
            return sysfschdir((const char *)tfr->a0);
        case SYSCALL_FSGETCWD:
            return sysfsgetcwd((char *)tfr->a0, (size_t)tfr->a1);
        case SYSCALL_FSREADDIR:
            return sysfsreaddir((const char *)tfr->a0, (int)tfr->a1, (struct fsinfo *)tfr->a2);
        case SYSCALL_FSSTAT:
            return sysfsstat((const char *)tfr->a0, (struct fsinfo *)tfr->a1);
        case SYSCALL_FSLINK:
            return sysfslink((const char *)tfr->a0, (const char *)tfr->a1);
        case SYSCALL_FSSYMLINK:
            return sysfssymlink((const char *)tfr->a0, (const char *)tfr->a1);
        case SYSCALL_FSREADLINK:
            return sysfsreadlink((const char *)tfr->a0, (char *)tfr->a1, (size_t)tfr->a2);
        default:
            return -ENOTSUP;    //If a7 doesn't match supported functions, return error
            break;

    }
}



/**
 * Exits the current process by calling process_exit()
 *
 * @return int: does not return
 *
 * @note Side effects: Exits the current process
 */
int sysexit(void) {
    //Exit the current process
    process_exit();
    return 0; 
}



/**
 * Performs validity checks on fd and argv, removes io at fd from iotable
 * Calls process exec on arguments passed into this function
 *
 * @param fd file descriptor containing io of elf executable to call process_exec on
 * @param argc number of arguments passed to process
 * @param argv pointer to argument strings to process
 *
 * @return int: returns possible error code of process_exec
 *
 * @note Side effects: Calls process_exec and edits the iotable
 */
int sysexec(int fd, int argc, char ** argv) {
    struct process * proc = current_process();
    //Ensure that fd is valid and contains an io endpoint in the iotab
    if (fd < 0 || fd >= PROCESS_IOMAX || proc->iotab[fd] == NULL) {
        kprintf("sysexec: Error invalid fd\n");
        return -EBADFD;
    }
    if(argc < 0 || (argc != 0 && argv == NULL)){
        kprintf("sysexec: bad argv\n");
        return -EBADFD;
    }

    //Check argv and every argument string before the fd is taken, so a bad
    //argv leaves the fd open (build_stack copies them with the kernel's access).
    //The limits are build_stack's: argv[] (with its NULL) and all the strings
    //must fit in the first stack page
    if(argc > 0){
        if((size_t)argc >= PAGE_SIZE / sizeof(char *)) return -EINVAL;
        int res = prepare_user_range(argv, argc * sizeof(char *), 0);
        size_t total = (argc + 1) * sizeof(char *);
        for(int i = 0; res == 0 && i < argc; i++){
            res = validate_user_string(argv[i], PAGE_SIZE);
            if(res == 0){
                total += strlen(argv[i]) + 1;
                if(total > PAGE_SIZE) res = -EINVAL;
            }
        }
        if(res < 0){
            kprintf("sysexec: bad argv\n");
            return res;
        }
    }

    //Close io object in iotab before calling process_exec
    struct io * exeio = proc->iotab[fd];
    proc->iotab[fd] = 0;

    //Call process_exec on the with the io endpoint and passed arguments as args
    int result = process_exec(exeio, argc, argv);

    //Return the result of process_exec
    return result;
}



/**
 * Creates a child process that is a copy of the current one, by calling
 * process_fork(). The child resumes from the same trap frame with a0 = 0.
 *
 * @param tfr trap frame of the fork system call
 *
 * @return int: thread ID of the child, or a negative error code
 */
int sysfork(const struct trap_frame * tfr) {
    if(!tfr) return -EINVAL;

    int child_pid = process_fork(tfr);

    return child_pid;
}

/**
 * Calls thread_join to wait for the child process with specified tid to exit
 * If tid=0 waits for any child of current process to exit, if no children or
 * specified child process DNE then returns error
 *
 * @param tid thread ID of child process to wait for exit
 *
 * @return int: thread ID of child process exited
 *
 * @note Side effects: Calls thread_join() which can yield control of current thread and reclaim
 *       exited child threads
 */
int syswait(int tid) {
    //Call thread_join() and retun the thread ID of exited child process, 
    //if no child processes or tid is not child return error value
    int rid = thread_join(tid);
    if(rid < 0) return -ECHILD;
    return rid;
}

/**
 * Checks a string passed in from user space.
 *
 * @param msg string pointer from the user, or NULL
 *
 * @return int: 0 if msg is NULL or a NULL-terminated string (at most 512
 *         bytes) in readable user memory, -EFAULT for a bad address and
 *         -EINVAL if it is not NULL-terminated
 */
int help_valid_str(const char * msg){
    if(msg == NULL){
        return 0;
    }
    return validate_user_string(msg, 512);
}


/**
 * Prints a message from a user program on the console, prefixed with the
 * thread's name and id.
 *
 * @param msg NULL-terminated string in user memory
 *
 * @return int: 0 on success, or the error from help_valid_str()
 */
int sysprint(const char * msg) {
    //Loop through msg to check if msg is null-terminated, return an error if not
    int res = help_valid_str(msg);
    if(res < 0){
        kprintf("sysprint: Error bad or not NULL-terminated message\n");
        return res;
    }
    kprintf("Thread <%s:%d> %s", thread_name(running_thread()), running_thread(), msg);
    return 0;
}

/**
 * If the timer is not already initialized, initialize it
 * Use an alarm to sleep the process for us many microseconds
 *
 * @param us Number of microseconds to sleep for
 *
 * @return int: return 0 on completion
 *
 * @note Side effects: Will initialize the timer if not already done
 *       Creates an alarm and yields control of process to sleep
 */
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
    if (name == NULL) return -EINVAL;
    int res = help_valid_str(name);
    if(res < 0){
        kprintf("sysdevopen: Error bad or not NULL-terminated name\n");
        return res;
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

    //Turn the name into an absolute path (also checks it is NULL terminated)
    char *path = kmalloc(PROCESS_CWD_MAX);
    if (path == NULL) return -ENOMEM;
    int res = make_abs_path(name, path);
    if(res < 0){
        kfree(path);
        return res;
    }

    //Open an io file and add it to the io table
    struct io *fsio;
    int toReturn = fsopen(path, &fsio);
    kfree(path);
    if (toReturn < 0) {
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
    //The kernel writes into buf: it must be writable user memory
    int valid = validate_user_range(buf, bufsz, 1);
    if (valid < 0) {
        kprintf("sysread: Error bad buffer\n");
        return valid;
    }

    //Read a chunk at a time, mapping the chunk's untouched pages first: the
    //kernel must not fault on user memory, and mapping one chunk at a time
    //keeps a big buffer from using RAM for pages the data never reaches
    struct io *io = proc->iotab[fd];
    long done = 0;
    int use_readat = 0;   //io has no read: read at offsets instead (#14)
    while ((size_t)done < bufsz) {
        long n = (bufsz - done < USER_IO_CHUNK) ? (long)(bufsz - done) : USER_IO_CHUNK;
        int res = fault_in_user_range((char *)buf + done, n, 1);
        if (res < 0)
            return (done > 0) ? done : res;

        long got = use_readat ? ioreadat(io, done, (char *)buf + done, n)
                              : ioread(io, (char *)buf + done, n);
        if (got < 0 && done == 0 && !use_readat) {
            use_readat = 1;
            got = ioreadat(io, 0, buf, n);
        }
        if (got < 0) {
            if (done > 0)
                return done;
            kprintf("sysread: Error io read and readat unsuccesful\n");
            return -EINVAL;
        }
        done += got;
        if (got < n)
            break;   //End of file, or no more data for now
    }
    return done;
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
    //The kernel reads from buf: it must be readable user memory
    int valid = validate_user_range(buf, len, 0);
    if (valid < 0) {
        kprintf("syswrite: Error bad buffer\n");
        return valid;
    }

    //Write a chunk at a time, mapping the chunk's untouched pages first (the
    //kernel must not fault on user memory; untouched pages read as zeros)
    struct io *io = proc->iotab[fd];
    long done = 0;
    int use_writeat = 0;   //io has no write: write at offsets instead (#14)
    while ((size_t)done < len) {
        long n = (len - done < USER_IO_CHUNK) ? (long)(len - done) : USER_IO_CHUNK;
        int res = fault_in_user_range((const char *)buf + done, n, 0);
        if (res < 0)
            return (done > 0) ? done : res;

        long put = use_writeat ? iowriteat(io, done, (const char *)buf + done, n)
                               : iowrite(io, (const char *)buf + done, n);
        if (put <= 0 && done == 0 && !use_writeat) {
            use_writeat = 1;
            put = iowriteat(io, 0, buf, n);
        }
        if (put <= 0) {
            if (done > 0)
                return done;
            kprintf("syswrite: Error io write and writeat unsuccesful\n");
            return -EINVAL;
        }
        done += put;
        if (put < n)
            break;
    }
    return done;
}


/**
 * Sends a control command to an open file descriptor. The argument is an
 * unsigned long long in user memory (written for GETEND and GETPOS, read for
 * SETEND and SETPOS, ignored for GETBLKSZ).
 *
 * @param fd file descriptor
 * @param cmd IOCTL_ command
 * @param arg pointer to the argument in user memory
 *
 * @return int: result of ioctl(), or -EBADFD, -EINVAL, -ENOTSUP or -EFAULT
 */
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

    //GETEND/GETPOS write *arg, SETEND/SETPOS read it, GETBLKSZ ignores it
    if(cmd != IOCTL_GETBLKSZ){
        int writable = (cmd == IOCTL_GETEND || cmd == IOCTL_GETPOS);
        int valid = prepare_user_range(arg, sizeof(unsigned long long), writable);
        if(valid < 0){
            kprintf("sysioctl: Error bad arg\n");
            return valid;
        }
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


/**
 * If wfdptr or rfdptr are negative, find a free fd in the table for them
 * Call create_pipe and assign the wio and rio to wfdptr and rfdptr in the io table
 *
 * @param wfdptr pointer to fd to assign writeable io to, if negative find a valid one
 * @param rfdptr pointer to fd to assign readable io to, if negative find a valid one
 *
 * @return int: return 0 if succesful, -EBADFD if fd error, -EMFILE if no fd left
 *         in iotab, and -ENOMEM if the pipe cannot be allocated
 *
 * @note Side effects: Modifies the io table of the current process and creates a pipe
 */
int syspipe(int * wfdptr, int * rfdptr) {
    //Check for NULL fd pointers, return error if either is NULL
    if(wfdptr == NULL || rfdptr == NULL){
        kprintf("syspipe(): Error NULL pointer input");
        return -EBADFD;
    }
    //The kernel reads and writes both fds
    int valid = prepare_user_range(wfdptr, sizeof(int), 1);
    if(valid == 0) valid = prepare_user_range(rfdptr, sizeof(int), 1);
    if(valid < 0){
        kprintf("syspipe(): Error bad pointer input");
        return valid;
    }

    struct process *proc = current_process();
    int wfd = *wfdptr;
    int rfd = *rfdptr;

    //A negative fd means "choose one": take the lowest free fd, and for the
    //read end one that is not the write end's (the two searches used to pick
    //the same, last free fd, so a pipe with both fds chosen always failed)
    if(wfd < 0){
        for(int i = 0; i < PROCESS_IOMAX && wfd < 0; i++){
            if(proc->iotab[i] == NULL)
                wfd = i;
        }
        if(wfd < 0){
            kprintf("syspipe(): Error no free fd in iotab for *wfdptr");
            return -EMFILE;
        }
    }
    if(rfd < 0){
        for(int i = 0; i < PROCESS_IOMAX && rfd < 0; i++){
            if(proc->iotab[i] == NULL && i != wfd)
                rfd = i;
        }
        if(rfd < 0){
            kprintf("syspipe(): Error no free fd in iotab for *rfdptr");
            return -EMFILE;
        }
    }

    //Check to ensure that provided or found fd are valid
    if(rfd == wfd || rfd >= PROCESS_IOMAX || wfd >= PROCESS_IOMAX){
        kprintf("syspipe(): Error invalid fd");
        return -EBADFD;
    }
    if(proc->iotab[rfd] != NULL || proc->iotab[wfd] != NULL){
        kprintf("syspipe(): Error provided fd is occupied in iotab");
        return -EBADFD;
    }

    //Create the pipe and store its read and write io pointers in iotab
    struct io * wio = NULL;
    struct io * rio = NULL;
    int result = create_pipe(&wio, &rio);
    if(result < 0){
        kprintf("syspipe(): Error cannot create pipe");
        return result;
    }

    proc->iotab[wfd] = wio;
    proc->iotab[rfd] = rio;

    //Report the fds only once the pipe exists
    *wfdptr = wfd;
    *rfdptr = rfd;
    return 0;
}


/**
 * Create a new file of size 0 in the filesystem with the specified name
 * If an error occurs, return a negative value
 *
 * @param name Name of file to create in fs
 *
 * @return int: return 0 if succesful and negative value if error
 *
 * @note Side effects: calls ktfs_create()
 */
int sysfscreate(const char* name) {
    char *path = kmalloc(PROCESS_CWD_MAX);
    if (path == NULL) return -ENOMEM;
    int res = make_abs_path(name, path);
    if (res == 0) res = fscreate(path);
    kfree(path);
    return res;
}



/**
 * Delete a file in the filesystem with the specified name
 * If an error occurs, return a negative value
 *
 * @param name Name of file to delete from
 *
 * @return int: return 0 if succesful and negative value if error
 *
 * @note Side effects: calls ktfs_delete()
 */
int sysfsdelete(const char* name) {
    char *path = kmalloc(PROCESS_CWD_MAX);
    if (path == NULL) return -ENOMEM;
    int res = make_abs_path(name, path);
    if (res == 0) res = fsdelete(path);
    kfree(path);
    return res;
}


/**
 * Ensures that oldfd is valid and full and new fd is valid. If newfd is
 * already open, it is closed first (dup2 semantics). Adds a reference to
 * io ptr in oldref, increments refcnt, and stores it in newref
 *
 * @param oldfd file descriptor that is index to io pointer to duplicate in iotab
 * @param newfd file descriptor that is index in iotab where duplicate is stored
 *
 * @return int: fd of new reference to duplicated io pointer
 *
 * @note Side effects: Modifies iotab and increments refcnt of io object
 */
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


/**
 * Turns a user path into an absolute, normalized path: relative paths start at the
 * calling process's current directory, empty and "." components are dropped and
 * ".." removes the previous component (".." at the root stays at the root).
 *
 * @param path User path (must be NULL terminated within 512 bytes)
 * @param out Buffer of PROCESS_CWD_MAX bytes for the result
 *
 * @return int: 0 on success, -EINVAL for a missing or unterminated string, -EFAULT
 *         for a string outside readable user memory, -ENOENT for an empty path,
 *         -ENAMETOOLONG if the result does not fit
 */
static int make_abs_path(const char * path, char * out) {
    if (path == NULL) return -EINVAL;
    int valid = help_valid_str(path);
    if (valid < 0) return valid;
    if (*path == '\0') return -ENOENT;

    size_t len = 0;
    out[0] = '\0';

    //First walk the current directory (for relative paths), then the path itself
    for (int pass = 0; pass < 2; pass++) {
        const char *p = (pass == 1) ? path : (path[0] == '/' ? "" : current_process()->cwd);

        while (*p != '\0') {
            while (*p == '/') p++;
            if (*p == '\0') break;

            const char *end = p;
            while (*end != '\0' && *end != '/') end++;
            size_t n = end - p;

            if (n == 1 && p[0] == '.') {
                //"." stays in the same directory
            } else if (n == 2 && p[0] == '.' && p[1] == '.') {
                //".." drops the last component
                while (len > 0 && out[len - 1] != '/') len--;
                if (len > 0) len--;
                out[len] = '\0';
            } else {
                if (len + 1 + n + 1 > PROCESS_CWD_MAX) return -ENAMETOOLONG;
                out[len++] = '/';
                memcpy(out + len, p, n);
                len += n;
                out[len] = '\0';
            }
            p = end;
        }
    }

    if (len == 0) {
        out[0] = '/';
        out[1] = '\0';
    }
    return 0;
}

/**
 * Renames or moves a file, symbolic link or directory
 *
 * @param oldpath Existing path
 * @param newpath New path
 *
 * @return int: 0 on success, negative error code otherwise
 *
 * @note Side effects: calls fsrename()
 */
int sysfsrename(const char * oldpath, const char * newpath) {
    char *a = kmalloc(PROCESS_CWD_MAX);
    char *b = kmalloc(PROCESS_CWD_MAX);
    int res = (a && b) ? 0 : -ENOMEM;
    if (res == 0) res = make_abs_path(oldpath, a);
    if (res == 0) res = make_abs_path(newpath, b);
    if (res == 0) res = fsrename(a, b);
    if (a) kfree(a);
    if (b) kfree(b);
    return res;
}

/**
 * Creates a directory
 *
 * @param path Path of the new directory
 *
 * @return int: 0 on success, negative error code otherwise
 *
 * @note Side effects: calls fsmkdir()
 */
int sysfsmkdir(const char * path) {
    char *abs = kmalloc(PROCESS_CWD_MAX);
    if (abs == NULL) return -ENOMEM;
    int res = make_abs_path(path, abs);
    if (res == 0) res = fsmkdir(abs);
    kfree(abs);
    return res;
}

/**
 * Removes an empty directory
 *
 * @param path Path of the directory
 *
 * @return int: 0 on success, negative error code otherwise
 *
 * @note Side effects: calls fsrmdir()
 */
int sysfsrmdir(const char * path) {
    char *abs = kmalloc(PROCESS_CWD_MAX);
    if (abs == NULL) return -ENOMEM;
    int res = make_abs_path(path, abs);
    if (res == 0) res = fsrmdir(abs);
    kfree(abs);
    return res;
}

/**
 * Changes the current directory of the calling process
 *
 * @param path Directory to change to
 *
 * @return int: 0 on success, -ENOTDIR if path is not a directory, negative error code otherwise
 *
 * @note Side effects: Modifies the process's cwd
 */
int sysfschdir(const char * path) {
    struct fsinfo info;
    char *abs = kmalloc(PROCESS_CWD_MAX);
    if (abs == NULL) return -ENOMEM;
    int res = make_abs_path(path, abs);
    if (res == 0) res = fsstat(abs, &info);
    if (res == 0 && info.type != FSINFO_TYPE_DIR) res = -ENOTDIR;
    if (res == 0) memcpy(current_process()->cwd, abs, PROCESS_CWD_MAX);
    kfree(abs);
    return res;
}

/**
 * Copies the current directory of the calling process into buf
 *
 * @param buf User buffer
 * @param bufsz Size of buf
 *
 * @return int: Length of the path, -EINVAL if buf is NULL or too small
 */
int sysfsgetcwd(char * buf, size_t bufsz) {
    const char *cwd = current_process()->cwd;
    size_t len = strlen(cwd);
    if (buf == NULL || bufsz < len + 1) return -EINVAL;
    int valid = prepare_user_range(buf, len + 1, 1);
    if (valid < 0) return valid;
    memcpy(buf, cwd, len + 1);
    return (int)len;
}

/**
 * Returns information about the index-th entry of a directory
 *
 * @param path Directory path
 * @param index Entry index starting at 0
 * @param info User struct to fill
 *
 * @return int: 0 on success, -ENOENT past the last entry, negative error code otherwise
 *
 * @note Side effects: calls fsreaddir()
 */
int sysfsreaddir(const char * path, int index, struct fsinfo * info) {
    if (info == NULL) return -EINVAL;
    int valid = prepare_user_range(info, sizeof *info, 1);
    if (valid < 0) return valid;
    char *abs = kmalloc(PROCESS_CWD_MAX);
    if (abs == NULL) return -ENOMEM;
    int res = make_abs_path(path, abs);
    if (res == 0) res = fsreaddir(abs, index, info);
    kfree(abs);
    return res;
}

/**
 * Returns information about a path, following symbolic links
 *
 * @param path Path to examine
 * @param info User struct to fill
 *
 * @return int: 0 on success, negative error code otherwise
 *
 * @note Side effects: calls fsstat()
 */
int sysfsstat(const char * path, struct fsinfo * info) {
    if (info == NULL) return -EINVAL;
    int valid = prepare_user_range(info, sizeof *info, 1);
    if (valid < 0) return valid;
    char *abs = kmalloc(PROCESS_CWD_MAX);
    if (abs == NULL) return -ENOMEM;
    int res = make_abs_path(path, abs);
    if (res == 0) res = fsstat(abs, info);
    kfree(abs);
    return res;
}

/**
 * Creates a hard link newpath for the existing file oldpath
 *
 * @param oldpath Existing file
 * @param newpath New name
 *
 * @return int: 0 on success, negative error code otherwise
 *
 * @note Side effects: calls fslink()
 */
int sysfslink(const char * oldpath, const char * newpath) {
    char *a = kmalloc(PROCESS_CWD_MAX);
    char *b = kmalloc(PROCESS_CWD_MAX);
    int res = (a && b) ? 0 : -ENOMEM;
    if (res == 0) res = make_abs_path(oldpath, a);
    if (res == 0) res = make_abs_path(newpath, b);
    if (res == 0) res = fslink(a, b);
    if (a) kfree(a);
    if (b) kfree(b);
    return res;
}

/**
 * Creates a symbolic link. The target is stored exactly as given (a relative target
 * is resolved from the link's directory when the link is used).
 *
 * @param target Path the link points to
 * @param linkpath Path of the new link
 *
 * @return int: 0 on success, negative error code otherwise
 *
 * @note Side effects: calls fssymlink()
 */
int sysfssymlink(const char * target, const char * linkpath) {
    if (target == NULL) return -EINVAL;
    int valid = help_valid_str(target);
    if (valid < 0) return valid;
    char *abs = kmalloc(PROCESS_CWD_MAX);
    if (abs == NULL) return -ENOMEM;
    int res = make_abs_path(linkpath, abs);
    if (res == 0) res = fssymlink(target, abs);
    kfree(abs);
    return res;
}

/**
 * Reads the target of a symbolic link into buf (null-terminated)
 *
 * @param path Path of the link
 * @param buf User buffer
 * @param bufsz Size of buf
 *
 * @return long: Length of the target, negative error code otherwise
 *
 * @note Side effects: calls fsreadlink()
 */
long sysfsreadlink(const char * path, char * buf, size_t bufsz) {
    if (buf == NULL || bufsz == 0) return -EINVAL;
    int valid = validate_user_range(buf, bufsz, 1);
    if (valid < 0) return valid;
    //Read the target into a kernel page, then map and fill only the user bytes
    //it needs: bufsz may be much larger than any target (paths are short)
    size_t n = (bufsz < PAGE_SIZE) ? bufsz : PAGE_SIZE;
    char *target = alloc_phys_page();
    if (target == NULL) return -ENOMEM;
    char *abs = kmalloc(PROCESS_CWD_MAX);
    if (abs == NULL) {
        free_phys_page(target);
        return -ENOMEM;
    }
    long res = make_abs_path(path, abs);
    if (res == 0) res = fsreadlink(abs, target, (long)n);
    if (res >= 0) {
        int copy = fault_in_user_range(buf, res + 1, 1);   //target and its NUL
        if (copy < 0) res = copy;
        else memcpy(buf, target, res + 1);
    }
    kfree(abs);
    free_phys_page(target);
    return res;
}
