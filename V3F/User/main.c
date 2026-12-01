/********************************** (C) COPYRIGHT *******************************
 * File Name          : main.c (V3F)
 * Author             : Open SHARC Debugger
 * Version            : V0.1.0
 * Description        : V3F 启动核 —— 只负责配时钟、放 V5F 出去，然后待着。
 *******************************************************************************/
/* ==========================================================================
 * 为什么 V3F 不干活：
 *   - 大核 V5F(400MHz) 承担 USBHS + JTAG/SPI + 协议栈，V3F(100MHz) 只做启动；
 *   - 但 SystemInit()（PLL/Flash latency/时钟树）必须在启动核上先跑一遍，
 *     之后 V5F 才能起来直接用 400MHz；
 *   - 官方例程让 V3F 进 STOP 等 HSEM 唤醒，是因为活最终还在 V3F 上做。
 *     本工程反过来：USB 与 PLL 的 480M 一路都在跑，V3F 进 STOP 有可能把
 *     整块芯片的时钟树带下去，风险不值得冒 —— 所以这里只 WFI 空转，
 *     等价于"睡在 SLEEP 模式"，内核停摆但外设与时钟全活。
 * ========================================================================== */
#include "debug.h"
#include "hardware.h"
#include "board_cfg.h"

/*********************************************************************
 * @fn      main
 *
 * @brief   V3F 主程序。
 *
 * @return  none
 */
int main(void)
{
    SystemInit();                 /* 时钟树：HSE 25M -> PLL 400M，V3F 内核 100M */
    SystemAndCoreClockUpdate();
    Delay_Init();
    USART_Printf_Init(ICE_DEBUG_BAUD);

    printf("\r\n[V3F] boot, SystemClk:%d  CoreClk:%d\r\n", SystemClock, SystemCoreClock);

    /* 把 V5F 放出去（地址必须 1KB 对齐，NVIC_WakeUp_V5F 内部会 &= ~0x3FF） */
    NVIC_WakeUp_V5F(Core_V5F_StartAddr);
    printf("[V3F] V5F released @ 0x%08X, V3F idles.\r\n", (unsigned)Core_V5F_StartAddr);

    Hardware();                   /* V3F 侧实现是 for(;;) __WFI(); */

    while (1)
    {
    }
}
