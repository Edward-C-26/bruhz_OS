/**
 * @file thread.h
 * @brief A thread of execution
 */

#ifndef _THREAD_H_
#define _THREAD_H_

#include <stdint.h>

struct thread; // opaque decl.

struct thread_list {
    struct thread * head;
    struct thread * tail;
};

struct condition {
    const char * name; // optional
	struct thread_list wait_list;
};

/**
 * @brief A sleeping lock that its owner may claim more than once.
 *
 * Each thread keeps a list of the locks it holds (linked through @c next),
 * so the locks can be released if the thread exits while holding them.
 */
struct lock {
    struct condition released;  ///< broadcast when the lock becomes free
    struct thread * owner;      ///< thread holding the lock, NULL when free
    struct lock * next;         ///< next lock in the owner's list of held locks
    uint16_t wait_num;          ///< threads waiting to claim the lock
    uint16_t claim_count;       ///< times the owner has claimed it (recursive)
};

// EXPORTED FUNCTION DECLARATIONS
//

extern char thrmgr_initialized;
extern void thrmgr_init(void);

// struct thread * running_thread(void)
// Returns the currently running thread (pointer to struct thread).

extern int running_thread(void);

// int thread_spawn(const char * name, void (*start)(void *), ...)
// 
// Creates and starts a new thread. Argument _name_ is the name of the thread
// (optional, may be NULL), _start_ is the thread entry point, and _arg_ is an
// argument passed to the thread. The thread is added to the runnable thread
// list. If _start_ returns, this is equivalent to calling thread_exit from
// _start_. Returns the TID of the spawned thread or a negative value on error.

extern int thread_spawn (
    const char * name,
    void (*entry)(void),
    ...);

// void thread_yield(void)
// 
// Yields the CPU to another thread and returns when the current thread is next
// scheduled to run.

extern void thread_yield(void);

// int thread_join(int tid)
//
// Waits for a child of the current thread to exit. if _tid_ is not zero, the
// function waits for the identified child of the running thread to exit.
// Otherwise, the function waits for any child of the running thread. The
// function returns the thread id of the child thrad that exited or an error.
// The thread_join function returns -EINVAL if _tid_ is not zero and the
// identified thread does not exist or is not a child of the running thread. The
// thread_join function returns -EINVAL if _tid_ is zero and the running thread
// does not have any children.

extern int thread_join(int tid);

// void thread_exit(void)
//
// Terminates the currently running thread. This function does not return.

extern void __attribute__ ((noreturn)) thread_exit(void);

// Returns the name of a thread.

extern const char * thread_name(int tid);

// Returns the name of the running thread.

extern const char * running_thread_name(void);

// void condition_init(struct condition * cond, const char * name)
//
// Initializes a condition variable. The _cond_ argument must be a pointer to a
// condition struct to initialize. The _name_ argument is the name of the
// condition variable, which may be NULL. (Names are purely a debugging
// convenience.) It is valid initialize a struct condition with all zeroes.

extern void condition_init(struct condition * cond, const char * name);

// void condition_wait(struct condition * cond)
// Suspends the current thread until a condition is signalled by another thread
// or interrupt service routine. The condition_wait function may be called with
// interrupts disabled. It will enable interrupts while the thread is suspended
// and will restore interrupt enable/disable state to its value when called.
// Note that in cases where a thread needs to wait for a condition to be
// signalled by an ISR, condition_wait() should be called with interrupts
// disabled to avoid a race condition.

extern void condition_wait(struct condition * cond);

// void condition_broadcast(struct condition * cond)

// Wakes up all threads waiting on a condition. This function may be called from
// an ISR. Calling condition_broadcast() does not cause a context switch from
// the currently running thread.
// Waiting threads are added to the ready-to-run list in the order they were
// added to the wait queue.

extern void condition_broadcast(struct condition * cond);

// Locks

//This function creates a lock
//The lock begins unclaimed, need to call lock_acquire() for a thread to claim it
//Clears all member variables of the lock struct and calls condition_init on the release CV.
extern void lock_init(struct lock * lock);


//This function claims the provided lock for the current thread if it is unclaimed.
//If the thread has already been claimed, the thread increments the waiting counter of the lock
//and waits on the released condition variable.
//Once the lock is released, waiting threads will decrement the waiting counter and
//claim the lock.
//We allow recursive locking, owner can claim lock again and increase claim counter.
//Adds lock to the lock list for the current thread at the head
extern void lock_acquire(struct lock * lock);

//This function releases a lock held by the current thread.
//If non-owner thread calls this, function just returns
//Sets the owner pointer of the lock to NULL and broadcasts the released condition variable.
//Also searches the thread's linked list and removes the lock from it
//We allow recursive locking, if owner has multiple claims, claim count is decremented
//and owner keeps control of the lock.
extern void lock_release(struct lock * lock);

// Process support

//Returns a pointer to the process struct of a thread's process
extern struct process * thread_process(int tid);

//Returns a pointer to the process struct of the currently running thread's process
extern struct process * running_thread_process(void);

//Sets associated process of a thread with id: tid to proc
extern void thread_set_process(int tid, struct process * proc);

//Helper function to get kernel stack anshor pointer from thread struct
//Including thread.c in process.c makes errors, so I use this
extern void * helper_kern_anchor();

extern struct thread * helper_get_tp();


#endif // _THREAD_H_