/**
 * @file vioblk.c
 * @brief VirtIO block device driver
 */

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

#ifndef VIOBLK_BLK_SIZE
/// VirtIO sectors are always 512 bytes, even if the device's block size differs
#define VIOBLK_BLK_SIZE 512
#endif

#ifndef VIOBLK_INTR_PRIO
/// PLIC priority of the vioblk interrupt
#define VIOBLK_INTR_PRIO 1
#endif

#ifndef VIOBLK_NAME
/// Name the device is registered under
#define VIOBLK_NAME "vioblk"
#endif

// INTERNAL CONSTANT DEFINITIONS
//

// VirtIO block device feature bits (number, *not* mask)

#define VIRTIO_BLK_F_SIZE_MAX       1   ///< device has a maximum segment size
#define VIRTIO_BLK_F_SEG_MAX        2   ///< device has a maximum segment count
#define VIRTIO_BLK_F_GEOMETRY       4   ///< device reports its disk geometry
#define VIRTIO_BLK_F_RO             5   ///< device is read-only
#define VIRTIO_BLK_F_BLK_SIZE       6   ///< device reports its block size
#define VIRTIO_BLK_F_FLUSH          9   ///< device supports the flush command
#define VIRTIO_BLK_F_TOPOLOGY       10  ///< device reports its topology
#define VIRTIO_BLK_F_CONFIG_WCE     11  ///< writeback cache mode can be set
#define VIRTIO_BLK_F_MQ             12  ///< device has several queues
#define VIRTIO_BLK_F_DISCARD        13  ///< device supports discard
#define VIRTIO_BLK_F_WRITE_ZEROES   14  ///< device supports write zeroes

// Request types for the virtio block request struct

#define VIRTIO_BLK_T_IN             0   ///< read sectors
#define VIRTIO_BLK_T_OUT            1   ///< write sectors
#define VIRTIO_BLK_T_FLUSH          4   ///< flush the write cache
#define VIRTIO_BLK_T_GET_ID         8   ///< read the device id string
#define VIRTIO_BLK_T_GET_LIFETIME   10  ///< read device lifetime information
#define VIRTIO_BLK_T_DISCARD        11  ///< discard sectors
#define VIRTIO_BLK_T_WRITE_ZEROES   13  ///< write zeroes to sectors
#define VIRTIO_BLK_T_SECURE_ERASE   14  ///< securely erase sectors


// INTERNAL TYPE DEFINITIONS
//

/**
 * @brief A VirtIO block device. Each request is one indirect descriptor
 * pointing to a three-entry table: request header, data buffer, status byte.
 */
struct vioblk_device {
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

        struct virtq_desc desc[1];  ///< points to the indirect table indesc
    } vq;   ///< virtqueue 0

    struct virtq_desc indesc[3];    ///< indirect descriptors: header, data, status

    /** @brief Request header read by the device */
    struct {
        uint32_t type;      ///< VIRTIO_BLK_T_IN or VIRTIO_BLK_T_OUT
        uint32_t reserved;  ///< must be zero
        uint64_t sector;    ///< first 512-byte sector of the request
    }req_info;  ///< header of the request in flight

    uint8_t req_stat[1];    ///< status byte the device writes (0 = OK)

    uint32_t blksz;         ///< logical block size of the device

    struct condition data_ready;    ///< broadcast by the ISR when a request completes

    //I added a lock so that only one driver in all threads can access the device at once
    //struct lock using_lock;
};

/**
 * @brief Layout of a whole VirtIO block request, as the specification gives
 * it (the driver sends the parts through separate descriptors instead).
 */
struct virtio_blk_req{
    uint32_t type;      ///< Request type (VIRTIO_BLK_T_*)
    uint32_t reserved;  ///< must be zero
    uint64_t sector;    ///< Offset to be multiplied by 512 to determine where reads and writes occur
    uint8_t data[VIOBLK_BLK_SIZE];  ///< data read or written
    uint8_t status;     ///< written by the device: 0 on success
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

/**
 * Allocates a vioblk device struct in memory and initializes its member variables.
 * Negotiates features of vioblk device and sets the block size
 * Initializes io interface for vioblk device
 * Sets up the structure of the indirect descriptor table for vioblk requests
 * Attaches virtqueue and registers device with device table
 *
 * @param regs memory mapped registers to be used for the vioblk device
 * @param irqno interrupt request number for the vioblk device
 *
 * @note Side effects: Creates a new vioblk struct and registers it with the device table
 */
void vioblk_attach(volatile struct virtio_mmio_regs * regs, int irqno) {

    // Negotiate features. We need:
    //  - VIRTIO_F_RING_RESET and
    //  - VIRTIO_F_INDIRECT_DESC
    // We want:
    //  - VIRTIO_BLK_F_BLK_SIZE and
    //  - VIRTIO_BLK_F_TOPOLOGY.

    //Check for null pointer to registers and return if found
    if(regs == NULL){
        return;
    }
    
    //Variables for features and result of feature negotiation
    virtio_featset_t enabled_features, wanted_features, needed_features;
    int result;

    //Signal device that we found a driver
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

    //Create a vioblk struct and allocate memory for it
    struct vioblk_device * viobdev;
    viobdev = kcalloc(1, sizeof(struct vioblk_device));

    // If the device provides a block size, use it. Otherwise, use 512.
    if (virtio_featset_test(enabled_features, VIRTIO_BLK_F_BLK_SIZE))
        viobdev->blksz = regs->config.blk.blk_size;
    else
        viobdev->blksz = 512;

    // blksz must be a power of two
    assert(((viobdev->blksz - 1) & viobdev->blksz) == 0);

    // FIX ME
    //Create io interface for the vioblk device
    static const struct iointf vioblk_iointf = {
        .close = &vioblk_close,
        .readat = &vioblk_readat,
        .writeat = &vioblk_writeat,
        .cntl = &vioblk_cntl
    };

    //Set the registers and irqno of the vioblk device
    viobdev->regs = regs;
    viobdev->irqno = irqno;

    //Connect the iointerface and the io struct in vioblk
    ioinit0(&viobdev->io, &vioblk_iointf);

    //Initialize indirect descriptor table in descriptor ring
    //Has four entries that make up a vioblk request
    viobdev->vq.desc[0].addr = (uint64_t)viobdev->indesc;
    viobdev->vq.desc[0].len = sizeof(struct virtq_desc)*4;
    viobdev->vq.desc[0].flags = VIRTIO_F_INDIRECT_DESC;
    viobdev->vq.desc[0].next = 0;

    //Indirect descriptor table entry defined for request information
    //Driver can write to it, and it contains 16 bytes
    viobdev->indesc[0].addr = (uint64_t)&viobdev->req_info;
    viobdev->indesc[0].len = 16;
    viobdev->indesc[0].flags = VIRTQ_DESC_F_NEXT;
    viobdev->indesc[0].next = 1;

    //Indirect descriptor table entry defined for read buffer
    //Driver can read from it, is 512 bytes, and is not indirect
    viobdev->indesc[1].addr = (uint64_t)NULL;
    viobdev->indesc[1].len = VIOBLK_BLK_SIZE;
    viobdev->indesc[1].flags = VIRTQ_DESC_F_WRITE | VIRTQ_DESC_F_NEXT;
    viobdev->indesc[1].next = 2;

   //Indirect descriptor table entry defined for request status
    //Driver can read from it, and it contains 1 byte
    viobdev->indesc[2].addr = (uint64_t)viobdev->req_stat;
    viobdev->indesc[2].len = 1;
    viobdev->indesc[2].flags = VIRTQ_DESC_F_WRITE;
    viobdev->indesc[2].next = 0;


    //Use virtio_attatch_virtq to attatch virtq_used and virtq_avail structs
    virtio_attach_virtq(regs, 0, 1, (uint64_t)viobdev->vq.desc, (uint64_t)&viobdev->vq.used, (uint64_t)&viobdev->vq.avail);

    //Register the vioblk device with the device table
    viobdev->instno = register_device(VIOBLK_NAME, vioblk_open, viobdev);

    //Signal that driver is attatched and ready to open
    regs->status |= VIRTIO_STAT_DRIVER_OK;

    //           fence o,oi
    __sync_synchronize();

}

/**
 * Checks if the vioblk device is busy and returns error if so
 * Sets up ring buffer, condition var, lock, virtqueue, and enables vioblk on PLIC
 * Places a pointer to the bioblk io in *ioptr
 *
 * @param ioptr reference for io pointer to opened vioblk block device
 * @param aux pointer to vioblk device to open
 *
 * @return 0 if succesful or an error code in unsuccesful
 *
 * @note Side effects: Disables interrupts and puts thread to sleep while waiting for
 *       read data from device. Overwrites data in buf.
 */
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
    //lock_init(&viobdev->using_lock);

    //Enables the vioblk device as a PLIC source
    enable_intr_source(viobdev->irqno, VIOBLK_INTR_PRIO, &vioblk_isr, viobdev);

    //Enables the used and avail queues for use
    virtio_enable_virtq(viobdev->regs, 0);

    //Provide VIOBLK Device ref for system access 
    *ioptr = ioaddref(&viobdev->io);
    
    return 0;
}

/**
 * Checks if there are any references to the vioblk device
 * If not, resets the ring buffer, virtqueue, and disables vioblk on the PLIC
 *
 * @param io io pointer to vioblk block device
 *
 * @note Side effects: Closes the vioblk device with the io pointer passed to the function
 */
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

/**
 * Reads the blocks containing the bytes requested from memory.
 * Adjusts the read to be block aligned and within the device capacity.
 * Copies the requested data from the read blocks to the buffer
 * Returns the number of bytes read from the device.
 *
 * @param io io pointer to vioblk block device
 * @param pos starting position of read in vioblk device (in bytes)
 * @param buf pointer to buffer to fill with read data
 * @param bufsz number of bytes to read from vioblk device into buffer
 *
 * @return Number of bytes read or an error code
 *
 * @note Side effects: Disables interrupts and puts thread to sleep while waiting for
 *       read data from device. Overwrites data in buf.
 */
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
    long cutsz = bufsz;
    if(newsz%viobdev->blksz != 0){
        newsz = ((newsz/viobdev->blksz)+1) * viobdev->blksz;
    }

    //If the read request overflows the device, truncate it to the end of device
    uint64_t total_blocks = (newpos+newsz)/viobdev->blksz;
    if(total_blocks >= viobdev->regs->config.blk.capacity){
        //If the offset is greater than device size, return an error
        if(newpos/viobdev->blksz >= viobdev->regs->config.blk.capacity){
            //DEBUG: kprintf("%d, %d", viobdev->regs->config.blk.capacity, newpos/viobdev->blksz);
            return -ENOTSUP;
        }
        newsz = (viobdev->regs->config.blk.capacity - newpos/viobdev->blksz)*(viobdev->blksz);
        cutsz = (viobdev->regs->config.blk.capacity)*(viobdev->blksz) - pos;
    }

    //Set request information and next: type and reserved and sector
    viobdev->req_info.type = (uint32_t)VIRTIO_BLK_T_IN;
    viobdev->req_info.sector = (uint64_t)(newpos/viobdev->blksz);

    //Allocate buffer to read from block device and assign its address to read buffer descriptor
    char * read_buf = kmalloc(newsz*sizeof(char));
    viobdev->indesc[1].addr = (uint64_t)read_buf;
    viobdev->indesc[1].len = (uint32_t)newsz;
    viobdev->indesc[1].flags = (uint16_t)(VIRTQ_DESC_F_NEXT | VIRTQ_DESC_F_WRITE);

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
    int offset = pos - newpos;
    if(bufsz > cutsz){
        memcpy(buf, read_buf+offset, cutsz);
        read = cutsz;
    }
    else{
        memcpy(buf, read_buf+offset, bufsz);
        read = bufsz;
    }

    //Free read buffer and return number of bytes read
    kfree(read_buf);
    return read;
}

/**
 * Writes the requested bytes to the corrsponding location in the block device
 * Adjusts the write to be block aligned and within the device capacity.
 * Reads the blocks that will be written to and modifies the necessary bytes.
 * Copies the requested data from the buffer to the blocks and writes these blocks.
 * Returns the number of bytes written to the device.
 *
 * @param io io pointer to vioblk block device
 * @param pos starting position of write in vioblk device (in bytes)
 * @param buf pointer to buffer cointaining data to write
 * @param len number of bytes to write from buffer to block device
 *
 * @return Number of bytes written or an error code
 *
 * @note Side effects: Disables interrupts and puts thread to sleep while waiting for
 *       write data from device. Overwrites data in block device.
 */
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
    long cutsz = len;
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
        cutsz = (viobdev->regs->config.blk.capacity)*(viobdev->blksz) - pos;
    }

    //Create buffer containing blocks to be modified, 
    //read blocks from memory to get their initial state and return an error if failed
    char * wr_buf = kmalloc(newsz*sizeof(char));
    int rd_res = vioblk_readat(io, newpos, wr_buf, newsz);
    if(rd_res != newsz){
        return -ENOTSUP;
    }

    //Find the offset from the blocks written to the buffer, copy buffer data to write buffer
    //If vioblk read size was truncated return the truncated size
    unsigned long long offset = pos - newpos;
    if(len > cutsz){
        memcpy(wr_buf+offset, buf, cutsz);
        written = cutsz;
    }
    else{
        memcpy(wr_buf+offset, buf, len);
        written = len;
    }

    //Set request information and next: type and reserved and sector
    viobdev->req_info.type = VIRTIO_BLK_T_OUT;
    viobdev->req_info.sector = (newpos/viobdev->blksz);

    //Allocate buffer to write to block device and assign its address to write buffer descriptor
    viobdev->indesc[1].addr = (uint64_t)wr_buf;
    viobdev->indesc[1].len = newsz;
    viobdev->indesc[1].flags = VIRTQ_DESC_F_NEXT;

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

/**
 * If cmd = GETBLKSZ, return the block size, if cmd = GETEND return the capacity
 * Return an error code for all other cases
 *
 * @param io io pointer to vioblk block device
 * @param cmd command that determines what the function should return
 * @param arg optional argument to the command (unused for implemented commands)
 *
 * @return block size in bytes, capacity in bytes, or an error code if invalid command
 */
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

/**
 * Writes to vioblk device registers to acknowledge interrupt
 * Wakes up readat/writeat functions waiting for data_ready by broadcasting it
 *
 * @param srcno source number of device that raised interrupt
 * @param aux pointer to vioblk device that raised interrupt
 *
 * @note Side effects: Broadcasts data_ready and wakes up threads waiting on it
 */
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


