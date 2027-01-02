/**
 * @file device.c
 * @brief Device manager and device operations
 */

#include "device.h"
#include "error.h"
#include "io.h"
#include "conf.h"
#include "heap.h"
#include "string.h"
#include "assert.h"
#include "assert.h"

#include <stddef.h>
#include <limits.h> // INT_MAX

// INTERNAL MACRO DEFINITIONS
//

/**
 * @brief Evaluates to 1 if its argument is either zero or a power of two. The
 * argument must be an integer type. Cast pointers to `uintptr_t` to test
 * pointer alignment.
 */
#define ISPOW2(n) (((n)&((n)-1)) == 0)

// INTERNAL GLOBAL VARIABLES
//

/** @brief A registered device */
static struct {
    const char * name;  ///< device name, such as "uart"; NULL marks a free slot
    int (*openfn)(struct io ** ioptr, void * aux);  ///< open function, or NULL
    void * aux;         ///< argument passed to openfn (the driver's device)
} devtab[NDEV];         ///< devices in registration order

// EXPORTED GLOBAL VARIABLES
//

/// Set to 1 by devmgr_init()
char devmgr_initialized = 0;

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Initializes the device manager.
 */
void devmgr_init(void) {
    trace("%s()", __func__);
    devmgr_initialized = 1;
}

/**
 * Adds a device to the device table. Devices with the same name are numbered
 * in the order they register. Panics if the table is full.
 *
 * @param name device name, such as "uart"
 * @param openfn function open_device() calls, or NULL if it cannot be opened
 * @param aux argument passed to @p openfn
 *
 * @return instance number of the device among those with this name
 */
int register_device (
    const char * name,
    int (*openfn)(struct io ** ioptr, void * aux),
    void * aux)
{
    int instno = 0;
    int i;

    assert (name != NULL);

    for (i = 0; i < NDEV; i++) {
        if (devtab[i].name == NULL) {
            devtab[i].name = name;
            devtab[i].openfn = openfn;
            devtab[i].aux = aux;
            return instno;
        } else if (strcmp(name, devtab[i].name) == 0)
            instno += 1;
    }
    
    panic(NULL);
}

/**
 * Opens a device by name and instance number.
 *
 * @param name device name
 * @param instno instance number (0 for the first device with this name)
 * @param ioptr where to put the opened I/O endpoint
 *
 * @return 0 on success, -ENODEV if there is no such device, -ENOTSUP if it
 * cannot be opened, or the device's open error
 */
int open_device(const char * name, int instno, struct io ** ioptr) {
    int i, k = 0;

    trace("%s(%s,%d)", __func__, name, instno);

    // Find numbered instance of device in devtab

    for (i = 0; i < NDEV; i++) {
        if (devtab[i].name == NULL)
            break;

        if (strcmp(name, devtab[i].name) == 0) {
            if (k++ == instno) {
                if (devtab[i].openfn != NULL)
                    return devtab[i].openfn(ioptr, devtab[i].aux);
                else
                    return -ENOTSUP;
            }
        }
    }

    debug("Device %s%d not found", name, instno);
    return -ENODEV;
}

/**
 * Splits a device spec such as "uart1" into a name and an instance number.
 * The number is cut off @p spec, leaving the name ("uart").
 *
 * @param spec device spec; modified in place
 *
 * @return the instance number, or -EINVAL if @p spec does not end in a
 * number or has characters that are not printable
 */
int parse_device_spec(char * spec) {
    char * s = spec; // position in string
    char * p = NULL; // start of number
    unsigned long ulval; // for strtoul
    char * end; // for strtoul

    while (*s != '\0') {
        if ('0' <= *s && *s <= '9') {
            if (p == NULL)
                p = s;
        } else if (' ' < *s && *s < '\x7f')
            p = NULL;
        else
            return -EINVAL;
        
        s += 1;
    }

    if (p != NULL && p != s) {
        ulval = strtoul(p, &end, 10);
        if (ulval <= INT_MAX && *end == '\0') {
            *p = '\0';
            return (int)ulval;
        }
    }

    return -EINVAL;
}