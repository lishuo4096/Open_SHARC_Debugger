/******************************************************************************
 * Open SHARC Debugger — V3F Core (100 MHz) APP Entry
 *
 * V3F APP runs at 0x08010000 (launched by the independent 64 KB IAP Bootloader
 * at 0x08000000). Its responsibilities:
 *   1. Initialize system clocks & delay timer;
 *   2. Configure devkit recovery keys (PF14 BOOT_N / PF2 SOFT_RESET_N EXTI2);
 *   3. Wake up the 400 MHz V5F core at APP_V5_BASE (0x08020000) and sleep in WFI.
 ******************************************************************************/
#include "board_cfg.h"
#include "debug.h"
#include "recovery.h"
#include "boot_controls.h"

int main(void)
{
    SystemAndCoreClockUpdate();
    Delay_Init();
    boot_controls_init();

    NVIC_WakeUp_V5F(APP_V5_BASE);
    for (;;) {
        __WFI();
    }
}
