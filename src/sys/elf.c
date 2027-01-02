/**
 * @file elf.c
 * @brief ELF file loader
 */

#include "elf.h"
#include "conf.h"
#include "io.h"
#include "string.h"
#include "memory.h"
#include "assert.h"
#include "error.h"

// need heap.h for kmalloc
#include "heap.h"

#include <stdint.h>

// Offsets into e_ident

#define EI_CLASS        4   ///< 32- or 64-bit (ELFCLASS*)
#define EI_DATA         5   ///< byte order (ELFDATA*)
#define EI_VERSION      6   ///< ELF version (EV_*)
#define EI_OSABI        7   ///< target OS ABI
#define EI_ABIVERSION   8   ///< ABI version
#define EI_PAD          9   ///< start of padding


// ELF header e_ident[EI_CLASS] values

#define ELFCLASSNONE 0  ///< invalid class
#define ELFCLASS32 1    ///< 32-bit objects
#define ELFCLASS64 2    ///< 64-bit objects

// ELF header e_ident[EI_DATA] values

#define ELFDATANONE 0   ///< invalid byte order
#define ELFDATA2LSB 1   ///< little-endian
#define ELFDATA2MSB 2   ///< big-endian

// ELF header e_ident[EI_VERSION] values

#define EV_NONE     0   ///< invalid version
#define EV_CURRENT  1   ///< current version

/** @brief ELF header e_type values */
enum elf_et {
    ET_NONE = 0,    ///< no file type
    ET_REL,         ///< relocatable object
    ET_EXEC,        ///< executable
    ET_DYN,         ///< shared object
    ET_CORE         ///< core dump
};

/** @brief ELF64 file header, at offset 0 of the file */
struct elf64_ehdr {
    unsigned char e_ident[16];  ///< magic number and EI_* fields
    uint16_t e_type;        ///< file type (elf_et)
    uint16_t e_machine;     ///< target architecture (EM_*)
    uint32_t e_version;     ///< ELF version
    uint64_t e_entry;       ///< entry point address
    uint64_t e_phoff;       ///< file offset of the program header table
    uint64_t e_shoff;       ///< file offset of the section header table
    uint32_t e_flags;       ///< architecture flags
    uint16_t e_ehsize;      ///< size of this header
    uint16_t e_phentsize;   ///< size of one program header
    uint16_t e_phnum;       ///< number of program headers
    uint16_t e_shentsize;   ///< size of one section header
    uint16_t e_shnum;       ///< number of section headers
    uint16_t e_shstrndx;    ///< index of the section name string table
};

/** @brief Program header p_type values */
enum elf_pt {
	PT_NULL = 0,    ///< unused entry
	PT_LOAD,        ///< segment to load into memory
	PT_DYNAMIC,     ///< dynamic linking information
	PT_INTERP,      ///< path of an interpreter
	PT_NOTE,        ///< auxiliary information
	PT_SHLIB,       ///< reserved
	PT_PHDR,        ///< the program header table itself
	PT_TLS          ///< thread-local storage template
};

// Program header p_flags bits

#define PF_X 0x1    ///< segment is executable
#define PF_W 0x2    ///< segment is writable
#define PF_R 0x4    ///< segment is readable

/** @brief ELF64 program header: describes one segment */
struct elf64_phdr {
    uint32_t p_type;    ///< segment type (elf_pt)
    uint32_t p_flags;   ///< PF_* permission bits
    uint64_t p_offset;  ///< file offset of the segment's data
    uint64_t p_vaddr;   ///< virtual address to load it at
    uint64_t p_paddr;   ///< physical address (unused)
    uint64_t p_filesz;  ///< bytes of data in the file
    uint64_t p_memsz;   ///< bytes in memory (the rest is zeroed)
    uint64_t p_align;   ///< alignment
};

// ELF header e_machine values (short list)

#define  EM_RISCV   243 ///< RISC-V

// INTERNAL FUNCTION DECLARATIONS
//

static int elf_read_headers(struct io * elfio, struct elf64_ehdr * ehdr, struct elf64_phdr ** phdrs);

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Checks the ELF header and program headers without mapping anything, so that
 * process_exec can reject a bad file (and the shell can print the error) while
 * the old program is still loaded.
 *
 * @param elfio The IO object of the executable
 *
 * @return int: 0 if the file passes every check elf_load makes before mapping,
 *         negative error code otherwise (-EBADFMT, -EINVAL, -EIO, -ENOMEM)
 */
int elf_checks(struct io * elfio) {
    struct elf64_ehdr elf_header;
    struct elf64_phdr *program_headers = NULL;

    int result = elf_read_headers(elfio, &elf_header, &program_headers);
    if (result == 0)
        kfree(program_headers);
    return result;
}

/**
 * Loads a validated ELF file into the active memory space, returning the entry
 * point through eptr. The checks are done by elf_read_headers (the same ones
 * elf_checks runs); what can still fail here is allocation and reading the
 * segment data. On failure all of user memory is unmapped and freed.
 *
 * @param elfio The IO object of the executable
 * @param mtag unused: the segments go into the active memory space
 * @param eptr where to put the entry point
 * @param sptr optional; set to 0 (the caller sets up the stack)
 *
 * @return int: 0 on success, negative error code otherwise
 */
int elf_load(struct io * elfio, mtag_t mtag, uintptr_t * eptr, uintptr_t * sptr) {
    struct elf64_ehdr elf_header;
    struct elf64_phdr *program_headers = NULL;
    long read_result;
    int result;

    result = elf_read_headers(elfio, &elf_header, &program_headers);
    if (result != 0)
        return result;

    // loop through the program header table
    for(int ph_ind=0; ph_ind < elf_header.e_phnum; ph_ind++) {
        struct elf64_phdr *phdr = &program_headers[ph_ind];
        if(phdr->p_type != PT_LOAD || phdr->p_memsz == 0)
            continue;   // not loaded, or empty segment

        if(phdr->p_vaddr % PAGE_SIZE != 0)
            kprintf("ELF Warning: Segment %d not page aligned.\n", ph_ind);

        // determine mapping flags
        int map_flags = PTE_U;
        if(phdr->p_flags & PF_R) map_flags |= PTE_R;
        if(phdr->p_flags & PF_W) map_flags |= PTE_W;
        if(phdr->p_flags & PF_X) map_flags |= PTE_X;

        // allocate and map pages for segement
        // whole pages from the one holding p_vaddr to the one holding the last
        // byte (round the end, not the size: an unaligned start can add a page)
        uintptr_t map_vaddr = ROUND_DOWN(phdr->p_vaddr, PAGE_SIZE);
        size_t map_size = ROUND_UP(phdr->p_vaddr + phdr->p_memsz, PAGE_SIZE) - map_vaddr;

        void *mapped_addr = alloc_and_map_range(map_vaddr, map_size, map_flags);
        if(mapped_addr == NULL) {
            kprintf("ELF Error: Failed to allocate memory for segment.\n");
            result = -ENOMEM;
            break;
        }
        // the segment is fully mapped here, so its region is not lazy
        result = mregion_add(map_vaddr, map_vaddr + map_size, map_flags & (PTE_R | PTE_W | PTE_X));
        if(result != 0) {
            kprintf("ELF Error: Cannot add a region for segment %d.\n", ph_ind);
            break;
        }

        // read segment data from file into mapped memory
        if(phdr->p_filesz > 0) {
            void *segment_kernel_start = (char*)mapped_addr + (phdr->p_vaddr - map_vaddr);
            // read into mapped kernel vaddr
            read_result = ioreadat(elfio, phdr->p_offset, segment_kernel_start, phdr->p_filesz);
            if(read_result != (long)phdr->p_filesz) {
                kprintf("ELF Error: Failed to read segment %d data.\n", ph_ind);
                result = (read_result < 0) ? (int)read_result : -EIO;
                break;
            }
        }

        // zero bss
        if(phdr->p_memsz > phdr->p_filesz) {
            uintptr_t bss_start = phdr->p_vaddr + phdr->p_filesz;
            size_t bss_size = phdr->p_memsz - phdr->p_filesz;
            void *bss_kernel_start = (char*)mapped_addr + (bss_start - map_vaddr);
            memset(bss_kernel_start, 0, bss_size);
        }
    }

    kfree(program_headers);

    if(result == 0) {
        *eptr = elf_header.e_entry;
        if(sptr) *sptr = 0;
    } else {
        kprintf("ELF load failed during segment processing.\n");
        unmap_and_free_range((void*)UMEM_START_VMA, UMEM_END_VMA - UMEM_START_VMA);
    }

    return result;
}

// INTERNAL FUNCTION DEFINITIONS
//

/**
 * Reads the ELF header and the program header table of elfio and validates
 * everything elf_load relies on: the header fields, that every PT_LOAD segment
 * lies inside user memory, that its file data fits inside it and inside the
 * file, and that the entry point is in user memory.
 *
 * An executable file using the ELF file format consists of an ELF header,
 * followed by a program header table or a section header table, or both.
 * The ELF header is always at offset zero of the file. The program header
 * table's offset in the file is given in the ELF header.
 *
 * @param elfio The IO object of the executable
 * @param ehdr Filled with the ELF header
 * @param phdrs On success, set to a kmalloc'd copy of the program header
 *        table, which the caller must kfree. Untouched on failure.
 *
 * @return int: 0 on success, negative error code otherwise
 */
static int elf_read_headers(struct io * elfio, struct elf64_ehdr * ehdr, struct elf64_phdr ** phdrs) {
    struct elf64_phdr *program_headers = NULL;
    unsigned long long file_end = 0;
    int have_file_end;
    long read_result;
    int result = 0;

    // read and validate elf header

    // vioblk and memio have no read function, must be readat
    read_result = ioreadat(elfio, 0, ehdr, sizeof(*ehdr));
    if (read_result != sizeof(*ehdr)) {
        kprintf("ELF Error: Failed to read ELF header.\n");
        return (read_result < 0) ? (int)read_result : -EBADFMT;
    }

    //  validate identification (magic number)
    if (ehdr->e_ident[0] != 0x7F ||
        ehdr->e_ident[1] != 'E' ||
        ehdr->e_ident[2] != 'L' ||
        ehdr->e_ident[3] != 'F') {
        kprintf("ELF Error: Invalid magic number.\n");
        return -EBADFMT;
    }

    // validate class
    if (ehdr->e_ident[EI_CLASS] != ELFCLASS64 ||
        ehdr->e_ident[EI_DATA] != ELFDATA2LSB ||
        ehdr->e_ident[EI_VERSION] != EV_CURRENT ||
        ehdr->e_machine != EM_RISCV) {
        kprintf("ELF Error: Invalid class, data, version, or machine.\n");
        return -EBADFMT; // not a 64 bit RISC-V ELF file
    }

    // validate type
    if(ehdr->e_type != ET_EXEC) {
        kprintf("ELF Error: Not an executable file type.\n");
        return -EBADFMT;
    }

    // validate phdr size and num
    if(ehdr->e_phentsize != sizeof(struct elf64_phdr)) {
        kprintf("ELF Error: Invalid program header entry size.\n");
        return -EBADFMT;
    }

    if(ehdr->e_phnum == 0 || ehdr->e_phoff == 0) {
        kprintf("ELF Error: No program headers found.\n");
        return -EBADFMT;
    }

    // the entry point must be in user memory
    if(ehdr->e_entry < UMEM_START_VMA || ehdr->e_entry >= UMEM_END_VMA) {
        kprintf("ELF Error: Entry point is outside user memory bounds.\n");
        return -EBADFMT;
    }

    // read program headers
    size_t ph_table_size = ehdr->e_phnum * sizeof(struct elf64_phdr);
    program_headers = kmalloc(ph_table_size);
    if (program_headers == NULL) {
        kprintf("ELF Error: Failed to allocate memory for program header.\n");
        return -ENOMEM; // memory allocation error
    }

    // read the program header table
    read_result = ioreadat(elfio, ehdr->e_phoff, program_headers, ph_table_size);
    // verify correct size read
    if (read_result != (long)ph_table_size) {
        kprintf("ELF Error: Failed to read program headers.\n");
        kfree(program_headers);
        return (read_result < 0) ? (int)read_result : -EBADFMT;
    }

    // file size, if this kind of io can report it, to catch truncated files
    have_file_end = (ioctl(elfio, IOCTL_GETEND, &file_end) == 0);

    // validate every segment that elf_load will map
    int load_cnt = 0;
    uint64_t seg_start[MREGION_MAX]; // page-rounded ranges of the segments so far
    uint64_t seg_end[MREGION_MAX];
    for(int ph_ind=0; ph_ind < ehdr->e_phnum; ph_ind++) {
        struct elf64_phdr *phdr = &program_headers[ph_ind];
        if(phdr->p_type != PT_LOAD || phdr->p_memsz == 0)
            continue;

        // each segment becomes a region; the heap and stack take two more
        if(++load_cnt > MREGION_MAX - 2) {
            kprintf("ELF Error: More than %d loadable segments.\n", MREGION_MAX - 2);
            result = -EBADFMT;
            break;
        }

        // segments go below the heap. The end is checked before rounding (so
        // it cannot wrap or round up to 0) and after, because elf_load maps
        // whole pages: a segment ending just below the heap must not take
        // the heap's first page
        uint64_t data_end = phdr->p_vaddr + phdr->p_memsz;
        uint64_t segment_start = ROUND_DOWN(phdr->p_vaddr, PAGE_SIZE);
        uint64_t segment_end;
        if (data_end < phdr->p_vaddr || data_end > USER_HEAP_START_VMA ||
            segment_start < UMEM_START_VMA ||
            (segment_end = ROUND_UP(data_end, PAGE_SIZE)) > USER_HEAP_START_VMA) {
            kprintf("ELF Error: Segment %d is outside program memory.\n", ph_ind);
            result = -EINVAL;
            break;
        }

        // segments must not share a page: each one is mapped with its own
        // pages and permissions, and becomes its own region
        for (int j = 0; j < load_cnt - 1; j++) {
            if (segment_start < seg_end[j] && seg_start[j] < segment_end) {
                kprintf("ELF Error: Segment %d overlaps an earlier segment.\n", ph_ind);
                result = -EINVAL;
                break;
            }
        }
        if (result != 0)
            break;
        seg_start[load_cnt - 1] = segment_start;
        seg_end[load_cnt - 1] = segment_end;

        // the file data is copied into the segment, so it must fit inside it
        if (phdr->p_filesz > phdr->p_memsz) {
            kprintf("ELF Error: Segment %d file size is larger than its memory size.\n", ph_ind);
            result = -EBADFMT;
            break;
        }

        // the file data must be inside the file
        if (have_file_end && phdr->p_filesz > 0 &&
            (phdr->p_offset > file_end || phdr->p_filesz > file_end - phdr->p_offset)) {
            kprintf("ELF Error: Segment %d data is past the end of the file.\n", ph_ind);
            result = -EBADFMT;
            break;
        }
    }

    if (result != 0) {
        kfree(program_headers);
        return result;
    }

    *phdrs = program_headers;
    return 0;
}
