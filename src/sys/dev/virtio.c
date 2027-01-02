/**
 * @file virtio.c
 * @brief MMIO-based VirtIO
 */

#include "virtio.h"
#include "assert.h"
#include "console.h"
#include "error.h"

#include <stddef.h>

/// Value of magic_value in every VirtIO MMIO device ("virt" in little-endian)
#define VIRTIO_MAGIC 0x74726976

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Probes a VirtIO MMIO slot and, if a supported device is there, resets it,
 * acknowledges it and calls the attach function of its driver.
 *
 * @param mmio_base address of the slot's registers
 * @param irqno PLIC interrupt source number of the slot
 */
void virtio_attach(void * mmio_base, int irqno) {
    volatile struct virtio_mmio_regs * const regs = mmio_base;

    extern void viocons_attach (
        volatile struct virtio_mmio_regs * regs, int irqno); // viocons.c
    
    extern void vioblk_attach (
        volatile struct virtio_mmio_regs * regs, int irqno); // vioblk.c

    extern void viorng_attach (
        volatile struct virtio_mmio_regs * regs, int irqno); // viorng.c

    extern void viogpu_attach (
        volatile struct virtio_mmio_regs * regs, int irqno); // viogpu.c

    if (regs->magic_value != VIRTIO_MAGIC) {
        kprintf("%p: No virtio magic number found\n", mmio_base);
        return;
    }

    if (regs->version != 2) {
        kprintf("%p: Unexpected virtio version (found %u, expected %u)\n",
            mmio_base, (unsigned int)regs->version, 2);
        return;
    }

    if (regs->device_id == VIRTIO_ID_NONE)
        return;

    regs->status = 0; // reset
    regs->status = VIRTIO_STAT_ACKNOWLEDGE;

    switch (regs->device_id) {
    case VIRTIO_ID_CONSOLE:
        debug("%p: Found virtio console device", regs);
        viocons_attach(regs, irqno);
        break;
    case VIRTIO_ID_BLOCK:
        debug("%p: Found virtio block device", regs);
        vioblk_attach(regs, irqno);
        break;
    case VIRTIO_ID_RNG:
        debug("%p: Found virtio rng device", regs);
        viorng_attach(regs, irqno);
        break;
    case VIRTIO_ID_GPU:
        debug("%p: Found virtio gpu device", regs);
        viogpu_attach(regs, irqno);
        break;
    default:
        kprintf("%p: Unknown virtio device type %u ignored\n",
            mmio_base, (unsigned int) regs->device_id);
        return;
    }
}

/**
 * Negotiates features with a device: checks that every needed feature is
 * offered, then enables the wanted ones that are offered and sets
 * FEATURES_OK.
 *
 * @param regs device registers
 * @param enabled set to the features that were enabled
 * @param wanted features the driver would like (a superset of @p needed)
 * @param needed features the driver cannot work without
 *
 * @return 0 on success, -ENOTSUP if a needed feature is missing
 */
int virtio_negotiate_features (
    volatile struct virtio_mmio_regs * regs,
    virtio_featset_t enabled,
    const virtio_featset_t wanted,
    const virtio_featset_t needed)
{
    uint_fast32_t i;
    
    // Check if all needed features are offered

    for (i = 0; i < VIRTIO_FEATLEN; i++) {
        if (needed[i] != 0) {
            regs->device_features_sel = i;
            __sync_synchronize(); // fence o,i
            if ((regs->device_features & needed[i]) != needed[i])
                return -ENOTSUP;
        }
    }

    // All required features are available. Now request the desired ones (which
    // should be a superset of the required ones).

    for (i = 0; i < VIRTIO_FEATLEN; i++) {
        if (wanted[i] != 0) {
            regs->device_features_sel = i;
            regs->driver_features_sel = i;
            __sync_synchronize(); // fence o,i
            enabled[i] = regs->device_features & wanted[i];
            regs->driver_features = enabled[i];
            __sync_synchronize(); // fence o,o
        }
    }

    regs->status |= VIRTIO_STAT_FEATURES_OK;
    assert (regs->status & VIRTIO_STAT_FEATURES_OK);

    return 0;
}

/**
 * Tells the device where a virtqueue's rings are.
 *
 * @param regs device registers
 * @param qid queue number
 * @param len number of entries in the queue
 * @param desc_addr address of the descriptor table
 * @param used_addr address of the used ring
 * @param avail_addr address of the available ring
 */
void virtio_attach_virtq (
    volatile struct virtio_mmio_regs * regs, int qid, uint_fast16_t len,
    uint64_t desc_addr, uint64_t used_addr, uint64_t avail_addr)
{
    regs->queue_sel = qid;
    __sync_synchronize(); // fence o,o
    regs->queue_desc = desc_addr;
    regs->queue_device = used_addr;
    regs->queue_driver = avail_addr;
    regs->queue_num = len;
    __sync_synchronize(); // fence o,o
}

// The following provide weak no-op attach functions that are overridden if the
// appropriate device driver is linked in.

/**
 * Default (weak) console attach, used when no viocons driver is linked in:
 * ignores the device.
 *
 * @param regs device registers
 * @param irqno interrupt source number
 */
void __attribute__ ((weak)) viocons_attach (
    volatile struct virtio_mmio_regs * regs, int irqno)
{
    // nothing
}

/**
 * Default (weak) block device attach, used when vioblk.c is not linked in:
 * ignores the device.
 *
 * @param regs device registers
 * @param irqno interrupt source number
 */
void __attribute__ ((weak)) vioblk_attach (
    volatile struct virtio_mmio_regs * regs, int irqno)
{
    // nothing
}

/**
 * Default (weak) RNG attach, used when viorng.c is not linked in: ignores
 * the device.
 *
 * @param regs device registers
 * @param irqno interrupt source number
 */
void __attribute__ ((weak)) viorng_attach (
    volatile struct virtio_mmio_regs * regs, int irqno)
{
    // nothing
}

/**
 * Default (weak) GPU attach, used when no viogpu driver is linked in:
 * ignores the device.
 *
 * @param regs device registers
 * @param irqno interrupt source number
 */
void __attribute__ ((weak)) viogpu_attach (
    volatile struct virtio_mmio_regs * regs, int irqno)
{
    // nothing
}