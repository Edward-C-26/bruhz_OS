// thread.c - Threads
//
// Copyright (c) 2024-2025 University of Illinois
// SPDX-License-identifier: NCSA
//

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

// NTHR is the maximum number of threads

#ifndef NTHR
#define NTHR 16
#endif

#ifndef STACK_SIZE
#define STACK_SIZE 4000
#endif

// EXPORTED GLOBAL VARIABLES
//

char thrmgr_initialized = 0;

// INTERNAL TYPE DEFINITIONS
//

enum thread_state {
    THREAD_UNINITIALIZED = 0,
    THREAD_WAITING,
    THREAD_SELF,
    THREAD_READY,
    THREAD_EXITED
};

struct thread_context {
    uint64_t s[12];
    void * ra;
    void * sp;
};

struct thread_stack_anchor {
    struct thread * ktp;
    void * kgp;
};

struct thread {
    struct thread_context ctx;  // must be first member (thrasm.s)
    int id; // index into thrtab[]
    enum thread_state state;
    const char * name;
    struct thread_stack_anchor * stack_anchor;
    void * stack_lowest;
    struct thread * parent;
    struct thread * list_next;
    struct condition * wait_cond;
    struct condition child_exit;
    struct lock * lock_list;    //MP 3.1: Linked list of locks held by thread
    struct process * thrd_proc;    //MP 3.2: pointer to process associated with thread
};


// INTERNAL MACRO DEFINITIONS
// 

// Pointer to running thread, which is kept in the tp (x4) register.

#define TP ((struct thread*)__builtin_thread_pointer())

// Macro for changing thread state. If compiled for debugging (DEBUG is
// defined), prints function that changed thread state.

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

// Initializes the main and idle threads. called from threads_init().

static void init_main_thread(void);
static void init_idle_thread(void);

// Sets the RISC-V thread pointer to point to a thread.

static void set_running_thread(struct thread * thr);

// Returns a string representing the state name. Used by debug and trace
// statements, so marked unused to avoid compiler warnings.

static const char * thread_state_name(enum thread_state state)
    __attribute__ ((unused));

// void thread_reclaim(int tid)
//
// Reclaims a thread's slot in thrtab and makes its parent the parent of its
// children. Frees the struct thread of the thread.

static void thread_reclaim(int tid);

// struct thread * create_thread(const char * name)
//
// Creates and initializes a new thread structure. The new thread is not added
// to any list and does not have a valid context (_thread_switch cannot be
// called to switch to the new thread).

static struct thread * create_thread(const char * name);

// void running_thread_suspend(void)
// Suspends the currently running thread and resumes the next thread on the
// ready-to-run list using _thread_swtch (in threasm.s). Must be called with
// interrupts enabled. Returns when the current thread is next scheduled for
// execution. If the current thread is TP, it is marked READY and placed
// on the ready-to-run list. Note that running_thread_suspend will only return if the
// current thread becomes READY.

static void running_thread_suspend(void);

// The following functions manipulate a thread list (struct thread_list). Note
// that threads form a linked list via the list_next member of each thread
// structure. Thread lists are used for the ready-to-run list (ready_list) and
// for the list of waiting threads of each condition variable. These functions
// are not interrupt-safe! The caller must disable interrupts before calling any
// thread list function that may modify a list that is used in an ISR.

static void tlclear(struct thread_list * list);
static int tlempty(const struct thread_list * list);
static void tlinsert(struct thread_list * list, struct thread * thr);
static struct thread * tlremove(struct thread_list * list);
//static void tlappend(struct thread_list * l0, struct thread_list * l1);

static void idle_thread_func(void);

// IMPORTED FUNCTION DECLARATIONS
// defined in thrasm.s
//

extern struct thread * _thread_swtch(struct thread * thr);

extern void _thread_startup(void);

// INTERNAL GLOBAL VARIABLES
//

#define MAIN_TID 0
#define IDLE_TID (NTHR-1)

static struct thread main_thread;
static struct thread idle_thread;

extern char _main_stack_lowest[]; // from start.s
extern char _main_stack_anchor[]; // from start.s

static struct thread main_thread = {
    .id = MAIN_TID,
    .name = "main",
    .state = THREAD_SELF,
    .stack_anchor = (void*)_main_stack_anchor,
    .stack_lowest = _main_stack_lowest,
    .child_exit.name = "main.child_exit"
};

extern char _idle_stack_lowest[]; // from thrasm.s
extern char _idle_stack_anchor[]; // from thrasm.s

static struct thread idle_thread = {
    .id = IDLE_TID,
    .name = "idle",
    .state = THREAD_READY,
    .parent = &main_thread,
    .stack_anchor = (void*)_idle_stack_anchor,
    .stack_lowest = _idle_stack_lowest,
    .ctx.sp = _idle_stack_anchor,
    .ctx.ra = &_thread_startup,
    // FIXME your code goes here
    .ctx.s[8] = (uint64_t)&idle_thread_func
};

static struct thread * thrtab[NTHR] = {
    [MAIN_TID] = &main_thread,
    [IDLE_TID] = &idle_thread
};

static struct thread_list ready_list = {
    .head = &idle_thread,
    .tail = &idle_thread
};

// EXPORTED FUNCTION DEFINITIONS
//

int running_thread(void) {
    return TP->id;
}

void thrmgr_init(void) {
    trace("%s()", __func__);
    init_main_thread();
    init_idle_thread();
    set_running_thread(&main_thread);
    thrmgr_initialized = 1;
}

//Inputs: const char * name - optional name for alarm
//  void (*entry)(void) - pointer to entry function
//  eight optional arguments to the entry function
//Ouptuts: Integer, return id of spawned thread
//Description: Initialize a thread struct with the current running thread as its parnent
//  Use the function inputs to set this threads entry function and arguments
//  Spawned threads are set up to call thread_startup helper function to move around context
//Side Effects: Initializes a new child thread, current thread now has a child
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


    // FIXME your code goes here

    //assert(entry != NULL);  MP 3.1 was causing problems with elf load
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

//Inputs: None
//Ouptuts: None
//Description: Call running_thread_suspend() for all threads but main, call halt success
// for main, make parents adopt granchildren if thread exits
//Side Effects: calls halt functions, running_thread_suspend, and can change children of threads
void thread_exit(void) {
    // FIXME your code goes here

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

void thread_yield(void) {
    trace("%s() in <%s:%d>", __func__, TP->name, TP->id);
    running_thread_suspend();
}

int thread_join(int tid) {
    // FIXME your code goes here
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

const char * thread_name(int tid) {
    assert (0 <= tid && tid < NTHR);
    assert (thrtab[tid] != NULL);
    return thrtab[tid]->name;
}

const char * running_thread_name(void) {
    return TP->name;
}

void condition_init(struct condition * cond, const char * name) {
    tlclear(&cond->wait_list);
    cond->name = name;
}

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

void condition_broadcast(struct condition * cond) {
    // FIXME your code goes here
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

//MP 3.1: Locks

//Inputs: struct lock * lock
//Ouptuts: None
//Description: Initializes lock struct and release condition struct within the lock.
//Clears waiting list of released CV, and sets owner pointer, waiting counter, and claim count to 0.
//Side Effects: Modifies values within the provided lock struct.
void lock_init(struct lock * lock){
    //Calls clear on waiting list of CV, no name provided 
    condition_init(&(lock->released), NULL);
    lock->owner = NULL;
    lock->next = NULL;
    lock->wait_num = 0;
    lock->claim_count = 0;
    return;
}

//Inputs: struct lock * lock
//Ouptuts: None
//Description: If lock is unclaimed, claims it for current thread and adds lock to the threads lock list.
//Otherwise, wait for released condition variable of lock struct to be broadcast.
//Side Effects: Modifies owner, wait num, and claim count of lock struct, can cause threads to wait.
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

//Inputs: struct lock * lock
//Ouptuts: None
//Description: If the lock has been claimed multiple times, decreases the claim count.
//If the final claim on the lock is removed, set owner to NULL, removes the lock from
//the thread's lock list, and broadcasts the condition variable 
//Side Effects: Modifies owner and claim count of lock struct, calls condition broadcast.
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

//MP 3.2 Processes

//Inputs: int tid: thread id
//Ouptuts: struct process *: pointer to associated process of thread
//Description: Returns a pointer to the associated process of thread with tid
//             Checks if thread with tid exists and if it has a process, 
//             returns an error if not
//Side Effects: None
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

//Inputs: None
//Ouptuts: struct process *: pointer to associated process of running thread
//Description: Returns a pointer to the associated process of running thread
//             calls thread_process() to do so
//Side Effects: None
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

//Inputs: int tid: thread id, struct process * proc: process to set
//Ouptuts: struct process *: pointer to associated process of thread
//Description: Returns sets process of thread with tid to proc
//             Checks if thread with tid exists and returns an error if not
//Side Effects: Modifies the thread struct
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

void * helper_kern_anchor(){
    return TP->stack_anchor;
}

struct thread * helper_get_tp(){
    return TP;
}

