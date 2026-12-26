/**
 * @file util.h
 * @brief Small helpers shared by the shell and the file programs
 */

#ifndef _UTIL_H_
#define _UTIL_H_

#include <stddef.h>
#include <stdint.h>

// The terminal is file descriptor 2 (see UART_DESC in string.c); printf and getsn use it
#define CONSOLE_FD 2

// Human-readable text for a (negative or positive) error code from a system call
extern const char * error_message(int code);

// Formats seconds since 1970 as "YYYY-MM-DD HH:MM" (UTC) into buf
extern void format_time(char * buf, size_t bufsz, uint32_t t);

// Last component of a path ("a/b/c" -> "c"); returns a pointer into path
extern const char * path_basename(const char * path);

#endif // _UTIL_H_
