/**
 * @file rtc.c
 * @brief Goldfish RTC driver
 */

#ifdef RTC_TRACE
#define TRACE
#endif

#ifdef RTC_DEBUG
#define DEBUG
#endif

#include "conf.h"
#include "assert.h"
#include "rtc.h"
#include "device.h"
#include "ioimpl.h"
#include "console.h"
#include "string.h"
#include "heap.h"

#include "error.h"

#include <stdint.h>

// INTERNAL TYPE DEFINITIONS
// 

/** @brief Goldfish RTC registers: time in nanoseconds, read low word first */
struct rtc_regs {
  uint32_t time_low;    ///< low 32 bits (reading it latches time_high)
  uint32_t time_high;   ///< high 32 bits
};

/** @brief A real-time clock device */
struct rtc_device {
  struct rtc_regs * regs;   ///< MMIO registers
  struct io io;             ///< I/O endpoint
  uint32_t inst;            ///< instance number from register_device()
};

// INTERNAL FUNCTION DEFINITIONS
//

static int rtc_open(struct io ** ioptr, void * aux);
static void rtc_close(struct io * io);
static int rtc_cntl(struct io * io, int cmd, void * arg);
static long rtc_read(struct io * io, void * buf, long bufsz);

static uint64_t read_real_time(struct rtc_regs * regs);

// INTERNAL GLOBAL VARIABLES
//

/// Registers of the first attached RTC, used by rtc_seconds()
static struct rtc_regs * rtc_first_regs = NULL;

// EXPORTED FUNCTION DEFINITIONS
// 

/**
 * Creates and attatches the io interface to the newly initialized rtc struct
 * Mmio base is the address of the rtc registers and is connected to the rtc struct
 * The io interface of the rtc is initialized and the rtc is registered as a device
 *
 * @param mmio_base base address of the RTC registers
 *
 * @note Side effects: Creates a new rtc object and prepares it to be communicated with
 */
void rtc_attach(void * mmio_base) {
  //check if the MMIO base is a NULL pointer and return if so
  if(mmio_base == NULL) {
    return;
  }

  //Create the io interface struct
  static const struct iointf rtc_iointf = {
     .close = &rtc_close,
     .cntl = &rtc_cntl,
     .read = &rtc_read				 
  };

  //Create a new rtc struct in memory and set the address of its registers to mmio_base
  struct rtc_device * rtc;
  rtc = kcalloc(1, sizeof(struct rtc_device));
  rtc->regs = (struct rtc_regs*)mmio_base;
  if (rtc_first_regs == NULL)
    rtc_first_regs = rtc->regs;

  //Initialize the io interface of the rtc and register the device
  ioinit0(&(rtc->io), &rtc_iointf);
  rtc->inst = register_device("rtc", rtc_open, rtc);
  return;
}

/**
 * Returns the current wall-clock time from the first attached RTC
 *
 * @return uint64_t seconds since 1970-01-01 UTC, or 0 if no RTC is attached
 */
uint64_t rtc_seconds(void) {
  if (rtc_first_regs == NULL)
    return 0;

  //The Goldfish RTC counts nanoseconds
  return read_real_time(rtc_first_regs) / 1000000000UL;
}

/**
 * If the inputs are valid, sets *ioptr to the io pointer of aux
 * Also increments the refcount of the rtc's iopointer
 *
 * @param ioptr a pointer the the io pointer to be set to the rtc's io pointer
 * @param aux a pointer to a rtc device to set up
 *
 * @return Integer, 0 indicates success and -ENOTSUP indicates failure
 *
 * @note Side effects: Allows communication with the rtc through a reference to its io pointer
 */
int rtc_open(struct io ** ioptr, void * aux) {
  //Ensure io pointer reference and aux aren't NULL, indicate failure if they are
  if(ioptr == NULL || aux == NULL) {
    return -ENOTSUP;
  }

  //Set the contents of ioptr to the io pointer of the rtc in aux
  struct rtc_device * rtc = (struct rtc_device*) aux;
  *ioptr = &(rtc->io);

  //Increment the refcounter of the rtc in aux's io pointer and indicate success
  rtc->io.refcnt += 1;
  return 0;
}

/**
 * If the inputs are valid and the refcount of the io pointer is greater than 0
 * then close a reference to the device. If refcount is 0, return and do nothing.
 *
 * @param io A pointer to the io of an rtc to close
 *
 * @note Side effects: May close a reference to the io pointer provided and may decrement the refcnt
 */
void rtc_close(struct io * io) {
  //Ensure that the io pointer input is not NULL
  if(io == NULL) {
    return;
  }

  //Use offsetof() to obtain the rtc address form the address of its io pointer
  struct rtc_device * rtc = (void *)io - offsetof(struct rtc_device, io);

  //If the refcount of the io pointer is greater than 0, decrement it
  if(rtc->io.refcnt == 0){
    return;
  }
  rtc->io.refcnt -= 1;
  return;
}

/**
 * If the inputs are valid, outputs a value based on cmd and args.
 * It is currently only set up to return the block size
 *
 * @param io A pointer to the io of an rtc to interact with
 * @param cmd number that indicates interaction type with io
 * @param arg optional arguments to interaction with io
 *
 * @return Returns an integer that is the output of the function specified by cmd
 *         If an error occurred, returns -ENOTSUP
 */
int rtc_cntl(struct io * io, int cmd, void * arg) {
  //Ensure that the io pointer and argument pointer are not NULL
  if(io == NULL || arg == NULL) {
    return -ENOTSUP;
  }

  //Return the block size for the correct cmd, all other cmd return -ENOTSUP
  switch(cmd) {
  case IOCTL_GETBLKSZ:
    return 8;
    break;
  default:
    return -ENOTSUP;
    break;
  }
  return -ENOTSUP;
}

/**
 * If the inputs are valid, calls the read_real_time() helper function
 * Gives the helper function a pointer to the registers of the rtc device and recieves the time
 *
 * @param io A pointer to the io of an rtc to read from
 * @param buf Buffer to write the read value to
 * @param bufsz size of the buffer in bytes
 *
 * @return long matching the number of bytes read, -ENOTSUP if an error occurs
 *
 * @note Side effects: Calls the helper function read_real_time()
 */
long rtc_read(struct io * io, void * buf, long bufsz) {
  //Ensure the io pointer and buffer pointer are not NULL
    if(io == NULL || buf == NULL) {
      return -ENOTSUP;
    }

    //The time is 8 bytes, return an error if the buffer is too small for the time
    if(bufsz < 8){
      return -ENOTSUP;
    }

    //Use offsetof() to get the rtc pointer from the io pointer
    struct rtc_device * const rtc = (void*)io - offsetof(struct rtc_device, io);

    //Call read_real_time, write its output at the buffer pointer, and return 8 bytes read
    uint64_t cur_time = read_real_time(rtc->regs);
    *(uint64_t*)buf = cur_time;
    return 8;
}

/**
 * Reads the low bits of the time first to latch the higher ones in place
 * Then reads the higher bits and combines the two parts into a 64-bit time
 *
 * @param regs pointer to registers to read the time from
 *
 * @return uint64_t which is the 64-bit time that was read
 *
 * @note Side effects: Accesses the time registers for an rtc device
 */
uint64_t read_real_time(struct rtc_regs * regs) {
  
  //Read the lower time bits, then the high time bits and combine them into a 64-bit value
  uint64_t lowfirst = (uint64_t)(regs->time_low);
  uint64_t time_out = ((((uint64_t)regs->time_high) << 32) | lowfirst);

  //Return the 64-bit time that was read from the registers
  return time_out;
}
