#include "board_cfg.h"
#include "debug.h"
#include "recovery.h"
#include "ice2000_proto.h"
#include "usb_glue.h"
#include "boot_controls.h"
#if ICE_ENABLE_USBSS_UHSIF
#include "usbss_trace.h"
#include "uhsif_capture.h"
#endif
#include "ws2812_led.h"
#ifdef ICE_SCOPE_TOGGLE
extern void jtag_scope_init(void);
extern void jtag_scope_poll(void);
#endif
#ifdef ICE_IAP
void SW_Handler(void) __attribute__((naked));
void SW_Handler(void) { __asm volatile("li a4, 0x10000\n jr a4"); }
#endif
int main(void)
{
#if defined(Core_V3F)
#ifdef ICE_IAP
    SystemInit();
#endif
    SystemAndCoreClockUpdate(); Delay_Init();
    boot_controls_init();
#ifdef ICE_IAP
    /* SWD remains at reset ownership during this bounded rescue window. */
    Delay_Ms(1500);
    recovery_init(); composite_init(); cdc_write("SHARC HID IAP v1; HOLD within 8s.\r\n");
    for(;;) { composite_poll(); recovery_poll(); Delay_Us(1000); }
#else
    NVIC_WakeUp_V5F(APP_V5_BASE);
    for(;;) __WFI();
#endif
#else
    SystemAndCoreClockUpdate(); Delay_Init();
    recovery_init(); jtag_init(); ice_core_init(); usb_glue_reset(); composite_init();
#if ICE_ENABLE_USBSS_UHSIF
    usbss_trace_init();
#endif
    ws2812_init();
#ifdef ICE_SCOPE_TOGGLE
    jtag_scope_init();
#endif
    cdc_write("SHARC APP v1.0: ADI IF0, HID IF1, CDC IF2/3.\r\n");
    for(;;) {
        composite_poll();
#if ICE_ENABLE_USBSS_UHSIF
        uhsif_capture_poll(); usbss_trace_poll();
#endif
        recovery_poll();
        ws2812_poll();
#ifdef ICE_SCOPE_TOGGLE
        jtag_scope_poll();
#endif
    }
#endif
}
