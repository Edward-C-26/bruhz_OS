/**
 * @file io.c
 * @brief Unified I/O object
 */

#include "io.h"
#include "ioimpl.h"
#include "assert.h"
#include "string.h"
#include "heap.h"
#include "error.h"
#include "thread.h"
#include "memory.h"

#include <stddef.h>
#include <limits.h>
// INTERNAL TYPE DEFINITIONS
//

/** @brief An I/O endpoint backed by a block of memory (readat/writeat only) */
struct memio {
    struct io io;   ///< I/O struct of memory I/O
    void * buf;     ///< Block of memory
    size_t size;    ///< Size of memory block
};

// #define PIPE_BUFSZ PAGE_SIZE

/**
 * @brief Adds a position to an endpoint that only supports readat/writeat,
 * giving it read and write.
 *
 * The end is not kept here: it is asked of the backing endpoint each time,
 * since another endpoint on the same file (a second open of it) can grow it
 * (Fix #10).
 */
struct seekio {
    struct io io;           ///< I/O struct of seek I/O
    struct io * bkgio;      ///< Backing I/O supporting _readat_ and _writeat_
    unsigned long long pos; ///< Current position within backing endpoint
    int blksz;              ///< Block size of backing endpoint
};

/** @brief Ring buffer of one page, holding the bytes in a pipe */
struct ringbuf {
    unsigned int hpos;  ///< head of queue (from where elements are removed)
    unsigned int tpos;  ///< tail of queue (where elements are inserted)
    char * data;        ///< the buffer: one page from alloc_phys_page()
};

/**
 * @brief A pipe: a write endpoint and a read endpoint sharing a ring buffer.
 * Freed when both endpoints are closed.
 */
struct pipe{
    struct io wio;              ///< write endpoint
    struct io rio;              ///< read endpoint
    struct ringbuf pipe_buf;    ///< bytes written but not yet read
    struct condition buf_full;  ///< broadcast when a byte is read (buffer not full)
    struct condition buf_empty; ///< broadcast when a byte is written (buffer not empty)
    int reader_open;            ///< read endpoint still open
    int writer_open;            ///< write endpoint still open
};


// INTERNAL FUNCTION DEFINITIONS
//

/**
 * @brief Control function of a memory endpoint: supports IOCTL_GETEND,
 * IOCTL_SETEND (only to shrink) and IOCTL_GETBLKSZ (1).
 * @param io memory endpoint
 * @param cmd IOCTL_ command
 * @param arg pointer to an unsigned long long for GETEND and SETEND
 * @return 0 or the block size on success, -EINVAL or -ENOTSUP on failure
 */
static int memio_cntl(struct io * io, int cmd, void * arg);

/**
 * @brief Copies bytes out of the memory block. Reads stop at the end of the
 * block.
 * @param io memory endpoint
 * @param pos offset in the block to read from
 * @param buf where to put the bytes
 * @param bufsz most bytes to read
 * @return number of bytes read; 0 at or past the end
 */
static long memio_readat (
    struct io * io, unsigned long long pos, void * buf, long bufsz);

/**
 * @brief Copies bytes into the memory block. Writes stop at the end of the
 * block (the block never grows).
 * @param io memory endpoint
 * @param pos offset in the block to write to
 * @param buf bytes to write
 * @param len number of bytes to write
 * @return number of bytes written; 0 at or past the end
 */
static long memio_writeat (
    struct io * io, unsigned long long pos, const void * buf, long len);

/**
 * @brief Closes a seekable endpoint: drops its reference to the backing
 * endpoint and frees it. Called by ioclose() when the last reference goes.
 * @param io seekable endpoint
 */
static void seekio_close(struct io * io);

/**
 * @brief Control function of a seekable endpoint. Handles IOCTL_GETBLKSZ,
 * IOCTL_GETPOS and IOCTL_SETPOS itself; passes everything else (including
 * GETEND and SETEND) to the backing endpoint.
 * @param io seekable endpoint
 * @param cmd IOCTL_ command
 * @param arg command argument
 * @return 0 or the block size on success, negative error code on failure
 * (-EINVAL for a position that is unaligned or past the end)
 */
static int seekio_cntl(struct io * io, int cmd, void * arg);

/**
 * @brief Reads from the current position and advances it. Reads stop at the
 * backing endpoint's current end and are rounded down to whole blocks.
 * @param io seekable endpoint
 * @param buf where to put the bytes
 * @param bufsz most bytes to read
 * @return number of bytes read (0 at the end), or a negative error code
 */
static long seekio_read(struct io * io, void * buf, long bufsz);

/**
 * @brief Writes at the current position and advances it, growing the backing
 * endpoint first if the write goes past its end. The length is rounded down
 * to whole blocks.
 * @param io seekable endpoint
 * @param buf bytes to write
 * @param len number of bytes to write
 * @return number of bytes written, or a negative error code
 */
static long seekio_write(struct io * io, const void * buf, long len);

/**
 * @brief Reads at a given position of the backing endpoint (the current
 * position is not used or changed).
 * @param io seekable endpoint
 * @param pos position to read from
 * @param buf where to put the bytes
 * @param bufsz most bytes to read
 * @return what ioreadat() on the backing endpoint returns
 */
static long seekio_readat (
    struct io * io, unsigned long long pos, void * buf, long bufsz);

/**
 * @brief Writes at a given position of the backing endpoint (the current
 * position is not used or changed).
 * @param io seekable endpoint
 * @param pos position to write to
 * @param buf bytes to write
 * @param len number of bytes to write
 * @return what iowriteat() on the backing endpoint returns
 */
static long seekio_writeat (
    struct io * io, unsigned long long pos, const void * buf, long len);

/**
 * @brief Empties a ring buffer.
 * @param rbuf ring buffer
 */
static void rbuf_init(struct ringbuf * rbuf);

/**
 * @brief Tells whether a ring buffer is empty.
 * @param rbuf ring buffer
 * @return 1 if empty, 0 otherwise
 */
static int rbuf_empty(const struct ringbuf * rbuf);

/**
 * @brief Tells whether a ring buffer is full (holds PAGE_SIZE bytes).
 * @param rbuf ring buffer
 * @return 1 if full, 0 otherwise
 */
static int rbuf_full(const struct ringbuf * rbuf);

/**
 * @brief Adds a byte at the tail of a ring buffer. The caller checks that
 * the buffer is not full.
 * @param rbuf ring buffer
 * @param c byte to add
 */
static void rbuf_putc(struct ringbuf * rbuf, char c);

/**
 * @brief Removes the byte at the head of a ring buffer. The caller checks
 * that the buffer is not empty.
 * @param rbuf ring buffer
 * @return the byte removed
 */
static char rbuf_getc(struct ringbuf * rbuf);

/**
 * @brief Writes bytes into a pipe, sleeping while the buffer is full.
 * @param io write endpoint of the pipe
 * @param buf bytes to write
 * @param len number of bytes to write
 * @return @p len; if the read endpoint closes, the bytes written before that,
 * or -EPIPE if there were none; -EINVAL for a NULL buffer
 */
static long wio_write(struct io * io, const void * buf, long len);

/**
 * @brief Closes the write endpoint of a pipe (called by ioclose() when its
 * last reference goes). Wakes a waiting reader, which then sees end of file.
 * Frees the pipe if the read endpoint is closed too.
 * @param io write endpoint of the pipe
 */
static void wio_close(struct io * io);

/**
 * @brief Reads the bytes in a pipe, up to @p bufsz. Sleeps only while the
 * pipe is empty and the write endpoint is open.
 * @param io read endpoint of the pipe
 * @param buf where to put the bytes
 * @param bufsz most bytes to read
 * @return number of bytes read (at least 1), 0 at end of file (pipe empty and
 * write endpoint closed), or -EINVAL for a NULL buffer
 */
static long rio_read(struct io * io, void * buf, long bufsz);

/**
 * @brief Closes the read endpoint of a pipe (called by ioclose() when its
 * last reference goes). Wakes a waiting writer, whose write then fails.
 * Frees the pipe if the write endpoint is closed too.
 * @param io read endpoint of the pipe
 */
static void rio_close(struct io * io);

/**
 * @brief Frees a pipe's buffer page and the pipe itself.
 * @param pipe_ptr pipe whose endpoints are both closed
 */
static void pipe_close(struct pipe * pipe_ptr);
 


// INTERNAL GLOBAL CONSTANTS

/// Interface of a seekable endpoint (create_seekable_io())
static const struct iointf seekio_iointf = {
    .close = &seekio_close,
    .cntl = &seekio_cntl,
    .read = &seekio_read,
    .write = &seekio_write,
    .readat = &seekio_readat,
    .writeat = &seekio_writeat
};
/// Interface of a memory endpoint (create_memory_io())
static const struct iointf memio_iointf = {
    .close = NULL,
    .cntl = &memio_cntl,
    .read = NULL,
    .write = NULL,
    .readat = &memio_readat,
    .writeat = &memio_writeat
};

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Initializes an I/O endpoint with a reference count of 0.
 *
 * @param io endpoint to initialize
 * @param intf its interface (function table)
 *
 * @return @p io
 */
struct io * ioinit0(struct io * io, const struct iointf * intf) {
    assert (io != NULL);
    assert (intf != NULL);
    io->intf = intf;
    io->refcnt = 0;
    return io;
}

/**
 * Initializes an I/O endpoint with a reference count of 1 (the caller's).
 *
 * @param io endpoint to initialize
 * @param intf its interface (function table)
 *
 * @return @p io
 */
struct io * ioinit1(struct io * io, const struct iointf * intf) {
    assert (io != NULL);
    io->intf = intf;
    io->refcnt = 1;
    return io;
}

/**
 * Returns the number of references to an I/O endpoint.
 *
 * @param io endpoint
 *
 * @return its reference count
 */
unsigned long iorefcnt(const struct io * io) {
    assert (io != NULL);
    return io->refcnt;
}

/**
 * Adds a reference to an I/O endpoint. Each reference needs its own
 * ioclose().
 *
 * @param io endpoint
 *
 * @return @p io
 */
struct io * ioaddref(struct io * io) {
    assert (io != NULL);
    io->refcnt += 1;
    return io;
}

/**
 * Drops a reference to an I/O endpoint. When the last reference goes, the
 * endpoint's close function (if any) is called.
 *
 * @param io endpoint with at least one reference
 */
void ioclose(struct io * io) {
    assert (io != NULL);
    assert (io->intf != NULL);
    
    assert (io->refcnt != 0);
    io->refcnt -= 1;

    if (io->refcnt == 0 && io->intf->close != NULL)
        io->intf->close(io);
}

/**
 * Reads from an I/O endpoint. May read fewer bytes than asked for.
 *
 * @param io endpoint
 * @param buf where to put the bytes
 * @param bufsz most bytes to read
 *
 * @return number of bytes read (0 at the end), -ENOTSUP if the endpoint
 * cannot read, -EINVAL if @p bufsz is negative, or the endpoint's error code
 */
long ioread(struct io * io, void * buf, long bufsz) {
    assert (io != NULL);
    assert (io->intf != NULL);

    if (io->intf->read == NULL)
        return -ENOTSUP;
    
    if (bufsz < 0)
        return -EINVAL;
    
    return io->intf->read(io, buf, bufsz);
}

/**
 * Reads from an I/O endpoint until the buffer is full, the end is reached or
 * an error occurs.
 *
 * @param io endpoint
 * @param buf where to put the bytes
 * @param bufsz bytes to read
 *
 * @return number of bytes read (less than @p bufsz only at the end), or a
 * negative error code
 */
long iofill(struct io * io, void * buf, long bufsz) {
	long bufpos = 0; // position in buffer for next read
    long nread; // result of last read

    assert (io != NULL);
    assert (io->intf != NULL);

    if (io->intf->read == NULL)
        return -ENOTSUP;

    if (bufsz < 0)
        return -EINVAL;

    while (bufpos < bufsz) {
        nread = io->intf->read(io, buf+bufpos, bufsz-bufpos);
        
        if (nread <= 0)
            return (nread < 0) ? nread : bufpos;
        
        bufpos += nread;
    }

    return bufpos;
}

/**
 * Writes all of a buffer to an I/O endpoint, calling its write function
 * again after a short write.
 *
 * @param io endpoint
 * @param buf bytes to write
 * @param len number of bytes to write
 *
 * @return number of bytes written (less than @p len if the endpoint stopped
 * taking bytes), or a negative error code
 */
long iowrite(struct io * io, const void * buf, long len) {
	long bufpos = 0; // position in buffer for next write
    long n; // result of last write

    assert (io != NULL);
    assert (io->intf != NULL);
    
    if (io->intf->write == NULL)
        return -ENOTSUP;

    if (len < 0)
        return -EINVAL;
    
    do {
        n = io->intf->write(io, buf+bufpos, len-bufpos);

        if (n <= 0)
            return (n < 0) ? n : bufpos;

        bufpos += n;
    } while (bufpos < len);

    return bufpos;
}

/**
 * Reads from a given position of an I/O endpoint.
 *
 * @param io endpoint
 * @param pos position to read from
 * @param buf where to put the bytes
 * @param bufsz most bytes to read
 *
 * @return number of bytes read, -ENOTSUP if the endpoint has no readat,
 * -EINVAL if @p bufsz is negative, or the endpoint's error code
 */
long ioreadat (
    struct io * io, unsigned long long pos, void * buf, long bufsz)
{
    assert (io != NULL);
    assert (io->intf != NULL);
    
    if (io->intf->readat == NULL)
        return -ENOTSUP;
    
    if (bufsz < 0)
        return -EINVAL;
    
    return io->intf->readat(io, pos, buf, bufsz);
}

/**
 * Writes at a given position of an I/O endpoint.
 *
 * @param io endpoint
 * @param pos position to write to
 * @param buf bytes to write
 * @param len number of bytes to write
 *
 * @return number of bytes written, -ENOTSUP if the endpoint has no writeat,
 * -EINVAL if @p len is negative, or the endpoint's error code
 */
long iowriteat (
    struct io * io, unsigned long long pos, const void * buf, long len)
{
    assert (io != NULL);
    assert (io->intf != NULL);
    
    if (io->intf->writeat == NULL)
        return -ENOTSUP;
    
    if (len < 0)
        return -EINVAL;
    
    return io->intf->writeat(io, pos, buf, len);
}

/**
 * Sends a control command (IOCTL_*) to an I/O endpoint. An endpoint with no
 * control function reports a block size of 1 and supports nothing else.
 *
 * @param io endpoint
 * @param cmd IOCTL_ command
 * @param arg command argument
 *
 * @return command result (0 or a value such as the block size), or a negative
 * error code such as -ENOTSUP
 */
int ioctl(struct io * io, int cmd, void * arg) {
    assert (io != NULL);
    assert (io->intf != NULL);

	if (io->intf->cntl != NULL)
        return io->intf->cntl(io, cmd, arg);
    else if (cmd == IOCTL_GETBLKSZ)
        return 1; // default block size
    else
        return -ENOTSUP;
}

/**
 * Returns the block size of an I/O endpoint.
 *
 * @param io endpoint
 *
 * @return block size in bytes, or a negative error code
 */
int ioblksz(struct io * io) {
    return ioctl(io, IOCTL_GETBLKSZ, NULL);
}

/**
 * Sets the position of an I/O endpoint.
 *
 * @param io endpoint
 * @param pos new position
 *
 * @return 0 on success, or a negative error code
 */
int ioseek(struct io * io, unsigned long long pos) {
    return ioctl(io, IOCTL_SETPOS, &pos);
}

/**
 * Creates an I/O endpoint for a block of memory. It supports readat, writeat
 * and control; wrap it with create_seekable_io() to read and write it.
 *
 * @param buf the memory block
 * @param size size of the block in bytes
 *
 * @return the endpoint, with one reference
 */
struct io * create_memory_io(void * buf, size_t size) {
    // FIX ME
    struct memio * mio;
    // io
    mio = kmalloc(sizeof(struct memio));
    // buf*
    mio->buf = buf;
    // size
    mio->size = size;
    return ioinit1(&mio->io, &memio_iointf);
}

/**
 * Wraps an endpoint that supports readat and writeat in one that also has a
 * position, so read and write work on it. The new endpoint holds a reference
 * to @p io.
 *
 * @param io backing endpoint; its block size must be a power of two
 *
 * @return the new endpoint (position 0, one reference), or NULL if out of
 * memory
 */
struct io * create_seekable_io(struct io * io) {
    struct seekio * sio;
    unsigned long end;
    int result;
    int blksz;
    
    blksz = ioblksz(io);
    assert (0 < blksz);
    
    // block size must be power of two
    assert ((blksz & (blksz - 1)) == 0);

    result = ioctl(io, IOCTL_GETEND, &end);
    assert (result == 0);
    
    sio = kcalloc(1, sizeof(struct seekio));
    if (sio == NULL)
        return NULL;

    sio->pos = 0;
    sio->blksz = blksz;
    sio->bkgio = ioaddref(io);

    return ioinit1(&sio->io, &seekio_iointf);

};

int create_pipe(struct io ** wioptr, struct io ** rioptr);

// INTERNAL FUNCTION DEFINITIONS
//

long memio_readat (
    struct io * io,
    unsigned long long pos,
    void * buf, long bufsz)
{
    // FIX ME
    struct memio * const mio = (void*)io - offsetof(struct memio, io);

    // don't read beyond end of memory
    if (pos >= mio->size) {
        return 0;
    }

    // adjust buffer size if it exceeds the memory
    if (pos + bufsz > mio->size) {
        bufsz = mio->size - pos;
    }
    
    memcpy(buf, (char *)mio->buf + pos, bufsz);

    return bufsz;
}

long memio_writeat (
    struct io * io,
    unsigned long long pos,
    const void * buf, long len)
{
    struct memio * const mio = (void*)io - offsetof(struct memio, io);

    // don't write if beyond memory size
    if (pos >= mio->size) {
        return 0;
    }

    // adjust length if it exceeds the memory size
    if (pos + len > mio->size) {
        len = mio->size - pos;
    }

    memcpy((char *)mio->buf + pos, buf, len);
    return len;
}

int memio_cntl(struct io * io, int cmd, void * arg) {
    // FIX ME
    struct memio * const mio = (void*)io - offsetof(struct memio, io);
    unsigned long long * ullarg = arg;

    switch(cmd) {
        case IOCTL_GETEND:
            if(ullarg) {        // check if arg is NULL so there is somewhere to put the size
                *ullarg = mio->size;
                return 0;       
            }
            return -EINVAL;
        case IOCTL_SETEND:
            if(ullarg && *ullarg <= mio->size){ //Check if ularg pointer exists and new end is less than mem size
                mio->size = *ullarg;
                return 0;
            }
            return -EINVAL;
        case IOCTL_GETBLKSZ:
            return 1;           // block size is 1 byte
        default:
            return -ENOTSUP;    // inproper command
    }
}

void seekio_close(struct io * io) {
    struct seekio * const sio = (void*)io - offsetof(struct seekio, io);
    ioclose(sio->bkgio);
    kfree(sio);
}

int seekio_cntl(struct io * io, int cmd, void * arg) {
    struct seekio * const sio = (void*)io - offsetof(struct seekio, io);
    unsigned long long * ullarg = arg;
    unsigned long long end;
    int result;

    switch (cmd) {
    case IOCTL_GETBLKSZ:
        return sio->blksz;
    case IOCTL_GETPOS:
        *ullarg = sio->pos;
        return 0;
    case IOCTL_SETPOS:
        // New position must be multiple of block size
        if ((*ullarg & (sio->blksz - 1)) != 0)
            return -EINVAL;
        
        // New position must not be past the current end
        result = ioctl(sio->bkgio, IOCTL_GETEND, &end);
        if (result != 0)
            return result;
        if (*ullarg > end)
            return -EINVAL;
        
        sio->pos = *ullarg;
        return 0;
    case IOCTL_GETEND:
    case IOCTL_SETEND:
        // The backing endpoint owns the end
        return ioctl(sio->bkgio, cmd, arg);
    default:
        return ioctl(sio->bkgio, cmd, arg);
    }
}

long seekio_read(struct io * io, void * buf, long bufsz) {
    struct seekio * const sio = (void*)io - offsetof(struct seekio, io);
    unsigned long long const pos = sio->pos;
    unsigned long long end;
    long rcnt;
    int result;

    // Cannot read past end (the current one: another handle may have grown it)
    result = ioctl(sio->bkgio, IOCTL_GETEND, &end);
    if (result != 0)
        return result;
    if (pos >= end)
        return 0;
    if (end - pos < bufsz)
        bufsz = end - pos;

    if (bufsz == 0)
        return 0;
        
    // Request must be for at least blksz bytes if not zero
    if (bufsz < sio->blksz)
        return -EINVAL;

    // Truncate buffer size to multiple of blksz
    bufsz &= ~(sio->blksz - 1);

    rcnt = ioreadat(sio->bkgio, pos, buf, bufsz);
    sio->pos = pos + ((rcnt < 0) ? 0 : rcnt);
    return rcnt;
}


long seekio_write(struct io * io, const void * buf, long len) {
    struct seekio * const sio = (void*)io - offsetof(struct seekio, io);
    unsigned long long const pos = sio->pos;
    unsigned long long end;
    int result;
    long wcnt;

    if (len == 0)
        return 0;
    
    // Request must be for at least blksz bytes
    if (len < sio->blksz)
        return -EINVAL;
    
    // Truncate length to multiple of blksz
    len &= ~(sio->blksz - 1);

    // Check if write is past end. If it is, we need to change end position.
    // Ask for the current end: another handle on the file may have grown it, and
    // setting a smaller end would be a truncation, which the file refuses

    if (ULLONG_MAX - pos < (unsigned long long)len)
        return -EINVAL;

    result = ioctl(sio->bkgio, IOCTL_GETEND, &end);
    if (result != 0)
        return result;

    if (end < pos + len) {
        unsigned long long new_end = pos + len;

        result = ioctl(sio->bkgio, IOCTL_SETEND, &new_end);

        // Still fine if another handle grew the file past it meanwhile
        if (result != 0 &&
            (ioctl(sio->bkgio, IOCTL_GETEND, &end) != 0 || end < pos + len))
            return result;
    }

    wcnt = iowriteat(sio->bkgio, sio->pos, buf, len);
    sio->pos = pos + ((wcnt < 0) ? 0 : wcnt);
    return wcnt;
}

long seekio_readat (
    struct io * io, unsigned long long pos, void * buf, long bufsz)
{
    struct seekio * const sio = (void*)io - offsetof(struct seekio, io);
    return ioreadat(sio->bkgio, pos, buf, bufsz);
}

long seekio_writeat (
    struct io * io, unsigned long long pos, const void * buf, long len)
{
    struct seekio * const sio = (void*)io - offsetof(struct seekio, io);
    return iowriteat(sio->bkgio, pos, buf, len);
}

/**
 * Creates a pipe: bytes written to the write endpoint can be read from the
 * read endpoint. The buffer holds one page.
 *
 * @param wioptr where to put the write endpoint
 * @param rioptr where to put the read endpoint
 *
 * @return 0 on success, -EINVAL for a NULL argument, or -ENOMEM if the pipe
 * or its buffer page cannot be allocated (nothing is left allocated then)
 *
 * @note Side effects: allocates the pipe and a physical page for its buffer.
 */
int create_pipe(struct io ** wioptr, struct io ** rioptr){
    //Check for NULL ptr
    if(wioptr == NULL || rioptr == NULL){
        kprintf("create_pipe(): Error NULL pointer input");
        return -EINVAL;
    }
    //Allocate memory for the pipe struct
    struct pipe *pipe_ptr = kmalloc(sizeof(struct pipe));
    if(pipe_ptr == NULL)
        return -ENOMEM;

    //Set up ring buffer for the pipe
    void * pipe_page = alloc_phys_page();
    if(pipe_page == NULL){
        kfree(pipe_ptr);
        return -ENOMEM;
    }
    pipe_ptr->pipe_buf.data = (char *) pipe_page;
    rbuf_init(&pipe_ptr->pipe_buf);

    //Set up condition variables for the pipe
    condition_init(&pipe_ptr->buf_empty, "pipe_buf_empty");
    condition_init(&pipe_ptr->buf_full, "pipe_buf_full");

    //Open write io ptr and read io ptr and store them in the function args
    static struct iointf wio_iointf = {
        .close = &wio_close,
        .cntl = NULL,
        .read = NULL,
        .write = &wio_write,
        .readat = NULL,
        .writeat = NULL
    };
    ioinit0(&pipe_ptr->wio, &wio_iointf);
    *wioptr = ioaddref(&(pipe_ptr->wio));

    static struct iointf rio_iointf = {
        .close = &rio_close,
        .cntl = NULL,
        .read = &rio_read,
        .write = NULL,
        .readat = NULL,
        .writeat = NULL
    };
    ioinit0(&pipe_ptr->rio, &rio_iointf);
    *rioptr = ioaddref(&(pipe_ptr->rio));
    
    //Indicate that pipe_ptr has reader io ptr and writer io ptr open
    pipe_ptr->reader_open = 1;
    pipe_ptr->writer_open = 1;
    
    //Pipe struct has been allocated and initialized
    return 0;
}


long wio_write(struct io * io, const void * buf, long len){
    //If the buffer has nothing to write, return
    if(len < 1){
        return 0;
    }

    //If buffer is NULL return error (iowrite already checked io)
    if(buf == NULL){
        kprintf("wio_write(): Error NULL pointer input");
        return -EINVAL;
    }

    struct pipe * const pipe_ptr = (void*)io - offsetof(struct pipe, wio);

    for(long i = 0; i < len; i++){
        //Wait for room. rio_close broadcasts buf_full too, so a writer waiting
        //here wakes up when the reader goes away instead of sleeping forever
        while(pipe_ptr->reader_open && rbuf_full(&pipe_ptr->pipe_buf)){
            condition_wait(&pipe_ptr->buf_full);
        }

        //No reader: nobody will ever read the rest. Report what was written
        //so far; the next call gets -EPIPE
        if(!pipe_ptr->reader_open){
            return (i > 0) ? i : -EPIPE;
        }

        //Put a character into pipe_buf, tell a waiting reader it is not empty
        rbuf_putc(&pipe_ptr->pipe_buf, ((const char *)buf)[i]);
        condition_broadcast(&pipe_ptr->buf_empty);
    }

    return len;
}

void wio_close(struct io * io){
    //Called by ioclose() when the last reference to the write end goes
    struct pipe * const pipe_ptr = (void*)io - offsetof(struct pipe, wio);

    pipe_ptr->writer_open = 0;

    //A reader waiting for data must wake up and see the end of file
    condition_broadcast(&pipe_ptr->buf_empty);

    //Free the pipe once both ends are closed
    if(!pipe_ptr->reader_open){
        pipe_close(pipe_ptr);
    }
}

long rio_read(struct io * io, void * buf, long bufsz){
    //If the buffer has no room, return
    if(bufsz < 1){
        return 0;
    }

    //If buffer is NULL return error (ioread already checked io)
    if(buf == NULL){
        kprintf("rio_read(): Error NULL pointer input");
        return -EINVAL;
    }

    //The read endpoint is the rio member (this used to subtract the offset of
    //wio, so every read used the wrong memory as the pipe and crashed)
    struct pipe * const pipe_ptr = (void*)io - offsetof(struct pipe, rio);

    //Wait until there is at least one byte, or the writer is gone (end of
    //file). wio_close broadcasts buf_empty, so this wakes up then too
    while(rbuf_empty(&pipe_ptr->pipe_buf) && pipe_ptr->writer_open){
        condition_wait(&pipe_ptr->buf_empty);
    }

    //Take what is there, up to bufsz, without waiting for more: a reader
    //asking for 512 bytes gets the 5 already written. Bytes written before
    //the writer closed are still read; only then does a read return 0
    long cnt = 0;
    while(cnt < bufsz && !rbuf_empty(&pipe_ptr->pipe_buf)){
        ((char *)buf)[cnt++] = rbuf_getc(&pipe_ptr->pipe_buf);
    }

    //Tell a waiting writer there is room again
    if(cnt > 0){
        condition_broadcast(&pipe_ptr->buf_full);
    }

    return cnt;
}

void rio_close(struct io * io){
    //Called by ioclose() when the last reference to the read end goes
    struct pipe * const pipe_ptr = (void*)io - offsetof(struct pipe, rio);

    pipe_ptr->reader_open = 0;

    //A writer waiting for room must wake up and get -EPIPE
    condition_broadcast(&pipe_ptr->buf_full);

    //Free the pipe once both ends are closed
    if(!pipe_ptr->writer_open){
        pipe_close(pipe_ptr);
    }
}

void pipe_close(struct pipe * pipe_ptr){
    //Ensure that pipe_ptr is not NULL
    if(pipe_ptr == NULL){
        kprintf("pipe_close(): Error NULL pointer input");
        return;
    }

    //Free the ring buffer page and then the pipe struct
    free_phys_page((void*)pipe_ptr->pipe_buf.data);
    kfree(pipe_ptr);

    return;
}


//Copied and modified ring buffer functions from uart.c
void rbuf_init(struct ringbuf * rbuf) {
    rbuf->hpos = 0;
    rbuf->tpos = 0;
}

int rbuf_empty(const struct ringbuf * rbuf) {
    return (rbuf->hpos == rbuf->tpos);
}

int rbuf_full(const struct ringbuf * rbuf) {
    return ((uint16_t)(rbuf->tpos - rbuf->hpos) == PAGE_SIZE);
}

void rbuf_putc(struct ringbuf * rbuf, char c) {
    uint_fast16_t tpos;

    tpos = rbuf->tpos;
    rbuf->data[tpos % PAGE_SIZE] = c;
    asm volatile ("" ::: "memory");
    rbuf->tpos = tpos + 1;
}

char rbuf_getc(struct ringbuf * rbuf) {
    uint_fast16_t hpos;
    char c;

    hpos = rbuf->hpos;
    c = rbuf->data[hpos % PAGE_SIZE];
    asm volatile ("" ::: "memory");
    rbuf->hpos = hpos + 1;
    return c;
}
