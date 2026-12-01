#ifndef SHARC_UHSIF_CAPTURE_H
#define SHARC_UHSIF_CAPTURE_H
#include <stdint.h>
uint32_t uhsif_capture_command(uint32_t action,const uint8_t *p,uint16_t n,uint8_t out[56]);
/* Transparent ICE-2000 capture hooks: zero JTAG pad mutation, non-blocking. */
void uhsif_capture_poll(void);
void uhsif_capture_abort(void);
void uhsif_on_jtag_scan_start(void);
uint32_t uhsif_capture_ready_bytes(void);
#endif
