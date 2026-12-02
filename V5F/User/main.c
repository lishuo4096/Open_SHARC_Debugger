/******************************************************************************
 * Open SHARC Debugger — V5F Core (400 MHz) APP Entry
 *
 * V5F APP runs at 0x08020000 (woken up by V3F APP). Reads persistent mode
 * config from Flash (0x08074000, untouched by IAP):
 *   - Mode 0 (ICE-2000): USBHS composite (ADI ICE-2000 + HID + CDC),
 *                        25 MHz SPI3 JTAG, dynamic VIO18, WS2812 cyan/emerald.
 *   - Mode 1 (USBI):     Analog Devices USBi (VID 0456 / PID 7031, CyUSB.sys),
 *                        3.125 MHz SPI3 on shared 14P header, EP0 0xB2~0xB6
 *                        + 0xD0~0xD3 management, WS2812 violet/magenta.
 ******************************************************************************/
#include "board_cfg.h"
#include "debug.h"
#include "recovery.h"
#include "mode_cfg.h"
#include "ice2000_proto.h"
#include "usbi_proto.h"
#include "usb_glue.h"
#if ICE_ENABLE_USBSS_UHSIF
#include "usbss_trace.h"
#include "uhsif_capture.h"
#endif
#include "ws2812_led.h"

#ifdef ICE_SCOPE_TOGGLE
extern void jtag_scope_init(void);
extern void jtag_scope_poll(void);
#endif

int main(void)
{
    uint8_t vio_code = 3u;
    uint8_t mode;

    SystemAndCoreClockUpdate();
    Delay_Init();

    mode = mode_cfg_read(&vio_code);
    app_set_active_mode(mode);

    recovery_init();

    if (mode == APP_MODE_USBI) {
        usbi_init(vio_code);
        composite_init();
        ws2812_init();
        ws2812_set_mode(APP_MODE_USBI);

        for (;;) {
            composite_poll();
            usbi_poll();
            recovery_poll();
            ws2812_poll();
        }
    }

    jtag_init();
    jtag_set_voltage(vio_code);
    ice_core_init();
    usb_glue_reset();
    composite_init();

#if ICE_ENABLE_USBSS_UHSIF
    usbss_trace_init();
#endif
    ws2812_init();
    ws2812_set_mode(APP_MODE_ICE2000);

#ifdef ICE_SCOPE_TOGGLE
    jtag_scope_init();
#endif

    cdc_write("SHARC APP v1.1.0: ICE-2000 + USBI dual mode.\r\n");

    for (;;) {
        composite_poll();
#if ICE_ENABLE_USBSS_UHSIF
        uhsif_capture_poll();
        usbss_trace_poll();
#endif
        recovery_poll();
        ws2812_poll();
#ifdef ICE_SCOPE_TOGGLE
        jtag_scope_poll();
#endif
    }
}
