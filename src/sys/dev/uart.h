/**
 * @file uart.h
 * @brief NS8250-compatible uart port
 */

#ifndef _UART_H_
#define _UART_H_

extern void uart_attach(void * mmio_base, int irqno);

#endif // _UART_H_