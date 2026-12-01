/********************************** (C) COPYRIGHT *******************************
 * File Name          : main.c (V5F)
 * Author             : Open SHARC Debugger
 * Version            : V0.1.0
 * Description        : V5F 主核 —— ICE-2000 替身的全部业务都在这一侧。
 *******************************************************************************/
/* ==========================================================================
 * 和官方例程的差别：
 *   - 官方例程里 V5F 只发个 HSEM 信号量就把活交回 V3F；
 *     本工程反过来：V3F 把 V5F 叫醒后就彻底躺平，V5F 接管 USBHS + SPI + 协议。
 *   - V5F **不调 SystemInit()**：SYSCLK/PLL 是 V3F 配好的，V5F 只反推自己的频率。
 *     谁要是给 V5F 也加一句 SystemInit()，两核会同时改 RCC，PLL 会抖。
 * ========================================================================== */
#include "debug.h"
#include "hardware.h"
#include "board_cfg.h"

/*********************************************************************
 * @fn      main
 *
 * @brief   V5F 主程序。Hardware() 不返回。
 *
 * @return  none
 */
int main(void)
{
    SystemAndCoreClockUpdate();
    Delay_Init();
    USART_Printf_Init(ICE_DEBUG_BAUD);

    printf("\r\n[V5F] boot, SystemCoreClk:%d\r\n", SystemCoreClock);

    /* 双核模式：把 V3F 从 STOP 里叫出来（V3F 若只是 WFI 也不会被打扰）。
     * 单核 V5F 模式下这两句没意义，但没有副作用，保留以便切换。 */
#if (Run_Core == Run_Core_V3FandV5F)
    HSEM_FastTake(HSEM_ID0);
    HSEM_ReleaseOneSem(HSEM_ID0, 0);
#endif

    Hardware();

    while (1)
    {
    }
}
