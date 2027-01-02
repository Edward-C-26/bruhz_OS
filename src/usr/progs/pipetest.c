/**
 * @file pipetest.c
 * @brief Test program: pipes between a process and itself, and parent and child
 *
 * Checks that _pipe picks two different free fds, that a read returns the
 * bytes already in the pipe instead of waiting for a full buffer, that data
 * larger than the pipe's one-page buffer arrives whole and in order, that
 * closing the write end gives the reader the bytes left and then end of file
 * (0), and that closing the read end makes writes fail. The last checks wait
 * for the other end to close while blocked, so a missing wake-up shows up as
 * a hang. Prints "pipetest: FAIL ..." for every check that did not pass, then
 * "pipetest: done, N failed".
 */

#include "string.h"
#include "syscall.h"

#define BIG 10000   ///< bytes sent through the pipe in the large transfer (over 2 pages)

static int failures;        ///< number of checks that failed
static char buf[BIG + 16];  ///< read buffer shared by the tests

/**
 * Reports a failure unless result equals want
 *
 * @param name What was tested
 * @param result Value that was found
 * @param want Value that was expected
 */
static void expect(const char * name, long result, long want) {
    if (result != want) {
        printf("pipetest: FAIL %s: got %d, want %d\n", name, (int)result, (int)want);
        failures++;
    }
}

/**
 * Byte @p i of the large transfer
 *
 * @param i Position in the transfer
 *
 * @return char: The byte expected there
 */
static char pattern(long i) {
    return (char)('a' + (i * 7 + i / 251) % 26);
}

/**
 * Makes a pipe with both fds chosen by the kernel
 *
 * @param wfd Where to put the write end
 * @param rfd Where to put the read end
 *
 * @return int: 0 on success, or the error from _pipe
 */
static int make_pipe(int * wfd, int * rfd) {
    *wfd = -1;
    *rfd = -1;
    return _pipe(wfd, rfd);
}

/**
 * _pipe with fds of -1 must pick two different free fds
 */
static void test_auto_fds(void) {
    int wfd, rfd;

    expect("pipe with chosen fds", make_pipe(&wfd, &rfd), 0);
    expect("write fd chosen", wfd >= 0, 1);
    expect("read fd chosen", rfd >= 0, 1);
    expect("fds differ", wfd != rfd, 1);
    if (wfd >= 0) _close(wfd);
    if (rfd >= 0 && rfd != wfd) _close(rfd);
}

/**
 * A read returns what is in the pipe without waiting for a full buffer; the
 * bytes left after the writer closes are still read, then end of file
 */
static void test_short_read_and_eof(void) {
    int wfd, rfd;

    if (make_pipe(&wfd, &rfd) != 0) {
        expect("pipe for short read", -1, 0);
        return;
    }

    expect("write hello", _write(wfd, "hello", 5), 5);
    expect("short read", _read(rfd, buf, 512), 5);
    expect("short read data", memcmp(buf, "hello", 5), 0);

    // Close the write end with bytes still in the pipe
    expect("write abc", _write(wfd, "abc", 3), 3);
    _close(wfd);
    expect("read after writer closed", _read(rfd, buf, 512), 3);
    expect("data after writer closed", memcmp(buf, "abc", 3), 0);
    expect("end of file", _read(rfd, buf, 512), 0);
    expect("end of file again", _read(rfd, buf, 512), 0);
    _close(rfd);
}

/**
 * Writing after the read end is closed fails instead of waiting forever
 */
static void test_write_no_reader(void) {
    int wfd, rfd;

    if (make_pipe(&wfd, &rfd) != 0) {
        expect("pipe for no reader", -1, 0);
        return;
    }
    _close(rfd);
    expect("write without reader fails", _write(wfd, "x", 1) < 0, 1);
    _close(wfd);
}

/**
 * A child writes more than the pipe holds and exits; the parent reads it all,
 * in order, then gets end of file (the child's exit closes the write end)
 */
static void test_big_transfer(void) {
    int wfd, rfd;
    char chunk[700];

    if (make_pipe(&wfd, &rfd) != 0) {
        expect("pipe for big transfer", -1, 0);
        return;
    }

    int child = _fork();
    if (child == 0) {
        _close(rfd);
        for (long sent = 0; sent < BIG; ) {
            long n = (BIG - sent < (long)sizeof(chunk)) ? BIG - sent : (long)sizeof(chunk);
            for (long i = 0; i < n; i++)
                chunk[i] = pattern(sent + i);
            long w = _write(wfd, chunk, n);
            if (w <= 0)
                break;
            sent += w;
        }
        _exit();
    }

    _close(wfd);
    long total = 0;
    long n;
    int bad = 0;
    while (total <= BIG && (n = _read(rfd, buf + total, sizeof(buf) - total)) > 0)
        total += n;
    for (long i = 0; i < total && i < BIG; i++)
        if (buf[i] != pattern(i))
            bad++;
    expect("big transfer size", total, BIG);
    expect("big transfer bytes wrong", bad, 0);
    _close(rfd);
    _wait(child);
}

/**
 * The parent waits in a read on an empty pipe; the child writes late and
 * exits. The read must return the data, and the next one end of file
 */
static void test_reader_woken_by_close(void) {
    int wfd, rfd;

    if (make_pipe(&wfd, &rfd) != 0) {
        expect("pipe for reader wake-up", -1, 0);
        return;
    }

    int child = _fork();
    if (child == 0) {
        _close(rfd);
        _usleep(200000);
        _write(wfd, "late", 4);
        _usleep(200000);
        _exit();   // closes wfd while the parent waits in _read
    }

    _close(wfd);
    expect("read late data", _read(rfd, buf, 512), 4);
    expect("late data", memcmp(buf, "late", 4), 0);
    expect("end of file after child exit", _read(rfd, buf, 512), 0);
    _close(rfd);
    _wait(child);
}

/**
 * The parent fills the pipe and waits to write more; the child, which holds
 * the read end, exits without reading. The write must fail, not hang
 */
static void test_writer_woken_by_close(void) {
    int wfd, rfd;
    static char fill[8192];

    if (make_pipe(&wfd, &rfd) != 0) {
        expect("pipe for writer wake-up", -1, 0);
        return;
    }

    int child = _fork();
    if (child == 0) {
        _close(wfd);
        _usleep(200000);
        _exit();   // closes rfd while the parent waits in _write
    }

    _close(rfd);
    memset(fill, 'z', sizeof(fill));
    expect("write to full pipe fails after reader exits",
        _write(wfd, fill, sizeof(fill)) < 0, 1);
    _close(wfd);
    _wait(child);
}

/**
 * Entry point. Runs every test, then prints "pipetest: done, N failed".
 *
 * @param argc unused
 * @param argv unused
 */
void main(int argc, char ** argv) {
    test_auto_fds();
    test_short_read_and_eof();
    test_write_no_reader();
    test_big_transfer();
    test_reader_woken_by_close();
    test_writer_woken_by_close();
    printf("pipetest: done, %d failed\n", failures);
}
