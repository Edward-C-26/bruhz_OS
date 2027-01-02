/**
 * @file memtest.c
 * @brief Test program: memory regions, lazy pages, fork and exec checks (Fix #6)
 *
 * Checks the layout every process gets from exec: heap and stack pages are
 * mapped (zeroed) on first use by the program or by the kernel, nothing is
 * allocated before it is used, memory outside the regions is refused, fork
 * gives the child its own copy, and exec refuses an ELF file whose segments
 * would overlap the heap, the kernel or each other's slots, while the old
 * program keeps running. Prints "memtest: FAIL ..." for every check that did
 * not pass, then "memtest: done".
 *
 * Uses the heap area directly (it never calls malloc).
 */

#include "string.h"
#include "syscall.h"
#include "error.h"
#include "util.h"

#include <stdint.h>

#define PAGE        4096UL                   ///< page size
#define UMEM_END    0x100000000UL            ///< end of user memory
#define STACK_SIZE  (8UL << 20)              ///< USER_STACK_SIZE in src/sys/conf.h
#define STACK_START (UMEM_END - STACK_SIZE)  ///< lowest address of the stack region
#define HEAP_START  0xE0000000UL             ///< start of the heap region
#define HEAP_END    0xF0000000UL             ///< end of the heap region

#define FILE_BUF    ((char *)HEAP_START)          ///< /bin/ls is read here
#define ELF_BUF     ((char *)0xEA000000UL)        ///< patched copies are built here
#define ZERO_PAGES  ((char *)0xED000000UL)        ///< never written by the parent
#define FORK_SEEN   ((char *)0xEE000000UL)        ///< written before fork
#define FORK_CHILD  ((char *)0xEE100000UL)        ///< written by the child only

static int failures;            ///< number of checks that failed
static int survivor = 12345;    ///< must keep its value through rejected execs

static void expect(const char * name, long result, long want);
static void test_stack(void);
static long test_big_read(void);
static void test_zero_pages(void);
static void test_fork(void);
static void test_bad_elfs(long size);
static void test_page_below_heap(void);
static void test_out_of_memory(void);
static int write_buf(long size);

/**
 * Entry point. Runs every check and prints "memtest: done, N failed". Run as
 * "memtest heap" (by test_page_below_heap()), it only checks that the heap is
 * writable.
 *
 * @param argc number of arguments, including the program name
 * @param argv program name, optionally followed by "heap"
 */
void main(int argc, char ** argv) {
    // "memtest heap": run by test_page_below_heap (a copy of this program
    // with an extra segment just below the heap) to check the heap is writable
    if (argc > 1 && strcmp(argv[1], "heap") == 0) {
        volatile char * heap = (volatile char *)HEAP_START;
        heap[0] = 'h';
        if (heap[0] == 'h')
            printf("memtest: heap ok\n");
        return;
    }

    test_stack();
    long size = test_big_read();
    test_zero_pages();
    test_fork();
    if (size > 0) {
        test_bad_elfs(size);
        test_page_below_heap();
    }
    test_out_of_memory();
    expect("data intact after rejected execs", survivor, 12345);
    printf("memtest: done, %d failed\n", failures);
}

/**
 * Reports a failure unless result equals want
 *
 * @param name What was tested
 * @param result Value seen
 * @param want Value expected
 */
static void expect(const char * name, long result, long want) {
    if (result != want) {
        printf("memtest: FAIL %s: got %d, want %d\n", name, (int)result, (int)want);
        failures++;
    }
}

/**
 * Uses the stack 512 KB deep, then checks the edges of the stack region
 */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wuninitialized" // big is read before it is written, on purpose
static void test_stack(void) {
    char big[512 * 1024];
    volatile char * deepest = big; // read before written, on purpose

    // The deepest page was never used: a load gets a zeroed page
    expect("load from deep stack", *deepest, 0);
    *deepest = 7;
    expect("store to deep stack", *deepest, 7);

    // The kernel writing to an untouched stack page maps it
    char * deep = (char *)(UMEM_END - 4 * 1024 * 1024);
    expect("fsgetcwd into untouched stack", _fsgetcwd(deep, 64) >= 0, 1);
    expect("fsgetcwd result in stack", deep[0], '/');

    // The stack region starts exactly STACK_SIZE below the top
    expect("fsgetcwd at stack start", _fsgetcwd((char *)STACK_START, 64) >= 0, 1);
    expect("fsgetcwd below stack", _fsgetcwd((char *)STACK_START - 64, 64), -EFAULT);
    expect("fsgetcwd across stack start", _fsgetcwd((char *)STACK_START - 8, 64), -EFAULT);
}
#pragma GCC diagnostic pop

/**
 * Reads /bin/ls with a 192 MB length: more than the machine's RAM, so it only
 * works if the kernel maps just the pages the data lands on
 *
 * @return long: size of /bin/ls (now at FILE_BUF), or -1
 */
static long test_big_read(void) {
    int fd = _fsopen(-1, "/bin/ls");
    if (fd < 0) {
        printf("memtest: FAIL cannot open /bin/ls\n");
        failures++;
        return -1;
    }

    size_t room = 192UL << 20;
    long total = 0;
    long n = _read(fd, FILE_BUF, room);
    expect("192 MB read succeeds", n > 0, 1);
    while (n > 0) {
        total += n;
        n = _read(fd, FILE_BUF + total, room - total);
    }
    _close(fd);

    expect("read got an ELF file", FILE_BUF[0] == 0x7f && FILE_BUF[1] == 'E', 1);
    // Pages past the data were not touched, so they read as zero
    expect("page after file data is zero", FILE_BUF[total + 2 * PAGE], 0);
    return total;
}

/**
 * Checks that heap pages never used before read as zero
 */
static void test_zero_pages(void) {
    int nonzero = 0;
    for (int i = 0; i < 16; i++) {
        volatile char * page = ZERO_PAGES + i * PAGE;
        if (page[0] != 0 || page[PAGE / 2] != 0 || page[PAGE - 1] != 0)
            nonzero++;
    }
    expect("untouched heap pages are zero", nonzero, 0);
}

/**
 * The child gets the parent's regions and its own copy of the memory
 */
static void test_fork(void) {
    FORK_SEEN[0] = 'A';

    int pid = _fork();
    if (pid == 0) {
        // Child: sees what the parent wrote, has the heap and stack regions
        expect("child sees parent's heap data", FORK_SEEN[0], 'A');
        FORK_SEEN[0] = 'B';
        FORK_CHILD[0] = 'C';
        expect("child fsgetcwd into new heap page", _fsgetcwd(FORK_CHILD + PAGE, 64) >= 0, 1);
        expect("child still refuses kernel memory", _fsgetcwd((char *)0x80200000UL, 64), -EFAULT);
        _exit();
    }
    expect("fork succeeds", pid > 0, 1);
    if (pid > 0)
        _wait(pid);

    // The child's stores went to its own pages
    expect("parent keeps its heap data", FORK_SEEN[0], 'A');
    expect("child's new page not in parent", FORK_CHILD[0], 0);
}

// ELF64 offsets (little-endian)
#define E_PHOFF   0x20  ///< file header: offset of the program header table
#define E_PHNUM   0x38  ///< file header: number of program headers
#define PH_SIZE   56    ///< size of one program header
#define P_TYPE    0     ///< program header: segment type
#define P_FLAGS   4     ///< program header: permission flags
#define P_OFFSET  8     ///< program header: file offset of the data
#define P_VADDR   16    ///< program header: virtual address
#define P_PADDR   24    ///< program header: physical address
#define P_FILESZ  32    ///< program header: bytes in the file
#define P_MEMSZ   40    ///< program header: bytes in memory
#define PT_LOAD   1     ///< segment type of a loadable segment

/** @brief Reads an unaligned 64-bit value. @param p where to read @return the value */
static uint64_t get64(const char * p) { uint64_t v; memcpy(&v, p, 8); return v; }
/** @brief Reads an unaligned 32-bit value. @param p where to read @return the value */
static uint32_t get32(const char * p) { uint32_t v; memcpy(&v, p, 4); return v; }
/** @brief Writes an unaligned 64-bit value. @param p where to write @param v value */
static void put64(char * p, uint64_t v) { memcpy(p, &v, 8); }
/** @brief Writes an unaligned 32-bit value. @param p where to write @param v value */
static void put32(char * p, uint32_t v) { memcpy(p, &v, 4); }
/** @brief Writes an unaligned 16-bit value. @param p where to write @param v value */
static void put16(char * p, uint16_t v) { memcpy(p, &v, 2); }

/**
 * Writes size bytes of ELF_BUF to /badelf and execs it
 *
 * @param size File size
 *
 * @return int: what _exec returned (it only returns on failure)
 */
static int exec_buf(long size) {
    int fd = write_buf(size);
    if (fd < 0)
        return fd;
    fd = _fsopen(-1, "/badelf");
    if (fd < 0)
        return fd;
    return _exec(fd, 0, NULL); // exec owns fd: it is closed even on failure
}

/**
 * Copies /bin/ls to ELF_BUF and returns its first PT_LOAD program header
 *
 * @param size File size
 *
 * @return char *: the program header, or NULL
 */
static char * fresh_copy(long size) {
    memcpy(ELF_BUF, FILE_BUF, size);
    char * ph = ELF_BUF + get64(ELF_BUF + E_PHOFF);
    for (int i = 0; i < 8; i++, ph += PH_SIZE)
        if (get32(ph + P_TYPE) == PT_LOAD)
            return ph;
    return NULL;
}

/**
 * exec must refuse ELF files whose segments break the memory layout, and the
 * refusal must leave this program running
 *
 * @param size Size of /bin/ls at FILE_BUF
 */
static void test_bad_elfs(long size) {
    char * ph;

    // A segment inside the heap
    if ((ph = fresh_copy(size)) != NULL) {
        put64(ph + P_VADDR, HEAP_START);
        put64(ph + P_PADDR, HEAP_START);
        expect("exec segment in heap", exec_buf(size), -EINVAL);
    }

    // A segment that starts in program memory and grows into the heap
    if ((ph = fresh_copy(size)) != NULL) {
        put64(ph + P_MEMSZ, HEAP_START - get64(ph + P_VADDR) + 1);
        expect("exec segment reaching heap", exec_buf(size), -EINVAL);
    }

    // A segment over the kernel
    if ((ph = fresh_copy(size)) != NULL) {
        put64(ph + P_VADDR, 0x80200000UL);
        put64(ph + P_PADDR, 0x80200000UL);
        expect("exec segment over kernel", exec_buf(size), -EINVAL);
    }

    // A segment whose end wraps around
    if ((ph = fresh_copy(size)) != NULL) {
        put64(ph + P_VADDR, 0xFFFFFFFFFFFFF000UL);
        put64(ph + P_MEMSZ, 0x2000);
        expect("exec segment wrapping around", exec_buf(size), -EINVAL);
    }

    // An end that wraps around but lands back in the segment's first page
    // (rounding it up would make it look like a normal one-page segment)
    if ((ph = fresh_copy(size)) != NULL) {
        put64(ph + P_VADDR, 0xC0000800UL);
        put64(ph + P_PADDR, 0xC0000800UL);
        put64(ph + P_FILESZ, 0);
        put64(ph + P_MEMSZ, (unsigned long)-0x100L);
        expect("exec segment wrapping into its own page", exec_buf(size), -EINVAL);
    }

    // Two segments that share a page (each would get its own page and region)
    if (fresh_copy(size) != NULL) {
        char * phtab = ELF_BUF + get64(ELF_BUF + E_PHOFF);
        for (int i = 0; i < 2; i++) {
            char * p = phtab + i * PH_SIZE;
            memset(p, 0, PH_SIZE);
            put32(p + P_TYPE, PT_LOAD);
            put32(p + P_FLAGS, i == 0 ? 5 : 6); // R|X, then R|W
            put64(p + P_VADDR, 0xC0000000UL + i * 0x800);
            put64(p + P_PADDR, 0xC0000000UL + i * 0x800);
            put64(p + P_MEMSZ, 0x800);
        }
        put16(ELF_BUF + E_PHNUM, 2);
        expect("exec segments sharing a page", exec_buf(size), -EINVAL);
    }

    // More loadable segments than the region table has room for (6 + heap + stack)
    if (fresh_copy(size) != NULL) {
        char * phtab = ELF_BUF + get64(ELF_BUF + E_PHOFF);
        for (int i = 0; i < 7; i++) {
            char * p = phtab + i * PH_SIZE;
            memset(p, 0, PH_SIZE);
            put32(p + P_TYPE, PT_LOAD);
            put32(p + P_FLAGS, 4); // R
            put64(p + P_OFFSET, 0);
            put64(p + P_VADDR, 0xC0000000UL + i * PAGE);
            put64(p + P_PADDR, 0xC0000000UL + i * PAGE);
            put64(p + P_FILESZ, 0);
            put64(p + P_MEMSZ, PAGE);
        }
        put16(ELF_BUF + E_PHNUM, 7);
        expect("exec 7 loadable segments", exec_buf(size), -EBADFMT);
    }

    _fsdelete("/badelf");
}

/**
 * Writes size bytes of ELF_BUF to /badelf
 *
 * @param size Bytes to write
 *
 * @return int: 0 on success, negative error code if /badelf cannot be opened
 */
static int write_buf(long size) {
    _fsdelete("/badelf");
    _fscreate("/badelf");
    int fd = _fsopen(-1, "/badelf");
    if (fd < 0)
        return fd;
    for (long done = 0; done < size; ) {
        long n = _write(fd, ELF_BUF + done, size - done);
        if (n <= 0)
            break;
        done += n;
    }
    _close(fd);
    return 0;
}

/**
 * Runs a copy of this program with an extra tiny read-only segment at
 * [0xDFFFF800, 0xDFFFF900), in the last page below the heap. Only that page
 * may be mapped for it: rounding the segment's pages into the heap's first
 * page would make that page read only, and the copy, run as "memtest heap",
 * would be killed by its first store to the heap. Its output goes to
 * /heapout, which must then say "heap ok".
 */
static void test_page_below_heap(void) {
    // Read /bin/memtest into ELF_BUF
    long size = 0;
    int fd = _fsopen(-1, "/bin/memtest");
    if (fd >= 0) {
        long n;
        while ((n = _read(fd, ELF_BUF + size, 1 << 20)) > 0)
            size += n;
        _close(fd);
    }
    if (size <= 0) {
        expect("read /bin/memtest", size > 0, 1);
        return;
    }

    // Turn the first header that is not loaded (RISCV_ATTRIBUTES) into the segment
    char * p = ELF_BUF + get64(ELF_BUF + E_PHOFF);
    int phnum = get32(ELF_BUF + E_PHNUM) & 0xFFFF; // e_phnum is 16 bits
    int i;
    for (i = 0; i < phnum && get32(p + P_TYPE) == PT_LOAD; i++, p += PH_SIZE)
        continue;
    if (i == phnum) {
        expect("memtest has a header to reuse", 0, 1);
        return;
    }
    memset(p, 0, PH_SIZE);
    put32(p + P_TYPE, PT_LOAD);
    put32(p + P_FLAGS, 4); // R
    put64(p + P_VADDR, HEAP_START - 0x800);
    put64(p + P_PADDR, HEAP_START - 0x800);
    put64(p + P_MEMSZ, 0x100);
    if (write_buf(size) < 0) {
        expect("write /badelf", 0, 1);
        return;
    }

    _fsdelete("/heapout");
    _fscreate("/heapout");
    int pid = _fork();
    if (pid == 0) {
        int out = _fsopen(-1, "/heapout");
        _iodup(out, 1);
        _iodup(out, CONSOLE_FD);
        _close(out);
        char * args[] = { "memtest", "heap", NULL };
        _exec(_fsopen(-1, "/badelf"), 2, args);
        _exit(); // exec failed: /heapout stays empty
    }
    _wait(pid);

    char buf[128];
    long n = 0;
    fd = _fsopen(-1, "/heapout");
    if (fd >= 0) {
        n = _read(fd, buf, sizeof(buf) - 1);
        _close(fd);
    }
    buf[n > 0 ? n : 0] = '\0';
    expect("segment in the page below the heap leaves the heap writable",
        strncmp(buf, "memtest: heap ok", 16), 0);
    _fsdelete("/heapout");
    _fsdelete("/badelf");
}

/**
 * Runs physical memory out from inside system calls, in a child. The child
 * calls _fsgetcwd into one untouched heap page after another: each call makes
 * the kernel map a page. The heap (256 MB) is bigger than RAM (128 MB), so a
 * call must fail with -ENOMEM instead of panicking the kernel, and a _read into
 * an untouched page must then fail the same way. The child's memory is freed
 * when it exits, so the parent and later tests go on.
 */
static void test_out_of_memory(void) {
    int pid = _fork();
    if (pid == 0) {
        int fd = _fsopen(-1, "/bin/ls");  // before memory runs out
        long res = 0;
        char * page = (char *)HEAP_START;
        for (; page < (char *)HEAP_START + 0x10000000UL; page += PAGE) {
            res = _fsgetcwd(page, 2);
            if (res < 0)
                break;
        }
        long rd = (page < (char *)HEAP_START + 0x10000000UL) ? _read(fd, page, 16) : 0;
        if (res == -ENOMEM && rd == -ENOMEM)
            printf("memtest: system calls return -ENOMEM when memory runs out\n");
        else
            printf("memtest: FAIL out of memory: getcwd %d, read %d\n", (int)res, (int)rd);
        _exit();
    }
    _wait(pid);

    // The child's pages came back: the kernel can map a new page for us
    expect("memory usable after the child ran out", _fsgetcwd((char *)0xEF000000UL, 2) >= 0, 1);
}
