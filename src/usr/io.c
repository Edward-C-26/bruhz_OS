/**
 * @file io.c
 * @brief Abstract io interface
 */

#include "io.h"

#include <stddef.h>

// INTERNAL TYPE DEFINITIONS
//

/** @brief State of iovprintf(), passed to iovprintf_putc() */
struct iovprintf_state {
    struct io * io; ///< endpoint being written
    int err;        ///< first write error, or 0
};

// INTERNAL FUNCTION DECLARATIONS
//

/**
 * @brief Closes a terminal endpoint: closes the raw endpoint under it.
 * @param io terminal endpoint
 */
static void ioterm_close(struct io * io);

/**
 * @brief Reads from the raw endpoint, turning CR and CR LF into LF. Reads
 * again if nothing is left after the conversion.
 * @param io terminal endpoint
 * @param buf where to put the characters
 * @param len most characters to read
 * @return number of characters read, or a negative error code
 */
static long ioterm_read(struct io * io, void * buf, long len);

/**
 * @brief Writes to the raw endpoint, turning a lone CR or LF into CR LF.
 * @param io terminal endpoint
 * @param buf characters to write
 * @param len number of characters
 * @return number of characters of @p buf written (added characters do not
 * count), or a negative error code
 */
static long ioterm_write(struct io * io, const void * buf, long len);

/**
 * @brief Passes control commands to the raw endpoint, except IOCTL_SETPOS,
 * which a terminal does not support.
 * @param io terminal endpoint
 * @param cmd IOCTL_ command
 * @param arg command argument
 * @return result of the command, or -ENOTSUP for IOCTL_SETPOS
 */
static int ioterm_ioctl(struct io * io, int cmd, void * arg);

/**
 * @brief Output function for iovprintf(): writes a character, remembering
 * the first error and writing nothing after it.
 * @param c character to write
 * @param aux the struct iovprintf_state
 */
static void iovprintf_putc(char c, void * aux);

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Returns the number of references to an I/O endpoint.
 *
 * (User library copy. Doxygen merges it with the kernel function of the same
 * name in src/sys/io.c, which documents the parameters and return value.)
 */
unsigned long iorefcnt(const struct io * io) {
    return io->refcnt;
}

/**
 * Adds a reference to an I/O endpoint.
 *
 * (User library copy. Doxygen merges it with the kernel function of the same
 * name in src/sys/io.c, which documents the parameters and return value.)
 */
struct io * ioaddref(struct io * io) {
    io->refcnt += 1;
    return io;
}

/**
 * Drops a reference to an I/O endpoint, calling its close function when the
 * last one goes. Does nothing if there are no references.
 *
 * (User library copy. Doxygen merges it with the kernel function of the same
 * name in src/sys/io.c, which documents the parameters and return value.)
 */
void ioclose(struct io * io) {
	if (io->refcnt == 0) {
        return;
    }

    io->refcnt -= 1;

    if (io->refcnt == 0 && io->intf->close != NULL)
        io->intf->close(io);
}

/**
 * Reads from an I/O endpoint. May read fewer bytes than asked for.
 *
 * (User library copy. Doxygen merges it with the kernel function of the same
 * name in src/sys/io.c, which documents the parameters and return value.)
 */
long ioread(struct io * io, void * buf, long bufsz) {
	if (io->intf->read == NULL)
        return -ENOTSUP;
    
    if (bufsz < 0)
        return -EINVAL;
    
    return io->intf->read(io, buf, bufsz);
}

/**
 * Writes a buffer to an I/O endpoint, calling its write function again after
 * a short write.
 *
 * (User library copy. Doxygen merges it with the kernel function of the same
 * name in src/sys/io.c, which documents the parameters and return value.)
 */
long iowrite(struct io * io, const void * buf, long len) {
	long bufpos = 0; // position in buffer for next write
    long n; // result of last write

    if (io->intf->write == NULL)
        return -ENOTSUP;

    if (len < 0)
        return -EINVAL;
    
    do {
        // Continue after what the last call wrote (this used to pass buf and
        // len again, so a short write sent the start of the buffer twice)
        n = io->intf->write(io, buf + bufpos, len - bufpos);

        if (n <= 0)
            return (n < 0) ? n : bufpos;

        bufpos += n;
    } while (bufpos < len);

    return bufpos;
}

/**
 * Reads from a given position of an I/O endpoint.
 *
 * (User library copy. Doxygen merges it with the kernel function of the same
 * name in src/sys/io.c, which documents the parameters and return value.)
 */
long ioreadat (
    struct io * io, unsigned long long pos, void * buf, long bufsz)
{
	if (io->intf->readat == NULL)
        return -ENOTSUP;
    
    if (bufsz < 0)
        return -EINVAL;
    
    return io->intf->readat(io, pos, buf, bufsz);
}

/**
 * Writes at a given position of an I/O endpoint.
 *
 * (User library copy. Doxygen merges it with the kernel function of the same
 * name in src/sys/io.c, which documents the parameters and return value.)
 */
long iowriteat (
    struct io * io, unsigned long long pos, const void * buf, long len)
{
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
 * (User library copy. Doxygen merges it with the kernel function of the same
 * name in src/sys/io.c, which documents the parameters and return value.)
 */
int ioctl(struct io * io, int cmd, void * arg) {
	if (io->intf->cntl != NULL)
        return io->intf->cntl(io, cmd, arg);
    else if (cmd == IOCTL_GETBLKSZ)
        return 1; // default block size
    else
        return -ENOTSUP;
}

/**
 * Writes a string and a newline to an I/O endpoint.
 *
 * @param io endpoint
 * @param s string to write
 *
 * @return 0 on success, or a negative error code
 */
int ioputs(struct io * io, const char * s) {
    const char nl = '\n';
    size_t slen;
    long wlen;

    slen = strlen(s);

    wlen = iowrite(io, s, slen);
    if (wlen < 0)
        return wlen;

    // Write newline

    wlen = iowrite(io, &nl, 1);
    if (wlen < 0)
        return wlen;
    
    return 0;
}

/**
 * Prints formatted text to an I/O endpoint (see vgprintf() for the formats).
 *
 * @param io endpoint
 * @param fmt format string
 * @param ... values to format
 *
 * @return number of characters written, or the first write error
 */
long ioprintf(struct io * io, const char * fmt, ...) {
	va_list ap;
	long result;

	va_start(ap, fmt);
	result = iovprintf(io, fmt, ap);
	va_end(ap);
	return result;
}

/**
 * Prints formatted text to an I/O endpoint, taking the values from a va_list.
 *
 * @param io endpoint
 * @param fmt format string
 * @param ap values to format
 *
 * @return number of characters written, or the first write error
 */
long iovprintf(struct io * io, const char * fmt, va_list ap) {
    // state.nout is number of chars written or negative error code
    struct iovprintf_state state = { .io = io, .err = 0 };
    size_t nout;

	nout = vgprintf(iovprintf_putc, &state, fmt, ap);
    return state.err ? state.err : nout;
}

/**
 * Sets up a terminal endpoint on top of a raw one (such as a UART): line
 * endings are converted both ways, and ioterm_getsn() can edit lines.
 *
 * @param iot terminal state to initialize
 * @param rawio raw endpoint; closed when the terminal is closed
 *
 * @return the terminal endpoint
 */
struct io * ioterm_init(struct io_term * iot, struct io * rawio) {
    static const struct iointf ops = {
        .close = ioterm_close,
        .read = ioterm_read,
        .write = ioterm_write,
        .cntl = ioterm_ioctl
    };

    iot->io.intf = &ops;
    iot->rawio = rawio;
    iot->cr_out = 0;
    iot->cr_in = 0;

    return &iot->io;
};

/**
 * Reads a line from a terminal, echoing it and handling backspace. Beeps when
 * the buffer is full. The newline is not stored.
 *
 * @param iot terminal
 * @param buf where to put the line (terminated)
 * @param n size of @p buf
 *
 * @return @p buf, or NULL if writing the echo failed
 */
char * ioterm_getsn(struct io_term * iot, char * buf, size_t n) {
    char * p = buf;
    int result;
    char c;

    for (;;) {
        c = iogetc(&iot->io); // already CRLF normalized

        switch (c) {
        case '\133': // escape
            iot->cr_in = 0;
            break;
        case '\r': // should not happen      
        case '\n':
            result = ioputc(iot->rawio, '\r');
            if (result < 0)
                return NULL;
            result = ioputc(iot->rawio, '\n');
            if (result < 0)
                return NULL;
            *p = '\0';
            return buf;
        case '\b': // backspace
        case '\177': // delete
            if (p != buf) {
                p -= 1;
                n += 1;
                
                result = ioputc(iot->rawio, '\b');
                if (result < 0)
                    return NULL;
                result = ioputc(iot->rawio, ' ');
                if (result < 0)
                    return NULL;
                result = ioputc(iot->rawio, '\b');
            } else
                result = ioputc(iot->rawio, '\a'); // beep
            
            if (result < 0)
                return NULL;
            break;

        default:
            if (n > 1) {
                result = ioputc(iot->rawio, c);
                *p++ = c;
                n -= 1;
            } else
                result = ioputc(iot->rawio, '\a'); // beep
            
            if (result < 0)
                return NULL;
        }
    }
}

void ioterm_close(struct io * io) {
    struct io_term * const iot = (void*)io - offsetof(struct io_term, io);
    ioclose(iot->rawio);
}

long ioterm_read(struct io * io, void * buf, long len) {
    struct io_term * const iot = (void*)io - offsetof(struct io_term, io);
    char * rp;
    char * wp;
    long cnt;
    char ch;

    do {
        // Fill buffer using backing io interface

        cnt = ioread(iot->rawio, buf, len);

        if (cnt < 0)
            return cnt;
        
        // Scan though buffer and fix up line endings. We may end up removing some
        // characters from the buffer.  We maintain two pointers /wp/ (write
        // position) and and /rp/ (read position). Initially, rp = wp, however, as
        // we delete characters, /rp/ gets ahead of /wp/, and we copy characters
        // from *rp to *wp to shift the contents of the buffer.
        // 
        // The processing logic is as follows:
        // if cr_in = 0 and ch == '\r': return '\n', cr_in <- 1;
        // if cr_in = 0 and ch != '\r': return ch;
        // if cr_in = 1 and ch == '\r': return \n;
        // if cr_in = 1 and ch == '\n': skip, cr_in <- 0;
        // if cr_in = 1 and ch != '\r' and ch != '\n': return ch, cr_in <- 0.

        wp = rp = buf;
        while ((void*)rp < buf+cnt) {
            ch = *rp++;

            if (iot->cr_in) {
                switch (ch) {
                case '\r':
                    *wp++ = '\n';
                    break;
                case '\n':
                    iot->cr_in = 0;
                    break;
                default:
                    iot->cr_in = 0;
                    *wp++ = ch;
                }
            } else {
                switch (ch) {
                case '\r':
                    iot->cr_in = 1;
                    *wp++ = '\n';
                    break;
                default:
                    *wp++ = ch;
                }
            }
        }

    // We need to return at least one character, however, it is possible that
    // the buffer is still empty. (This would happen if it contained a single
    // '\n' character and cr_in = 1.) If this happens, read more characters.
    } while (wp == buf);

    return (wp - (char*)buf);
}

long ioterm_write(struct io * io, const void * buf, long len) {
    struct io_term * const iot = (void*)io - offsetof(struct io_term, io);
    long acc = 0; // how many bytes from the buffer have been written
    const char * wp;  // everything up to /wp/ in buffer has been written out
    const char * rp;  // position in buffer we're reading
    long cnt;
    char ch;

    // Scan through buffer and look for cases where we need to modify the line
    // ending: lone \r and lone \n get converted to \r\n, while existing \r\n
    // are not modified. We can't modify the buffer, so mwe may need to do
    // partial writes.
    // The strategy we want to implement is:
    // if cr_out = 0 and ch == '\r': output \r\n to rawio, cr_out <- 1;
    // if cr_out = 0 and ch == '\n': output \r\n to rawio;
    // if cr_out = 0 and ch != '\r' and ch != '\n': output ch to rawio;
    // if cr_out = 1 and ch == '\r': output \r\n to rawio;
    // if cr_out = 1 and ch == '\n': no ouput, cr_out <- 0;
    // if cr_out = 1 and ch != '\r' and ch != '\n': output ch, cr_out <- 0.

    wp = rp = buf;

    while ((void*)rp < buf+len) {
        ch = *rp++;
        switch (ch) {
        case '\r':
            // We need to emit a \r\n sequence. If it already occurs in the
            // buffer, we're all set. Otherwise, we need to write what we have
            // from the buffer so far, then write \n, and then continue.
            if ((void*)rp < buf+len && *rp == '\n') {
                // The easy case: buffer already contains \r\n, so keep going.
                iot->cr_out = 0;
                rp += 1;
            } else {
                // Next character is not '\n' or we're at the end of the buffer.
                // We need to write out what we have so far and add a \n.
                cnt = iowrite(iot->rawio, wp, rp - wp);
                if (cnt < 0)
                    return cnt;
                else if (cnt == 0)
                    return acc;
                
                acc += cnt;
                wp += cnt;

                // Now output \n, which does not count toward /acc/.
                cnt = ioputc(iot->rawio, '\n');
                if (cnt < 0)
                    return cnt;
                
                iot->cr_out = 1;
            }
                
            break;
        
        case '\n':
            // If last character was \r, skip the \n. This should only occur at
            // the beginning of the buffer, because we check for a \n after a
            // \r, except if \r is the last character in the buffer. Since we're
            // at the start of the buffer, we don't have to write anything out.
            if (iot->cr_out) {
                iot->cr_out = 0;
                wp += 1;
                break;
            }
            
            // Previous character was not \r, so we need to write a \r first,
            // then the rest of the buffer. But before that, we need to write
            // out what we have so far, up to, but not including the \n we're
            // processing.
            if (wp != rp-1) {
                cnt = iowrite(iot->rawio, wp, rp-1 - wp);
                if (cnt < 0)
                    return cnt;
                else if (cnt == 0)
                    return acc;
                acc += cnt;
                wp += cnt;
            }
            
            cnt = ioputc(iot->rawio, '\r');
            if (cnt < 0)
                return cnt;
            
            // wp should now point to \n. We'll write it when we drain the
            // buffer later.

            iot->cr_out = 0;
            break;
            
        default:
            iot->cr_out = 0;
        }
    }

    if (rp != wp) {
        cnt = iowrite(iot->rawio, wp, rp - wp);

        if (cnt < 0)
            return cnt;
        else if (cnt == 0)
            return acc;
        acc += cnt;
    }

    return acc;
}

int ioterm_ioctl(struct io * io, int cmd, void * arg) {
    struct io_term * const iot = (void*)io - offsetof(struct io_term, io);

    // Pass ioctls through to backing io interface. Seeking is not supported,
    // because we maintain state on the characters output so far.
    if (cmd != IOCTL_SETPOS)
        return ioctl(iot->rawio, cmd, arg);
    else
        return -ENOTSUP;
}

void iovprintf_putc(char c, void * aux) {
    struct iovprintf_state * const state = aux;
    int result;

    if (state->err == 0) {
        result = ioputc(state->io, c);
        if (result < 0)
            state->err = result;
    }
}
