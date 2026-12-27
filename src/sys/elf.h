/**
 * @file elf.h
 * @brief ELF file loader
 */

#ifndef _ELF_H_
#define _ELF_H_

#include "io.h"
#include "memory.h"

// extern int elf_load(struct io * elfio, void (**eptr)(void));
extern int elf_load(struct io * elfio, mtag_t mtag, uintptr_t * eptr, uintptr_t * sptr);

// Checks the ELF header and program headers without mapping anything, so
// process_exec can reject a bad file while the old program is still loaded.
// Returns 0 if elf_load should succeed, a negative error code otherwise.
extern int elf_checks(struct io * elfio);

#endif // _ELF_H_
