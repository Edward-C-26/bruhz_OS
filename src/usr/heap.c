/**
 * @file heap.c
 * @brief Simple, non-freeing user heap memory manager
 */

#include "heap.h"
#include "string.h"
#include "syscall.h"

#include <stddef.h>

// INTERNAL GLOBAL VARIABLES
//

static void * heap_low; ///< lowest address of unused heap memory
static void * heap_end; ///< end of heap memory

// EXPORTED GLOBAL VARIABLES
//

/// Set to 1 by heap_init()
char heap_initialized = 0;

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Sets up the heap in a range of memory. Exits the program if the range is
 * backwards.
 *
 * (User library copy. Doxygen merges it with the kernel heap_init() in
 * src/sys/heap0.c, which documents the parameters.)
 */
void heap_init(void * start, void * end) {
    if (start > end){
        _print("Heap Uninitialized");
        _exit();
    }

    heap_low = start;
    heap_end = end;
    heap_initialized = 1;
}

/**
 * Allocates memory by moving the start of the unused heap up. Exits the
 * program if the heap is full.
 *
 * @param size bytes wanted (not rounded or aligned)
 *
 * @return the memory, or NULL if @p size is 0
 */
void * malloc(size_t size) {
    void * ptr;

    if (size == 0)
        return NULL;

    if (size > heap_end - heap_low) {
        _print("Heap Overflow");
        _exit();
    }

    ptr = heap_low;
    heap_low += size;
    
    return ptr;
}

/**
 * Allocates zeroed memory for an array.
 *
 * @param nelts number of elements
 * @param eltsz size of one element
 *
 * @return the zeroed memory, or NULL if the size is 0
 */
void * calloc(size_t nelts, size_t eltsz) {
    size_t size;
    void * ptr;
    size =  nelts * eltsz;

    ptr = malloc(size);
    
    // check if malloc allocated any memory
    if (!ptr) return NULL;

    memset(ptr, 0, size);
    return ptr;
}

/**
 * Does nothing: this heap never reuses memory.
 *
 * @param ptr memory from malloc() or calloc() (ignored)
 */
void free(void * ptr) {
    // DO NOTHING
}

