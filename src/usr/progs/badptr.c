/**
 * @file badptr.c
 * @brief Test program: passes bad pointers to system calls (Fix #6)
 *
 * Every call below gives the kernel an address it must not use: kernel memory,
 * user memory outside the process's regions or the program's own (read-only)
 * code. Each must fail with an error instead of crashing the kernel or touching
 * its memory. It also checks that heap pages never touched before are filled in
 * (zeroed) on first use, by the program and by the kernel. Prints
 * "badptr: FAIL ..." for every check that did not pass, then "badptr: done".
 */

#include "string.h"
#include "syscall.h"
#include "error.h"
#include "io.h"
#include "fsinfo.h"
#include "util.h"

#define KERNEL_ADDR ((void *)0x80200000UL)   ///< inside the kernel image
#define NO_REGION   ((void *)0xD0000000UL)   ///< user memory in no region (between program and heap)
#define GAP         ((void *)0xF8000000UL)   ///< user memory in no region (between heap and stack)
#define HEAP_W      ((void *)0xE0000000UL)   ///< untouched heap page the kernel writes (badptr never calls malloc)
#define HEAP_R      ((void *)0xE8000000UL)   ///< untouched heap page the program reads
#define HEAP_PATH   ((void *)0xEC000000UL)   ///< untouched heap page passed as a path (reads as "")
#define HEAP_END    ((char *)0xF0000000UL)   ///< first address after the heap

extern char _user_text_end[];   ///< umode.ld: end of the code
extern char _user_end[];        ///< umode.ld: end of data and bss (page aligned)

static int failures;    ///< number of checks that failed

static void edge_lengths(void);
static void edge_strings(void);
static void edge_regions(void);
static void edge_exec(void);

/**
 * Reports a failure unless result equals want
 *
 * @param name What was tested
 * @param result Return value of the system call
 * @param want Expected return value
 */
static void expect(const char * name, long result, long want) {
    if (result != want) {
        printf("badptr: FAIL %s: got %d, want %d\n", name, (int)result, (int)want);
        failures++;
    }
}

/**
 * Entry point. Runs every bad-pointer and untouched-heap check, then prints
 * "badptr: done".
 *
 * @param argc unused
 * @param argv unused
 */
void main(int argc, char ** argv) {
    struct fsinfo info;
    unsigned long long pos;
    int fds[2];

    int fd = _fsopen(-1, "/bin/ls");
    if (fd < 0) {
        printf("badptr: FAIL cannot open /bin/ls: %s\n", error_message(fd));
        return;
    }

    // Kernel memory
    expect("read into kernel", _read(fd, KERNEL_ADDR, 16), -EFAULT);
    expect("write from kernel", _write(CONSOLE_FD, KERNEL_ADDR, 16), -EFAULT);
    expect("fsopen kernel path", _fsopen(-1, KERNEL_ADDR), -EFAULT);
    expect("fsstat kernel path", _fsstat(KERNEL_ADDR, &info), -EFAULT);
    expect("fsstat into kernel", _fsstat("/", KERNEL_ADDR), -EFAULT);
    expect("fsreaddir into kernel", _fsreaddir("/", 0, KERNEL_ADDR), -EFAULT);
    expect("fsgetcwd into kernel", _fsgetcwd(KERNEL_ADDR, 64), -EFAULT);
    expect("fsreadlink into kernel", _fsreadlink("/x", KERNEL_ADDR, 64), -EFAULT);
    expect("pipe into kernel", _pipe(KERNEL_ADDR, &fds[1]), -EFAULT);
    expect("ioctl into kernel", _ioctl(fd, IOCTL_GETPOS, KERNEL_ADDR), -EFAULT);
    expect("ioctl from kernel", _ioctl(fd, IOCTL_SETPOS, KERNEL_ADDR), -EFAULT);
    _print(KERNEL_ADDR); // returns nothing: it just must not panic or print kernel memory

    // exec with a bad argv: the fd must stay open
    char * badarg[] = { KERNEL_ADDR, NULL };
    expect("exec kernel argv", _exec(fd, 1, KERNEL_ADDR), -EFAULT);
    expect("exec kernel argv[0]", _exec(fd, 1, badarg), -EFAULT);

    // User memory outside every region, read or written by the kernel
    expect("write from no region", _write(CONSOLE_FD, NO_REGION, 16), -EFAULT);
    expect("fsopen path in no region", _fsopen(-1, NO_REGION), -EFAULT);
    expect("read into no region", _read(fd, NO_REGION, 16), -EFAULT);
    expect("fsgetcwd into gap", _fsgetcwd(GAP, 64), -EFAULT);
    expect("read across heap end", _read(fd, (char *)0xF0000000UL - 8, 16), -EFAULT);

    // The program's own code is mapped without write access
    expect("read into code", _read(fd, (void *)main, 16), -EFAULT);

    // Still fine: the fd survived, good pointers work, and an unmapped page the
    // kernel writes to is allocated like a user store would allocate it
    expect("ioctl good", _ioctl(fd, IOCTL_GETPOS, &pos), 0);
    expect("close after bad exec", _close(fd), 0);
    long n = _fsgetcwd(HEAP_W, 64);
    if (n < 0 || ((char *)HEAP_W)[0] != '/') {
        printf("badptr: FAIL fsgetcwd into untouched heap page: %d\n", (int)n);
        failures++;
    }
    // A load from an untouched heap page gets a zeroed page (it used to panic)
    expect("load from untouched heap", *(volatile char *)HEAP_R, 0);
    // The kernel reading an untouched heap page sees an empty string
    expect("fsopen untouched heap path", _fsopen(-1, HEAP_PATH), -ENOENT);

    edge_lengths();
    edge_strings();
    edge_regions();
    edge_exec();

    printf("badptr: done, %d failed\n", failures);
}

/**
 * Buffers at the exact edges of a region, empty and overflowing lengths
 */
static void edge_lengths(void) {
    int fd = _fsopen(-1, "/bin/ls");

    // A buffer ending exactly at the heap end is fine, one byte more is not
    expect("read ending at heap end", _read(fd, HEAP_END - 16, 16), 16);
    expect("read 1 byte past heap end", _read(fd, HEAP_END - 15, 16), -EFAULT);

    // Length 0 never touches memory, so even a kernel address is accepted
    expect("read 0 bytes into kernel", _read(fd, KERNEL_ADDR, 0), 0);
    expect("write 0 bytes from kernel", _write(CONSOLE_FD, KERNEL_ADDR, 0), 0);

    // start + len wraps around, or start is far outside user memory
    expect("read with huge length", _read(fd, HEAP_W, (size_t)-1), -EFAULT);
    expect("read with length past 4 GB", _read(fd, HEAP_W, 0x100000000UL), -EFAULT);
    expect("read into top address", _read(fd, (void *)-4096L, 16), -EFAULT);
    expect("read starting below user memory", _read(fd, (void *)0xBFFFFFF0UL, 32), -EFAULT);
    expect("read past top of user memory", _read(fd, (void *)0xFFFFFFF8UL, 16), -EFAULT);

    // A small object straddling the heap end
    expect("fsstat info across heap end", _fsstat("/", (struct fsinfo *)(HEAP_END - 8)), -EFAULT);

    _close(fd);
}

/**
 * Strings that cross pages, regions and the length limit
 */
static void edge_strings(void) {
    // "/bin/ls" fills the end of a page; its NUL is the first byte of the next,
    // untouched page, which the kernel maps (zeroed) while scanning
    char * p = (char *)0xE1000000UL + 4096 - 7;
    memcpy(p, "/bin/ls", 7);
    int fd = _fsopen(-1, p);
    expect("path ending at untouched page opens", fd >= 0, 1);
    if (fd >= 0)
        _close(fd);

    // No NUL before the heap ends: the scan runs into memory in no region
    memset(HEAP_END - 4, 'a', 4);
    expect("path running off heap end", _fsopen(-1, HEAP_END - 4), -EFAULT);
    _print(HEAP_END - 4); // must not panic

    // No NUL before the top of user memory (the top of the stack page)
    char * top = (char *)0x100000000UL - 4;
    memset(top, 'a', 4);
    expect("path running off top of memory", _fsopen(-1, top), -EFAULT);

    // 512 bytes and no NUL is rejected as unterminated; 511 and a NUL is a
    // terminated string that is too long for a path
    char * s = (char *)0xE2000000UL;
    memset(s, 'a', 600);
    expect("unterminated 512-byte path", _fsopen(-1, s), -EINVAL);
    s[511] = '\0';
    expect("511-byte path", _fsopen(-1, s), -ENAMETOOLONG);

    // An empty path in good memory
    expect("empty path", _fsopen(-1, ""), -ENOENT);
}

/**
 * Buffers spanning two adjacent regions, or a region and a gap
 */
static void edge_regions(void) {
    uintptr_t text_end = ((uintptr_t)_user_text_end + 4095) & ~4095UL; // = data start
    uintptr_t data_end = (uintptr_t)_user_end;                         // page aligned

    _fscreate("/edge.tmp");
    int out = _fsopen(-1, "/edge.tmp");

    // Code and data are separate regions next to each other: reading across
    // them works, writing across them does not (code is read-only)
    expect("write from code+data", _write(out, (void *)(text_end - 16), 32), 32);
    int in = _fsopen(-1, "/bin/ls");
    expect("read into code+data", _read(in, (void *)(text_end - 16), 32), -EFAULT);

    // The end of the data segment is followed by memory in no region
    expect("read across data end", _read(in, (void *)(data_end - 8), 16), -EFAULT);
    expect("write across data end", _write(out, (void *)(data_end - 8), 16), -EFAULT);

    // ioctl: GETBLKSZ ignores arg; SETPOS reads an untouched heap page (0)
    expect("ioctl GETBLKSZ ignores bad arg", _ioctl(in, IOCTL_GETBLKSZ, KERNEL_ADDR) >= 0, 1);
    expect("ioctl SETPOS from untouched heap", _ioctl(in, IOCTL_SETPOS, (void *)0xE3000000UL), 0);

    // pipe: the second pointer is bad
    int wfd = -1;
    expect("pipe second ptr kernel", _pipe(&wfd, KERNEL_ADDR), -EFAULT);

    _close(in);
    _close(out);
    _fsdelete("/edge.tmp");
}

/**
 * exec with argv shapes that must be rejected before the program is replaced
 */
static void edge_exec(void) {
    int fd = _fsopen(-1, "/bin/ls");

    char * second_bad[] = { "/bin/ls", KERNEL_ADDR, NULL };
    expect("exec negative argc", _exec(fd, -1, second_bad) < 0, 1);
    expect("exec huge argc", _exec(fd, 1 << 20, second_bad), -EINVAL);
    expect("exec bad argv[1]", _exec(fd, 2, second_bad), -EFAULT);

    // The argv array itself runs off the end of the heap
    char ** tail = (char **)(HEAP_END - sizeof(char *));
    tail[0] = "/bin/ls";
    expect("exec argv array across heap end", _exec(fd, 2, tail), -EFAULT);

    // Valid strings that together do not fit in the new stack's first page
    // (build_stack's limit): refused before the fd is taken
    char * big = (char *)0xEE000000UL;   // untouched heap
    memset(big, 'a', 3000);
    big[3000] = '\0';
    char * too_long[] = { big, big, NULL };
    expect("exec argv strings larger than a page", _exec(fd, 2, too_long), -EINVAL);

    // 511 empty strings: argv[] and its NULL alone fill the page
    char ** many = (char **)0xEE100000UL;
    for (int i = 0; i < 511; i++)
        many[i] = "";
    expect("exec 511 arguments", _exec(fd, 511, many), -EINVAL);

    // Every rejected exec left the fd open
    expect("close after rejected execs", _close(fd), 0);
}
