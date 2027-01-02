/**
 * @file memory.h
 * @brief Physical page allocator, Sv39 page tables and per-process memory spaces
 */
#ifndef _MEMORY_H_
#define _MEMORY_H_

#include "trap.h" // for struct trap_frame

#include <stddef.h>
#include <stdint.h>

// EXPORTED CONSTANTS
//

#define PAGE_ORDER 12
#define PAGE_SIZE (1UL << PAGE_ORDER)

#define USER_START 0x0C0000000
#define USER_END 0x100000000

// The ROUND_UP and ROUND_DOWN macros round argument _n_ to a multiple of _k_.

#define ROUND_UP(n,k) (((n)+(k)-1)/(k)*(k))
#define ROUND_DOWN(n,k) ((n)/(k)*(k))

// Flags for alloc_and_map_range() and set_range_flags()

#define PTE_V (1 << 0) // internal use only
#define PTE_R (1 << 1)
#define PTE_W (1 << 2)
#define PTE_X (1 << 3)
#define PTE_U (1 << 4)
#define PTE_G (1 << 5)
#define PTE_A (1 << 6) // internal use only
#define PTE_D (1 << 7) // internal use only

/// Region flag: pages are allocated (zeroed) on first access instead of at exec
#define MREGION_LAZY (1 << 8)

/// Most regions a process can have (program segments, heap and stack)
#define MREGION_MAX 8

// EXPORTED TYPE DEFINITIONS
//

// We refer to a memory space using an opaque memory space tag

typedef unsigned long mtag_t;

/**
 * @brief A range of user memory the process may use, and how.
 *
 * Every user address a process may touch lies in one of its regions. A page
 * fault or a pointer passed to a system call is checked against the regions,
 * not against the page table: with lazy allocation a legal page may not be
 * mapped yet.
 */
struct mregion {
    uintptr_t start; ///< First address (page aligned)
    uintptr_t end;   ///< End address, exclusive (page aligned)
    int flags;       ///< PTE_R, PTE_W, PTE_X, plus MREGION_LAZY
};

/**
 * @brief The regions of one process (part of struct process).
 */
struct mregions {
    int cnt;                               ///< Number of regions in use
    struct mregion tab[MREGION_MAX];       ///< The regions, in the order they were added
};

// EXPORTED FUNCTION DECLARATIONS
//

extern char memory_initialized;


extern void memory_init(void);


extern mtag_t active_mspace(void);

extern mtag_t switch_mspace(mtag_t mtag);

extern mtag_t clone_active_mspace(void);

extern void reset_active_mspace(void);

extern mtag_t discard_active_mspace(void);

extern void * map_page(uintptr_t vma, void * pp, int rwxug_flags);

extern void * map_range (
    uintptr_t vma, size_t size, void * pp, int rwxug_flags);

extern void * alloc_and_map_range (
    uintptr_t vma, size_t size, int rwxug_flags);

extern void set_range_flags(const void * vp, size_t size, int rwxug_flags);

extern void unmap_and_free_range(void * vp, size_t size);

extern void * alloc_phys_page(void);

extern void free_phys_page(void * pp);

extern void * alloc_phys_pages(unsigned int cnt);

extern void free_phys_pages(void * pp, unsigned int cnt);

extern unsigned long free_phys_page_count(void);

/**
 * @brief Handles a page fault at a user address in U mode.
 *
 * If vma lies in a lazy region of the current process that allows the access and
 * its page is not mapped yet, a zeroed page is mapped there with the region's
 * permissions.
 *
 * @param vma Faulting address (stval)
 * @param access PTE_R for a load, PTE_W for a store, PTE_X for an instruction fetch
 * @return 1 if the page was mapped (retry the instruction), 0 if the fault is fatal
 */
extern int handle_user_page_fault(uintptr_t vma, int access);

/**
 * @brief Removes all regions of the current process (exec, before loading).
 */
extern void mregions_reset(void);

/**
 * @brief Adds a region to the current process.
 *
 * @param start First address, rounded down to a page
 * @param end End address (exclusive), rounded up to a page
 * @param flags PTE_R, PTE_W, PTE_X and MREGION_LAZY
 * @return 0 on success, -EINVAL for a range outside user memory, -ENOMEM if the table is full
 */
extern int mregion_add(uintptr_t start, uintptr_t end, int flags);

/**
 * @brief Checks a user buffer passed to a system call before the kernel uses it.
 *
 * Every byte must lie in a region of the current process with read access (and
 * write access if writable is set). Nothing is allocated: before touching the
 * buffer, call fault_in_user_range() on the part the kernel will use (or use
 * prepare_user_range() for both steps).
 *
 * @param p Start of the buffer (a user virtual address)
 * @param len Length in bytes; 0 is always valid
 * @param writable Nonzero if the kernel will write to the buffer
 * @return 0 if the buffer is usable, -EFAULT if not
 */
extern int validate_user_range(const void * p, size_t len, int writable);

/**
 * @brief Checks a NUL-terminated user string passed to a system call.
 *
 * Every byte up to and including the NUL must lie in a readable region of the
 * current process. Untouched lazy pages the string lies on are mapped as the
 * scan reaches them, so the kernel can then use the string without faulting.
 *
 * @param s Start of the string (a user virtual address)
 * @param max Most bytes to scan, including the NUL
 * @return 0 if valid, -EFAULT for a bad address, -ENOMEM if a page cannot be
 *         allocated, -EINVAL if there is no NUL within max bytes
 */
extern int validate_user_string(const char * s, size_t max);

/**
 * @brief Maps the pages of a validated user buffer that are not mapped yet.
 *
 * The kernel must not fault on user memory (a fault in S mode panics), so a
 * system call calls this after validate_user_range() and before touching the
 * buffer, while it holds no locks. Each untouched lazy page gets a zeroed page,
 * as a first access from the program would. Pages stay mapped until exec or
 * exit, and a process has one thread, so the buffer stays usable for the rest
 * of the system call.
 *
 * @param p Start of the buffer, which passed validate_user_range()
 * @param len Length in bytes (map only what will be used: each page costs RAM)
 * @param writable Nonzero if the kernel will write to the buffer
 * @return 0 on success, -ENOMEM if a page cannot be allocated
 */
extern int fault_in_user_range(const void * p, size_t len, int writable);

/**
 * @brief validate_user_range() then fault_in_user_range(), for small buffers.
 *
 * @param p Start of the buffer (a user virtual address)
 * @param len Length in bytes
 * @param writable Nonzero if the kernel will write to the buffer
 * @return 0 if the buffer is ready to use, -EFAULT if it is not valid, -ENOMEM
 *         if a page cannot be allocated
 */
extern int prepare_user_range(const void * p, size_t len, int writable);

#endif