/**
 * @file thread.c
 * @brief Threads
 */

#ifdef THREAD_TRACE
#define TRACE
#endif

#ifdef THREAD_DEBUG
#define DEBUG
#endif

#include "thread.h"

#include <stddef.h>
#include <stdint.h>

#include "assert.h"
#include "heap.h"
#include "string.h"
#include "riscv.h"
#include "intr.h"
#include "memory.h"
#include "process.h"
#include "error.h"

#include <stdarg.h>

// COMPILE-TIME PARAMETERS
//

#ifndef NTHR
/// Maximum number of threads, including the main and idle threads
#define NTHR 16
#endif

#ifndef STACK_SIZE
/// Old thread stack size; each thread now gets one physical page as its stack
#define STACK_SIZE 4000
#endif

// EXPORTED GLOBAL VARIABLES
//

/// Set to 1 by thrmgr_init() once the thread manager can be used
char thrmgr_initialized = 0;

// INTERNAL TYPE DEFINITIONS
//

/** @brief Scheduling state of a thread */
enum thread_state {
    THREAD_UNINITIALIZED = 0,   ///< created, not yet on any list
    THREAD_WAITING,             ///< asleep on a condition's wait list
    THREAD_SELF,                ///< the thread now running
    THREAD_READY,               ///< on the ready-to-run list
    THREAD_EXITED               ///< finished, waiting for its parent to join it
};

/**
 * @brief Registers saved by _thread_swtch (thrasm.s) when a thread is switched
 * out. Only the callee-saved registers are kept; the layout must match thrasm.s.
 */
struct thread_context {
    uint64_t s[12];     ///< s0-s11; a new thread's entry arguments go in s0-s7
    void * ra;          ///< return address (_thread_startup for a new thread)
    void * sp;          ///< stack pointer
};

/**
 * @brief Kept at the top of each kernel stack, so trap entry can find the
 * thread (tp) and global pointer (gp) that belong to the stack.
 */
struct thread_stack_anchor {
    struct thread * ktp;    ///< thread that owns this stack
    void * kgp;             ///< kernel global pointer
};

/** @brief A kernel thread. Each slot of thrtab[] points to one or is NULL. */
struct thread {
    struct thread_context ctx;  ///< saved registers; must be first member (thrasm.s)
    int id;                     ///< index into thrtab[]
    enum thread_state state;    ///< scheduling state
    const char * name;          ///< name for debugging, "unnamed" if none given
    struct thread_stack_anchor * stack_anchor; ///< top of the kernel stack
    void * stack_lowest;        ///< lowest address of the kernel stack page
    struct thread * parent;     ///< thread that may join this one
    struct thread * list_next;  ///< next thread in the ready or wait list
    struct condition * wait_cond; ///< condition being waited on, if WAITING
    struct condition child_exit;  ///< broadcast when a child thread exits
    struct lock * lock_list;    ///< locks held by this thread
    struct process * thrd_proc; ///< process this thread belongs to, or NULL
};


// INTERNAL MACRO DEFINITIONS
// 

/// Pointer to running thread, which is kept in the tp (x4) register.
#define TP ((struct thread*)__builtin_thread_pointer())

/**
 * @brief Changes the state of thread @p t to @p s. If compiled for debugging
 * (DEBUG is defined), prints the function that changed the thread state.
 */

#define set_thread_state(t,s) do { \
    debug("Thread <%s:%d> state changed from %s to %s by <%s:%d> in %s", \
        (t)->name, (t)->id, \
        thread_state_name((t)->state), \
        thread_state_name(s), \
        TP->name, TP->id, \
        __func__); \
    (t)->state = (s); \
} while (0)

// INTERNAL FUNCTION DECLARATIONS
//

/**
 * @brief Points the main thread's stack anchor at the main thread.
 * Called from thrmgr_init().
 */
static void init_main_thread(void);

/**
 * @brief Points the idle thread's stack anchor at the idle thread.
 * Called from thrmgr_init().
 */
static void init_idle_thread(void);

/**
 * @brief Sets the RISC-V thread pointer (tp) to point to a thread.
 * @param thr thread that becomes the running thread
 */
static void set_running_thread(struct thread * thr);

/**
 * @brief Returns a string representing the state name. Used by debug and
 * trace statements, so marked unused to avoid compiler warnings.
 * @param state thread state
 * @return name of the state, or "UNDEFINED" for a value out of range
 */
static const char * thread_state_name(enum thread_state state)
    __attribute__ ((unused));

/**
 * @brief Reclaims a thread's slot in thrtab and makes its parent the parent
 * of its children. Frees the struct thread of the thread.
 * @param tid id of an exited thread (not the main thread)
 */
static void thread_reclaim(int tid);

/**
 * @brief Creates and initializes a new thread structure, with one physical
 * page as its kernel stack. The new thread is not added to any list and does
 * not have a valid context (_thread_swtch cannot be called to switch to the
 * new thread).
 * @param name thread name, or NULL for "unnamed"
 * @return the new thread, or NULL if there is no free slot or memory
 */
static struct thread * create_thread(const char * name);

/**
 * @brief Suspends the currently running thread and resumes the next thread
 * on the ready-to-run list using _thread_swtch (in thrasm.s).
 *
 * Must be called with interrupts enabled. If the current thread is still
 * running (THREAD_SELF), it is marked READY and placed on the ready-to-run
 * list. An exited thread releases its locks here, and its stack is freed by
 * the next thread. Returns when the current thread is next scheduled for
 * execution, so it only returns if the current thread becomes READY again.
 */
static void running_thread_suspend(void);

// The following functions manipulate a thread list (struct thread_list). Note
// that threads form a linked list via the list_next member of each thread
// structure. Thread lists are used for the ready-to-run list (ready_list) and
// for the list of waiting threads of each condition variable. These functions
// are not interrupt-safe! The caller must disable interrupts before calling any
// thread list function that may modify a list that is used in an ISR.

/**
 * @brief Empties a thread list (does not touch the threads on it).
 * @param list list to clear
 */
static void tlclear(struct thread_list * list);

/**
 * @brief Tells whether a thread list is empty.
 * @param list list to check
 * @return 1 if the list has no threads, 0 otherwise
 */
static int tlempty(const struct thread_list * list);

/**
 * @brief Appends a thread to the tail of a thread list.
 * @param list list to add to
 * @param thr thread to add; must not be on another list
 */
static void tlinsert(struct thread_list * list, struct thread * thr);

/**
 * @brief Removes the thread at the head of a thread list.
 * @param list list to take from
 * @return the removed thread, or NULL if the list was empty
 */
static struct thread * tlremove(struct thread_list * list);
//static void tlappend(struct thread_list * l0, struct thread_list * l1);

/**
 * @brief Body of the idle thread: yields while other threads are ready and
 * sleeps with wfi when none are. Never returns.
 */
static void idle_thread_func(void);

// IMPORTED FUNCTION DECLARATIONS
// defined in thrasm.s
//

/**
 * @brief Saves the running thread's context and switches to @p thr
 * (thrasm.s). Returns when the calling thread is switched back in.
 * @param thr thread to switch to
 * @return the thread that was running before the caller resumed
 */
extern struct thread * _thread_swtch(struct thread * thr);

/**
 * @brief First code a new thread runs (thrasm.s): moves the entry arguments
 * from s0-s7 into a0-a7 and calls the entry function in s8, returning into
 * thread_exit (s9).
 */
extern void _thread_startup(void);

// INTERNAL GLOBAL VARIABLES
//

/// Thread id of the main thread
#define MAIN_TID 0
/// Thread id of the idle thread (last slot of thrtab[])
#define IDLE_TID (NTHR-1)

static struct thread main_thread;
static struct thread idle_thread;

extern char _main_stack_lowest[]; ///< bottom of the main thread's stack (start.s)
extern char _main_stack_anchor[]; ///< top of the main thread's stack (start.s)

/// The thread that runs main(); uses the boot stack from start.s
static struct thread main_thread = {
    .id = MAIN_TID,
    .name = "main",
    .state = THREAD_SELF,
    .stack_anchor = (void*)_main_stack_anchor,
    .stack_lowest = _main_stack_lowest,
    .child_exit.name = "main.child_exit"
};

extern char _idle_stack_lowest[]; ///< bottom of the idle thread's stack (thrasm.s)
extern char _idle_stack_anchor[]; ///< top of the idle thread's stack (thrasm.s)

/// Runs idle_thread_func() when no other thread is ready
static struct thread idle_thread = {
    .id = IDLE_TID,
    .name = "idle",
    .state = THREAD_READY,
    .parent = &main_thread,
    .stack_anchor = (void*)_idle_stack_anchor,
    .stack_lowest = _idle_stack_lowest,
    .ctx.sp = _idle_stack_anchor,
    .ctx.ra = &_thread_startup,
    .ctx.s[8] = (uint64_t)&idle_thread_func
};

/// All threads, indexed by thread id; NULL marks a free slot
static struct thread * thrtab[NTHR] = {
    [MAIN_TID] = &main_thread,
    [IDLE_TID] = &idle_thread
};

/// Threads that are ready to run, in the order they will run
static struct thread_list ready_list = {
    .head = &idle_thread,
    .tail = &idle_thread
};

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Returns the id of the running thread.
 *
 * @return thread id (index into thrtab[])
 */
int running_thread(void) {
    return TP->id;
}

/**
 * Initializes the thread manager: sets up the main and idle threads and makes
 * the main thread the running thread. Must be called before any other thread
 * function.
 *
 * @note Side effects: sets tp and thrmgr_initialized.
 */
void thrmgr_init(void) {
    trace("%s()", __func__);
    init_main_thread();
    init_idle_thread();
    set_running_thread(&main_thread);
    thrmgr_initialized = 1;
}

/**
 * Initialize a thread struct with the current running thread as its parnent
 * Use the function inputs to set this threads entry function and arguments
 * Spawned threads are set up to call thread_startup helper function to move around context
 *
 * @param name optional name for the thread
 * @param entry pointer to entry function
 * @param ... up to eight optional arguments to the entry function
 *
 * @return Integer, return id of spawned thread
 *
 * @note Side effects: Initializes a new child thread, current thread now has a child
 */
int thread_spawn (
    const char * name,
    void (*entry)(void),
    ...)
{
    struct thread * child;
    va_list ap;
    int pie;
    int i;

    child = create_thread(name);

    if (child == NULL)
        return -EMTHR;

    set_thread_state(child, THREAD_READY);

    pie = disable_interrupts();
    tlinsert(&ready_list, child);



    //assert(entry != NULL);  was causing problems with elf load
    //Set return address in context to thread_startup so it can set args and ra
    child->ctx.ra = &_thread_startup;
    //Set stack pointer to stach anchor address, set s9 to entry function ptr
    child->ctx.sp = child->stack_anchor;
    child->ctx.s[8] = (uint64_t)entry;
    child->ctx.s[9] = (uint64_t)&thread_exit;

    // filling in entry function arguments is given below, the rest is up to you

    va_start(ap, entry);
    for (i = 0; i < 8; i++)
        child->ctx.s[i] = va_arg(ap, uint64_t);
    va_end(ap);
    restore_interrupts(pie);

    return child->id;
}

/**
 * Call running_thread_suspend() for all threads but main, call halt success
 * for main, make parents adopt granchildren if thread exits
 *
 * @note Side effects: calls halt functions, running_thread_suspend, and can change children of threads
 */
void thread_exit(void) {

    //Check if running thread is the main thread, run halt_success() if so
    if(running_thread() == MAIN_TID){
        halt_success();
    }

    //Set state to thread_exited and broadcast child_exit cv of parent if has one
    set_thread_state(TP, THREAD_EXITED);
    if(TP->parent != NULL){
        condition_broadcast(&TP->parent->child_exit);
    }

    //Suspend the function and call failure if thread doesn't suspend
    running_thread_suspend();
    halt_failure();
}

/**
 * Gives up the CPU: the running thread goes to the back of the ready-to-run
 * list and the next ready thread runs.
 */
void thread_yield(void) {
    trace("%s() in <%s:%d>", __func__, TP->name, TP->id);
    running_thread_suspend();
}

/**
 * Waits for a child thread to exit and reclaims it.
 *
 * @param tid id of the child to wait for, or 0 for any child
 *
 * @return id of the child that exited, or -EINVAL if @p tid is not a child of
 * the running thread (or it has no children when @p tid is 0)
 *
 * @note Side effects: may sleep; frees the child's struct thread.
 */
int thread_join(int tid) {
    //id to be returned
    int rid = 0;
    //If tid is NULL, selects a child of the current thread
    if(tid == 0){
        //Loops through thread table and sets towait to a child of the current thread that is not exited
        struct thread * towait = NULL;
        for(int i = 0; i < NTHR; i++){
            if(thrtab[i] == NULL)
                continue;
            if(thrtab[i]->parent == TP){
                towait = thrtab[i];
                if(towait->state == THREAD_EXITED){
                    rid = towait->id;
                    thread_reclaim(towait->id);
                    return rid;
                }
            }
        }

        //If no children found, return
        if(towait == NULL){
            return -EINVAL;
        }

        //Wait for any child to complete
        condition_wait(&TP->child_exit);

        //Check to see which child exited, reclaim it, and return its id
        for(int i = 0; i < NTHR; i++){
            if(thrtab[i] == NULL)
                continue;
            if(thrtab[i]->parent == TP){
                towait = thrtab[i];
                if(towait->state == THREAD_EXITED){
                    rid = towait->id;
                    thread_reclaim(towait->id);
                    return rid;
                }
            }
        }
        //If no exited child detected, return an error
        return-EINVAL;
    }
    else if (tid >= NTHR || tid < 0) { // if the thread id is not possible
      return -EINVAL;
    }
    //If tid not NULL, tries to find if thread tid exists and is a child of the current thread
    else{
        if(thrtab[tid] == NULL){
            return -EINVAL;
        }
        if(thrtab[tid]->parent != TP){
            return -EINVAL;
        }
        
        //Wait until the thread with tid exits
        while(thrtab[tid]->state != THREAD_EXITED){
            condition_wait(&TP->child_exit);
        }
        thread_reclaim(tid);
        return tid;
    }



}

/**
 * Returns the name of a thread.
 *
 * @param tid id of an existing thread
 *
 * @return the thread's name
 */
const char * thread_name(int tid) {
    assert (0 <= tid && tid < NTHR);
    assert (thrtab[tid] != NULL);
    return thrtab[tid]->name;
}

/**
 * Returns the name of the running thread.
 *
 * @return the running thread's name
 */
const char * running_thread_name(void) {
    return TP->name;
}

/**
 * Initializes a condition variable with no waiting threads.
 *
 * @param cond condition to initialize
 * @param name optional name, for debugging
 */
void condition_init(struct condition * cond, const char * name) {
    tlclear(&cond->wait_list);
    cond->name = name;
}

/**
 * Puts the running thread to sleep on a condition until another thread (or
 * an ISR) calls condition_broadcast() on it. Must not be called from an ISR.
 *
 * @param cond condition to wait on
 *
 * @note Side effects: switches to another thread.
 */
void condition_wait(struct condition * cond) {
    int pie;

    trace("%s(cond=<%s>) in <%s:%d>", __func__,
        cond->name, TP->name, TP->id);

    assert(TP->state == THREAD_SELF);

    // Insert current thread into condition wait list
    
    set_thread_state(TP, THREAD_WAITING);
    TP->wait_cond = cond;
    TP->list_next = NULL;

    pie = disable_interrupts();
    tlinsert(&cond->wait_list, TP);
    restore_interrupts(pie);

    running_thread_suspend();
}

/**
 * Wakes every thread waiting on a condition: they move to the ready-to-run
 * list in the order they started waiting. Does not switch threads, so it may
 * be called from an ISR.
 *
 * @param cond condition to signal
 */
void condition_broadcast(struct condition * cond) {
    int pie;
    
    //Ensure condition pointer is not NULL
    assert(cond != 0);

    //Remove the threads from the waiting list and add them to the ready list
    pie = disable_interrupts();
    struct thread * curr = NULL;
    while(!tlempty(&cond->wait_list)){
        curr = tlremove(&cond->wait_list);
        set_thread_state(curr, THREAD_READY);
        tlinsert(&ready_list, curr);
    }
    tlclear(&cond->wait_list);
    restore_interrupts(pie);
    return;
}

// INTERNAL FUNCTION DEFINITIONS
//

void init_main_thread(void) {
    // Initialize stack anchor with pointer to self
    main_thread.stack_anchor->ktp = &main_thread;
}

void init_idle_thread(void) {
    // Initialize stack anchor with pointer to self
    idle_thread.stack_anchor->ktp = &idle_thread;
}

static void set_running_thread(struct thread * thr) {
    asm inline ("mv tp, %0" :: "r"(thr) : "tp");
}

const char * thread_state_name(enum thread_state state) {
    static const char * const names[] = {
        [THREAD_UNINITIALIZED] = "UNINITIALIZED",
        [THREAD_WAITING] = "WAITING",
        [THREAD_SELF] = "SELF",
        [THREAD_READY] = "READY",
        [THREAD_EXITED] = "EXITED"
    };

    if (0 <= (int)state && (int)state < sizeof(names)/sizeof(names[0]))
        return names[state];
    else
        return "UNDEFINED";
};

void thread_reclaim(int tid) {
    struct thread * const thr = thrtab[tid];
    int ctid;

    assert (0 < tid && tid < NTHR && thr != NULL);
    assert (thr->state == THREAD_EXITED);

    // Make our parent thread the parent of our child threads. We need to scan
    // all threads to find our children. We could keep a list of all of a
    // thread's children to make this operation more efficient.

    for (ctid = 1; ctid < NTHR; ctid++) {
        if (thrtab[ctid] != NULL && thrtab[ctid]->parent == thr)
            thrtab[ctid]->parent = thr->parent;
    }

    thrtab[tid] = NULL;
    kfree(thr);
}

struct thread * create_thread(const char * name) {
    struct thread_stack_anchor * anchor;
    void * stack_page_kva = NULL;
    struct thread * thr;
    int tid;

    trace("%s(name=\"%s\") in <%s:%d>", __func__, name, TP->name, TP->id);

    // Find a free thread slot.

    tid = 0;
    while (++tid < NTHR)
        if (thrtab[tid] == NULL)
            break;
    
    if (tid >= NTHR) {
        kprintf("create_thread: No free thread slots.\n");
        return NULL;
    }
    
    // Allocate a struct thread and a stack

    thr = kcalloc(1, sizeof(struct thread));
    if (!thr) {
        kprintf("create_thread: Failed to allocate struct thread.\n");
        return NULL;
    }

    
    stack_page_kva = alloc_phys_page();
    if (!stack_page_kva) {
        kprintf("create_thread: Failed to allocate kernel stack page.\n");
        kfree(thr);
        return NULL;
    }
    // set stack pointer at base, set stack size as exactly 1 page
    anchor = (struct thread_stack_anchor *)((char*)stack_page_kva + PAGE_SIZE - sizeof(struct thread_stack_anchor));

    thr->stack_lowest = stack_page_kva;
    thr->stack_anchor = anchor;

    anchor->ktp = thr;
    anchor->kgp = NULL;

    thrtab[tid] = thr;

    thr->id = tid;
    thr->name = name;
    thr->name = (name != NULL) ? name : "unnamed";
    thr->parent = TP;
    thr->lock_list = NULL;
    thr->thrd_proc = NULL;
    thr->state = THREAD_UNINITIALIZED;
    thr->list_next = NULL;
    thr->wait_cond = NULL;
    condition_init(&thr->child_exit, NULL);
    return thr;
}

void running_thread_suspend(void) {
    //Disable interrupts and take the next thread off of ready list
    //If the current thread is not exited or waiting, put it on ready list
    int pie;
    //struct process * prev_proc = NULL; // switching from
    struct process * next_proc = NULL; // switching to

    pie = disable_interrupts();

    if(TP->state == THREAD_SELF){
        tlinsert(&ready_list, TP);
        set_thread_state(TP, THREAD_READY);
    }
    struct thread * next = tlremove(&ready_list);
    if(!next) {
        restore_interrupts(pie);
        return;
    }
    set_thread_state(next, THREAD_SELF);

    restore_interrupts(pie);

    // if the current thread was exited, release its locks
    if(TP->state == THREAD_EXITED){
        while(TP->lock_list != NULL){
            TP->lock_list->claim_count = 1;
            lock_release(TP->lock_list);
        }
    }


    pie = enable_interrupts();

    next_proc = thread_process(next->id);
    if(next_proc && next_proc->mtag) {
        switch_mspace(next_proc->mtag);
    }
    
    struct thread * prev = _thread_swtch(next);

    assert(TP->state == THREAD_SELF);

    next_proc = current_process();
    if( next_proc &&  next_proc->mtag) {
        switch_mspace(next_proc->mtag);
    }

    restore_interrupts(pie);

    //If the previous thread was exited, free its stack
    if(prev && prev->state == THREAD_EXITED){
        free_phys_page(prev->stack_lowest);
        prev->stack_lowest = NULL;
    }

    return;
}

void tlclear(struct thread_list * list) {
    list->head = NULL;
    list->tail = NULL;
}

int tlempty(const struct thread_list * list) {
    return (list->head == NULL);
}

void tlinsert(struct thread_list * list, struct thread * thr) {
    thr->list_next = NULL;

    if (thr == NULL)
        return;

    if (list->tail != NULL) {
        assert (list->head != NULL);
        list->tail->list_next = thr;
    } else {
        assert(list->head == NULL);
        list->head = thr;
    }

    list->tail = thr;
}

struct thread * tlremove(struct thread_list * list) {
    struct thread * thr;

    thr = list->head;
    
    if (thr == NULL)
        return NULL;

    list->head = thr->list_next;
    
    if (list->head != NULL)
        thr->list_next = NULL;
    else
        list->tail = NULL;

    thr->list_next = NULL;
    return thr;
}

// Appends elements of l1 to the end of l0 and clears l1.
/*
void tlappend(struct thread_list * l0, struct thread_list * l1) {
    if (l0->head != NULL) {
        assert(l0->tail != NULL);
        
        if (l1->head != NULL) {
            assert(l1->tail != NULL);
            l0->tail->list_next = l1->head;
            l0->tail = l1->tail;
        }
    } else {
        assert(l0->tail == NULL);
        l0->head = l1->head;
        l0->tail = l1->tail;
    }

    l1->head = NULL;
    l1->tail = NULL;
}
    */

void idle_thread_func(void) {
    // The idle thread sleeps using wfi if the ready list is empty. Note that we
    // need to disable interrupts before checking if the thread list is empty to
    // avoid a race condition where an ISR marks a thread ready to run between
    // the call to tlempty() and the wfi instruction.

    for (;;) {
        // If there are runnable threads, yield to them.

        while (!tlempty(&ready_list))
            thread_yield();
        
        // No runnable threads. Sleep using the wfi instruction. Note that we
        // need to disable interrupts and check the runnable thread list one
        // more time (make sure it is empty) to avoid a race condition where an
        // ISR marks a thread ready before we call the wfi instruction.

        disable_interrupts();
        if (tlempty(&ready_list))
            asm ("wfi");
        enable_interrupts();
    }
}

// Locks

/**
 * Initializes lock struct and release condition struct within the lock.
 * Clears waiting list of released CV, and sets owner pointer, waiting counter, and claim count to 0.
 *
 * @param lock lock to initialize
 *
 * @note Side effects: Modifies values within the provided lock struct.
 */
void lock_init(struct lock * lock){
    //Calls clear on waiting list of CV, no name provided 
    condition_init(&(lock->released), NULL);
    lock->owner = NULL;
    lock->next = NULL;
    lock->wait_num = 0;
    lock->claim_count = 0;
    return;
}

/**
 * If lock is unclaimed, claims it for current thread and adds lock to the threads lock list.
 * Otherwise, wait for released condition variable of lock struct to be broadcast.
 * The owner may claim the lock again; each claim needs its own lock_release().
 *
 * @param lock lock to claim
 *
 * @note Side effects: Modifies owner, wait num, and claim count of lock struct, can cause threads to wait.
 */
void lock_acquire(struct lock * lock){
    //Allow recursive locking, owner can claim multiple times
    if(lock->owner == TP){
        lock->claim_count += 1;
        return;
    }
    //Wait until lock has no owner
    while (lock->owner != NULL){
        lock->wait_num += 1;
        condition_wait(&(lock->released));
        lock->wait_num -= 1;
    }
    //New thread becomes owner of the lock
    lock->owner = TP;
    lock->claim_count = 1;
    //Insert the lock at the head of the lock_list
    lock->next = TP->lock_list;
    TP->lock_list = lock;
    return;
}

/**
 * If the lock has been claimed multiple times, decreases the claim count.
 * If the final claim on the lock is removed, set owner to NULL, removes the lock from
 * the thread's lock list, and broadcasts the condition variable.
 * Does nothing if the running thread does not own the lock.
 *
 * @param lock lock to release
 *
 * @note Side effects: Modifies owner and claim count of lock struct, calls condition broadcast.
 */
void lock_release(struct lock * lock){
    //Only the owner thread can release a lock
    if(lock->owner != TP){
        return;
    }
    //We allow recursive locking, decrease claim count if > 1
    //If claim count is 1 release the lock and signal waiting threads
    if(lock->claim_count > 1){
        lock->claim_count -= 1;
    }
    else if(lock->claim_count == 1){
        lock->claim_count -= 1;
        lock->owner = NULL;
        //Find lock in the thread's lock list and remove it
        struct lock * list_walk = TP->lock_list;
        struct lock * list_prev = NULL;
        while(list_walk != NULL){
            if(list_walk == lock){
                //Case where lock is list head
                if(list_prev == NULL){
                    TP->lock_list = list_walk->next;
                    list_walk->next = NULL;
                }
                //Case where lock is at any other spot in the list
                else{
                    list_prev->next = list_walk->next;
                    list_walk->next = NULL;
                }
            }
            //Walk to next lock in the lock list
            list_prev = list_walk;
            list_walk = list_walk->next;
        }
        //Notify other threads that lock has been released
        condition_broadcast(&(lock->released));
    }
    return;
}

// Processes

/**
 * Returns a pointer to the associated process of thread with tid
 * Checks if thread with tid exists and if it has a process,
 * returns an error if not
 *
 * @param tid thread id
 *
 * @return struct process *: pointer to associated process of thread
 */
struct process * thread_process(int tid){
    //Idle thread is not associated with process, return if tid = IDLE_TID
    if(tid == IDLE_TID){
        return NULL;
    }
    //Get pointer to thread from thread table
    struct thread * target_thr = thrtab[tid];

    //Check that thread and process are valid, if so return pointer to process
    if(target_thr == NULL){
        kprintf("thread_process(): Error, thread %d does not exist in thrtab", tid);
        return NULL;
    }
    if(target_thr->thrd_proc == NULL){
        kprintf("thread_process(): Error, thread %d has no associated process", tid);
        return NULL;
    }
    return target_thr->thrd_proc;
}

/**
 * Returns a pointer to the associated process of running thread
 * calls thread_process() to do so
 *
 * @return struct process *: pointer to associated process of running thread
 */
struct process * running_thread_process(void){
    //Idle thread is not associated with process, return if tid = IDLE_TID
    if(TP->id == IDLE_TID){
        return NULL;
    }
    //Call thread_process with tid = id of running thread
    struct process * out =  thread_process(TP->id);

    //Return Error if bad function output and return
    if(out == NULL){
        kprintf("running_thread_process(): Error, bad thread_process() output");
    }
    return out;
}

/**
 * Sets the process of the thread with tid to proc
 * Checks if thread with tid exists and prints an error if not
 *
 * @param tid thread id
 * @param proc process to set
 *
 * @note Side effects: Modifies the thread struct
 */
void thread_set_process(int tid, struct process * proc){
    //Idle thread is not associated with process, return if tid = IDLE_TID
    if(tid == IDLE_TID){
        return;
    }
    //Get pointer to thread from thread table
    struct thread * target_thr = thrtab[tid];

    //Check that thread is valid, if so set its proc and return
    if(target_thr == NULL){
        kprintf("thread_process(): Error, thread %d does not exist in thrtab", tid);
        return;
    }
    target_thr->thrd_proc = proc;
    return;
}

/**
 * Returns the stack anchor of the running thread (used by process code to
 * find the top of the kernel stack).
 *
 * @return the running thread's stack anchor
 */
void * helper_kern_anchor(){
    return TP->stack_anchor;
}

/**
 * Returns the running thread's struct thread.
 *
 * @return the running thread
 */
struct thread * helper_get_tp(){
    return TP;
}

