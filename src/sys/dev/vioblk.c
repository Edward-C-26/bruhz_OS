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

    //The buffer storing the indirect descriptors
    struct virtq_desc indesc[4];

    //buffer of 16 bytes to store first part of block request
    char req_info[16];

    //buffer of 1 byte to store status of vioblk request
    char req_stat[1];

    //logical block size of the vioblk device
    uint32_t blksz;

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
        .writeat = &vioblk_writeat,
        .cntl = &vioblk_cntl
    };

    //Set the registers and irqno of the viorng device
    viobdev->regs = regs;
    viobdev->irqno = irqno;

    //Connect the iointerface and the io struct in viorng
    ioinit0(&viobdev->io, &viorng_iointf);

    //Initialize indirect descriptor table in descriptor ring
    //Has four entries that make up a vioblk request
    viobdev->vq.desc[0].addr = (uint64_t)viobdev->indesc;
    viobdev->vq.desc[0].len = sizeof(struct virtq_desc)*4;
    viobdev->vq.desc[0].flags = VIRTIO_F_INDIRECT_DESC;
    viobdev->vq.desc[0].next = 0;

    //Indirect descriptor table entry defined for request information
    //Driver can write to it, and it contains 16 bytes
    viobdev->indesc[0].addr = (uint64_t)viobdev->req_info;
    viobdev->indesc[0].len = 16;
    viobdev->indesc[0].flags = 0;
    viobdev->indesc[0].next = 1;

    //Indirect descriptor table entry defined for read buffer
    //Driver can read from it, is 512 bytes, and is not indirect
    viobdev->indesc[1].addr = NULL;
    viobdev->indesc[1].len = VIOBLK_BLK_SIZE;
    viobdev->indesc[1].flags = VIRTQ_DESC_F_WRITE;
    viobdev->indesc[1].next = 3;

    //Indirect descriptor table entry defined for write buffer
    //Driver can write to it, is 512 bytes, and is not indirect
    viobdev->indesc[2].addr = NULL;
    viobdev->indesc[2].len = VIOBLK_BLK_SIZE;
    viobdev->indesc[2].flags = 0;
    viobdev->indesc[2].next = 3;

    //Indirect descriptor table entry defined for request status
    //Driver can read from it, and it contains 1 byte
    viobdev->indesc[3].addr = (uint64_t)viobdev->req_stat;
    viobdev->indesc[3].len = 1;
    viobdev->indesc[3].flags = VIRTQ_DESC_F_WRITE;
    viobdev->indesc[3].next = 0;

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

long vioblk_readat(struct io * io, unsigned long long pos, void * buf, long bufsz){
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

    //If the read request overflows the device, truncate it to the end of device
    uint64_t total_blocks = (newpos+newsz)/viobdev->blksz;
    if(total_blocks >= viobdev->regs->config.blk.capacity){
        //If the offset is greater than device size, return an error
        if(newpos/viobdev->blksz >= viobdev->regs->config.blk.capacity){
            return -ENOTSUP;
        }
        newsz = (viobdev->regs->config.blk.capacity - newpos/viobdev->blksz)*(viobdev->blksz);
    }

    //Set request information and next: type and reserved and sector
    viobdev->req_info[0] = (uint32_t)VIRTIO_BLK_T_IN;
    viobdev->req_info[4] = (uint32_t)0;
    viobdev->req_info[8] = (uint64_t)(newpos/viobdev->blksz);
    viobdev->indesc[0].next = 1;

    //Allocate buffer to read from block device and assign its address to read buffer descriptor
    char * read_buf = kcalloc(newsz, sizeof(char));
    viobdev->indesc[1].addr = read_buf;
    viobdev->indesc[1].len = newsz;

    //Add index of indirect descriptor table buffer to avail ring
    viobdev->vq.last_used_idx = viobdev->vq.used.idx;
    viobdev->vq.avail.idx += 1;
    viobdev->vq.avail.ring[(viobdev->vq.avail.idx)%1] = 0;

    //Indicate that the buffer is available to the device, assuming qid = virtqueue index
    virtio_notify_avail(viobdev->regs, 0);

    //Disable interrupts, condition wait for new data and then restore interrupts
    int s = disable_interrupts();
    while(viobdev->vq.last_used_idx == viobdev->vq.used.idx || viobdev->regs->interrupt_status != 0){
        condition_wait(&viobdev->data_ready);
    }
    restore_interrupts(s);

    //Check if the status bit of the vioblk had an error written to it
    if(viobdev->req_stat[0] != 0){
        return -ENOTSUP;
    }

    //Find the offset from the blocks read to the buffer, copy read data to buffer
    //If vioblk read size was truncated return the truncated size
    unsigned long long offset = pos - newpos;
    if(bufsz > newsz){
        memcpy(buf, read_buf+offset, newsz);
        read = newsz;
    }
    else{
        memcpy(buf, read_buf+offset, bufsz);
        read = bufsz;
    }

    //Free read buffer and return number of bytes read
    kfree(read_buf);
    return read;
}

long vioblk_writeat(struct io * io, unsigned long long pos, const void * buf, long len){
    //Check for NULL pointers
    if(io == NULL || buf == NULL){
        return -ENOTSUP;
    }

    //Check if bufsz < 0, return if so
    if(len < 0){
        return -ENOTSUP;
    }

    //Get pointer to viorng device using io pointer and offsetof() function
    struct vioblk_device * const viobdev = (void*)io - offsetof(struct vioblk_device, io);

    //Track number of elements written
    long written = 0;

    //Adjust block memory write pos to be divisible by blksize and 
    //adjust memory write size to be divisible by blksize
    unsigned long long newpos = (pos/viobdev->blksz)*viobdev->blksz;
    long newsz = (pos-newpos) + len;
    if(newsz%viobdev->blksz != 0){
        newsz = ((newsz/viobdev->blksz)+1) * viobdev->blksz;
    }

    //If the write request overflows the device, truncate it to the end of device
    uint64_t total_blocks = (newpos+newsz)/viobdev->blksz;
    if(total_blocks >= viobdev->regs->config.blk.capacity){
        //If the offset is greater than device size, return an error
        if(newpos/viobdev->blksz >= viobdev->regs->config.blk.capacity){
            return -ENOTSUP;
        }
        newsz = (viobdev->regs->config.blk.capacity - newpos/viobdev->blksz)*(viobdev->blksz);
    }

    //Set request information and next: type and reserved and sector
    viobdev->req_info[0] = (uint32_t)VIRTIO_BLK_T_OUT;
    viobdev->req_info[4] = (uint32_t)0;
    viobdev->req_info[8] = (uint64_t)(newpos/viobdev->blksz);
    viobdev->indesc[0].next = 2;

    //Allocate buffer to write to block device and assign its address to write buffer descriptor
    char * wr_buf = kcalloc(newsz, sizeof(char));
    viobdev->indesc[2].addr = wr_buf;
    viobdev->indesc[2].len = newsz;

    //Find the offset from the blocks written to the buffer, copy buffer data to write buffer
    //If vioblk read size was truncated return the truncated size
    unsigned long long offset = pos - newpos;
    if(len > newsz){
        memcpy(wr_buf+offset, buf, newsz);
        written = newsz;
    }
    else{
        memcpy(wr_buf+offset, buf, len);
        written = len;
    }

    //Add index of indirect descriptor table buffer to avail ring
    viobdev->vq.last_used_idx = viobdev->vq.used.idx;
    viobdev->vq.avail.idx += 1;
    viobdev->vq.avail.ring[(viobdev->vq.avail.idx)%1] = 0;

    //Indicate that the buffer is available to the device, assuming qid = virtqueue index
    virtio_notify_avail(viobdev->regs, 0);

    //Disable interrupts, condition wait for new data and then restore interrupts
    int s = disable_interrupts();
    while(viobdev->vq.last_used_idx == viobdev->vq.used.idx || viobdev->regs->interrupt_status != 0){
        condition_wait(&viobdev->data_ready);
    }
    restore_interrupts(s);

    //Check if the status bit of the vioblk had an error written to it
    if(viobdev->req_stat[0] != 0){
        return -ENOTSUP;
    }

    //Free write buffer and return number of bytes written
    kfree(wr_buf);
    return written;
}

int vioblk_cntl(struct io * io, int cmd, void * arg){
    //Check for NULL pointer
    if(io == NULL) {
        return -ENOTSUP;
      }

    //Get pointer to viorng device using io pointer and offsetof() function
    struct vioblk_device * const viobdev = (void*)io - offsetof(struct vioblk_device, io);

    //If cmd is getblksz, return the block size in bytes
    //If cmd is getend, return the size of the block device in bytes
    //If any other cmd, return an error code
    switch(cmd) {
        case IOCTL_GETBLKSZ:
          return viobdev->regs->config.blk.blk_size;
          break;
        case IOCTL_GETEND:
          return viobdev->regs->config.blk.capacity*viobdev->regs->config.blk.blk_size;
          break;
        default:
          return -ENOTSUP;
          break;
        }
        return -ENOTSUP;
}

void vioblk_isr(int srcno, void * aux){
    //Check for NULL pointers
    if(aux == NULL){
        return;
    }

    struct vioblk_device * const viobdev = aux;

    //Acknowledge that the interrupt has been serviced (bit 1 = used buffer interrupt)
    viobdev->regs->interrupt_ack = 1;

    //Data is now ready for read function, wake up condition variable
    condition_broadcast(&viobdev->data_ready);

    return;
}


