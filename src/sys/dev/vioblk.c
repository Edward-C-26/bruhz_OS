// vioblk.c - VirtIO serial port (console)
// 
// Copyright (c) 2024-2025 University of Illinois
// SPDX-License-identifier: NCSA
//

#ifdef VIOBLK_TRACE
#define TRACE
#endif

#ifdef VIOBLK_DEBUG
#define DEBUG
#endif

#include "virtio.h"
#include "intr.h"
#include "assert.h"
#include "heap.h"
#include "io.h"
#include "device.h"
#include "thread.h"
#include "error.h"
#include "string.h"
#include "assert.h"
#include "ioimpl.h"
#include "io.h"
#include "conf.h"

#include <limits.h>

// COMPILE-TIME PARAMETERS
//

//MP3.1: block device always works in 512 byte blocks even if block size set differently
#ifndef VIOBLK_BLK_SIZE
#define VIOBLK_BLK_SIZE 512
#endif

#ifndef VIOBLK_INTR_PRIO
#define VIOBLK_INTR_PRIO 1
#endif

#ifndef VIOBLK_NAME
#define VIOBLK_NAME "vioblk"
#endif

// INTERNAL CONSTANT DEFINITIONS
//

// VirtIO block device feature bits (number, *not* mask)

#define VIRTIO_BLK_F_SIZE_MAX       1
#define VIRTIO_BLK_F_SEG_MAX        2
#define VIRTIO_BLK_F_GEOMETRY       4
#define VIRTIO_BLK_F_RO             5
#define VIRTIO_BLK_F_BLK_SIZE       6
#define VIRTIO_BLK_F_FLUSH          9
#define VIRTIO_BLK_F_TOPOLOGY       10
#define VIRTIO_BLK_F_CONFIG_WCE     11
#define VIRTIO_BLK_F_MQ             12
#define VIRTIO_BLK_F_DISCARD        13
#define VIRTIO_BLK_F_WRITE_ZEROES   14

//MP3.1: Request types for the virtio block request struct
#define VIRTIO_BLK_T_IN             0
#define VIRTIO_BLK_T_OUT            1
#define VIRTIO_BLK_T_FLUSH          4
#define VIRTIO_BLK_T_GET_ID         8
#define VIRTIO_BLK_T_GET_LIFETIME   10
#define VIRTIO_BLK_T_DISCARD        11
#define VIRTIO_BLK_T_WRITE_ZEROES   13
#define VIRTIO_BLK_T_SECURE_ERASE   14


//MP3.1: INTERNAL TYPE DEFINTITIONS
//Create a struct for the vio block device, contains mmio regs, interupt request number
//instance number, io, 
struct vioblk_device {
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

    //logical block size of the vioblk device
    uint32_t blksz;

    //buffers of 512 bytes for each read or write to block device
    char read_buf[VIOBLK_BLK_SIZE];
    char write_buf[VIOBLK_BLK_SIZE];

    //I added this condition variable to enable the vioblk driver to condition wait
    struct condition data_ready;

    //I added a lock so that only one driver in all threads can access the device at once
    struct lock using_lock;
};

//MP3.1: this struct is passed to the virtqueue by the driver
struct virtio_blk_req{
    uint32_t type;      //Request type
    uint32_t reserved;
    uint64_t sector;    //Offset to be multiplied by 512 to determine where reads and writes occur
    uint8_t data[VIOBLK_BLK_SIZE];
    uint8_t status;
};

// INTERNAL FUNCTION DECLARATIONS
//

static int vioblk_open(struct io ** ioptr, void * aux);
static void vioblk_close(struct io * io);

static long vioblk_readat (
    struct io * io,
    unsigned long long pos,
    void * buf,
    long bufsz);

static long vioblk_writeat (
    struct io * io,
    unsigned long long pos,
    const void * buf,
    long len);

static int vioblk_cntl (
    struct io * io, int cmd, void * arg);

static void vioblk_isr(int srcno, void * aux);

// EXPORTED FUNCTION DEFINITIONS
//

// Attaches a VirtIO block device. Declared and called directly from virtio.c.

void vioblk_attach(volatile struct virtio_mmio_regs * regs, int irqno) {

    // Negotiate features. We need:
    //  - VIRTIO_F_RING_RESET and
    //  - VIRTIO_F_INDIRECT_DESC
    // We want:
    //  - VIRTIO_BLK_F_BLK_SIZE and
    //  - VIRTIO_BLK_F_TOPOLOGY.
    
    //MP 3.1: Defined variables for features and result of feature negotiation
    virtio_featset_t enabled_features, wanted_features, needed_features;
    int result;

    //MP 3.1: Signal device that we found a driver
    regs->status |= VIRTIO_STAT_DRIVER;

    // fence o,io
    __sync_synchronize();

    virtio_featset_init(needed_features);
    virtio_featset_add(needed_features, VIRTIO_F_RING_RESET);
    virtio_featset_add(needed_features, VIRTIO_F_INDIRECT_DESC);
    virtio_featset_init(wanted_features);
    virtio_featset_add(wanted_features, VIRTIO_BLK_F_BLK_SIZE);
    virtio_featset_add(wanted_features, VIRTIO_BLK_F_TOPOLOGY);
    result = virtio_negotiate_features(regs,
        enabled_features, wanted_features, needed_features);

    if (result != 0) {
        kprintf("%p: virtio feature negotiation failed\n", regs);
        return;
    }

    //MP 3.1: Create a vioblk struct and allocate memory for it
    struct vioblk_device * viobdev;
    viobdev = kcalloc(1, sizeof(struct vioblk_device));

    // If the device provides a block size, use it. Otherwise, use 512.
    //MP 3.1: changed blksz to viobdev->blksz
    if (virtio_featset_test(enabled_features, VIRTIO_BLK_F_BLK_SIZE))
        viobdev->blksz = regs->config.blk.blk_size;
    else
        viobdev->blksz = 512;

    // blksz must be a power of two
    assert(((viobdev->blksz - 1) & viobdev->blksz) == 0);

    // FIX ME
    //Create io interface for the vioblk device
    static const struct iointf viorng_iointf = {
        .close = &vioblk_close,
        .readat = &vioblk_readat,
        .readat = &vioblk_writeat,
        .cntl = &vioblk_cntl
    };

    //Set the registers and irqno of the viorng device
    viobdev->regs = regs;
    viobdev->irqno = irqno;

    //Connect the iointerface and the io struct in viorng
    ioinit0(&viobdev->io, &viorng_iointf);

    //Descriptor table defined for read buffer
    //Driver can read from it, is 512 bytes, and is not indirect
    viobdev->vq.desc[0].addr = (uint64_t)viobdev->read_buf;
    viobdev->vq.desc[0].len = VIOBLK_BLK_SIZE;
    viobdev->vq.desc[0].flags = VIRTQ_DESC_F_WRITE;
    viobdev->vq.desc[0].next = 0;

    //Descriptor table defined for write buffer
    //Driver can write to it, is 512 bytes, and is not indirect
    viobdev->vq.desc[1].addr = (uint64_t)viobdev->write_buf;
    viobdev->vq.desc[1].len = VIOBLK_BLK_SIZE;
    viobdev->vq.desc[1].flags = 0;
    viobdev->vq.desc[1].next = 0;

    //Use virtio_attatch_virtq to attatch virtq_used and virtq_avail structs
    virtio_attach_virtq(regs, 0, 1, (uint64_t)viobdev->vq.desc, (uint64_t)&viobdev->vq.used, (uint64_t)&viobdev->vq.avail);

    //Register the vioblk device with the device table
    viobdev->instno = register_device(VIOBLK_NAME, vioblk_open, viobdev);

    //Signal that driver is attatched and ready to open
    regs->status |= VIRTIO_STAT_DRIVER_OK;

    //           fence o,oi
    __sync_synchronize();

}

int vioblk_open(struct io ** ioptr, void * aux) {
    //Check for NULL pointers
    if(ioptr == NULL || aux == NULL){
        return -ENOTSUP;
    }

    struct vioblk_device * const viobdev = aux;

    //If this device is already open, don't open again
    if (iorefcnt(&viobdev->io) != 0){
        return -EBUSY;
    }

    //Reset the ring buffers for the avail queue
    viobdev->vq.avail.idx = 0;

    //Initialize the condition variable and lock for the vioblk device
    condition_init(&viobdev->data_ready, NULL);
    lock_init(&viobdev->using_lock);

    //Enables the vioblk device as a PLIC source
    enable_intr_source(viobdev->irqno, VIOBLK_INTR_PRIO, &vioblk_isr, viobdev);

    //Enables the used and avail queues for use
    virtio_enable_virtq(viobdev->regs, 0);

    //Provide VIOBLK Device ref for system access 
    *ioptr = ioaddref(&viobdev->io);
    
    return 0;
}

void vioblk_close(struct io * io) {
    //Check for NULL pointers
    if(io == NULL){
        return;
    }

    //Gets the viorng device pointer from offsetof() io pointer
    struct vioblk_device * const viobdev = (void*)io - offsetof(struct vioblk_device, io);

    //Make sure no references to the VIOBLK device left
    assert(iorefcnt(io) == 0);

    //Reset the ring buffer for the avail queue
    viobdev->vq.avail.idx = 0;

    //Reset the virtqueue
    virtio_reset_virtq(viobdev->regs, 0);

    //Disable PLIC Interrupts for the virtqueue
    disable_intr_source(viobdev->irqno);

    return;

}

long vioblk_readat (struct io * io, unsigned long long pos, void * buf, long bufsz){
    //Check for NULL pointers
    if(io == NULL || buf == NULL){
        return -ENOTSUP;
    }

    //Check if bufsz < 0, return if so
    if(bufsz < 0){
        return -ENOTSUP;
    }

    //Get pointer to viorng device using io pointer and offsetof() function
    struct vioblk_device * const viobdev = (void*)io - offsetof(struct vioblk_device, io);

    //Track number of elements read
    long read = 0;

    //Adjust block memory access pos to be divisible by blksize and 
    //adjust memory access size to be divisible by blksize
    unsigned long long newpos = (pos/viobdev->blksz)*viobdev->blksz;
    long newsz = (pos-newpos) + bufsz;
    if(newsz%viobdev->blksz != 0){
        newsz = ((newsz/viobdev->blksz)+1) * viobdev->blksz;
    }

    //Request newsz/viobdev->blksz blocks from memory and transcribe each to buf
    for(int i = 0; i < newsz/viobdev->blksz; i++){
        
    }


}
