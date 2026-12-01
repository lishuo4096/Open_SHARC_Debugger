/******************************************************************************
 * Open SHARC Debugger — Independent 64 KB V3F USB IAP Bootloader (0x08000000)
 *
 * Keeps SWD free during the 1500 ms startup rescue window, verifies the
 * dual-core APP manifest + CRC32 at 0x08076000, and either jumps to APP V3F
 * (0x08010000 via SW_Handler) or stays in USB HID IAP mode when forced by
 * BOOT_N (PF14) or host request.
 ******************************************************************************/
#include "board_cfg.h"
#include "debug.h"
#include "recovery.h"
#include "boot_controls.h"

void SW_Handler(void) __attribute__((naked));
void SW_Handler(void)
{
    __asm volatile("li a4, 0x10000\n jr a4");
}

int main(void)
{
    SystemInit();
    SystemAndCoreClockUpdate();
    Delay_Init();
    boot_controls_init();

    /* SWD remains at reset ownership during this bounded rescue window. */
    Delay_Ms(1500);

    recovery_init();
    composite_init();
    cdc_write("SHARC HID IAP v1; HOLD within 8s.\r\n");

    for (;;) {
        composite_poll();
        recovery_poll();
        Delay_Us(1000);
    }
}
