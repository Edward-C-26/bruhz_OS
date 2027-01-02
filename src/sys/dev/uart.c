/**
 * @file uart.c
 * @brief NS8250-compatible uart port
 */

#ifdef UART_TRACE
#define TRACE
#endif

#ifdef UART_DEBUG
#define DEBUG
#endif

#include "conf.h"
#include "assert.h"
#include "uart.h"
#include "device.h"
#include "intr.h"
#include "heap.h"
#include "thread.h"

#include "ioimpl.h"
#include "console.h"

#include "error.h"

#include <stdint.h>

// COMPILE-TIME CONSTANT DEFINITIONS
//

#ifndef UART_RBUFSZ
/// Size of the receive and transmit ring buffers
#define UART_RBUFSZ 64
#endif

#ifndef UART_INTR_PRIO
/// PLIC priority of UART interrupts
#define UART_INTR_PRIO 1
#endif

#ifndef UART_NAME
/// Name the devices are registered under
#define UART_NAME "uart"
#endif

// INTERNAL TYPE DEFINITIONS
// 

/** @brief NS8250 register layout; some offsets hold two registers chosen by LCR.DLAB */
struct uart_regs {
    union {
        char rbr;       ///< receive buffer (DLAB=0, read)
        char thr;       ///< transmit holding (DLAB=0, write)
        uint8_t dll;    ///< divisor latch low byte (DLAB=1)
    };
    
    union {
        uint8_t ier;    ///< interrupt enable (DLAB=0)
        uint8_t dlm;    ///< divisor latch high byte (DLAB=1)
    };
    
    union {
        uint8_t iir;    ///< interrupt identification (read)
        uint8_t fcr;    ///< FIFO control (write)
    };

    uint8_t lcr;    ///< line control
    uint8_t mcr;    ///< modem control
    uint8_t lsr;    ///< line status
    uint8_t msr;    ///< modem status
    uint8_t scr;    ///< scratch
};

#define LCR_DLAB (1 << 7)   ///< LCR: divisor latch access
#define LSR_OE (1 << 1)     ///< LSR: overrun error (a byte was lost)
#define LSR_DR (1 << 0)     ///< LSR: data ready in rbr
#define LSR_THRE (1 << 5)   ///< LSR: thr empty
#define IER_DRIE (1 << 0)   ///< IER: data ready interrupt enable
#define IER_THREIE (1 << 1) ///< IER: thr empty interrupt enable

/** @brief Ring buffer of received or to-be-sent bytes */
struct ringbuf {
    unsigned int hpos;  ///< head of queue (from where elements are removed)
    unsigned int tpos;  ///< tail of queue (where elements are inserted)
    char data[UART_RBUFSZ]; ///< the bytes
};

/** @brief An interrupt-driven UART (not UART0, which the console polls) */
struct uart_device {
    volatile struct uart_regs * regs;   ///< MMIO registers
    int irqno;      ///< PLIC interrupt source number
    int instno;     ///< instance number from register_device()

    struct io io;   ///< I/O endpoint; a reference count of 0 means closed

    unsigned long rxovrcnt; ///< number of times OE was set

    struct ringbuf rxbuf;   ///< bytes received, waiting to be read
    struct ringbuf txbuf;   ///< bytes written, waiting to be sent

    struct condition rxbuf_not_empty;   ///< broadcast by the ISR when a byte arrives
    struct condition txbuf_not_full;    ///< broadcast by the ISR when a byte is sent
};

// INTERNAL FUNCTION DEFINITIONS
//

static int uart_open(struct io ** ioptr, void * aux);
static void uart_close(struct io * io);
static long uart_read(struct io * io, void * buf, long bufsz);
static long uart_write(struct io * io, const void * buf, long len);

static void uart_isr(int srcno, void * driver_private);

/**
 * @brief Empties a ring buffer.
 * @param rbuf ring buffer
 */
static void rbuf_init(struct ringbuf * rbuf);

/**
 * @brief Tells whether a ring buffer is empty.
 * @param rbuf ring buffer
 * @return 1 if empty, 0 otherwise
 */
static int rbuf_empty(const struct ringbuf * rbuf);

/**
 * @brief Tells whether a ring buffer is full (holds UART_RBUFSZ bytes).
 * @param rbuf ring buffer
 * @return 1 if full, 0 otherwise
 */
static int rbuf_full(const struct ringbuf * rbuf);

/**
 * @brief Adds a byte at the tail of a ring buffer. The caller checks that
 * the buffer is not full.
 * @param rbuf ring buffer
 * @param c byte to add
 */
static void rbuf_putc(struct ringbuf * rbuf, char c);

/**
 * @brief Removes the byte at the head of a ring buffer. The caller checks
 * that the buffer is not empty.
 * @param rbuf ring buffer
 * @return the byte removed
 */
static char rbuf_getc(struct ringbuf * rbuf);

// EXPORTED FUNCTION DEFINITIONS
// 

/**
 * Creates a UART device and registers it as a "uart" device. UART0 is
 * registered without an open function, since the console already uses it.
 *
 * @param mmio_base address of the UART's registers
 * @param irqno PLIC interrupt source number
 *
 * @note Side effects: allocates the device and sets its baud rate divisor.
 */
void uart_attach(void * mmio_base, int irqno) {
    static const struct iointf uart_iointf = {
        .close = &uart_close,
        .read = &uart_read,
        .write = &uart_write
    };

    struct uart_device * uart;

    uart = kcalloc(1, sizeof(struct uart_device));

    uart->regs = mmio_base;
    uart->irqno = irqno;

    ioinit0(&uart->io, &uart_iointf);

    // Check if we're trying to attach UART0, which is used for the console. It
    // had already been initialized and should not be accessed as a normal
    // device.

    if (mmio_base != (void*)UART0_MMIO_BASE) {

        uart->regs->ier = 0;
        uart->regs->lcr = LCR_DLAB;
        // fence o,o ?
        uart->regs->dll = 0x01;
        uart->regs->dlm = 0x00;
        // fence o,o ?
        uart->regs->lcr = 0; // DLAB=0

        uart->instno = register_device(UART_NAME, uart_open, uart);

    } else
        uart->instno = register_device(UART_NAME, NULL, NULL);
}

/**
 * If the device is not already in use, initialize the ring buffers and condition variables
 * Then enables source with PLIC, sets registers of UART, and enables global inerrupts
 * Finally, sets reference to the io pointer to the UART io pointer
 *
 * @param ioptr a pointer the the io pointer to be set to the UART's io pointer
 * @param aux a pointer to a UART device to set up
 *
 * @return Integer, 0 indicates success and -EBUSY indicates failure
 *
 * @note Side effects: Sets a UART device up with the plic initializes its members, and provides a
 *       reference to an io pointer to communicate to it with
 */
int uart_open(struct io ** ioptr, void * aux) {
    struct uart_device * const uart = aux;

    trace("%s()", __func__);

    //If another reference ot the UART is in use, return failure
    if (iorefcnt(&uart->io) != 0)
        return -EBUSY;
    
    // Reset receive and transmit buffers
    
    rbuf_init(&uart->rxbuf);
    rbuf_init(&uart->txbuf);

    //initialize condition variables
    condition_init(&uart->rxbuf_not_empty, NULL);
    condition_init(&uart->txbuf_not_full, NULL);

    // Read receive buffer register to flush any stale data in hardware buffer

    uart->regs->rbr; // forces a read because uart->regs is volatile

    //Enable Data Ready interrupt, register UART interrupt handler, and enable global interrupts

    enable_intr_source(uart->irqno, UART_INTR_PRIO, &uart_isr, uart);
    uart->regs->ier = uart->regs->ier | IER_DRIE;
    enable_interrupts();

    //Provide UART Device ref for system access
     *ioptr = ioaddref(&(uart->io));
     
    return 0;
}

/**
 * Get the UART pointer from the io pointer, disable IER on the UART,
 * assuming that the refcount of the UART is 0
 *
 * @param io A pointer to the io of a UART to close
 *
 * @note Side effects: Disables interrupts from the UART and unregisters it from the PLIC
 */
void uart_close(struct io * io) {
    //Use offsetof() to get the UART pointer from the io pointer
    struct uart_device * const uart =
        (void*)io - offsetof(struct uart_device, io);

    trace("%s()", __func__);
    //No references to this UART io must be open
    assert (iorefcnt(io) == 0);

    
    //Disables UART interrupt enable registers and unregisters device from the PLIC
    uart->regs->ier = uart->regs->ier & 0;
    disable_intr_source(uart->irqno);
    return;
}

/**
 * Get the UART pointer from the io pointer, conditiion wait for non-empty
 * read ring buffer, finally read bits from the read buffer until buffer is full or rbuf it empty
 *
 * @param io A pointer to the io of a UART to read from
 * @param buf Buffer to write the read value to
 * @param bufsz size of the buffer in bytes
 *
 * @return Long representing number of bytes read
 *
 * @note Side effects: Yields thread control in condition wait, reads from the rxbuf
 */
long uart_read(struct io * io, void * buf, long bufsz) {

  //If the buffer can't hold at least a byte, return
  if(bufsz < 1){
    return 0;
  }
  
  //Get the UART pointer from the io pointer
  struct uart_device * const uart = (void*)io - offsetof(struct uart_device, io);

  //Diable interrupts, consition wait for rxbuf not empty if rxbuf is empty, restore interrupts
  int s = disable_interrupts();
  while(rbuf_empty(&uart->rxbuf))
    condition_wait(&uart->rxbuf_not_empty);
  restore_interrupts(s);

  //While the rxbuf is not empty, write characters from rxbuf to the buffer pointer
  //Stop if the buffer is full, enable Data Ready interrupt after reading
  long num = 0;
  while(!rbuf_empty(&uart->rxbuf)){
    ((char*)buf)[num] = rbuf_getc(&uart->rxbuf);
    uart->regs->ier = uart->regs->ier | IER_DRIE;
    num += 1;
    if(num >= bufsz)
      break;
  }
  
  //Return the number of bytes read from rxbuf
  return num;
}

/**
 * Get the UART pointer from the io pointer, writes to txbuf until all characters
 * in the buffer pointer are written. Condition waits if txbuf is ever full
 *
 * @param io A pointer to the io of a UART to write to
 * @param buf Buffer to read the write values from
 * @param len number of characters to write
 *
 * @return Long representing number of bytes written
 *
 * @note Side effects: Yields thread control in condition wait, writes to the txbuf
 */
long uart_write(struct io * io, const void * buf, long len) {
  //If the buffer has nothing to write, return
  if(len < 1){
    return 0;
  }

  //Get the UART pointer from the io pointer using the io pointer
  struct uart_device * const uart = (void*)io - offsetof(struct uart_device, io);

  //Write len characters to txbuf, if txbuf is full then condition wait
  for(long i = 0; i < len; i++){
    //Disable interrupts and contion wait for txbuf to not be full, restore interrupts
    int s = disable_interrupts();
    while(rbuf_full(&uart->txbuf)){
      condition_wait(&uart->txbuf_not_full);
      uart->regs->ier = uart->regs->ier | IER_THREIE;
    }
    restore_interrupts(s);

    //Put a character from buf pointer into txbuf, enable THRE interrupt enable byte ready to write
    rbuf_putc(&uart->txbuf, ((char *)buf)[i]);
    uart->regs->ier = uart->regs->ier | IER_THREIE;

  }
  
  //Return number of bytes written
  return len; 

}

/**
 * If DR is high and there is room in the rxbuf, writes into the rxbuf
 * If THRE is high and the txbuf isn't empty reads from the txbuf
 * Broadcasts conndition variables when interacting with the ring buffers
 * Disables IE registers if it can't do anything
 *
 * @param srcno interrupt source number
 * @param aux pointer to UART device originating interrupt
 *
 * @note Side effects: Interracts with ring buffers, condition variables, and IE registers
 */
void uart_isr(int srcno, void * aux) {
  struct uart_device * const uart = aux;
  //If DR is high and rxbuf not full, put char from rbr to rxbuf and broadcast rxbuf not empty
  if((uart->regs->lsr & LSR_DR)){
     if(!rbuf_full(&uart->rxbuf)){
       rbuf_putc(&uart->rxbuf, uart->regs->rbr);
       condition_broadcast(&uart->rxbuf_not_empty);
     }
     //If can't read from RBR into rxbuf, disable IER DRIE
     else
       uart->regs->ier = uart->regs->ier & ~IER_DRIE;
  }
  //If THRE is high and txbuf not empty, get char from txbuf to thr and broadcast txbuf not full
  if((uart->regs->lsr & LSR_THRE)){
     if(!rbuf_empty(&uart->txbuf)){
       uart->regs->thr = rbuf_getc(&uart->txbuf);
       condition_broadcast(&uart->txbuf_not_full);
     }
     //If cant write from txbuf into thr, disable IER THREIE
     else
       uart->regs->ier = uart->regs->ier & ~IER_THREIE;
  }
  return;

}

void rbuf_init(struct ringbuf * rbuf) {
    rbuf->hpos = 0;
    rbuf->tpos = 0;
}

int rbuf_empty(const struct ringbuf * rbuf) {
    return (rbuf->hpos == rbuf->tpos);
}

int rbuf_full(const struct ringbuf * rbuf) {
    return ((uint16_t)(rbuf->tpos - rbuf->hpos) == UART_RBUFSZ);
}

void rbuf_putc(struct ringbuf * rbuf, char c) {
    uint_fast16_t tpos;

    tpos = rbuf->tpos;
    rbuf->data[tpos % UART_RBUFSZ] = c;
    asm volatile ("" ::: "memory");
    rbuf->tpos = tpos + 1;
}

char rbuf_getc(struct ringbuf * rbuf) {
    uint_fast16_t hpos;
    char c;

    hpos = rbuf->hpos;
    c = rbuf->data[hpos % UART_RBUFSZ];
    asm volatile ("" ::: "memory");
    rbuf->hpos = hpos + 1;
    return c;
}

// The functions below provide polled uart input and output for the console.

/// Registers of UART0, the console
#define UART0 (*(volatile struct uart_regs*)UART0_MMIO_BASE)

/**
 * Sets up UART0 for polled console I/O: interrupts off, fastest baud rate.
 */
void console_device_init(void) {
    UART0.ier = 0x00;

    // Configure UART0. We set the baud rate divisor to 1, the lowest value,
    // for the fastest baud rate. In a physical system, the actual baud rate
    // depends on the attached oscillator frequency. In a virtualized system,
    // it doesn't matter.
    
    UART0.lcr = LCR_DLAB;
    UART0.dll = 0x01;
    UART0.dlm = 0x00;

    // The com0_putc and com0_getc functions assume DLAB=0.

    UART0.lcr = 0;
}

/**
 * Sends one byte on the console, spinning until the UART can take it.
 *
 * @param c byte to send
 */
void console_device_putc(char c) {
    // Spin until THR is empty
    while (!(UART0.lsr & LSR_THRE))
        continue;

    UART0.thr = c;
}

/**
 * Reads one byte from the console, spinning until one arrives.
 *
 * @return the byte received
 */
char console_device_getc(void) {
    // Spin until RBR contains a byte
    while (!(UART0.lsr & LSR_DR))
        continue;
    
    return UART0.rbr;
}
