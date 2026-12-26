/**
 * @file see.h
 * @brief Supervisor Execution Environment
 */

#ifndef _SEE_H_
#define _SEE_H_

#include <stdint.h>

extern void halt_success(void) __attribute__ ((noreturn));
extern void halt_failure(void) __attribute__ ((noreturn)) ;
extern void set_stcmp(uint64_t stcmp_value);

#endif // _SEE_H_