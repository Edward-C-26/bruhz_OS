/**
 * @file main_ktfs_test.c
 * @brief Kernel test entry point for KTFS on a memory device (kernel_test.elf)
 *
 * Mounts the KTFS image embedded in the kernel as a blob through a memory I/O
 * endpoint and checks that a known file reads back correctly. Skipped by
 * Doxygen (EXCLUDE_PATTERNS).
 */

// Include necessary headers
#include "conf.h"
#include "heap.h"
#include "intr.h"
#include "console.h"
#include "elf.h"
#include "assert.h"
#include "thread.h"
#include "ktfs.h"
#include "fs.h"         // fsmount, fsopen, fsflush aliases
#include "io.h"         // ioreadat, ioclose, create_memory_io, ioctl commands
#include "ioimpl.h"     // Access to io struct details if needed
#include "device.h"
#include "dev/rtc.h"
#include "dev/uart.h"
#include "intr.h"
#include "dev/virtio.h"
#include "string.h"
#include "error.h"      // Error codes

// Symbols for the embedded KTFS filesystem image
extern char _kimg_blob_start[];     ///< start of the embedded KTFS image
extern char _kimg_blob_end[];       ///< end of the embedded KTFS image
extern char _binary_blob_raw_size[]; ///< size of the image (its address is the size)

/**
 * Mounts the embedded KTFS image through a memory endpoint, opens
 * "simple.txt" and checks that it contains "Data" and a newline. Prints the result of
 * each step.
 */
void run_ktfs_memio_tests() {
    kprintf("\n--- Starting KTFS Tests (using memio) ---\n");

    int result;
    struct io *memio_dev = NULL;
    struct io *file_io = NULL;
    char read_buffer[128];
    const char * test_filename = "simple.txt";
    const char * expected_content = "Data\n"; 
    size_t expected_len = strlen(expected_content); // Adjust if includes newline

    // calculate blob size and create memio Device
    size_t blob_size = (size_t)(_kimg_blob_end - _kimg_blob_start);
    if (blob_size == 0) {
        kprintf("TEST FAILED: Embedded KTFS image size is zero.\n");
        goto cleanup;
    }
    kprintf("Test Info: Embedded KTFS image size: %u bytes\n", blob_size);

    memio_dev = create_memory_io(_kimg_blob_start, blob_size);
    if (memio_dev == NULL) {
        kprintf("TEST FAILED: create_memory_io returned NULL.\n");
        goto cleanup;
    }
    kprintf("Test Info: Memory I/O device created.\n");

    // mount KTFS on memio
    kprintf("Test Info: Attempting ktfs_mount...\n");
    result = fsmount(memio_dev);
    if (result != 0) {
        kprintf("TEST FAILED: fsmount failed with error %d (%s).\n", -result, error_name(-result));
        goto cleanup;
    }
    kprintf("Test PASS: fsmount successful.\n");

    // open test file
    kprintf("Test Info: Attempting fsopen('%s')...\n", test_filename);
    result = fsopen(test_filename, &file_io);
    if (result != 0 || file_io == NULL) {
        kprintf("TEST FAILED: fsopen('%s') failed with error %d (%s).\n", test_filename, -result, error_name(-result));
        goto cleanup;
    }
    kprintf("Test PASS: fsopen('%s') successful.\n", test_filename);
    assert(iorefcnt(file_io) == 1); // Check initial refcount

    // test ioctl (GETEND)
    kprintf("Test Info: Testing ioctl(GETEND)...\n");
    unsigned long long file_size = 0;
    result = ioctl(file_io, IOCTL_GETEND, &file_size);
    if (result != 0) {
        kprintf("TEST FAILED: ioctl(GETEND) failed with error %d (%s).\n", -result, error_name(-result));
        goto cleanup; // Or continue testing other things? Decide test strategy.
    } else if (file_size != expected_len) {
        kprintf("TEST FAILED: ioctl(GETEND) returned size %llu, expected %u.\n", file_size, expected_len);
        // Continue testing read...
    } else {
        kprintf("Test PASS: ioctl(GETEND) returned correct size %llu.\n", file_size);
    }

    // test ioctl (GETBLKSZ)
    kprintf("Test Info: Testing ioctl(GETBLKSZ)...\n");
    result = ioctl(file_io, IOCTL_GETBLKSZ, NULL);
    if (result != 1) {
        kprintf("TEST FAILED: ioctl(GETBLKSZ) returned %d, expected 1.\n", result);
    } else {
        kprintf("Test PASS: ioctl(GETBLKSZ) returned 1.\n");
    }

    // test ioreadat (Read full expected content)
    kprintf("Test Info: Testing ioreadat(pos=0, len=%d)...\n", sizeof(read_buffer) - 1);
    memset(read_buffer, 0, sizeof(read_buffer)); // Clear buffer
    long bytes_read = ioreadat(file_io, 0, read_buffer, sizeof(read_buffer) - 1); // Read into buffer

    if (bytes_read < 0) {
        kprintf("TEST FAILED: ioreadat(0, ...) failed with error %ld (%s).\n", -bytes_read, error_name((int)-bytes_read));
    } else if (bytes_read != (long)expected_len) {
        kprintf("TEST FAILED: ioreadat(0, ...) read %ld bytes, expected %u.\n", bytes_read, expected_len);
        kprintf("           Read buffer: '%s'\n", read_buffer); // Show what was read
    } else if (strncmp(read_buffer, expected_content, expected_len) != 0) {
        kprintf("TEST FAILED: ioreadat(0, ...) content mismatch.\n");
        kprintf("           Expected: '%s'\n", expected_content);
        kprintf("           Read:     '%s'\n", read_buffer);
    } else {
        kprintf("Test PASS: ioreadat(0, ...) read correct content '%s'.\n", read_buffer);
    }

    // test ioreadat (Read past EOF)
    kprintf("Test Info: Testing ioreadat(pos=EOF, ...)\n");
    bytes_read = ioreadat(file_io, file_size, read_buffer, 10); // Try reading 10 bytes at EOF
    if (bytes_read < 0) {
        kprintf("TEST FAILED: ioreadat(EOF) failed with error %ld (%s).\n", -bytes_read, error_name((int)-bytes_read));
    } else if (bytes_read != 0) {
        kprintf("TEST FAILED: ioreadat(EOF) returned %ld bytes, expected 0.\n", bytes_read);
    } else {
        kprintf("Test PASS: ioreadat(EOF) correctly returned 0 bytes.\n");
    }

    // test ioreadat (Read partial, specific offset)
    size_t partial_offset = 6; // Start at 'K' in "Hello KTFS!"
    size_t partial_len = 4;   // Read "KTFS"
    if (partial_offset + partial_len <= expected_len) { // Only if offset is valid
        kprintf("Test Info: Testing ioreadat(pos=%d, len=%d)...\n", partial_offset, partial_len);
        memset(read_buffer, 0, sizeof(read_buffer));
        bytes_read = ioreadat(file_io, partial_offset, read_buffer, partial_len);
        if (bytes_read < 0) {
             kprintf("TEST FAILED: ioreadat(offset) failed with error %ld (%s).\n", -bytes_read, error_name((int)-bytes_read));
        } else if (bytes_read != (long)partial_len) {
             kprintf("TEST FAILED: ioreadat(offset) read %ld bytes, expected %u.\n", bytes_read, partial_len);
             kprintf("           Read buffer: '%s'\n", read_buffer);
        } else if (strncmp(read_buffer, expected_content + partial_offset, partial_len) != 0) {
             kprintf("TEST FAILED: ioreadat(offset) content mismatch.\n");
             kprintf("           Expected: '%.*s'\n", (int)partial_len, expected_content + partial_offset);
             kprintf("           Read:     '%s'\n", read_buffer);
        } else {
             kprintf("Test PASS: ioreadat(offset) read correct content '%s'.\n", read_buffer);
        }
    } else {
        kprintf("Test SKIP: Partial read offset/len out of bounds for expected content.\n");
    }

    // test ioclose (Indirectly tests ktfs_file_close)
    kprintf("Test Info: Testing ioclose on file handle...\n");
    ioclose(file_io);
    file_io = NULL; // Avoid dangling pointer use
    kprintf("Test PASS: ioclose completed.\n");

    // test fsflush (should call cache_flush)
    kprintf("Test Info: Testing fsflush...\n");
    result = fsflush();
    if (result != 0) {
         kprintf("TEST FAILED: fsflush failed with error %d (%s).\n", -result, error_name(-result));
    } else {
         kprintf("Test PASS: fsflush completed.\n");
    }


cleanup:
    kprintf("--- Cleaning up KTFS Tests ---\n");
    // close file handle if it wasn't already
    if (file_io != NULL) {
        kprintf("Cleanup: Closing file_io...\n");
        ioclose(file_io);
    }
    // Need unmount eventually, for now just flush again maybe
    // fs_unmount() would be ideal here...

    // Close the memio device
    if (memio_dev != NULL) {
        kprintf("Cleanup: Closing memio_dev...\n");
        ioclose(memio_dev);
    }
    kprintf("--- KTFS Tests Finished ---\n");
}

/**
 * Placeholder for block cache tests: only prints a banner.
 */
void run_cache_tests() {
    kprintf("--- Starting cache Tests ----");
    
}

/// Distance between the register blocks of consecutive VirtIO MMIO slots
#define VIRTIO_MMIO_STEP (VIRTIO1_MMIO_BASE-VIRTIO0_MMIO_BASE)
extern char _kimg_end[]; ///< end of the kernel image (kernel.ld)

/**
 * Test entry point: initializes the kernel, runs the cache and KTFS tests,
 * then halts.
 */
void main(void) {
    //struct io *blkio;
    //int result;
    //int i;
    //int tid;
    //void (*exe_entry)(struct io*);

    //Initialize our kernel
    console_init();
    devmgr_init();
    intrmgr_init();
    thrmgr_init();
    heap_init(_kimg_end, UMEM_START); 
    uart_attach((void*)UART0_MMIO_BASE, UART0_INTR_SRCNO+0);
    uart_attach((void*)UART1_MMIO_BASE, UART0_INTR_SRCNO+1);
    rtc_attach((void*)RTC_MMIO_BASE);

    // Run the tests
    run_cache_tests();
    run_ktfs_memio_tests();

    // Halt or enter main loop after tests
    kprintf("Tests complete. Halting.\n");

}