/**
 * @file viorng.c
 * @brief VirtIO rng device
 */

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
/// Bytes of random data fetched from the device at a time
#define VIORNG_BUFSZ 256
#endif

#ifndef VIORNG_NAME
/// Name the device is registered under
#define VIORNG_NAME "rng"
#endif

#ifndef VIORNG_IRQ_PRIO
/// PLIC priority of the viorng interrupt
#define VIORNG_IRQ_PRIO 1
#endif

// INTERNAL TYPE DEFINITIONS
//

/** @brief A VirtIO entropy device (random number generator) */
struct viorng_device {
    volatile struct virtio_mmio_regs * regs;    ///< MMIO registers
    int irqno;      ///< PLIC interrupt source number
    int instno;     ///< instance number from register_device()

    struct io io;   ///< I/O endpoint; a reference count of 0 means closed

    /** @brief The single-entry virtqueue */
    struct {
        uint16_t last_used_idx; ///< used.idx when the last request was sent

        union {
            struct virtq_avail avail;   ///< available ring
            char _avail_filler[VIRTQ_AVAIL_SIZE(1)]; ///< room for a one-entry ring
        };

        union {
            volatile struct virtq_used used;    ///< used ring
            char _used_filler[VIRTQ_USED_SIZE(1)];   ///< room for a one-entry ring
        };

        // The first descriptor is a regular descriptor and is the one used in
        // the avail and used rings.

        struct virtq_desc desc[1];  ///< descriptor pointing to buf
    } vq;   ///< virtqueue 0

    // bufcnt is the number of bytes left in buffer. The usable bytes are
    // between buf+0 and buf+bufcnt. (We read from the end of the buffer.)

    unsigned int bufcnt;        ///< random bytes left in buf
    char buf[VIORNG_BUFSZ];     ///< random bytes from the device

    struct condition data_ready;    ///< broadcast by the ISR when the device fills buf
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

/**
 * Initializes the virtqueue by negotiating features and setting registers
 * Allocates memory for the viorng device, registers it, sets up its io interface,
 * Also connects the viorng object to the virtqueue.
 *
 * @param regs register map to connect to viorng device
 * @param irqno interrupt request number of the viorng device
 *
 * @note Side effects: Initializes the virtqueue and the viorng device
 */
void viorng_attach(volatile struct virtio_mmio_regs * regs, int irqno) {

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

/**
 * Checks that the arguments a are valid and that viorng is not already open
 * Initializes the condition variable and ring buffer, sets up viorng interrupts
 * , enables virtqueue, and updates device referense to ioptr of viorng
 *
 * @param ioptr reference to io pointer used by the device
 * @param aux pointer to viorng device to be opened
 *
 * @return Int, 0 if success or -ENOTSUP/-EBUSY if failure
 *
 * @note Side effects: Enables virtqueue, allows for viorng interrupts, performs initialization
 */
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

/**
 * If inputs are valid, reset queue and virtqueue and disable virtqueue interrupts
 *
 * @param io pointer to viorng device to close
 *
 * @note Side effects: Resets the virtqueue and viorng members, disables PLIC interrupts
 */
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

/**
 * Reads a max of VIORNG_BUFSZ bytes from the viorng device across the virtqueue
 * If the number of bytes read is small, can reuse some old ones, otherwise need to interrupt device
 * A condition wait is used to wait for new data from the viorng device.
 *
 * @param io A pointer to the io of a viorng to read from
 * @param buf Buffer to write the read value to
 * @param bufsz size of the buffer in bytes
 *
 * @return Long representing number of bytes read
 *
 * @note Side effects: Requests data from the viorng device and can exit the thread during condition wait.
 */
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

/**
 * Writes to interrupt acknowledge register and wakes up condition variable when data  ready
 *
 * @param irqno request number of interrupt signalled
 * @param aux pointer to viorng device that interrupt originated from
 *
 * @note Side effects: Wakes up the condition variable for viorng and writes to the interrupt acknowledge register
 */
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