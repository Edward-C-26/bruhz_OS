/**
 * @file elf.c
 * @brief ELF file loader
 */
//
// Copyright (c) 2024-2025 University of Illinois
// SPDX-License-identifier: NCSA
//

#include "elf.h"
#include "conf.h"
#include "io.h"
#include "string.h"
#include "memory.h"
#include "assert.h"
#include "error.h"

//M: need heap.h for kmalloc
#include "heap.h"

#include <stdint.h>

// Offsets into e_ident

#define EI_CLASS        4   
#define EI_DATA         5
#define EI_VERSION      6
#define EI_OSABI        7
#define EI_ABIVERSION   8   
#define EI_PAD          9  


// ELF header e_ident[EI_CLASS] values

#define ELFCLASSNONE 0
#define ELFCLASS32 1
#define ELFCLASS64 2

// ELF header e_ident[EI_DATA] values

#define ELFDATANONE 0
#define ELFDATA2LSB 1
#define ELFDATA2MSB 2

// ELF header e_ident[EI_VERSION] values

#define EV_NONE     0
#define EV_CURRENT  1

// ELF header e_type values

enum elf_et {
    ET_NONE = 0,
    ET_REL,
    ET_EXEC,
    ET_DYN,
    ET_CORE
};

struct elf64_ehdr {
    unsigned char e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff; 
    uint32_t e_flags; 
    uint16_t e_ehsize; 
    uint16_t e_phentsize; 
    uint16_t e_phnum; 
    uint16_t e_shentsize; 
    uint16_t e_shnum;
    uint16_t e_shstrndx;
};

enum elf_pt {
	PT_NULL = 0, 
	PT_LOAD,
	PT_DYNAMIC,
	PT_INTERP,
	PT_NOTE,
	PT_SHLIB,
	PT_PHDR,
	PT_TLS
};

// Program header p_flags bits

#define PF_X 0x1
#define PF_W 0x2
#define PF_R 0x4

struct elf64_phdr {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
};

// ELF header e_machine values (short list)

#define  EM_RISCV   243

// Validates an ELF file, then loads ELF file into memory, returning the start of the entry point through eptr. 
// An executable file using the ELF file format consists of an ELF header, 
// followed by a program header table or a section header table, or both. 
// The ELF header is always at offset zero of the file. 
// The program header table and the section header table's offset in the file are defined in the ELF header. 
// The two tables describe the rest of the particularities of the file. 
int elf_load(struct io * elfio, mtag_t mtag, uintptr_t * eptr, uintptr_t * sptr) {
    // FIX ME

    // verify elf file is valid
    //  read header struct
    struct elf64_ehdr elf_header;
    struct elf64_phdr *program_headers = NULL;
    long read_result;
    int result = -EBADFMT;
    uint64_t segment_start, segment_end;

    // read and validate elf header

    //M: vioblk and memio have no read function, must be readat
    read_result = ioreadat(elfio, 0, &elf_header, sizeof(elf_header));
    if (read_result != sizeof(elf_header)) {
        kprintf("ELF Error: Failed to read ELF header.\n");
        return (read_result < 0) ? (int)read_result : -EIO;
    }
    
    //  validate identification (magic number)
    if (elf_header.e_ident[0] != 0x7F ||
        elf_header.e_ident[1] != 'E' ||
        elf_header.e_ident[2] != 'L' ||
        elf_header.e_ident[3] != 'F') {
        kprintf("ELF Error: Invalid magic number.\n");
        return result; // invalid ELF magic number
    }

    // validate class
    if (elf_header.e_ident[EI_CLASS] != ELFCLASS64 ||
        elf_header.e_ident[EI_DATA] != ELFDATA2LSB ||
        elf_header.e_ident[EI_VERSION] != EV_CURRENT ||
        elf_header.e_machine != EM_RISCV) {
        kprintf("ELF Error: Invalid class, data, version, or machine.\n");
        return -EBADFMT; // not a 64 bit ELF file
    }

    // validate type
    if(elf_header.e_type != ET_EXEC) {
        kprintf("ELF Error: Not an executable file type.\n", elf_header.e_type);
        return -EBADFMT;
    }

    // validate phdr size and num
    if(elf_header.e_phentsize != sizeof(struct elf64_phdr)) {
        kprintf("ELF Error: Invalid program header entry size.\n");
        return -EBADFMT;
    }

    if(elf_header.e_phnum == 0 || elf_header.e_phoff == 0) {
        kprintf("ELF Error: No program headers found.\n");
        return -EBADFMT;
    }

    // read program headers
    size_t ph_table_size = elf_header.e_phnum * sizeof(struct elf64_phdr);
    program_headers = kmalloc(ph_table_size);
    if (program_headers == NULL) {
        kprintf("ELF Error: Failed to allocate memory for program header.\n");
        return -ENOMEM; // memory allocation error
    }

    // read the program header table
    read_result = ioreadat(elfio, elf_header.e_phoff, program_headers, elf_header.e_phnum * sizeof(struct elf64_phdr));
    // verify correct size read
    if (read_result != (long)ph_table_size) {
        kprintf("ELF Error: Failed to read program headers.\n");
        kfree(program_headers);
        return (read_result < 0) ? (int)read_result : -EIO;
    }

    result = 0;
    // loop through the program header table
    for(int ph_ind=0; ph_ind < elf_header.e_phnum; ph_ind++) {
        struct elf64_phdr *phdr = &program_headers[ph_ind];
        if(phdr->p_type == PT_LOAD) {
            if(phdr->p_memsz == 0) {
                // skip empty segment
                continue;
            }
            // check if segment in correct memory range
            segment_start = phdr->p_vaddr;
            segment_end = phdr->p_vaddr + phdr->p_memsz;

            if(phdr->p_vaddr % PAGE_SIZE != 0) {
                kprintf("ELF Warning: Segment %d not page aligned.\n", ph_ind);
                segment_start = ROUND_DOWN(phdr->p_vaddr, PAGE_SIZE);
            }
            if (segment_start < UMEM_START_VMA || segment_end > UMEM_END_VMA || segment_start > segment_end) {
                result = -EINVAL;
                break;
            }

            // determine mapping flags
            int map_flags = PTE_U;
            if(phdr->p_flags & PF_R) map_flags |= PTE_R;
            if(phdr->p_flags & PF_W) map_flags |= PTE_W;
            if(phdr->p_flags & PF_X) map_flags |= PTE_X;

            // allocate and map pages for segement
            size_t map_size = ROUND_UP(phdr->p_memsz, PAGE_SIZE);
            uintptr_t map_vaddr = ROUND_DOWN(phdr->p_vaddr, PAGE_SIZE);
            map_size += (phdr->p_vaddr - map_vaddr);    // adjustement if vaddr isn't page aligned

            void *mapped_addr = alloc_and_map_range(map_vaddr, map_size, map_flags);
            //kprintf("Mapped VADDR: %lx, MAPPED PADDR: %lx, SIZE:%lx, FLAGS:%lx\n", map_vaddr, mapped_addr, map_size, map_flags);
            if(mapped_addr == NULL) {
                kprintf("ELF Error: Failed to allocate memory for segment.\n");
                result = -ENOMEM;
                break;
            }

            // read segment data from file into mapped memory
            if(phdr->p_filesz > 0) {
                void *segment_kernel_start = (char*)mapped_addr + (phdr->p_vaddr - map_vaddr);
                // read into mapped kernel vaddr
                read_result = ioreadat(elfio, phdr->p_offset, segment_kernel_start, phdr->p_filesz);
                if(read_result != (long)phdr->p_filesz) {
                    kprintf("ELF Error: Failed to read segment %d data.\n", ph_ind);
                    unmap_and_free_range((void*)map_vaddr, map_size);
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

    }

    // clean up program_headers
    if(program_headers) {
        kfree(program_headers);
    }

    // success
    if(result == 0) {
        if(elf_header.e_entry < UMEM_START_VMA || elf_header.e_entry >= UMEM_END_VMA) {
            kprintf("ELF Warning: Entry point is outside user memory bounds.\n");
        }

        *eptr = elf_header.e_entry;
        if(sptr) *sptr = 0;
    } else {
        kprintf("ELF load failed during segment processing.\n");
        unmap_and_free_range((void*)UMEM_START_VMA, UMEM_END_VMA - UMEM_START_VMA);
    }
    
    return result;
}