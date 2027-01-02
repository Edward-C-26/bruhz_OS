/**
 * @file sharefile.c
 * @brief Test program: several handles on the same file (Fix #10)
 *
 * Opens one file more than once and checks that every handle sees the others'
 * writes: the size each handle reports, reads through a handle opened before
 * the file grew, a write through a handle that still had the old size, appends
 * that alternate between handles, a hard link added and a name removed while the
 * file is open, a file replaced by rename while open, and a child process
 * appending through its own handle. Prints "sharefile: FAIL ..." for every check
 * that did not pass, then "sharefile: done, N failed". The files it makes are
 * deleted at the end, so `ktfs.py check` afterwards shows no block or inode was
 * leaked.
 */

#include "string.h"
#include "syscall.h"
#include "io.h"
#include "fsinfo.h"

#define F1 "/share1"     ///< main test file
#define F2 "/share2"     ///< second file, for links and renames

static int failures;        ///< number of checks that failed
static char buf[2048];      ///< read buffer shared by the tests
static char big[1200];      ///< data for writes larger than one block

/**
 * Reports a failure unless result equals want
 *
 * @param name What was tested
 * @param result Value that was found
 * @param want Value that was expected
 */
static void expect(const char * name, long result, long want) {
    if (result != want) {
        printf("sharefile: FAIL %s: got %d, want %d\n", name, (int)result, (int)want);
        failures++;
    }
}

/**
 * @param fd Open file
 * @return long: Size the handle reports (IOCTL_GETEND), or the error
 */
static long size_of(int fd) {
    unsigned long long end = 0;
    int result = _ioctl(fd, IOCTL_GETEND, &end);
    return (result < 0) ? result : (long)end;
}

/**
 * Moves a handle's position
 *
 * @param fd Open file
 * @param pos New position
 * @return int: 0 or the error
 */
static int seek(int fd, unsigned long long pos) {
    return _ioctl(fd, IOCTL_SETPOS, &pos);
}

/**
 * Reads a whole file from the start through fd into buf (null-terminated)
 *
 * @param fd Open file
 * @return long: Bytes read, or the error
 */
static long read_all(int fd) {
    long result = seek(fd, 0);
    if (result < 0) return result;
    result = _read(fd, buf, sizeof(buf) - 1);
    buf[(result < 0) ? 0 : result] = '\0';
    return result;
}

/**
 * Checks the contents of a file read through fd
 *
 * @param name What was tested
 * @param fd Open file
 * @param want Expected contents
 */
static void expect_contents(const char * name, int fd, const char * want) {
    long n = read_all(fd);
    if (n != (long)strlen(want) || memcmp(buf, want, n) != 0) {
        printf("sharefile: FAIL %s: read %d bytes \"%s\", want \"%s\"\n", name, (int)n, buf, want);
        failures++;
    }
}

/**
 * Creates (or empties) a file: deletes it if it is there, then creates it
 *
 * @param path File to make
 * @return int: 0 or the error
 */
static int make_empty(const char * path) {
    _fsdelete(path);
    return _fscreate(path);
}

/**
 * @param path File to look at
 * @return long: Size fsstat reports, or the error
 */
static long stat_size(const char * path) {
    struct fsinfo info;
    int result = _fsstat(path, &info);
    return (result < 0) ? result : (long)info.size;
}

/**
 * @param path File to look at
 * @return long: Link count fsstat reports, or the error
 */
static long stat_links(const char * path) {
    struct fsinfo info;
    int result = _fsstat(path, &info);
    return (result < 0) ? result : (long)info.nlink;
}

static void test_grow_and_see(void);
static void test_stale_write(void);
static void test_alternate_append(void);
static void test_links_while_open(void);
static void test_rename_over_open(void);
static void test_child_append(void);
static void test_many_handles(void);

/**
 * Entry point. Runs every test, deletes the test files and prints
 * "sharefile: done, N failed".
 *
 * @param argc unused
 * @param argv unused
 */
void main(int argc, char ** argv) {
    test_grow_and_see();
    test_stale_write();
    test_alternate_append();
    test_links_while_open();
    test_rename_over_open();
    test_child_append();
    test_many_handles();

    _fsdelete(F1);
    _fsdelete(F2);
    printf("sharefile: done, %d failed\n", failures);
}

/**
 * One handle grows the file; a handle opened before sees the new size and data,
 * and its own write past the end extends the file instead of starting a new one
 */
static void test_grow_and_see(void) {
    expect("create", make_empty(F1), 0);
    int a = _fsopen(-1, F1);
    int b = _fsopen(-1, F1);
    expect("open a", a >= 0, 1);
    expect("open b", b >= 0, 1);
    if (a < 0 || b < 0) return;

    expect("write hello through a", _write(a, "hello", 5), 5);
    expect("b sees a's size", size_of(b), 5);
    expect_contents("b reads a's data", b, "hello");

    // b appends at the end it now sees
    expect("seek b to end", seek(b, 5), 0);
    expect("write world through b", _write(b, " world", 6), 6);
    expect("a sees b's size", size_of(a), 11);
    expect_contents("a reads both writes", a, "hello world");
    expect("fsstat size", stat_size(F1), 11);

    _close(a);
    _close(b);

    int c = _fsopen(-1, F1);
    expect_contents("reopened file kept both writes", c, "hello world");
    _close(c);
}

/**
 * The case that lost data: b is opened while the file is empty, a then writes
 * 1200 bytes (3 blocks), and b writes 10 bytes at offset 0. Those 10 bytes must
 * replace the start of a's data, not become a new 10-byte file whose old blocks leak
 */
static void test_stale_write(void) {
    for (int i = 0; i < (int)sizeof(big); i++)
        big[i] = 'a' + (i % 26);

    expect("create", make_empty(F1), 0);
    int a = _fsopen(-1, F1);
    int b = _fsopen(-1, F1);
    if (a < 0 || b < 0) {
        expect("open two handles", 0, 1);
        return;
    }

    expect("write 1200 through a", _write(a, big, sizeof(big)), sizeof(big));
    expect("write 10 at 0 through b", _write(b, "0123456789", 10), 10);
    expect("size after b's short write", size_of(a), sizeof(big));
    expect("fsstat size after b's write", stat_size(F1), sizeof(big));

    memcpy(big, "0123456789", 10);
    long n = read_all(a);
    expect("a reads all 1200", n, sizeof(big));
    expect("data is a's with b's 10 bytes on top", memcmp(buf, big, sizeof(big)), 0);

    _close(b);
    _close(a);
}

/**
 * Two handles take turns appending one byte each, like two `cmd >> file`
 */
static void test_alternate_append(void) {
    expect("create", make_empty(F1), 0);
    int a = _fsopen(-1, F1);
    int b = _fsopen(-1, F1);
    if (a < 0 || b < 0) {
        expect("open two handles", 0, 1);
        return;
    }

    for (int i = 0; i < 10; i++) {
        expect("seek a to end", seek(a, size_of(a)), 0);
        expect("append a", _write(a, "a", 1), 1);
        expect("seek b to end", seek(b, size_of(b)), 0);
        expect("append b", _write(b, "b", 1), 1);
    }
    expect_contents("turns were kept", a, "abababababababababab");

    _close(a);
    _close(b);
}

/**
 * A hard link made while the file is open, and the first name removed while it
 * is open: the open file's writes must not undo the link counts
 */
static void test_links_while_open(void) {
    expect("create", make_empty(F1), 0);
    _fsdelete(F2);
    int a = _fsopen(-1, F1);
    if (a < 0) {
        expect("open", 0, 1);
        return;
    }

    expect("link while open", _fslink(F1, F2), 0);
    expect("write after link", _write(a, "linked", 6), 6);
    expect("links after write", stat_links(F2), 2);
    expect("size through the link", stat_size(F2), 6);

    expect("delete first name while open", _fsdelete(F1), 0);
    expect("write after delete", _write(a, "!", 1), 1);
    expect("links after delete and write", stat_links(F2), 1);
    expect("size after delete and write", stat_size(F2), 7);

    int b = _fsopen(-1, F2);
    expect_contents("second name reads the data", b, "linked!");
    expect("write through second name", _write(b, "?", 1), 1);
    expect("first handle sees it", size_of(a), 8);
    _close(a);
    _close(b);
    expect("links after close", stat_links(F2), 1);
    expect("delete second name", _fsdelete(F2), 0);
}

/**
 * rename onto a name that is open: the open handle keeps the replaced file
 * (an orphan), which is freed at its close; the new name has the other data
 */
static void test_rename_over_open(void) {
    expect("create f1", make_empty(F1), 0);
    expect("create f2", make_empty(F2), 0);
    int a = _fsopen(-1, F1);
    int old = _fsopen(-1, F2);
    if (a < 0 || old < 0) {
        expect("open", 0, 1);
        return;
    }
    expect("write f1", _write(a, "new", 3), 3);
    expect("write f2", _write(old, "old", 3), 3);

    expect("rename f1 over open f2", _fsrename(F1, F2), 0);
    expect("orphan still grows", _write(old, "er", 2), 2);
    expect_contents("orphan keeps its data", old, "older");
    expect("new name has f1's size", stat_size(F2), 3);

    int c = _fsopen(-1, F2);
    expect_contents("new name reads f1's data", c, "new");
    expect("a and c share the file", size_of(a), size_of(c));
    _close(old);
    _close(a);
    _close(c);
}

/**
 * A child opens the file itself and appends; the parent's handle sees it
 */
static void test_child_append(void) {
    expect("create", make_empty(F1), 0);
    int a = _fsopen(-1, F1);
    if (a < 0) {
        expect("open", 0, 1);
        return;
    }
    expect("parent writes", _write(a, "parent ", 7), 7);

    int pid = _fork();
    if (pid == 0) {
        int c = _fsopen(-1, F1);
        if (c >= 0) {
            seek(c, size_of(c));
            _write(c, "child", 5);
            _close(c);
        }
        _exit();
    }
    expect("fork", pid > 0, 1);
    if (pid > 0)
        _wait(pid);

    expect("parent sees child's size", size_of(a), 12);
    expect_contents("parent reads child's data", a, "parent child");
    _close(a);
}

/**
 * Many handles on one file, closed in a mixed order: the last one to close
 * still works, and a file with every handle closed can be opened again
 */
static void test_many_handles(void) {
    int fds[8];

    expect("create", make_empty(F1), 0);
    for (int i = 0; i < 8; i++) {
        fds[i] = _fsopen(-1, F1);
        expect("open handle", fds[i] >= 0, 1);
        if (fds[i] < 0) return;
    }
    for (int i = 0; i < 8; i++)
        expect("each handle appends", _write(fds[i], "x", 1), 1);

    // Each handle writes at its own position (all at 1 after the first write),
    // so the file is 1 byte; now grow it from the last handle
    expect("size after 8 writes at 0", size_of(fds[0]), 1);
    seek(fds[7], 1);
    expect("last handle grows it", _write(fds[7], "yz", 2), 2);

    for (int i = 0; i < 7; i += 2) _close(fds[i]);   // 0 2 4 6
    for (int i = 1; i < 7; i += 2) _close(fds[i]);   // 1 3 5
    expect_contents("last open handle", fds[7], "xyz");
    _close(fds[7]);

    int c = _fsopen(-1, F1);
    expect_contents("reopen after all closed", c, "xyz");
    _close(c);
}
