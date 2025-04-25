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

#define VIRTIO_MMIO_STEP (VIRTIO1_MMIO_BASE-VIRTIO0_MMIO_BASE)
extern char _kimg_end[]; 

void main(void) {
    struct io *blkio;
    //struct io *termio;
    struct io *trekio;
    int result;
    int i;

    console_init();
    devmgr_init();
    intrmgr_init();

    memory_init();

    thrmgr_init();
    procmgr_init();

    //heap_init(_kimg_end, UMEM_START); 
    uart_attach((void*)UART0_MMIO_BASE, UART0_INTR_SRCNO+0);
    uart_attach((void*)UART1_MMIO_BASE, UART0_INTR_SRCNO+1);
    rtc_attach((void*)RTC_MMIO_BASE);
    
    for (i = 0; i < 8; i++) {
        virtio_attach ((void*)VIRTIO0_MMIO_BASE + i*VIRTIO_MMIO_STEP, VIRTIO0_INTR_SRCNO + i);
    }

    result = open_device("vioblk", 0, &blkio);
    result = 1;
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

    // result = open_device("uart", 1, &termio);
    // if (result < 0) {
    //     kprintf("Error: %d\n", result);
    //     panic("Failed to open UART\n");
    // }

    
    result = fsopen("stest.elf", &trekio);
    if (result < 0 || trekio == NULL) {
        kprintf("Error: %d\n", result);
        panic("Failed to open trek\n");
    }

    char *dummy_argv[] = {"trek", NULL};
    int dummy_argc = 1;

    result = process_exec(trekio, dummy_argc, dummy_argv);
    // shouldn't return
    kprintf("process_exec failed with error: %d\n", result);
    ioclose(trekio);
    panic("process_exec failed");
}
