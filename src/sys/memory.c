/*! @file memory.c
    @brief Physical and virtual memory manager
*/

#ifdef MEMORY_TRACE
#define TRACE
#endif

#ifdef MEMORY_DEBUG
#define DEBUG
#endif

#include "memory.h"
#include "conf.h"
#include "riscv.h"
#include "heap.h"
#include "console.h"
#include "assert.h"
#include "string.h"
#include "thread.h"
#include "process.h"
#include "error.h"
#include "memory.h"

// COMPILE-TIME CONFIGURATION
//

#ifndef HEAP_INIT_MIN
/// Minimum amount of memory in the initial heap block.
#define HEAP_INIT_MIN 256
#endif

// INTERNAL CONSTANT DEFINITIONS
//

#define MEGA_SIZE ((1UL << 9) * PAGE_SIZE) ///< megapage size (2 MB)
#define GIGA_SIZE ((1UL << 9) * MEGA_SIZE) ///< gigapage size (1 GB)

#define PTE_ORDER 3     ///< log2 of the size of a PTE (8 bytes)
/// Number of PTEs in one page table (512)
#define PTE_CNT (1U << (PAGE_ORDER - PTE_ORDER))

#ifndef PAGING_MODE
/// Paging mode written to satp
#define PAGING_MODE RISCV_SATP_MODE_Sv39
#endif

#ifndef ROOT_LEVEL
/// Level of the root page table (2 for Sv39's three levels)
#define ROOT_LEVEL 2
#endif

// IMPORTED GLOBAL SYMBOLS
//

// linker-provided (kernel.ld)
extern char _kimg_start[];          ///< start of the kernel image
extern char _kimg_text_start[];     ///< start of .text
extern char _kimg_text_end[];       ///< end of .text
extern char _kimg_rodata_start[];   ///< start of .rodata
extern char _kimg_rodata_end[];     ///< end of .rodata
extern char _kimg_data_start[];     ///< start of .data and .bss
extern char _kimg_data_end[];       ///< end of .data and .bss
extern char _kimg_end[];            ///< end of the kernel image

// EXPORTED GLOBAL VARIABLES
//

/// Set to 1 by memory_init() once paging and the heap are set up
char memory_initialized = 0;

// INTERNAL TYPE DEFINITIONS
//

// We keep free physical pages in a linked list of _chunks_, where each chunk
// consists of several consecutive pages of memory. Initially, all free pages
// are in a single large chunk. To allocate a block of pages, we break up the
// smallest chunk on the list.

/**
 * @brief Section of consecutive physical pages. We keep free physical pages in a
 * linked list of chunks. Initially, all free pages are in a single large chunk. To
 * allocate a block of pages, we break up the smallest chunk in the list
 */
struct page_chunk {
    struct page_chunk * next; ///< Next page in list
    unsigned long pagecnt; ///< Number of pages in chunk
};

/**
 * @brief RISC-V PTE. RTDC (RISC-V docs) for what each of these fields means!
 */
struct pte {
    uint64_t flags:8;       ///< V, R, W, X, U, G, A, D bits
    uint64_t rsw:2;         ///< reserved for software
    uint64_t ppn:44;        ///< physical page number of the page or next table
    uint64_t reserved:7;    ///< must be zero
    uint64_t pbmt:2;        ///< page-based memory type (Svpbmt)
    uint64_t n:1;           ///< NAPOT translation (Svnapot)
};

// INTERNAL MACRO DEFINITIONS
//

#define VPN(vma) ((vma) / PAGE_SIZE)                  ///< virtual page number
#define VPN2(vma) ((VPN(vma) >> (2*9)) % PTE_CNT)   ///< index into the root table
#define VPN1(vma) ((VPN(vma) >> (1*9)) % PTE_CNT)   ///< index into a level 1 table
#define VPN0(vma) ((VPN(vma) >> (0*9)) % PTE_CNT)   ///< index into a level 0 table

#define MIN(a,b) (((a)<(b))?(a):(b))    ///< smaller of @p a and @p b

#define ROUND_UP(n,k) (((n)+(k)-1)/(k)*(k))  ///< @p n rounded up to a multiple of @p k
#define ROUND_DOWN(n,k) ((n)/(k)*(k))       ///< @p n rounded down to a multiple of @p k

// The following macros test is a PTE is valid, global, or a leaf. The argument
// is a struct pte (*not* a pointer to a struct pte).

#define PTE_VALID(pte) (((pte).flags & PTE_V) != 0)    ///< PTE is valid
#define PTE_GLOBAL(pte) (((pte).flags & PTE_G) != 0)   ///< PTE is global
/// PTE maps a page (R, W or X set) rather than pointing to a table
#define PTE_LEAF(pte) (((pte).flags & (PTE_R | PTE_W | PTE_X)) != 0)

/// Index into the level @p lvl table for virtual page number @p vpn
#define PT_INDEX(lvl, vpn) (((vpn) & (0x1FF << (lvl * (PAGE_ORDER - PTE_ORDER)))) \
                             >> (lvl * (PAGE_ORDER - PTE_ORDER)))
// INTERNAL FUNCTION DECLARATIONS
//



/**
 * @brief Returns the mtag (satp value) of the active memory space.
 * @return the current satp value
 */
static inline mtag_t active_space_mtag(void);

/**
 * @brief Builds an mtag (satp value) for a root page table.
 * @param root root page table (its physical address)
 * @param asid address space id
 * @return satp value with the paging mode, ASID and root PPN
 */
static inline mtag_t ptab_to_mtag(struct pte * root, unsigned int asid);

/**
 * @brief Returns the root page table an mtag (satp value) points to.
 * @param mtag satp value
 * @return root page table
 */
static inline struct pte * mtag_to_ptab(mtag_t mtag);

/**
 * @brief Returns the root page table of the active memory space.
 * @return root page table
 */
static inline struct pte * active_space_ptab(void);

/**
 * @brief Converts a physical page number to a pointer.
 * @param n page number
 * @return address of the start of the page
 */
static inline void * pageptr(uintptr_t n);

/**
 * @brief Converts a pointer to its page number.
 * @param p address
 * @return number of the page holding @p p
 */
static inline uintptr_t pagenum(const void * p);

/**
 * @brief Tells whether an address is well-formed for Sv39 (bits 63:38 all
 * equal).
 * @param vma virtual address
 * @return nonzero if well-formed
 */
static inline int wellformed(uintptr_t vma);

/**
 * @brief Builds a leaf PTE that maps a page. A, D and V are always set.
 * @param pp physical page to map
 * @param rwxug_flags R, W, X, U and G flags
 * @return the PTE
 */
static inline struct pte leaf_pte(const void * pp, uint_fast8_t rwxug_flags);

/**
 * @brief Builds a non-leaf PTE that points to a lower-level page table.
 * @param pt page table to point to
 * @param g_flag PTE_G for a global table, or 0
 * @return the PTE
 */
static inline struct pte ptab_pte(const struct pte * pt, uint_fast8_t g_flag);

/**
 * @brief Returns an invalid (all-zero) PTE.
 * @return the PTE
 */
static inline struct pte null_pte(void);

static const struct mregion * mregion_find(uintptr_t vma);
static int map_lazy_page(uintptr_t vma, int access);

// INTERNAL GLOBAL VARIABLES
//

/// mtag of the main (kernel) memory space, set up by memory_init()
static mtag_t main_mtag;

/// Root page table of the main memory space
static struct pte main_pt2[PTE_CNT]
    __attribute__ ((section(".bss.pagetable"), aligned(4096)));

/// Level 1 table for the gigabyte of RAM at 0x80000000; maps it in megapages
static struct pte main_pt1_0x80000[PTE_CNT]
    __attribute__ ((section(".bss.pagetable"), aligned(4096)));

/// Level 0 table that maps the first 2 MB of RAM (kernel image, heap) in 4 KB pages
static struct pte main_pt0_0x80000[PTE_CNT]
    __attribute__ ((section(".bss.pagetable"), aligned(4096)));

/// Free physical memory, as a list of chunks of consecutive pages
static struct page_chunk * free_chunk_list;

// EXPORTED FUNCTION DECLARATIONS
// 

/**
 * @brief Initializes kernel memory pages (with proper permissions), sets up the heap memory manager, and adds remaining memory to the free chunk list.
 * 
 */
void memory_init(void) {
    const void * const text_start = _kimg_text_start;
    const void * const text_end = _kimg_text_end;
    const void * const rodata_start = _kimg_rodata_start;
    const void * const rodata_end = _kimg_rodata_end;
    const void * const data_start = _kimg_data_start;
    
    void * heap_start;
    void * heap_end;

    uintptr_t pma;
    const void * pp;

    trace("%s()", __func__);

    assert (RAM_START == _kimg_start);

    kprintf("           RAM: [%p,%p): %zu MB\n",
        RAM_START, RAM_END, RAM_SIZE / 1024 / 1024);
    kprintf("  Kernel image: [%p,%p)\n", _kimg_start, _kimg_end);

    // Kernel must fit inside 2MB megapage (one level 1 PTE)
    
    if (MEGA_SIZE < _kimg_end - _kimg_start)
        panic(NULL);

    // Initialize main page table with the following direct mapping:
    // 
    //         0 to RAM_START:           RW gigapages (MMIO region)
    // RAM_START to _kimg_end:           RX/R/RW pages based on kernel image
    // _kimg_end to RAM_START+MEGA_SIZE: RW pages (heap and free page pool)
    // RAM_START+MEGA_SIZE to RAM_END:   RW megapages (free page pool)
    //
    // RAM_START = 0x80000000
    // MEGA_SIZE = 2 MB
    // GIGA_SIZE = 1 GB
    
    // Identity mapping of MMIO region as two gigapage mappings
    for (pma = 0; pma < RAM_START_PMA; pma += GIGA_SIZE)
        main_pt2[VPN2(pma)] = leaf_pte((void*)pma, PTE_R | PTE_W | PTE_G);
    
    // Third gigarange has a second-level subtable
    main_pt2[VPN2(RAM_START_PMA)] = ptab_pte(main_pt1_0x80000, PTE_G);

    // First physical megarange of RAM is mapped as individual pages with
    // permissions based on kernel image region.

    main_pt1_0x80000[VPN1(RAM_START_PMA)] = ptab_pte(main_pt0_0x80000, PTE_G);

    for (pp = text_start; pp < text_end; pp += PAGE_SIZE) {
        main_pt0_0x80000[VPN0((uintptr_t)pp)] =
            leaf_pte(pp, PTE_R | PTE_X | PTE_G);
    }

    for (pp = rodata_start; pp < rodata_end; pp += PAGE_SIZE) {
        main_pt0_0x80000[VPN0((uintptr_t)pp)] =
            leaf_pte(pp, PTE_R | PTE_G);
    }

    for (pp = data_start; pp < RAM_START + MEGA_SIZE; pp += PAGE_SIZE) {
        main_pt0_0x80000[VPN0((uintptr_t)pp)] =
            leaf_pte(pp, PTE_R | PTE_W | PTE_G);
    }

    // Remaining RAM mapped in 2MB megapages

    for (pp = RAM_START + MEGA_SIZE; pp < RAM_END; pp += MEGA_SIZE) {
        main_pt1_0x80000[VPN1((uintptr_t)pp)] =
            leaf_pte(pp, PTE_R | PTE_W | PTE_G);
    }

    // Enable paging; this part always makes me nervous.

    main_mtag = ptab_to_mtag(main_pt2, 0);
    csrw_satp(main_mtag);

    // Give the memory between the end of the kernel image and the next page
    // boundary to the heap allocator, but make sure it is at least
    // HEAP_INIT_MIN bytes.

    heap_start = _kimg_end;
    heap_end = (void*)ROUND_UP((uintptr_t)heap_start, PAGE_SIZE);

    if (heap_end - heap_start < HEAP_INIT_MIN) {
        heap_end += ROUND_UP (
            HEAP_INIT_MIN - (heap_end - heap_start), PAGE_SIZE);
    }

    if (RAM_END < heap_end)
        panic("out of memory");
    
    // Initialize heap memory manager

    heap_init(heap_start, heap_end);

    kprintf("Heap allocator: [%p,%p): %zu KB free\n",
        heap_start, heap_end, (heap_end - heap_start) / 1024);
    
    // TODO: Initialize the free chunk list here
    //One page chunk is allocated with pages from the end of the heap to the end of RAM

    sfence_vma();

    void *first_free_page_addr = (void*)ROUND_UP((uintptr_t)heap_end, PAGE_SIZE); // page align
    if(first_free_page_addr < RAM_END) {
        free_chunk_list = (struct page_chunk *) first_free_page_addr;
        free_chunk_list->next = NULL;
        free_chunk_list->pagecnt = ((uintptr_t)RAM_END - (uintptr_t)first_free_page_addr)/ PAGE_SIZE; // store num pages not bytes
        if(free_chunk_list->pagecnt == 0) free_chunk_list = NULL; // edge checking for rounding function taking mem
    } else {
        free_chunk_list = NULL;
    }
    
    // Allow supervisor to access user memory. We could be more precise by only
    // enabling supervisor access to user memory when we are explicitly trying
    // to access user memory, and disable it at other times. This would catch
    // bugs that cause inadvertent access to user memory (due to bugs).

    csrs_sstatus(RISCV_SSTATUS_SUM);

    memory_initialized = 1;
}

/**
 * @brief Returns the mtag of the active memory space.
 *
 * @return mtag_t: satp value of the active memory space
 */
mtag_t active_mspace(void) {
    return active_space_mtag();
}

/**
 * @brief Makes another memory space active and flushes the TLB.
 *
 * @param mtag memory space to switch to
 *
 * @return mtag_t: mtag of the memory space that was active before
 */
mtag_t switch_mspace(mtag_t mtag) {
    mtag_t prev;
    
    prev = csrrw_satp(mtag);
    sfence_vma();
    return prev;
}


/**
 * @brief Copies one level of a page table, and everything below it.
 *
 * Global entries are shared with the copy. Non-global tables are cloned
 * recursively, and non-global pages get a new physical page holding a copy of
 * the data. Entries that cannot be copied (out of memory) are left invalid.
 *
 * @param parent_table_kva page table to copy
 * @param level level of @p parent_table_kva (ROOT_LEVEL for the root)
 *
 * @return the new page table, or NULL if its page could not be allocated
 */
static struct pte *clone_pte_level(const struct pte *parent_table_kva, int level) {
    struct pte *child_table_kva = alloc_phys_page();
    if (!child_table_kva) return NULL;
    memset(child_table_kva, 0, PAGE_SIZE);

    for (int i = 0; i < PTE_CNT; ++i) {
        struct pte parent_pte = parent_table_kva[i];

        if (!PTE_VALID(parent_pte)) continue;

        if (PTE_GLOBAL(parent_pte)) {
            // copy pte directly if global
            child_table_kva[i] = parent_pte;
        } else if (!PTE_LEAF(parent_pte)) {
            if (level == 0) {
                 kprintf("Clone Error: Non leaf PTE found at L0.\n");
                 continue;
            }
            // clone next level table with recursion
            struct pte *parent_next_level_kva = pageptr(parent_pte.ppn);
            struct pte *child_next_level_kva = clone_pte_level(parent_next_level_kva, level - 1);
            if (!child_next_level_kva) {
                kprintf("Clone Error: Recursive clone failed.\n");
                continue;
            }
            // point child current level PTE to newly cloned next level table
            child_table_kva[i] = ptab_pte(child_next_level_kva, 0); // non leaf and non global
        } else {
            // leaf PTE
            void* parent_page_phys = pageptr(parent_pte.ppn);
            void* parent_page_kva = parent_page_phys; // *Assume kernel directly maps phys RAM
            void* child_page_phys = NULL;
            size_t page_size_to_alloc = (level == 0) ? PAGE_SIZE : MEGA_SIZE;
            unsigned int num_pages = page_size_to_alloc / PAGE_SIZE;

            child_page_phys = alloc_phys_pages(num_pages);
            if (!child_page_phys) {
                 kprintf("Clone Error: Failed to alloc %u pages for leaf copy.\n", num_pages);
                 continue;
            }
            void* child_page_kva = child_page_phys;

            // copy parent page content to child page
            memcpy(child_page_kva, parent_page_kva, page_size_to_alloc);

            // create PTE pointing to new phys pages, preserving flags
            child_table_kva[i] = leaf_pte(child_page_kva, parent_pte.flags & (PTE_R|PTE_W|PTE_X|PTE_U));
        }
    }
    return child_table_kva;
}

/**
 * @brief Makes a copy of the active memory space: kernel (global) mappings
 * are shared, user pages are copied.
 *
 * @return mtag_t: mtag of the new memory space, or 0 if out of memory
 */
mtag_t clone_active_mspace(void) {
    struct pte *parent_root_kva = active_space_ptab();
    if(!parent_root_kva) return 0;

    // clone level 2 table
    struct pte *child_root_kva = clone_pte_level(parent_root_kva, ROOT_LEVEL);
    // failed cloning root page table
    if(!child_root_kva) return 0;
    return ptab_to_mtag(child_root_kva, 0); 
}

/**
 * @brief Unmaps and frees all non-global pages from the active memory space.
 * 
 */
void reset_active_mspace(void) {
    // TODO
    // Unmaps and frees all non-global pages from the active memory space.
    // [0xC000’0000,0x1’0000’0000) are all user spaces
    //mtag_t active_memory_space = active_mspace();
    
    unsigned long vp = USER_START;
    unsigned long size = USER_END - vp;
    unmap_and_free_range((void *)vp, (size_t)size); // unmap and free non-global pages with existing function
    sfence_vma();
    return; 
}

/**
 * @brief Switches memory spaces to main, unmaps and frees all non-global pages from the previously active memory space.
 * 
 * @return mtag_t: mtag of the previous memory space that was switched out
 */
mtag_t discard_active_mspace(void) {
    reset_active_mspace();

    mtag_t prev;
    prev = csrrw_satp(main_mtag);
    sfence_vma();
    return prev;
}

/**
 * @brief Walks the active page table to the level 0 PTE for an address.
 *
 * @param vma virtual address to look up
 * @param create nonzero to allocate missing page tables on the way;
 *        0 to return NULL when a table is missing
 *
 * @return pointer to the level 0 PTE (which may be invalid), or NULL if a
 * table is missing (and @p create is 0), memory ran out, or the address is in
 * a megapage
 */
static struct pte* help_ptab_walk(uintptr_t vma, int create) {
    struct pte *root_table = active_space_ptab();
    if(root_table == NULL) {
        kprintf("PTW Error: Active page root table is NULL.\n");
        return NULL;
    }

    // walk root table
    uint32_t ind2 = VPN2(vma);
    struct pte *pte2 = &root_table[ind2];

    struct pte *lvl1_table;
    if(!PTE_VALID(*pte2)) {
        if(!create) return NULL; // no valid L1 table

        lvl1_table = alloc_phys_page();
        if(!lvl1_table) {
            kprintf("PTW Error: Failed to allocate page for L1 table.\n");
            return NULL;
        }

        memset(lvl1_table, 0, PAGE_SIZE);

        *pte2 = ptab_pte(lvl1_table, 0);
        sfence_vma();
    } else if(PTE_LEAF(*pte2)) {
        // GIGAPAGE
        lvl1_table = pageptr(pte2->ppn);
    } else {
        lvl1_table = pageptr(pte2->ppn);
    }

    // level 1 walk
    uint32_t ind1 = VPN1(vma);
    struct pte *pte1 = &lvl1_table[ind1];
    struct pte *lvl0_table;
    if(!PTE_VALID(*pte1)) {
        if(!create) return NULL; // no valid L0 table

        lvl0_table = alloc_phys_page();
        if(!lvl0_table) {
            kprintf("PTW Error: Failed to allocate page for L0 table.\n");
            return NULL;
        }
        memset(lvl0_table, 0, PAGE_SIZE);
        *pte1 = ptab_pte(lvl0_table, 0);
        sfence_vma();
    } else if(PTE_LEAF(*pte1)) {
        kprintf("PTW Info: Megapage mapping at L1.");
        return NULL;
    } else {
        lvl0_table = pageptr(pte1->ppn);
    }

    // level 0
    uint32_t ind0 = VPN0(vma);
    struct pte *pte0 = &lvl0_table[ind0];

    if(PTE_VALID(*pte0) && !PTE_LEAF(*pte0)) {
        kprintf("PTW Error: Found valid but non leaf PTE at L0 for VMA 0x%lx\n", vma);
        return NULL;
    }

    return pte0;
}

// The map_page() function maps a single page into the active address space at
// the specified address. The map_range() function maps a range of contiguous
// pages into the active address space. Note that map_page() is a special case
// of map_range(), so it can be implemented by calling map_range(). Or
// map_range() can be implemented by calling map_page() for each page in the
// range. The current implementation does the latter.

// We currently map 4K pages only. At some point it may be disirable to support
// mapping megapages and gigapages.

/**
 * @brief Maps one physical page at a virtual address in the active memory
 * space. Kernel addresses get PTE_G and user addresses PTE_U automatically.
 *
 * @param vma virtual address (rounded down to a page)
 * @param pp physical page to map
 * @param rwxug_flags R, W, X, U and G flags
 *
 * @return the page-aligned virtual address, or NULL if a page table could not
 * be allocated
 */
void * map_page(uintptr_t vma, void * pp, int rwxug_flags) {
    //Make sure VMA beginds at the start of the page
    vma = ROUND_DOWN(vma, PAGE_SIZE);

    //Use helper function to find pointer to pte in page table to map pp to
    //Create argument is set to 1 so that page table subtables are created if needed
    struct pte * map_pte = help_ptab_walk(vma, 1);
    if(map_pte == NULL){
        return NULL; // no memory for a page-table page
    }

    //If page mapped from kernel: G=1, if mapped from user: U=1
    if(vma < (uintptr_t)RAM_END && (uintptr_t)vma >= 0){
        rwxug_flags |= PTE_G;
    }
    else if(vma >= (uintptr_t)UMEM_START_VMA && vma < (uintptr_t)UMEM_END_VMA){
        rwxug_flags |= PTE_U;
    }

    //Sets PPN and flags of pte, automatically sets V, D, A flags
    *map_pte = leaf_pte(pp, rwxug_flags);

    //Returns newly mapped virtual address
    sfence_vma();
    return (void *) vma;
}

/**
 * @brief Maps consecutive physical pages at consecutive virtual addresses,
 * one page at a time with map_page().
 *
 * @param vma first virtual address (rounded down to a page)
 * @param size bytes to map (rounded up to whole pages)
 * @param pp first physical page
 * @param rwxug_flags R, W, X, U and G flags
 *
 * @return @p pp, or NULL if a page could not be mapped
 */
void * map_range(uintptr_t vma, size_t size, void * pp, int rwxug_flags) {
    //Size is in bytes, round up to nearest PAGE_NUM to determine pages to map
    size_t size_pagediv = ROUND_UP(size, PAGE_SIZE);
    vma = ROUND_DOWN(vma, PAGE_SIZE);

    //For each page in map_range, call map_page with necessary offsets
    void * result;
    for(size_t offset = 0; offset < size_pagediv; offset += PAGE_SIZE){
        result = map_page((size_t)vma+offset, (void*)((size_t)pp+offset), rwxug_flags);
        if((size_t)result != (size_t)vma+offset){
            kprintf("map_range: Error, unable to map vaddr: %x to paddr: %x\n", vma+offset, pp+offset);
            return NULL;
        }
    }

    return (void *) pp; 
}

/**
 * @brief Allocates physical pages and maps them at a virtual address.
 *
 * @param vma first virtual address (rounded down to a page)
 * @param size bytes to allocate and map (rounded up to whole pages)
 * @param rwxug_flags R, W, X, U and G flags
 *
 * @return the physical address of the pages, or NULL on failure
 */
void * alloc_and_map_range(uintptr_t vma, size_t size, int rwxug_flags) {
    //Call alloc_phys_pages with cnt determined by size/PAGE_SIZE rounded up
    unsigned int cnt = ROUND_UP(size, PAGE_SIZE)/PAGE_SIZE;
    void * pp_chunk = alloc_phys_pages(cnt);
    vma = ROUND_DOWN(vma, PAGE_SIZE);

    //Call map range on the chunk of allocated physical memory
    void * phys_pp = map_range(vma, size, pp_chunk, rwxug_flags);
    if(phys_pp == NULL){
        kprintf("alloc_and_map_range: Error, unable to map vaddr: %x\n", vma);
    }
    //struct pte * ept_pte = help_ptab_walk(3221226268, 0);
    //kprintf("EPT PAGE: %lx, EPT FLAGS: %lx\n", pageptr(ept_pte->ppn), ept_pte->flags);

    return (void *) phys_pp; 
}

/**
 * @brief Changes the flags of every mapped page in a range. Unmapped pages
 * are skipped. V is always kept set.
 *
 * @param vp first virtual address (rounded down to a page)
 * @param size bytes in the range (rounded up to whole pages)
 * @param rwxug_flags new R, W, X, U and G flags
 */
void set_range_flags(const void * vp, size_t size, int rwxug_flags) {
    //Round size up to the nearest page and cast vp as vma
    size_t size_pagediv = ROUND_UP(size, PAGE_SIZE);
    uintptr_t vma = (uintptr_t)vp;
    vma = ROUND_DOWN(vma, PAGE_SIZE);

    //Loop through the page table entries in the range and set their flags
    //Automatically sets valid, skips over unmapped, null, and invalid ptes
    for(size_t offset = 0; offset < size_pagediv; offset += PAGE_SIZE){
        struct pte * pte_walk = help_ptab_walk(vma+offset, 0);
        if(pte_walk == NULL){
            //Invalid or uninitialized vma, go to next loop iteration
            sfence_vma();
            continue;
        }
        //If pte is not a null pte, set its flags
        if(PTE_VALID(*pte_walk)){
            pte_walk->flags = rwxug_flags | PTE_V;
            sfence_vma();
        }
    }
    return; 
}

/**
 * @brief Unmaps every mapped page in a range and frees its physical page.
 * Unmapped pages are skipped.
 *
 * @param vp first virtual address (rounded down to a page)
 * @param size bytes in the range (rounded up to whole pages)
 */
void unmap_and_free_range(void * vp, size_t size) {
    //Round size up to the nearest page and cast vp as vma
    size_t size_pagediv = ROUND_UP(size, PAGE_SIZE);
    uintptr_t vma = (uintptr_t)vp;
    vma = ROUND_DOWN(vma, PAGE_SIZE);

    //Loop through the page table entries in the range sets pte to NULL and frees their pages
    //Skips over invalid or uninitialized pages
    for(size_t offset = 0; offset < size_pagediv; offset += PAGE_SIZE){
        struct pte * pte_walk = help_ptab_walk(vma+offset, 0);
        if(pte_walk == NULL){
            //Invalid or uninitialized vma, go to next loop iteration
            sfence_vma();
            continue;
        }
        //If pte is not a null pte, unmap and free it
        if(PTE_VALID(*pte_walk)){
            void * page_ptr = pageptr(pte_walk->ppn);
            *pte_walk = null_pte();
            sfence_vma();
            free_phys_page(page_ptr);
        }
    }
    return; 
}

/**
 * @brief Allocates a single new page using alloc_phys_pages().
 * 
 * @return void*: returns the newly allocated page
 */
void * alloc_phys_page(void) {
    return alloc_phys_pages(1);
}

/**
 * @brief Free a page using free_phys_pages().
 * 
 * @param pp: takes in a physical pointer
 */
void free_phys_page(void * pp) {
    return free_phys_pages(pp, 1); 
}

/**
 * @brief Allocates the passed number of contiguous physical pages from the free chunk list.
 * 
 * @param cnt: the amount of pages to allocate
 * @return void*: the first of the pages, or NULL if no free chunk is big enough
 */
void * alloc_phys_pages(unsigned int cnt) {
    // The list is sorted by address: take the first chunk that is big enough
    // (for one page, the head of the list), from its start
    struct page_chunk **prev_ptr = &free_chunk_list;
    struct page_chunk *curr = free_chunk_list;

    if (cnt == 0)
        return NULL;
    while (curr != NULL && curr->pagecnt < cnt) {
        prev_ptr = &curr->next;
        curr = curr->next;
    }
    if (curr == NULL)
        return NULL;

    if (curr->pagecnt > cnt) {
        // The rest of the chunk stays in the same place in the list
        struct page_chunk *rest = (struct page_chunk *)((char *)curr + cnt * PAGE_SIZE);
        rest->pagecnt = curr->pagecnt - cnt;
        rest->next = curr->next;
        *prev_ptr = rest;
    } else {
        *prev_ptr = curr->next;
    }
    return (void *)curr;
}

/**
 * @brief Adds chunk consisting of passed count of pages at passed pointer back to free chunk list.
 * 
 * @param pp: the physical pointer to the start of the pages to be free
 * @param cnt: the consecutive amount of pages to free
 */
void free_phys_pages(void * pp, unsigned int cnt) {
    struct page_chunk *chk = (struct page_chunk *) pp;
    struct page_chunk *prev = NULL;
    struct page_chunk *curr = free_chunk_list;

    if (pp == NULL || cnt == 0)
        return;

    // Keep the list sorted by address, so chunks next to each other in memory
    // are next to each other in the list and can be merged back together
    while (curr != NULL && curr < chk) {
        prev = curr;
        curr = curr->next;
    }
    chk->pagecnt = cnt;
    chk->next = curr;
    if (prev == NULL)
        free_chunk_list = chk;
    else
        prev->next = chk;

    // merge with the next chunk if it starts where this one ends
    if (curr != NULL && (char *)chk + chk->pagecnt * PAGE_SIZE == (char *)curr) {
        chk->pagecnt += curr->pagecnt;
        chk->next = curr->next;
    }
    // merge into the previous chunk if it ends where this one starts
    if (prev != NULL && (char *)prev + prev->pagecnt * PAGE_SIZE == (char *)chk) {
        prev->pagecnt += chk->pagecnt;
        prev->next = chk->next;
    }
}

/**
 * @brief Counts the number of pages remaining in the free chunk list.
 * 
 * @return unsigned long: the amount of pages remaining in the free chunk list
 */
unsigned long free_phys_page_count(void) {
    unsigned long num_free_pages = 0;
    struct page_chunk *curr = free_chunk_list;
    while (curr != NULL) { // while curr still exists
        num_free_pages += curr->pagecnt;
        curr = curr->next;
    }
    return num_free_pages;
}

/**
 * Finds the region of the current process that contains vma
 *
 * @param vma User virtual address
 *
 * @return const struct mregion *: the region, or NULL if vma is in none (or
 *         there is no current process)
 */
static const struct mregion * mregion_find(uintptr_t vma) {
    struct process * proc = current_process();
    if(proc == NULL)
        return NULL;

    for(int i = 0; i < proc->mregions.cnt; i++){
        const struct mregion * r = &proc->mregions.tab[i];
        if(r->start <= vma && vma < r->end)
            return r;
    }
    return NULL;
}

void mregions_reset(void) {
    struct process * proc = current_process();
    if(proc != NULL)
        proc->mregions.cnt = 0;
}

int mregion_add(uintptr_t start, uintptr_t end, int flags) {
    struct process * proc = current_process();
    if(proc == NULL)
        return -EINVAL;

    start = ROUND_DOWN(start, PAGE_SIZE);
    end = ROUND_UP(end, PAGE_SIZE);
    if(start < UMEM_START_VMA || end > UMEM_END_VMA || start >= end)
        return -EINVAL;
    if(proc->mregions.cnt >= MREGION_MAX)
        return -ENOMEM;

    proc->mregions.tab[proc->mregions.cnt++] = (struct mregion){
        .start = start, .end = end, .flags = flags };
    return 0;
}

int handle_user_page_fault(uintptr_t vma, int access) {
    return map_lazy_page(ROUND_DOWN(vma, PAGE_SIZE), access) == 0;
}

int validate_user_range(const void * p, size_t len, int writable) {
    uintptr_t start = (uintptr_t)p;
    int need = PTE_R | (writable ? PTE_W : 0);

    if(len == 0)
        return 0;
    if(start < UMEM_START_VMA || start >= UMEM_END_VMA || len > UMEM_END_VMA - start)
        return -EFAULT;

    //Walk the regions that cover [start, start+len); regions may be adjacent
    uintptr_t addr = start;
    while(addr < start + len){
        const struct mregion * r = mregion_find(addr);
        if(r == NULL || (r->flags & need) != need)
            return -EFAULT;
        addr = r->end;
    }
    return 0;
}

int fault_in_user_range(const void * p, size_t len, int writable) {
    if(len == 0)
        return 0;

    //No overflow: the range passed validate_user_range
    uintptr_t end = (uintptr_t)p + len;
    for(uintptr_t vma = ROUND_DOWN((uintptr_t)p, PAGE_SIZE); vma < end; vma += PAGE_SIZE){
        struct pte * pte = help_ptab_walk(vma, 0);
        if(pte != NULL && PTE_VALID(*pte))
            continue;   //Present, with its region's permissions
        int res = map_lazy_page(vma, writable ? PTE_W : PTE_R);
        if(res < 0)
            return res;
    }
    return 0;
}

int prepare_user_range(const void * p, size_t len, int writable) {
    int res = validate_user_range(p, len, writable);
    if(res == 0)
        res = fault_in_user_range(p, len, writable);
    return res;
}

int validate_user_string(const char * s, size_t max) {
    uintptr_t addr = (uintptr_t)s;
    uintptr_t region_end = 0;   //End of the readable region addr is in
    uintptr_t page_end = 0;     //End of the page addr is in, once it is mapped

    for(size_t i = 0; i < max; i++, addr++){
        //Entering a new region: it must exist and be readable
        if(addr >= region_end){
            const struct mregion * r = mregion_find(addr);
            if(r == NULL || !(r->flags & PTE_R))
                return -EFAULT;
            region_end = r->end;
        }
        //Entering a new page: map it first if it is an untouched lazy page,
        //so reading it cannot fault (and the caller can use the string later)
        if(addr >= page_end){
            int res = fault_in_user_range((const void *)addr, 1, 0);
            if(res < 0)
                return res;
            page_end = ROUND_DOWN(addr, PAGE_SIZE) + PAGE_SIZE;
        }
        if(*(const char *)addr == '\0')
            return 0;
    }
    return -EINVAL;
}

/**
 * Maps a zeroed page at vma if it is in a lazy region of the current process
 * that allows access and is not mapped yet
 *
 * @param vma Page-aligned user address
 * @param access PTE_R, PTE_W or PTE_X: the access that needs the page
 *
 * @return int: 0 if the page was mapped, -EFAULT if the process may not use
 *         vma this way (no region, not lazy, access not allowed, or the page is
 *         already mapped so this is a permission fault), -ENOMEM if no physical
 *         page (or page-table page) is free
 */
static int map_lazy_page(uintptr_t vma, int access) {
    //Only addresses in a lazy region that allows this access get a page
    const struct mregion * r = mregion_find(vma);
    if(r == NULL){
        kprintf("page fault: %p is outside the process's memory\n", (void *)vma);
        return -EFAULT;
    }
    if(!(r->flags & MREGION_LAZY) || !(r->flags & access))
        return -EFAULT;   //A permission fault (e.g. a store to code)

    //Already mapped: the fault was about permissions, not a missing page
    struct pte * pte = help_ptab_walk(vma, 0);
    if(pte != NULL && PTE_VALID(*pte))
        return -EFAULT;

    void * phys_page = alloc_phys_page();
    if(phys_page == NULL){
        kprintf("page fault: out of memory for %p\n", (void *)vma);
        return -ENOMEM;
    }
    //Zero it, or the process would see whatever the page held before
    memset(phys_page, 0, PAGE_SIZE);
    if(map_page(vma, phys_page, r->flags & (PTE_R | PTE_W | PTE_X)) == NULL){
        free_phys_page(phys_page);
        return -ENOMEM;   //No page for a page table
    }
    return 0;
}

mtag_t active_space_mtag(void) {
    return csrr_satp();
}

static inline mtag_t ptab_to_mtag(struct pte * ptab, unsigned int asid) {
    return (
        ((unsigned long)PAGING_MODE << RISCV_SATP_MODE_shift) |
        ((unsigned long)asid << RISCV_SATP_ASID_shift) |
        pagenum(ptab) << RISCV_SATP_PPN_shift);
}

static inline struct pte * mtag_to_ptab(mtag_t mtag) {
    return (struct pte *)((mtag << 20) >> 8);
}

static inline struct pte * active_space_ptab(void) {
    return mtag_to_ptab(active_space_mtag());
}

static inline void * pageptr(uintptr_t n) {
    return (void*)(n << PAGE_ORDER);
}

static inline unsigned long pagenum(const void * p) {
    return (unsigned long)p >> PAGE_ORDER;
}

static inline int wellformed(uintptr_t vma) {
    // Address bits 63:38 must be all 0 or all 1
    uintptr_t const bits = (intptr_t)vma >> 38;
    return (!bits || !(bits+1));
}

static inline struct pte leaf_pte(const void * pp, uint_fast8_t rwxug_flags) {
    return (struct pte) {
        .flags = rwxug_flags | PTE_A | PTE_D | PTE_V,
        .ppn = pagenum(pp)
    };
}

static inline struct pte ptab_pte(const struct pte * pt, uint_fast8_t g_flag) {
    return (struct pte) {
        .flags = g_flag | PTE_V,
        .ppn = pagenum(pt)
    };
}


static inline struct pte null_pte(void) {
    return (struct pte) { };
}