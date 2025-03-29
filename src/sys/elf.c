// elf.c - ELF file loader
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
int elf_load(struct io * elfio, void (**eptr)(void)) {
    // FIX ME

    // verify elf file is valid
    //  read header struct
    struct elf64_ehdr elf_header;
    uint64_t segment_start, segment_end;

    //M: vioblk and memio have no read function, must be readat
    long read_result = ioreadat(elfio, 0, &elf_header, sizeof(struct elf64_ehdr));


    if (read_result != sizeof(struct elf64_ehdr)) {
        return -EIO;    // error if improper size
    }
    
    //  validate identification (magic number)
    if (elf_header.e_ident[0] != 0x7F ||
        elf_header.e_ident[1] != 'E' ||
        elf_header.e_ident[2] != 'L' ||
        elf_header.e_ident[3] != 'F') {
        return -EINVAL; // invalid ELF magic number
    }

    // validate class
    if (elf_header.e_ident[EI_CLASS] != ELFCLASS64) {
        return -EINVAL; // not a 64 bit ELF file
    }

    // validate data encoding
    if (elf_header.e_ident[EI_DATA] != ELFDATA2LSB) {
        return -EINVAL; // Not little-endian
    }

    // validate version
    if (elf_header.e_ident[EI_VERSION] != EV_CURRENT) {
        return -EINVAL; // Invalid ELF version
    }

    // validate architecture
    if (elf_header.e_machine != EM_RISCV) {
        return -EINVAL; // not a RISC-V ELF file
    }

    //  ***unsure if verifying OSABI and ABI are necessary***

    // read program headers
    if (elf_header.e_phnum > 0) {
        // allocate memory for program header table
        struct elf64_phdr *program_headers = kmalloc(elf_header.e_phnum * sizeof(struct elf64_phdr));
        if (program_headers == NULL) {
            return -ENOMEM; // memory allocation error
        }

        // read the program header table
        long read_result = ioreadat(elfio, elf_header.e_phoff, program_headers, elf_header.e_phnum * sizeof(struct elf64_phdr));
        // verify correct size read
        if (read_result != elf_header.e_phnum * sizeof(struct elf64_phdr)) {
            kfree(program_headers);
            return -EIO; // I/O error
        }

        // loop through the program header table
        for(int ph_ind=0; ph_ind < elf_header.e_phnum; ph_ind++) {
            struct elf64_phdr phdr = program_headers[ph_ind];
            if(phdr.p_type == PT_LOAD) {
                // check if segment in correct memory range
                segment_start = phdr.p_vaddr;
                segment_end = phdr.p_vaddr + phdr.p_memsz;
                if (segment_start < UMEM_START_VMA || segment_end > UMEM_END_VMA) {
                    kfree(program_headers);
                    return -EINVAL; // invalid memory range
                }

                // allocate memory for segment
                void* segment_memory = kmalloc(phdr.p_memsz);

                // read segment data from program header
                long read_result = ioreadat(elfio, phdr.p_offset, segment_memory, phdr.p_filesz);
                // check if reading data failed
                if(read_result != phdr.p_filesz) {
                    kfree(program_headers);
                    kfree(segment_memory);
                    return -EIO; // I/O error
                }

                // zero fill remaining memory
                if(phdr.p_memsz > phdr.p_filesz) {
                    memset(segment_memory + phdr.p_filesz, 0, phdr.p_memsz - phdr.p_filesz);
                }

                // no memory permissions done
            }
        }

        // clean up program_headers
        kfree(program_headers);

    }

    
    // set eptr to entry point address of program
    *eptr = (void *)elf_header.e_entry;

    // success
    return 0;
}