// viorng.c - VirtIO rng device
// 
// Copyright (c) 2024-2025 University of Illinois
// SPDX-License-identifier: NCSA
//

#include "virtio.h"
#include "intr.h"
#include "heap.h"
#include "io.h"
#include "device.h"
#include "error.h"
#include "string.h"
#include "ioimpl.h"
#include "assert.h"
#include "conf.h"
#include "intr.h"
#include "console.h"
#include "thread.h"

// INTERNAL CONSTANT DEFINITIONS
//

#ifndef VIORNG_BUFSZ
#define VIORNG_BUFSZ 256
#endif

#ifndef VIORNG_NAME
#define VIORNG_NAME "rng"
#endif

#ifndef VIORNG_IRQ_PRIO
#define VIORNG_IRQ_PRIO 1
#endif

// INTERNAL TYPE DEFINITIONS
//

struct viorng_device {
    volatile struct virtio_mmio_regs * regs;
    int irqno;
    int instno;

    struct io io;

    struct {
        uint16_t last_used_idx;

        union {
            struct virtq_avail avail;
            char _avail_filler[VIRTQ_AVAIL_SIZE(1)];
        };

        union {
            volatile struct virtq_used used;
            char _used_filler[VIRTQ_USED_SIZE(1)];
        };

        // The first descriptor is a regular descriptor and is the one used in
        // the avail and used rings.

        struct virtq_desc desc[1];
    } vq;

    // bufcnt is the number of bytes left in buffer. The usable bytes are
    // between buf+0 and buf+bufcnt. (We read from the end of the buffer.)

    unsigned int bufcnt;
    char buf[VIORNG_BUFSZ];

    //I added this condition variable to enable the viorng to condition wait
    struct condition data_ready;
};

// INTERNAL FUNCTION DECLARATIONS
//

static int viorng_open(struct io ** ioptr, void * aux);
static void viorng_close(struct io * io);
static long viorng_read(struct io * io, void * buf, long bufsz);
static void viorng_isr(int irqno, void * aux);

// EXPORTED FUNCTION DEFINITIONS
//

// Attaches a VirtIO rng device. Declared and called directly from virtio.c.

//Inputs: virtio_mmio_regs * regs - register map to connect to viorng device
//  int irqno - interrupt request number of the viorng device
//Ouptuts: None
//Description: Initializes the virtqueue by negotiating features and setting registers
// Allocates memory for the viorng device, registers it, sets up its io interface, 
//  Also connects the viorng object to the virtqueue. 
//Side Effects: Initializes the virtqueue and the viorng device
void viorng_attach(volatile struct virtio_mmio_regs * regs, int irqno) {
    //           FIXME add additional declarations here if needed

    virtio_featset_t enabled_features, wanted_features, needed_features;
    int result;
    
    assert (regs->device_id == VIRTIO_ID_RNG);

    // Signal device that we found a driver
    regs->status |= VIRTIO_STAT_DRIVER;

    // fence o,io
    __sync_synchronize();

    virtio_featset_init(needed_features);
    virtio_featset_init(wanted_features);
    result = virtio_negotiate_features(regs,
        enabled_features, wanted_features, needed_features);

    if (result != 0) {
        kprintf("%p: virtio feature negotiation failed\n", regs);
        return;
    }

    //           FIXME Finish viorng initialization here! 

    //Create io interface for the viorng device
    static const struct iointf viorng_iointf = {
        .close = &viorng_close,
        .read = &viorng_read
    };

    //Allocate memory for the viorng device struct
    struct viorng_device * viordev;

    viordev = kcalloc(1, sizeof(struct viorng_device));

    //Set the registers and irqno of the viorng device
    viordev->regs = regs;
    viordev->irqno = irqno;

    //Connect the iointerface and the io struct in viorng
    ioinit0(&viordev->io, &viorng_iointf);

    //Set the address, length, flags, and next of the descriptor table
    viordev->vq.desc->addr = (uint64_t)viordev->buf;
    viordev->vq.desc->len = VIORNG_BUFSZ;
    viordev->vq.desc->flags = VIRTQ_DESC_F_WRITE;
    viordev->vq.desc->next = 0;

    //Initialize the bufcnt to bufsz
    viordev->bufcnt = 0;

    //Use virtio_attatch_virtq to attatch virtq_used and virtq_avail structs
    virtio_attach_virtq(regs, 0, 1, (uint64_t)viordev->vq.desc, (uint64_t)&viordev->vq.used, (uint64_t)&viordev->vq.avail);

    //Register the viorng device with the device table
    viordev->instno = register_device(VIORNG_NAME, viorng_open, viordev);

    // fence o,oi
    regs->status |= VIRTIO_STAT_DRIVER_OK;    
    //           fence o,oi
    __sync_synchronize();
}

//Inputs: struct io ** iotpr - reference to io pointer used by the device
//  void * aux - pointer to viorng device to be opened
//Ouptuts: Int, 0 if success or -ENOTSUP/-EBUSY if failure
//Description: Checks that the arguments a are valid and that viorng is not already open
//  Initializes the condition variable and ring buffer, sets up viorng interrupts
//  , enables virtqueue, and updates device referense to ioptr of viorng 
//Side Effects: Enables virtqueue, allows for viorng interrupts, performs initialization
int viorng_open(struct io ** ioptr, void * aux) {
    //Check for NULL pointers
    if(ioptr == NULL || aux == NULL){
        return -ENOTSUP;
    }

    struct viorng_device * const viordev = aux;

    //If this device is already open, don't open again
    if (iorefcnt(&viordev->io) != 0){
        return -EBUSY;
    }

    //Reset the ring buffers for the avail queue
    viordev->vq.avail.idx = 0;

    //Initialize the condition variable for the viorng device
    condition_init(&viordev->data_ready, NULL);

    //Enables the viorng device as a PLIC source
    enable_intr_source(viordev->irqno, VIORNG_IRQ_PRIO, &viorng_isr, viordev);

    //Enables the used and avail queues for use
    virtio_enable_virtq(viordev->regs, 0);

    //Provide VIORNG Device ref for system access
    *ioptr = ioaddref(&viordev->io);
    
    return 0;
}

//Inputs: struct io * io - pointer to viorng device to close
//Ouptuts: None
//Description: If inputs are valid, reset queue and virtqueue and disable virtqueue interrupts
//Side Effects: Resets the virtqueue and viorng members, disables PLIC interrupts
void viorng_close(struct io * io) {
    //Check for NULL pointers
    if(io == NULL){
        return;
    }

    //Gets the viorng device pointer from offsetof() io pointer
    struct viorng_device * const viordev = (void*)io - offsetof(struct viorng_device, io);

    //Make sure no references to the VIORNG device left
    assert(iorefcnt(io) == 0);

    //Reset the ring buffer for the avail queue
    viordev->vq.avail.idx = 0;

    //Reset the virtqueue
    virtio_reset_virtq(viordev->regs, 0);

    //Disable PLIC Interrupts for the virtqueue
    disable_intr_source(viordev->irqno);

    return;

}

//Inputs: struct io * io - A pointer to the io of a viorng to read from
//  void * buf - Buffer to write the read value to
// long bufsz - size of the buffer in bytes
//Ouptuts: Long representing number of bytes read
//Description: Reads a max of VIORNG_BUFSZ bytes from the viorng device across the virtqueue
// If the number of bytes read is small, can reuse some old ones, otherwise need to interrupt device
// A condition wait is used to wait for new data from the viorng device.
//Side Effects: Requests data from the viorng device and can exit the thread during condition wait.
long viorng_read(struct io * io, void * buf, long bufsz) {
    //Check for NULL pointers
    if(io == NULL || buf == NULL){
        return -ENOTSUP;
    }

    //Check if bufsz < 0, return if so
    if(bufsz < 0){
        return -ENOTSUP;
    }
    //If buffer size is greater than VIORNG buffer size, round down
    if(bufsz > VIORNG_BUFSZ){
        bufsz = VIORNG_BUFSZ;
    }

    //Get pointer to viorng device using io pointer and offsetof() function
    struct viorng_device * const viordev = (void*)io - offsetof(struct viorng_device, io);

    //Track number of elements read
    long read = 0;

    //If the read size is less than the remaining random numbers in viorng buf
    //Can read the extra bits from the last load into the buf

    if(bufsz < viordev->bufcnt){
        for(int i = 0; i < bufsz; i++){
            read++;
            ((char*)buf)[i] = viordev->buf[(int)viordev->bufcnt - i];
        }   
        viordev->bufcnt -= bufsz;
        //Prevents unsigned bufcnt from overflowing and becomeing large number
        if(viordev->bufcnt > VIORNG_BUFSZ){
            viordev->bufcnt = 0;
        }
    }
    else{
        //Add the buffer index into the avail ring
        viordev->vq.last_used_idx = viordev->vq.used.idx;
        viordev->vq.avail.idx += 1;
        viordev->vq.avail.ring[(viordev->vq.avail.idx)%1] = 0;

        //Indicate that the buffer is available to the device, assuming qid = virtqueue index
        virtio_notify_avail(viordev->regs, 0);

        //Disable interrupts, condition wait for new data and then restore interrupts
        int s = disable_interrupts();
        while(viordev->vq.last_used_idx == viordev->vq.used.idx || viordev->regs->interrupt_status != 0){
            condition_wait(&viordev->data_ready);
        }
        restore_interrupts(s);

            //Write bufsz random numbers from the virtqueue buffer to the provided buffer
        for(int i = 0; i < bufsz; i++){
            read++;
            ((char*)buf)[i] = viordev->buf[(int)viordev->bufcnt - i];
        }
        //Update the remaining bufcnt
        viordev->bufcnt -= bufsz;
        if(viordev->bufcnt > VIORNG_BUFSZ){
            viordev->bufcnt = 0;
        }
    }
    
    //Return number of bytes read
    return read;
}

//Inputs: int irqno - request number of interrupt signalled
//  void * aux - pointer to viorng device that interrupt originated from
//Ouptuts: None
//Description: Writes to interrupt acknowledge register and wakes up condition variable when data  ready
//Side Effects: Wakes up the condition variable for viorng and writes to the interrupt acknowledge register
void viorng_isr(int irqno, void * aux) {
    //Check for NULL pointers
    if(aux == NULL){
        return;
    }

    struct viorng_device * const viordev = aux;

    //read the interrupt status register to ensure the correct type of interrupt
    uint32_t int_stat = viordev->regs->interrupt_status;

    //We do not worry about configuration change interrupt in this MP
    //Reset the used bits in the buffer
    if(int_stat & 1){
        viordev->bufcnt = VIORNG_BUFSZ-1;
    }

    //Acknowledge that the interrupt has been serviced (bit 1 = used buffer interrupt)
    viordev->regs->interrupt_ack = 1;

    //Data is now ready for read function, wake up condition variable
    condition_broadcast(&viordev->data_ready);

    return;
}