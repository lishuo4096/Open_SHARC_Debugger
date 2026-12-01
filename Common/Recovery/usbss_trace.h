#ifndef SHARC_USBSS_TRACE_H
#define SHARC_USBSS_TRACE_H
#include <stdint.h>
void usbss_trace_init(void);
void usbss_trace_poll(void);
void usbss_trace_stop(void);
void usbss_trace_status(uint8_t out[56]);
void usbss_trace_mode(uint32_t mode);
#endif
