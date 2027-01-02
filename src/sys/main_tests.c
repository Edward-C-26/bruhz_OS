/**
 * @file main_tests.c
 * @brief Old kernel test entry point: reads a block from vioblk after mounting KTFS
 *
 * Much of this starter code is copied from the provided main.c. Test cases
 * are added on and various parts are disabled. Not built by default, and
 * skipped by Doxygen (EXCLUDE_PATTERNS).
 */

#include "conf.h"
#include "heap.h"
#include "console.h"
#include "elf.h"
#include "assert.h"
#include "thread.h"
#include "fs.h"
#include "io.h"
#include "device.h"
#include "dev/rtc.h"
#include "dev/uart.h"
#include "intr.h"
#include "dev/virtio.h"

/// Distance between the register blocks of consecutive VirtIO MMIO slots
#define VIRTIO_MMIO_STEP (VIRTIO1_MMIO_BASE-VIRTIO0_MMIO_BASE)
extern char _kimg_end[]; ///< end of the kernel image (kernel.ld)

//Testing: added this to access read-only memory allocated by the blob
extern char _kimg_blob_start[];     ///< start of the embedded blob
extern char _kimg_blob_end[];       ///< end of the embedded blob

/**
 * Test entry point: initializes the kernel and devices, mounts KTFS from
 * vioblk, opens uart1, then reads block 5 of the disk and prints its first
 * byte. The commented-out sections are earlier memio, ELF and vioblk tests.
 */
void main(void) {
    struct io *blkio;
    struct io *termio;
    struct io *trekio;
    int result;
    int i;
    int tid;
    void (*exe_entry)(struct io*);

    //Initialize our kernel
    console_init();
    devmgr_init();
    intrmgr_init();
    thrmgr_init();
    heap_init(_kimg_end, UMEM_START); 
    uart_attach((void*)UART0_MMIO_BASE, UART0_INTR_SRCNO+0);
    uart_attach((void*)UART1_MMIO_BASE, UART0_INTR_SRCNO+1);
    rtc_attach((void*)RTC_MMIO_BASE);

    //Start virtio
    for (i = 0; i < 8; i++) {
        virtio_attach ((void*)VIRTIO0_MMIO_BASE + i*VIRTIO_MMIO_STEP, VIRTIO0_INTR_SRCNO + i);
    }

    //TODO: Add other devices from main.c once we implement them

    //Open our vioblk device
    result = open_device("vioblk", 0, &blkio);
    if (result < 0) {
        kprintf("Error: %d\n", result);
        panic("Failed to open vioblk\n");
    }

    //Mount the filesystem with the vioblk device as backing device
    result = fsmount(blkio);
    if (result < 0) {
        kprintf("Error: %d\n", result);
        panic("Failed to mount filesystem\n");
    }

    //Open our uart device
    result = open_device("uart", 1, &termio);
    if (result < 0) {
        kprintf("Error: %d\n", result);
        panic("Failed to open UART\n");
    }

    //Testing: create memory io interface at blob start for size of blob

    //struct io *memio = create_memory_io(_kimg_blob_start, (size_t)_kimg_blob_end - (size_t)_kimg_blob_start);
    //char * readbuf; //each address is a byte, equivalent to char
    //readbuf = kmalloc((size_t)_kimg_blob_end - (size_t)_kimg_blob_start);
    //long result_mior = ioreadat(memio, 0, readbuf, (size_t)_kimg_blob_end - (size_t)_kimg_blob_start);
    //kprintf("Read Result: %s\n", readbuf);
    
    //Test ELF load on hello.o file renamed to blob.raw
    //void(*start_addr)() = NULL;
    //elf_load(memio, &start_addr);

    //start_addr(termio);



    //VIOBLK Testing

    //char * test_write = "DoesVioblkWorkCorrectly?";
    //kprintf("Read Result: %s\n", readbuf);
    //result = iowriteat(blkio, 0, test_write, 512);

    //char * new_readbuf; //each address is a byte, equivalent to char
    //new_readbuf = kmalloc((size_t)_kimg_blob_end - (size_t)_kimg_blob_start);
    //new_readbuf = kmalloc(10);
    //int new_result = ioreadat(blkio, 0, new_readbuf, 512);
    //kprintf("Write Result: %s\n", new_readbuf);
    //kprintf("%d %d", result, new_result);

    //kfree(readbuf);
    //kfree(new_readbuf);

    //int sz = ioctl(blkio, IOCTL_GETBLKSZ, NULL);
    //kprintf("%d", sz);



    //KTFS Testing
    char * new_readbuf = kmalloc(512);
    int new_result = ioreadat(blkio, 512*5, new_readbuf, 512);
    kprintf("Bytes Read: %d, Read Result: %u\n", new_result, *new_readbuf);
    kfree(new_readbuf);
    

}