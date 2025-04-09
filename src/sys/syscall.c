/*! @file syscall.c
    @brief system call handlers 
    @copyright Copyright (c) 2024-2025 University of Illinois
    @license SPDX-License-identifier: NCSA
*/



#ifdef SYSCALL_TRACE
#define TRACE
#endif

#ifdef SYSCALL_DEBUG
#define DEBUG
#endif

#include "conf.h"
#include "assert.h"
#include "scnum.h"
#include "process.h"
#include "memory.h"
#include "io.h"
#include "device.h"
#include "fs.h"
#include "intr.h"
#include "timer.h"
#include "error.h"
#include "thread.h"
#include "process.h"

// EXPORTED FUNCTION DECLARATIONS
//

extern void handle_syscall(struct trap_frame * tfr); // called from excp.c

// INTERNAL FUNCTION DECLARATIONS
//

static int64_t syscall(const struct trap_frame * tfr);

static int sysexit(void);
static int sysexec(int fd, int argc, char ** argv);
static int sysfork(const struct trap_frame * tfr);
static int syswait(int tid);
static int sysprint(const char * msg);
static int sysusleep(unsigned long us);

static int sysdevopen(int fd, const char * name, int instno);
static int sysfsopen(int fd, const char * name);

static int sysclose(int fd);
static long sysread(int fd, void * buf, size_t bufsz);
static long syswrite(int fd, const void * buf, size_t len);
static int sysioctl(int fd, int cmd, void * arg);
static int syspipe(int * wfdptr, int * rfdptr);

static int sysfscreate(const char* name); 
static int sysfsdelete(const char* name);
// EXPORTED FUNCTION DEFINITIONS
//



void handle_syscall(struct trap_frame * tfr) {    
}

// INTERNAL FUNCTION DEFINITIONS
//



int64_t syscall(const struct trap_frame * tfr) {
    return -ENOTSUP;
}




int sysexit(void) {
    return 0; 
}




int sysexec(int fd, int argc, char ** argv) {
    return 0;
}



int sysfork(const struct trap_frame * tfr) {
    return 0; 
}


int syswait(int tid) {
    return -EINVAL;
}



int sysprint(const char * msg) {
    return 0;
}


int sysusleep(unsigned long us) {
    return 0;
}



int sysdevopen(int fd, const char * name, int instno) {
    return 0;
}


int sysfsopen(int fd, const char * name) {
    return 0; 
}




int sysclose(int fd) {
    return 0;
}



long sysread(int fd, void * buf, size_t bufsz) {
    return 0;
}



long syswrite(int fd, const void * buf, size_t len) {
    return 0;
}


int sysioctl(int fd, int cmd, void * arg) {
    return -ENOTSUP;
}



int syspipe(int * wfdptr, int * rfdptr) {
    return 0;
}



int sysfscreate(const char* name) {
    return 0; 
}




int sysfsdelete(const char* name) {
    return 0; 
}

