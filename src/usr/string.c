/**
 * @file string.c
 * @brief String and memory functions
 */

# include "string.h"
# include "syscall.h"

#include <stdint.h>
#include <limits.h>
#include <stddef.h>
#include <stdarg.h>

#define UART_DESC 2     ///< file descriptor of the console
#define NDEV     16     ///< number of file descriptors tracked by dputc() and dgetc()

// INTERNAL STRUCTURE DEFINITIONS
// 

/** @brief Where vsnprintf() writes next, passed to vsnprintf_putc() */
struct vsnprintf_state {
    char * pos;     ///< next byte of the buffer to write
    size_t rem;     ///< bytes left in the buffer, including room for the '\0'
};

// INTERNAL FUNCTION DECLARATIONS
// 

/**
 * @brief Output function for vsnprintf(): stores a character in the buffer,
 * or drops it if only room for the '\0' is left.
 * @param c character to store
 * @param aux the struct vsnprintf_state
 */
static void vsnprintf_putc(char c, void * aux);

/**
 * @brief Formats an unsigned integer, padded on the left to @p len characters.
 * @param putcfn output function
 * @param aux argument for @p putcfn
 * @param val value to format
 * @param base number base (2 to 36)
 * @param zpad nonzero to pad with '0', 0 to pad with spaces
 * @param len minimum field width
 * @return number of characters output
 */
static size_t format_int (
    void (*putcfn)(char, void*), void * aux,
    uintmax_t val, unsigned int base, int zpad, unsigned int len);

/**
 * @brief Formats a string, padded on the right with spaces to @p len
 * characters. A NULL string prints as "(null)".
 * @param putcfn output function
 * @param aux argument for @p putcfn
 * @param s string to format
 * @param len minimum field width
 * @return number of characters output
 */
static size_t format_str (
    void (*putcfn)(char, void*), void * aux,
    const char * s, unsigned int len);

/**
 * @brief Output function for printf(): writes a character to the console.
 * @param c character to write
 * @param aux unused
 */
static void vprintf_putc(char c, void * __attribute__ ((unused)) aux);

/**
 * @brief Output function for dprintf(): writes a character to a file
 * descriptor.
 * @param c character to write
 * @param aux pointer to the int file descriptor
 */
static void dvprintf_putc(char c, void * aux);


// EXPORTED FUNCTION DEFINITIONS
// 

/**
 * Writes a character to the console (see dputc()).
 *
 * @param c character to write
 */
void putc(char c) {
    dputc(UART_DESC, c);
}

/**
 * Reads a character from the console (see dgetc()).
 *
 * @return the character read
 */
char getc(void) {
   return dgetc(UART_DESC);
}

/**
 * Writes a string and a newline to the console.
 *
 * @param str string to write
 */
void puts(const char * str) {
    dputs(UART_DESC, str);
}

/**
 * Writes a character to a file descriptor, turning line endings into CR LF:
 * a CR is followed by an LF, and an LF not after a CR is preceded by a CR.
 *
 * @param fd file descriptor (less than NDEV)
 * @param c character to write
 */
void dputc(int fd, char c) {
    static char pcprev[NDEV] = {'\0'};
    

    switch (c) {
    case '\r':
        _write(fd, &c, 1);
        _write(fd, "\n",1);
        break;
    case '\n':
        if (pcprev[fd] != '\r')
            _write(fd, "\r",1);
        // nobreak
    default:
        _write(fd, &c, 1);
        break;
    }

    pcprev[fd] = c;
}

/**
 * Reads a character from a file descriptor. CR, CR LF and LF all read as a
 * single LF (newline).
 *
 * @param fd file descriptor (less than NDEV)
 *
 * @return the character read
 */
char dgetc(int fd) {
    static char gcprev[NDEV] = {'\0'};
    char c;
    // Convert \r followed by any number of \n to just \n 

    do {
        _read(fd,&c,1);
    } while (c == '\n' && gcprev[fd] == '\r');
  
    gcprev[fd] = c;

    if (c == '\r')
        return '\n';
    else
        return c;
}

/**
 * Writes a string and a newline to a file descriptor.
 *
 * @param fd file descriptor
 * @param str string to write
 */
void dputs(int fd, const char * str) {
    while (*str != '\0')
        dputc(fd, *str++);
    dputc(fd, '\n');
}

/**
 * Reads a line from a file descriptor, without echo. Characters that do not
 * fit are dropped. The newline is not stored.
 *
 * @param fd file descriptor
 * @param buf where to put the line (always terminated)
 * @param n size of @p buf
 */
void dgetsn(int fd, char * buf, size_t n) {
    char * p = buf;
	char c;

	for (;;) {
		c = dgetc(fd);

		switch (c) {
        case '\0':	
		case '\n':
			*p = '\0';
			return;

		default:
			if (n > 1) {
				*p++ = c;
				n -= 1;
			} 
			break;
		}
	}
}

/**
 * Reads a line from the console, echoing it and handling backspace. Rings
 * the bell when the buffer is full. The newline is not stored.
 *
 * @param buf where to put the line (always terminated)
 * @param n size of @p buf
 *
 * @return @p buf
 */
char * getsn(char * buf, size_t n) {
	char * p = buf;
	char c;

	for (;;) {
		c = getc();

		switch (c) {
		case '\r':
			break;		
		case '\n':
			putc('\n');
			*p = '\0';
			return buf;
		case '\b':
		case '\177':
			if (p != buf) {
				putc('\b');
				putc(' ');
				putc('\b');

				p -= 1;
				n += 1;
			}
			break;
		default:
			if (n > 1) {
				putc(c);
				*p++ = c;
				n -= 1;
			} else
				putc('\a'); // bell
			break;
		}
	}
}

/**
 * Prints formatted text to a file descriptor (see vgprintf() for the formats).
 *
 * @param fd file descriptor
 * @param fmt format string
 * @param ... values to format
 */
void dprintf(int fd, const char * fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vgprintf(dvprintf_putc, &fd, fmt, ap);
    va_end(ap);
}

/**
 * Prints formatted text to the console (see vgprintf() for the formats).
 *
 * @param fmt format string
 * @param ... values to format
 */
void printf(const char * fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vgprintf(vprintf_putc, NULL, fmt, ap);
    va_end(ap);
}


/**
 * Compares two strings. A NULL pointer compares before any string.
 *
 * @param s1 first string
 * @param s2 second string
 *
 * @return -1, 0 or 1 as @p s1 is less than, equal to or greater than @p s2
 */
int strcmp(const char * s1, const char * s2) {
    // A null pointer compares before any non-null pointer

    if (s1 == NULL || s2 == NULL) {
        if (s1 == NULL)
            return (s2 == NULL) ? 0 : -1;
        else
            return 1;
    }

    // Find first non-matching character (or '\0')

    while (*s1 == *s2 && *s1 != '\0') {
        s1 += 1;
        s2 += 1;
    }

    if (*s1 < *s2)
        return -1;
    else if (*s1 > *s2)
        return 1;
    else // null char
        return 0;
}

/**
 * Compares at most @p n characters of two strings.
 *
 * @param s1 first string
 * @param s2 second string
 * @param n most characters to compare
 *
 * @return negative, 0 or positive as @p s1 is less than, equal to or greater
 * than @p s2
 */
int strncmp(const char * s1, const char * s2, size_t n) {
  while (n != 0 && *s1 != '\0' && *s1 == *s2) {
    s1 += 1;
    s2 += 1;
    n -= 1;
  }

  if (n != 0)
    return (unsigned int)*s1 - (unsigned int)*s2;
  else
    return 0;
}

/**
 * Returns the length of a string.
 *
 * @param s string, or NULL
 *
 * @return number of characters before the '\0' (0 for NULL)
 */
size_t strlen(const char * s) {
    const char * p = s;

    if (s == NULL)
        return 0;

    while (*p != '\0')
        p += 1;
    
    return (p - s);
}

/**
 * Copies at most @p n characters of a string. The copy is terminated only if
 * @p src is shorter than @p n.
 *
 * @param dst destination buffer
 * @param src string to copy
 * @param n size of @p dst
 *
 * @return @p dst
 */
char * strncpy(char *dst, const char *src, size_t n) {
    char * orig_dst = dst;

    while (n != 0 && *src != '\0') {
        *dst = *src;
        src += 1;
        dst += 1;
        n -= 1;
    }

    if (n != 0)
        *dst = '\0';
    
    return orig_dst;
}

/**
 * Finds the first occurrence of a character in a string.
 *
 * @param s string to search
 * @param c character to find (not '\0')
 *
 * @return pointer to the character, or NULL if not found
 */
char * strchr(const char * s, int c) {
    while (*s != '\0') {
        if (*s == c)
            return (char*)s;
        s += 1;
    }

    return NULL;
}

/**
 * Finds the last occurrence of a character in a string.
 *
 * @param s string to search
 * @param c character to find (not '\0')
 *
 * @return pointer to the character, or NULL if not found
 */
char * strrchr(const char * s, int c) {
    char * p = NULL;

    while (*s != '\0') {
        if (*s == c)
            p = (char*)s;
        s += 1;
    }

    return p;
}

/**
 * Fills memory with a byte.
 *
 * @param s memory to fill
 * @param c byte value
 * @param n number of bytes
 *
 * @return @p s
 */
void * memset(void * s, int c, size_t n) {
  char * p = s;

  while (n != 0) {
    *p++ = c;
    n -= 1;
  }

  return s;
}

/**
 * Copies memory. The areas must not overlap.
 *
 * @param dst destination
 * @param src source
 * @param n number of bytes
 *
 * @return @p dst
 */
void * memcpy(void * restrict dst, const void * restrict src, size_t n) {
    const char * q = src;
    char * p = dst;
    
    while (n != 0) {
        *p = *q;
        p += 1;
        q += 1;
        n -= 1;
    }

    return dst;
}

/**
 * Compares two blocks of memory byte by byte.
 *
 * @param p1 first block
 * @param p2 second block
 * @param n number of bytes
 *
 * @return difference of the first differing bytes, or 0 if equal
 */
int memcmp(const void * p1, const void * p2, size_t n) {
    const uint8_t * u = p1;
    const uint8_t * v = p2;

    while (n != 0) {
        if (*u != *v)
            return (*u - *v);
        u += 1;
        v += 1;
        n -= 1;
    }

    return 0;
}

/**
 * Converts a string to an unsigned long. Only bases 2 to 10 are supported.
 * A leading '-' negates the result.
 *
 * @param str string to convert
 * @param endptr if not NULL, set to the first character not converted (NULL
 *        on error)
 * @param base number base (2 to 10)
 *
 * @return the value, or -1UL for a NULL string or unsupported base
 */
unsigned long strtoul(const char * str, char ** endptr, int base) {
    unsigned long val = 0;
    int neg = 0;
    char c;

    // strtoul not implemented for base 0 or bases greater than 10
    //

    if (str == NULL || base <= 1 || 10 < base) {        
        if (endptr != NULL)
            *endptr = NULL;
        return -1UL;
    }

    if (*str == '-') {
        str += 1;
        neg = 1;
    } else if (*str == '+')
        str += 1;


    if (base <= 10) {
        for (;;) {
            c = *str;
            if (c < '0' || '0' + base <= c) {
                if (endptr != NULL)
                    *endptr = (char*)str;
                return neg ? -val : val;
            }
            
            val *= base;
            val += c - '0';
            str += 1;
        }
    }

    return val;
}

/**
 * Formats into a buffer (see vgprintf() for the formats). The result is
 * always terminated if @p bufsz is not 0.
 *
 * @param buf buffer
 * @param bufsz size of @p buf
 * @param fmt format string
 * @param ... values to format
 *
 * @return length of the full result, which may exceed what fit in @p buf
 */
size_t snprintf(char * buf, size_t bufsz, const char * fmt, ...) {
    va_list ap;
    size_t n;

    va_start(ap, fmt);
    n = vsnprintf(buf, bufsz, fmt, ap);
    va_end(ap);
    return n;
}

/**
 * Formats into a buffer, taking the values from a va_list (see snprintf()).
 *
 * @param buf buffer
 * @param bufsz size of @p buf
 * @param fmt format string
 * @param ap values to format
 *
 * @return length of the full result, which may exceed what fit in @p buf
 */
size_t vsnprintf(char * buf, size_t bufsz, const char * fmt, va_list ap) {
    struct vsnprintf_state state;
    size_t n;

    state.pos = buf;
    state.rem = bufsz;

    n = vgprintf(vsnprintf_putc, &state, fmt, ap);

    if (state.rem != 0)
        *state.pos = '\0';

    return n;
}

/**
 * Formats text and sends each character to an output function. The user
 * library version supports %d, %u, %x, %s, %c and %p, a field width with
 * optional '0' padding, and 'l' length modifiers. (Doxygen merges it with the
 * kernel's vgprintf(), which documents the parameters.)
 */
size_t vgprintf (
    void (*putcfn)(char, void*), void * aux,
    const char * fmt, va_list ap)
{
    const char * p;
    size_t nout;
    int zpad;
    unsigned int len;
    unsigned int lcnt;
    intmax_t ival;
    int base;

    p = fmt;
    nout = 0;

    while (*p != '\0') {
        if (*p == '%') {
            p += 1;

            // Parse width specifier
            
            zpad = (*p == '0');
            len = 0;

            while ('0' <= *p && *p <= '9') {
                len = 10 * len + (*p - '0');
                p += 1;
            }

            // Check for l and other prefixes prefix

            lcnt = 0;
            while (*p == 'l') {
                lcnt += 1;
                p += 1;
            }

            if (*p == 'z') {
                if (sizeof(size_t) == sizeof(int))
                    lcnt = 0;
                if (sizeof(size_t) == sizeof(long))
                    lcnt = 1;
                if (sizeof(size_t) == sizeof(long long))
                    lcnt = 2;
                p += 1;
            } else if (*p == 'j') {
                if (sizeof(intmax_t) == sizeof(int))
                    lcnt = 0;
                if (sizeof(intmax_t) == sizeof(long))
                    lcnt = 1;
                if (sizeof(intmax_t) == sizeof(long long))
                    lcnt = 2;
                p += 1;
            }

            // Parse format specifier character

            switch (*p) {
            case 'd':
                if (lcnt > 0)
                    if (lcnt > 1)
                        ival = va_arg(ap, long long);
                    else
                        ival = va_arg(ap, long);
                else
                    ival = va_arg(ap, int);
                
                if (ival < 0) {
                    putcfn('-', aux);
                    nout += 1;

                    ival = -ival;
                    if (len > 0)
                        len -= 1;
                }

                nout += format_int(putcfn, aux, ival, 10, zpad, len);
                break;

            case 'u':
            case 'x':
                if (lcnt > 0)
                    if (lcnt > 1)
                        ival = va_arg(ap, unsigned long long);
                    else
                        ival = va_arg(ap, unsigned long);
                else
                    ival = va_arg(ap, unsigned int);
                
                if (*p == 'x')
                    base = 16;
                else
                    base = 10;
                
                nout += format_int(putcfn, aux, ival, base, zpad, len);
                break;
            
            case 's':
                nout += format_str(putcfn, aux, va_arg(ap, char *), len);
                break;
            case 'c':
                char ch = (char)va_arg(ap, int);
                putcfn(ch, aux);
                nout += 1;
                break;
            case 'p':
                ival = (uintptr_t)va_arg(ap, void *);
                nout += format_str(putcfn, aux, "0x", 2);
                nout += format_int(putcfn, aux, ival, 16, zpad, len);
                break;
            
            default:
                putcfn('%', aux);
                nout += 1;

                if (*p < ' ' || 0x7f <= *p)
                    putcfn('?', aux);
                else
                    putcfn(*p, aux);
                nout += 1;

                if (*p == '\0')
                    p -= 1;
                break;
            }
        
        } else {
            putcfn(*p, aux);
            nout += 1;
        }

        p += 1;
    }

    return nout;
}

// INTERNAL FUNCTION DEFINITIONS
// 

void vsnprintf_putc(char c, void * aux) {
    struct vsnprintf_state * state = aux;

    if (state->rem <= 1)
        return;

    *state->pos = c;
    state->pos += 1;
    state->rem -= 1;
}

size_t format_int (
    void (*putcfn)(char, void*), void * aux,
    uintmax_t val, unsigned int base, int zpad, unsigned int len)
{
    char buf[40];
    size_t nout;
    char * p;
    int d;

    nout = 0;
    p = buf + sizeof(buf);

    // Write formatted integer to buf from end

    do {
        d = val % base;
        val /= base;
        p -= 1;

        if (d < 10)
            *p = '0' + d;
        else
            *p = 'a' + d - 10;
    } while (val != 0);

    // Write padding if needed

    while (buf + sizeof(buf) - p < len) {
        if (zpad)
            putcfn('0', aux);
        else
            putcfn(' ', aux);
        nout += 1;
        len -= 1;
    }
    
    // Write formatted integer in buf.

    while (p < buf + sizeof(buf)) {
        putcfn(*p, aux);
        nout += 1;
        p += 1;
    }

    return nout;
}

size_t format_str (
    void (*putcfn)(char, void*), void * aux,
    const char * s, unsigned int len)
{
    size_t nout = 0;

    if (s == NULL)
        s = "(null)";

    while (*s != '\0') {
        putcfn(*s, aux);
        nout += 1;
        s += 1;
    }

    if (nout < len) {
        len -= nout;
        nout += len;

        while (len > 0) {
            putcfn(' ', aux);
            len -= 1;
        }
    }

    return nout;
}

void vprintf_putc(char c, void * __attribute__ ((unused)) aux) {
    putc(c);
}

void dvprintf_putc(char c, void *  aux) {
    dputc(*((int*)aux), c);
}