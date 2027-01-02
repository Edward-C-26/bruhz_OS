/**
 * @file process.c
 * @brief user process
 */



#include "console.h"
#ifdef PROCESS_TRACE
#define TRACE
#endif

#ifdef PROCESS_DEBUG
#define DEBUG
#endif

#include "conf.h"
#include "assert.h"
#include "process.h"
#include "elf.h"
#include "fs.h"
#include "io.h"
#include "string.h"
#include "thread.h"
#include "riscv.h"
#include "trap.h"
#include "memory.h"
#include "heap.h"
#include "error.h"

// COMPILE-TIME PARAMETERS
//


#ifndef NPROC
#define NPROC 16
#endif

// INTERNAL FUNCTION DECLARATIONS
//

/**
 * @brief Builds the initial user stack for exec: argv[] and its strings, at
 * the top of a page that will be mapped as the highest page of user memory.
 * The pointers written into argv[] are user addresses.
 * @param stack kernel address of the stack page
 * @param argc number of arguments
 * @param argv arguments (still in the old program's memory)
 * @return bytes used at the top of the page (a multiple of 16), or -ENOMEM if
 * the arguments do not fit in one page
 */
static int build_stack(void * stack, int argc, char ** argv);


static void fork_func(struct condition * forked, struct trap_frame * tfr);

// INTERNAL GLOBAL VARIABLES
//

/// Process of the main kernel thread, set up by procmgr_init()
static struct process main_proc;

/// All processes, indexed by process index; NULL marks a free slot
static struct process * proctab[NPROC] = {
    &main_proc
};

// EXPORTED GLOBAL VARIABLES
//

/// Set to 1 by procmgr_init()
char procmgr_initialized = 0;

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Initializes process management system. Creates the initial process
 * structure for main kernel thread running at boot. Associates
 * the thread with the process structure and initial kernel memory space.
 * Initializes process's I/O table to be empty. Marks process
 * manager as initialized. Only called once.
 *
 * @note Side effects: Initializes main_proc structure and proctab array, calls running_thread(),
 *       calls active_mspace() for memory space tag, calls thread_set_process(),
 *       sets initialized flag to 1
 */
void procmgr_init(void) {
    assert (memory_initialized && heap_initialized);
    assert (!procmgr_initialized);

    main_proc.idx = 0;
    main_proc.tid = running_thread();
    main_proc.mtag = active_mspace();

    // initialize I/O table
    for(int i=0; i<PROCESS_IOMAX; i++) {
        main_proc.iotab[i] = NULL;
    }

    // start in the root directory
    strncpy(main_proc.cwd, "/", PROCESS_CWD_MAX);

    thread_set_process(main_proc.tid, &main_proc);
    procmgr_initialized = 1;
}

/**
 * Replaces the current process's program with an ELF executable and jumps to
 * it in U-mode. The file is checked before the old program is freed, so a bad
 * file returns an error to the caller; a failure after that (out of memory
 * while loading) ends the process.
 *
 * @param exeio executable; exec takes over this reference and closes it
 * @param argc number of arguments
 * @param argv arguments, copied onto the new user stack
 *
 * @return int: only returns on failure: -ENOMEM, or the error from
 *         elf_checks()
 *
 * @note Side effects: frees the old user memory and regions.
 */
int process_exec(struct io * exeio, int argc, char ** argv) {
    int result = 0;
    struct process *proc = current_process();
    struct thread *thr = NULL;
    uintptr_t entry_point = 0; // for elf entry point
    void *user_stack_phys_page = NULL;
    int stack_size = 0;
    struct trap_frame tf;
    unsigned long* kernel_sp = NULL;

    // get thread struct
    thr = helper_get_tp();
    if(!thr) panic("process_exec: Cannot find thread");
    kernel_sp = helper_kern_anchor();
    if(!kernel_sp) panic("proces_exec: Thread has NULL stack pointer");

    // allocate the new user stack and copy the arguments onto it while argv
    // (which points into the old program's memory) is still mapped
    // exec owns exeio (sysexec already took it out of iotab), so every path
    // below must close it exactly once
    user_stack_phys_page = alloc_phys_page();
    if(user_stack_phys_page == NULL) {
        kprintf("process_exec: Error - Failed to allocate physical page for user stack.\n");
        ioclose(exeio);
        return -ENOMEM;
    }
    stack_size = build_stack(user_stack_phys_page, argc, argv);
    if(stack_size < 0) {
        kprintf("process_exec: Error - build_stack failed.\n");
        free_phys_page(user_stack_phys_page);
        ioclose(exeio);
        return -ENOMEM;
    }

    //validate elf file before freeing mem space
    result = elf_checks(exeio);
    if (result < 0) {
        kprintf("process_exec: Error: bad elf file\n");
        free_phys_page(user_stack_phys_page);
        ioclose(exeio);
        return result;
    }

    // POINT OF NO RETURN: the old program's memory is freed below, so there is
    // no user code left to return an error to. Any failure from here on ends
    // the process instead of returning.

    // prepare mem space: no pages and no regions; elf_load adds a region per
    // segment, the heap and stack regions are added after it
    unmap_and_free_range((void*)UMEM_START_VMA, UMEM_END_VMA - UMEM_START_VMA);
    mregions_reset();

    // load elf executable; elf_load reads every segment into memory, so the
    // file is no longer needed whether it succeeded or not
    result = elf_load(exeio, proc->mtag, &entry_point, NULL);
    ioclose(exeio);
    if(result != 0) {
        kprintf("process_exec: Error - elf_load failed (%d), killing process.\n", result);
        free_phys_page(user_stack_phys_page);
        process_exit();
    }

    // heap and stack: pages are allocated on first use. elf_checks made sure
    // the segments stay below the heap and leave room in the region table
    if(mregion_add(USER_HEAP_START_VMA, USER_HEAP_END_VMA, PTE_R | PTE_W | MREGION_LAZY) < 0 ||
       mregion_add(UMEM_END_VMA - USER_STACK_SIZE, UMEM_END_VMA, PTE_R | PTE_W | MREGION_LAZY) < 0) {
        kprintf("process_exec: Error - cannot add heap and stack regions, killing process.\n");
        free_phys_page(user_stack_phys_page);
        process_exit();
    }

    // map physical page to top of user memory
    uintptr_t user_stack_vma_top = UMEM_END_VMA;
    uintptr_t user_stack_vma_base = user_stack_vma_top - PAGE_SIZE;

    // map with user R/W perms
    void* map_result = map_page(user_stack_vma_base, user_stack_phys_page, PTE_U | PTE_W | PTE_R);
    if(map_result == NULL) {
        kprintf("process_exec: Error - Failed to map user stack page, killing process.\n");
        free_phys_page(user_stack_phys_page);
        process_exit();
    }

    // calculate final user stack pointer val
    uintptr_t user_sp = user_stack_vma_top - stack_size;
    uintptr_t user_argv_addr = user_stack_vma_top - stack_size;

    // prepare trap fram for user mode jump
    memset(&tf, 0, sizeof(tf));

    tf.sp = (void*) user_sp;
    tf.a0 = (long) argc;
    tf.a1 = (long) user_argv_addr;

    tf.sepc = (void*) entry_point;

    tf.tp = (void*)kernel_sp[0];
    tf.gp = (void*)kernel_sp[1];


    // set status register for return to user mode
    unsigned long sstatus = (unsigned long)csrr_sstatus();
    sstatus &= ~RISCV_SSTATUS_SPP;
    sstatus |= RISCV_SSTATUS_SPIE;
    tf.sstatus = (long)sstatus;

    //Trap.S says that a1 should be sp - sizeof(trap frame)
    kernel_sp -= sizeof(struct trap_frame);

    trap_frame_jump(&tf, kernel_sp);

    panic("process_exec: tramp_fram_jump returned unexpected");
    return -EIO; 
}

/**
 * Creates a child by allocating resources (process, thread, trap frame copy),
 * duplicates parent memory space as well as the IO descriptor table, spawns new kernel thread
 * for child and returns child PID.
 *
 * @param tfr Ptr to parent process trap frame at time of fork syscall
 *
 * @return int: Child's PID to parent process on success, error code otherwise
 *
 * @note Side effects: Creates new thread and process. Allocates memory. Increments reference counts for shared IO objs.
 *       Clones address space.
 */
int process_fork(const struct trap_frame * tfr) {
    struct process *parent_proc = current_process();
    struct process *child_proc = NULL;
    int child_pid = -1;
    int child_tid = -1;
    int i;
    struct condition fork_done;
    struct lock fork_lock;

    // find free process slot
    for(i=0; i < NPROC; i++) {
        if(proctab[i] == NULL) {
            child_pid = i;
            break;
        }
    }

    if(child_pid == -1) {
        kprintf("process_fork error: No free process slot.\n");
        return -EMPROC;
    }

    // setup sync
    lock_init(&fork_lock);
    condition_init(&fork_done, "fork_sync");

    //Allocate child process struct
    child_proc = kmalloc(sizeof(struct process));

    // spawn child kernel thread
    child_tid = thread_spawn("child_fork", (void (*)(void))fork_func, (uint64_t)&fork_done, (uint64_t)tfr);
    if(child_tid < 0) {
        // thread spawn failed
        kprintf("proces_fork error: thread_spawn failed.\n");
        kfree(child_proc);
        return child_tid;
    }

    // init child process struct
    child_proc->idx = child_pid;
    child_proc->tid = child_tid;

    // memory space handling
    child_proc->mtag = clone_active_mspace();
    if(!child_proc->mtag) {
        kprintf("process_fork error: Failed to clone memory space.\n");
        kfree(child_proc);
        return -ENOMEM;
    }
    
    // duplicate IO table
    for(i = 0; i < PROCESS_IOMAX; i++) {
        if(parent_proc->iotab[i] != NULL) {
            child_proc->iotab[i] = parent_proc->iotab[i];
            ioaddref(child_proc->iotab[i]); // increment ref count
        }
        else child_proc->iotab[i] = NULL;
    }

    // child starts in the parent's working directory
    memcpy(child_proc->cwd, parent_proc->cwd, PROCESS_CWD_MAX);
    child_proc->mregions = parent_proc->mregions; // same layout as the cloned memory

    thread_set_process(child_tid, child_proc);
    proctab[child_pid] = child_proc;

    // modify tfr wait for child
    struct trap_frame *modified_tfr = (struct trap_frame *)tfr;
    long original_a0 = modified_tfr->a0;
    void* original_tp = modified_tfr->tp;

    lock_acquire(&fork_lock);
    modified_tfr->a0 = 0;
    condition_wait(&fork_done);
    modified_tfr->a0 = original_a0;
    modified_tfr->tp = original_tp;
    lock_release(&fork_lock);

    return child_pid;
}

/**
 * Cleans up a finished process by reclaiming the resources of the process
 * Checks that the process is not main and then frees IO objects from the
 * io table, and calls thread_exit on the thread associated with
 * the process
 *
 * @note Side effects: Closes any io objects in the table of the process, frees process struct
 *       Calls thread_exit()
 */
void process_exit(void) {
    struct process *proc = current_process();

    //Close all non-NULL io objects in the table of the process
    for(int i = 0; i < PROCESS_IOMAX; i++){
        if(proc->iotab[i] != NULL){
            ioclose(proc->iotab[i]);
        }
    }

    //Flush the cache, discard the active memory space
    int res = fsflush();
    discard_active_mspace();
    sfence_vma();
    if(res < 0){
        kprintf("process_exit: Error with cache flush");
    }

    //Check if the current process is the main process and panic if so
    if(proc->idx == 0){
        panic("process_exit: Exiting from main process");
    }

    //Remove process from proctab
    proctab[proc->idx] = NULL;  

    //Free the process struct and exit the current thread
    kfree(proc);
    thread_exit();
    
}

// INTERNAL FUNCTION DEFINITIONS
//

int build_stack(void * stack, int argc, char ** argv) {
    size_t stksz, argsz;
    uintptr_t * newargv;
    char * p;
    int i;

    // We need to be able to fit argv[] on the initial stack page, so _argc_
    // cannot be too large. Note that argv[] contains argc+1 elements (last one
    // is a NULL pointer).

    if (PAGE_SIZE / sizeof(char*) - 1 < argc)
        return -ENOMEM;
    
    stksz = (argc+1) * sizeof(char*);

    // Add the sizes of the null-terminated strings that argv[] points to.

    for (i = 0; i < argc; i++) {
        argsz = strlen(argv[i])+1;
        if (PAGE_SIZE - stksz < argsz)
            return -ENOMEM;
        stksz += argsz;
    }

    // Round up stksz to a multiple of 16 (RISC-V ABI requirement).

    stksz = ROUND_UP(stksz, 16);
    assert (stksz <= PAGE_SIZE);

    // Set _newargv_ to point to the location of the argument vector on the new
    // stack and set _p_ to point to the stack space after it to which we will
    // copy the strings. Note that the string pointers we write to the new
    // argument vector must point to where the user process will see the stack.
    // The user stack will be at the highest page in user memory, the address of
    // which is `(UMEM_END_VMA - PAGE_SIZE)`. The offset of the _p_ within the
    // stack is given by `p - newargv'.

    newargv = stack + PAGE_SIZE - stksz;
    p = (char*)(newargv+argc+1);

    for (i = 0; i < argc; i++) {
        newargv[i] = (UMEM_END_VMA - PAGE_SIZE) + ((void*)p - (void*)stack);
        argsz = strlen(argv[i])+1;
        memcpy(p, argv[i], argsz);
        p += argsz;
    }

    newargv[argc] = 0;
    return stksz;
}

/**
 * Signals parent process with condition variable that child is ready to proceed,
 * then prepares to jump to user mode with parent trap frame
 *
 * @param done Ptr to condition variable
 * @param tfr Ptr to parent trap frame struct
 */
void fork_func(struct condition * done, struct trap_frame * tfr) {
    struct thread *child_thread = helper_get_tp();
    struct process *child_proc = current_process();

    assert(child_proc != NULL);
    assert(child_thread != NULL);
    assert(done != NULL);
    assert(tfr != NULL);
    
    assert(tfr->a0 == 0);
    tfr->tp = child_thread;
    condition_broadcast(done);

    switch_mspace(child_proc->mtag);

    void * kernel_sp = helper_kern_anchor();
    //Trap.S says that a1 should be sp - sizeof(trap frame)
    kernel_sp -= sizeof(struct trap_frame);

    trap_frame_jump(tfr, kernel_sp);

    panic("fork_func: trap_frame_jump returned");
}
