/**
 * @file heap0.c
 * @brief Simple, heap memory manager
 */



#ifdef HEAP_TRACE
#define TRACE
#endif

#ifdef HEAP_DEBUG
#define DEBUG
#endif

#include "conf.h"
#include "heap.h"
#include "memory.h"
#include "string.h"
#include "riscv.h"
#include "assert.h"
#include "memory.h"

#include <stddef.h>
#include <stdint.h>

#ifndef HEAP_ALIGN
/// Alignment and size granularity of heap blocks
#define HEAP_ALIGN 16
#endif

/// Marks the header of a heap block
#define HEAP_ALLOC_MAGIC 0xEAEAEAEA

/// Marks the free record of a freed block
#define HEAP_FREE_MAGIC 0x25252525

// INTERNAL TYPE DEFINITIONS
//

//        +----------------+----------------+
//        |  ALLOC_MAGIC   |      size      |
//        +----------------+----------------+
//        |   size_inv     |    alloc_ra    |
// ptr -> +----------------+----------------+
//        |  FREE_MAGIC    |    free_ra     |
//        +---------------------------------+
//        |     next free block (freed)     |
//        +---------------------------------+
//
// Freed blocks keep their header and are linked through their free record on
// a free list, so kmalloc can hand them out again.


/** @brief Header that precedes each heap block. Must be a multiple of HEAP_ALIGN. */
struct heap_alloc_header {
    uint32_t magic; ///< HEAP_ALLOC_MAGIC
    uint32_t size; ///< Size of memory block being allocated
    uint32_t size_inv; ///< Bitwise not of the size
    uint32_t ra32;    ///< Caller return address
};

/** @brief Written at the start of a freed block; links it on the free list */
struct heap_free_record {
    uint32_t magic; ///< HEAP_FREE_MAGIC
    uint32_t ra32; ///< Caller return address
    struct heap_free_record * next; ///< Next block on the free list
};

_Static_assert(sizeof(struct heap_free_record) <= HEAP_ALIGN, "free record must fit in the smallest block");

/**
 * @brief Evaluates to 1 if its argument is either zero or a power of two. The
 * argument must be an integer type. Cast pointers to uintptr_t to test
 * pointer alignment.
 */
#define ISPOW2(n) (((n)&((n)-1)) == 0)

// INTERNAL GLOBAL VARIABLES
//


static void * heap_low; ///< lowest address of unused heap memory

static void * heap_end; ///< end of unused heap memory (blocks are taken from the top)

static struct heap_free_record * free_list; ///< freed blocks available for reuse


// INTERNAL FUNCTION DEFINITIONS
//

/**
 * @brief Allocates a heap block: reuses a freed block (exact fit first, else
 * the first larger one), or carves one from the top of the heap, taking a new
 * page when the heap runs out. Panics if memory runs out.
 * @param size bytes wanted (rounded up to HEAP_ALIGN)
 * @param ra caller's return address, kept in the header for debugging
 * @return the block (filled with 0x33), or NULL if @p size is 0
 */
static void * heap_malloc_actual(size_t size, void * ra);

/**
 * @brief Allocates a zeroed heap block for an array.
 * @param nelts number of elements
 * @param eltsz size of one element
 * @param ra caller's return address, kept in the header for debugging
 * @return the zeroed block
 */
static void * heap_calloc_actual(size_t nelts, size_t eltsz, void * ra);

/**
 * @brief Frees a heap block: checks its header (panics on corruption or a
 * double free), fills it with 0x11 and puts it on the free list.
 * @param ptr block from kmalloc() or kcalloc(), or NULL (ignored)
 * @param ra caller's return address, kept in the free record for debugging
 */
static void heap_free_actual(void * ptr, void * ra);

// EXPORTED GLOBAL VARIABLES
//

/// Set to 1 by heap_init()
char heap_initialized = 0;

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Sets up the heap in a range of memory.
 *
 * @param start start of the heap memory (rounded up to HEAP_ALIGN)
 * @param end end of the heap memory (rounded down to HEAP_ALIGN)
 */
void heap_init(void * start, void * end) {
    trace("%s(%p,%p)", __func__, start, end);

    assert (4 <= HEAP_ALIGN);
    assert (ISPOW2(HEAP_ALIGN));

    // Round start up and end down to a HEAP_ALIGN boundary

    start = (void*)ROUND_UP((uintptr_t)start, HEAP_ALIGN);
    end = (void*)ROUND_DOWN((uintptr_t)end, HEAP_ALIGN);
    assert (start < end);

    heap_low = start;
    heap_end = end;
    heap_initialized = 1;
}

/**
 * Allocates memory from the kernel heap. Panics if memory runs out.
 *
 * @param size bytes wanted
 *
 * @return the memory (contents undefined), or NULL if @p size is 0
 */
void * kmalloc(size_t size) {
    return heap_malloc_actual(size, __builtin_return_address(0));
}

/**
 * Allocates zeroed memory for an array from the kernel heap.
 *
 * @param nelts number of elements
 * @param eltsz size of one element
 *
 * @return the zeroed memory
 */
void * kcalloc(size_t nelts, size_t eltsz) {
    return heap_calloc_actual(nelts, eltsz, __builtin_return_address(0));
}

/**
 * Returns memory to the kernel heap.
 *
 * @param ptr memory from kmalloc() or kcalloc(), or NULL (does nothing)
 */
void kfree(void * ptr) {
    return heap_free_actual(ptr, __builtin_return_address(0));
}

// INTERNAL FUNCTION DEFINITIONS
//


void * heap_malloc_actual(size_t size, void * ra) {
    struct heap_alloc_header * hdr;
    size_t leftover;
    void * newpage;
    void * ptr;

    trace("%s(%zu,ra=%p)", __func__, size, ra);

    if (size == 0)
        return NULL;

    size = ROUND_UP(size, HEAP_ALIGN);

    if (HEAP_ALLOC_MAX < size)
        panic("malloc request too large");

    // Reuse a freed block: an exact fit if there is one, otherwise the first
    // block that is large enough. The block keeps its original size.

    struct heap_free_record ** best = NULL;
    for (struct heap_free_record ** pp = &free_list; *pp != NULL; pp = &(*pp)->next) {
        size_t blksz = ((struct heap_alloc_header*)*pp - 1)->size;
        if (blksz == size) {
            best = pp;
            break;
        }
        if (best == NULL && size < blksz)
            best = pp;
    }
    if (best != NULL) {
        ptr = *best;
        *best = (*best)->next;
        hdr = (struct heap_alloc_header*)ptr - 1;
        hdr->size_inv = ~hdr->size;
        hdr->ra32 = (uint32_t)(uintptr_t)ra;
        memset(ptr, 0x33, hdr->size);
        return ptr;
    }
    
    // Check if request is larger than remaining heap (include overflow). If we
    // implement heap growth (HAVE_MEMORY is defined), ask for another page from
    // the page allocator.

    if (size + sizeof(struct heap_alloc_header) <= heap_end - heap_low) {
        // have enough in current pool
        ptr = heap_end - size;
        heap_end = (struct heap_alloc_header*)ptr - 1;
    } else {
        // need to get another page
        if (PAGE_SIZE - sizeof(struct heap_alloc_header) < size)
            panic(NULL);
        
        // Decide whether to switch to the new page or satisfy allocation
        // request from new page but keep using old heap. Here, _leftover_ is
        // the space left in the page after we satisfy the allocation request.

        newpage = alloc_phys_page();
        if (newpage == NULL)
            panic("kmalloc: out of memory");
        ptr = newpage + PAGE_SIZE - size;
        leftover = PAGE_SIZE - size - sizeof(struct heap_alloc_header);

        if (heap_end - heap_low < leftover) {
            heap_end = ptr - sizeof(struct heap_alloc_header);
            heap_low = newpage;
        }
    }

    hdr = (struct heap_alloc_header*)ptr - 1;
    hdr->magic = HEAP_ALLOC_MAGIC;
    hdr->size = size;
    hdr->size_inv = ~size;
    hdr->ra32 = (uint32_t)(uintptr_t)ra;

    memset(ptr, 0x33, size);
    return ptr;
}


void * heap_calloc_actual(size_t nelts, size_t eltsz, void * ra) {
    size_t size;
    void * ptr;

    trace("%s(%zu,%zu,ra=%p)", __func__, nelts, eltsz, ra);

    assert (nelts <= HEAP_ALLOC_MAX / eltsz);
    size = nelts * eltsz;

    ptr = heap_malloc_actual(size, ra);
    memset(ptr, 0, size);
    return ptr;
}


void heap_free_actual(void * ptr, void * ra) {
    struct heap_alloc_header * hdr;
    struct heap_free_record * rec;

    trace("%s(%p,ra=%p)", __func__, ptr, ra);

    // Freeing NULL does nothing, as in C. kmalloc(0) returns NULL, so
    // kfree(kmalloc(0)) must work; without this the header check below reads
    // the 16 bytes before address 0 and panics
    if (ptr == NULL)
        return;

    // Make pointers to alloc header and free record

    hdr = ptr;
    hdr -= 1;
    rec = ptr;

    // Check integrity

    if (hdr->size != ~hdr->size_inv) {
        if (hdr->magic != HEAP_ALLOC_MAGIC)
            panic(NULL);
        else if (hdr->size_inv == 0 && rec->magic == HEAP_FREE_MAGIC)
            panic(NULL);
        else
            panic(NULL);
    }
    
    memset(rec+1, 0x11, hdr->size - sizeof(struct heap_free_record));
    rec->magic = HEAP_FREE_MAGIC;
    rec->ra32 = (uint32_t)(uintptr_t)ra;
    hdr->size_inv = 0; // a second kfree of this block fails the check above

    // Make the block available to kmalloc again
    rec->next = free_list;
    free_list = rec;
}