/******************************************************************************
 * Open SHARC Debugger — V5F Core (400 MHz) APP Entry
 *
 * V5F APP runs at 0x08020000 (woken up by V3F APP). Its responsibilities:
 *   1. Initialize USBHS composite device (IF0 ADI ICE-2000, IF1 HID IAP, IF2/3 CDC);
 *   2. Run 25 MHz SPI3 + double-buffered USBHS JTAG engine & dynamic VIO18 control;
 *   3. Drive onboard WS2812 RGB status LED (TIM8_CH1N + DMA1 when USB3/UHSIF off);
 *   4. Optionally run USB 3.0 + 100 MS/s UHSIF trace when ICE_ENABLE_USBSS_UHSIF=1.
 ******************************************************************************/
#include "board_cfg.h"
#include "debug.h"
#include "recovery.h"
#include "ice2000_proto.h"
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
    SystemAndCoreClockUpdate();
    Delay_Init();

    recovery_init();
    jtag_init();
    ice_core_init();
    usb_glue_reset();
    composite_init();

#if ICE_ENABLE_USBSS_UHSIF
    usbss_trace_init();
#endif
    ws2812_init();

#ifdef ICE_SCOPE_TOGGLE
    jtag_scope_init();
#endif

    cdc_write("SHARC APP v1.0.1: ADI IF0, HID IF1, CDC IF2/3.\r\n");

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
