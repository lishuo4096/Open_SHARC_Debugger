#ifndef USBI_PROTO_H
#define USBI_PROTO_H

#include <stdint.h>

/* Analog Devices USBi (EVAL-ADUSB2EBZ) EP0 Vendor Requests */
#define USBI_REQ_WRITE_REGISTER             0xB2u
#define USBI_REQ_READ_REGISTER              0xB3u
#define USBI_REQ_READ_REGISTER_RESPONSE     0xB4u
#define USBI_REQ_READ_REGISTER_ACK          0xB5u
#define USBI_REQ_READ_REGISTER_RESPONSE_ACK 0xB6u

/* Open SHARC Debugger Management EP0 Vendor Requests (non-conflicting) */
#define SHARC_USBI_REQ_INFO                 0xD0u /* IN  64B: device & mode info */
#define SHARC_USBI_REQ_SET_MODE             0xD1u /* OUT 0B:  wValue=mode(0/1), wIndex=vio(0..3) */
#define SHARC_USBI_REQ_ENTER_IAP            0xD2u /* OUT 0B:  reboot to IAP (1209:D417) */
#define SHARC_USBI_REQ_CTRL                 0xD3u /* OUT 0B:  wValue=1 reset pulse, wValue=2 set vio */

void usbi_init(uint8_t vio_code);
void usbi_poll(void);
void usbi_usb_reset(void);
void usbi_target_reset_pulse(void);

/* EP0 Vendor Request callbacks invoked by composite_usb.c in USBI mode.
 * Returns 0 on success (with *out_ptr / *out_len for IN requests, or *need_out
 * set to non-zero for OUT requests with data stage), or -1 to STALL EP0. */
int  usbi_vendor_setup(uint8_t bmReqType, uint8_t bRequest,
                       uint16_t wValue, uint16_t wIndex, uint16_t wLength,
                       const uint8_t **out_ptr, uint16_t *out_len,
                       uint16_t *need_out);
int  usbi_ep0_out_chunk(const uint8_t *buf, uint16_t len);
int  usbi_ep0_out_finish(void);

#endif /* USBI_PROTO_H */
