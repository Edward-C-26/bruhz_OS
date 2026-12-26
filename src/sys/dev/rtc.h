/**
 * @file rtc.h
 * @brief Goldfish RTC driver
 */

#ifndef _RTC_H_
#define _RTC_H_

#include <stdint.h>

extern void rtc_attach(void * mmio_base);
extern uint64_t rtc_seconds(void);

#endif // _RTC_H_
