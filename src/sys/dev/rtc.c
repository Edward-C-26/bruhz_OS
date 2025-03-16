// rtc.c - Goldfish RTC driver
// 
// Copyright (c) 2024-2025 University of Illinois
// SPDX-License-identifier: NCSA
//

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

//Struct that contains the 32-bit time_low and time_high registers for the rtc
struct rtc_regs {
  uint32_t time_low;
  uint32_t time_high;
};

//Struct that contains pointers to the io struct and register struct for the rtc
//Also contains instance number in case there are multiple devices
struct rtc_device {
  struct rtc_regs * regs;
  struct io io;
  uint32_t inst;
};

// INTERNAL FUNCTION DEFINITIONS
//

static int rtc_open(struct io ** ioptr, void * aux);
static void rtc_close(struct io * io);
static int rtc_cntl(struct io * io, int cmd, void * arg);
static long rtc_read(struct io * io, void * buf, long bufsz);

static uint64_t read_real_time(struct rtc_regs * regs);

// EXPORTED FUNCTION DEFINITIONS
// 

//Inputs: void * mmio_base - base address of the RTC registers
//Ouptuts: None
//Description: Creates and attatches the io interface to the newly initialized rtc struct
//  Mmio base is the address of the rtc registers and is connected to the rtc struct
//  The io interface of the rtc is initialized and the rtc is registered as a device
//Side Effects: Creates a new rtc object and prepares it to be communicated with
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

  //Initialize the io interface of the rtc and register the device
  ioinit0(&(rtc->io), &rtc_iointf);
  rtc->inst = register_device("rtc", rtc_open, rtc);
  return;
}

//Inputs: struct io ** ioptr - a pointer the the io pointer to be set to the rtc's io pointer
//   void * aux - a pointer to a rtc device to set up
//Ouptuts: Integer, 0 indicates success and -ENOTSUP indicates failure
//Description: If the inputs are valid, sets *ioptr to the io pointer of aux
//  Also increments the refcount of the rtc's iopointer
//Side Effects: Allows communication with the rtc through a reference to its io pointer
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

//Inputs: struct io * io - A pointer to the io of an rtc to close
//Ouptuts: None
//Description: If the inputs are valid and the refcount of the io pointer is greater than 0
//  then close a reference to the device. If refcount is 0, return and do nothing.
//Side Effects: May close a reference to the io pointer provided and may decrement the refcnt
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

//Inputs: struct io * io - A pointer to the io of an rtc to interact with
//  int cmd - number that indicates interaction type with io
//  void * arg - optional arguments to interaction with io
//Ouptuts: Returns an integer that is the output of the function specified by cmd
//  If an error occurred, returns -ENOTSUP
//Description: If the inputs are valid, outputs a value based on cmd and args.
//  It is currently only set up to return the block size
//Side Effects: None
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

//Inputs: struct io * io - A pointer to the io of an rtc to read from
//  void * buf - Buffer to write the read value to
// long bufsz - size of the buffer in bytes
//Ouptuts: long matching the number of bytes read, -ENOTSUP if an error occurs
//Description: If the inputs are valid, calls the read_real_time() helper function
// Gives the helper function a pointer to the registers of the rtc device and recieves the time
//Side Effects: Calls the helper function read_real_time()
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

//Inputs: struct rtc_regs * regs - pointer to registers to read the time from
//Ouptuts: uint64_t which is the 64-bit time that was read
//Description: Reads the low bits of the time first to latch the higher ones in place
// Then reads the higher bits and combines the two parts into a 64-bit time
//Side Effects: Accesses the time registers for an rtc device
uint64_t read_real_time(struct rtc_regs * regs) {
  
  //Read the lower time bits, then the high time bits and combine them into a 64-bit value
  uint64_t lowfirst = (uint64_t)(regs->time_low);
  uint64_t time_out = ((((uint64_t)regs->time_high) << 32) | lowfirst);

  //Return the 64-bit time that was read from the registers
  return time_out;
}
