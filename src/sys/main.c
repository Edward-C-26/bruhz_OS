/**
 * @file main.c
 * @brief Kernel entry point: initialize devices, mount KTFS and start the shell
 */

#include "conf.h"
//#include "heap.h"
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
#include "memory.h"
#include "process.h"

/// Distance between the register blocks of consecutive VirtIO MMIO slots
#define VIRTIO_MMIO_STEP (VIRTIO1_MMIO_BASE-VIRTIO0_MMIO_BASE)
extern char _kimg_end[]; ///< end of the kernel image (kernel.ld)

/**
 * Kernel entry point, called from start.s. Initializes the kernel managers,
 * attaches the devices, mounts KTFS from the first vioblk device and execs
 * /shell.elf as the first user program. Panics if any of these fails.
 */
void main(void) {
    struct io *blkio;
    //struct io *termio;
    struct io *trekio;
    int result;
    int i;

    console_init();
    devmgr_init();
    intrmgr_init();
    thrmgr_init();
    memory_init();
    procmgr_init();

    //heap_init(_kimg_end, UMEM_START); 
    uart_attach((void*)UART0_MMIO_BASE, UART0_INTR_SRCNO+0);
    uart_attach((void*)UART1_MMIO_BASE, UART0_INTR_SRCNO+1);
    uart_attach((void*)UART_MMIO_BASE(2), UART0_INTR_SRCNO+2);
    rtc_attach((void*)RTC_MMIO_BASE);
    
    for (i = 0; i < 8; i++) {
        virtio_attach ((void*)VIRTIO0_MMIO_BASE + i*VIRTIO_MMIO_STEP, VIRTIO0_INTR_SRCNO + i);
    }
    enable_interrupts();

    result = open_device("vioblk", 0, &blkio);
    if (result < 0) {
        kprintf("Error: %d\n", result);
        panic("Failed to open vioblk\n");
    }


    result = fsmount(blkio);
    if (result < 0) {
        kprintf("Error: %d\n", result);
        ioclose(blkio);
        panic("Failed to mount filesystem\n");
    }

    
    result = fsopen("/shell.elf", &trekio);
    if (result < 0 || trekio == NULL) {
        kprintf("Error: %d\n", result);
        panic("Failed to open /shell.elf\n");
    }

    


    result = process_exec(trekio, 0, NULL);
    
}
