/********************************** (C) COPYRIGHT *******************************
* File Name          : hardware.c
* Author             : Open SHARC Debugger
* Version            : V0.1.0
* Date               : 2026
* Description        : ICE-2000 替身 —— 业务初始化与主循环。
*******************************************************************************/
/* ==========================================================================
 * 分工（V0.1）：
 *   V3F (100MHz) —— 只干三件事：SystemInit 配时钟、把 V5F 叫起来、然后趴着。
 *   V5F (400MHz) —— 全部活：JTAG/SPI 引擎 + ICE-2000 协议引擎 + USBHS 设备栈。
 *
 * 为什么大核跑 USB：
 *   1) 原调试器是 600MHz 的 ADSP-BF525，USB 与 JTAG 时序都在它上面跑，
 *      用 400MHz 的 V5F 才不至于在"每 8 拍 JTAG 一字节 + 512B 批量包"这条
 *      最热的路径上掉帧；
 *   2) JTAG 的 TCK 由 SPI1 硬件产生，V5F 可以用满 12.5MHz 而 V3F 只有 100MHz
 *      内核，喂 SPI 的软件开销相对更痛；
 *   3) USBHS 中断（IRQ 56）在被显式指派给 V5F 后，V5F 的向量表直接处理，
 *      V3F 完全不参与，避免两个核抢同一份端点寄存器。
 * ========================================================================== */
#include "hardware.h"
#include "board_cfg.h"
#include "ice2000_proto.h"
#include "usb_glue.h"
#include "usb_desc.h"
#include "usbhs_dev.h"

#if defined(Core_V5F)

/*********************************************************************
 * @fn      Hardware
 *
 * @brief   V5F 侧：把 ICE-2000 替身跑起来。本函数不返回。
 *
 * @return  none
 */
void Hardware(void)
{
    uint32_t idle_tick = 0;

    printf("\r\n");
    printf("========================================\r\n");
    printf(" Open SHARC Debugger  ICE-2000 stand-in\r\n");
    printf(" core   : V5F  (%d Hz)\r\n", SystemCoreClock);
    printf(" USB    : HS 480M  VID:PID=%04X:%04X\r\n", ICE_VID, ICE2000_PID);
    printf(" fw ver : 0x%04X\r\n", ICE_FW_VERSION);
    printf("========================================\r\n");

    /* 顺序不能乱：
     * JTAG 引脚先配好（把 SPI1/TMS/TRST/SRST/电压脚都占住），
     * 再起 USB —— 虽然本板上 USB 在 PB8/PB9、和 JTAG 不撞，
     * 但保持和 CH32V307 版一致的次序，省得以后改脚时踩坑。 */
    jtag_init();
    printf("jtag   : SPI1 TCK=PA5 TDI=PD7 TDO=PF3 TMS=PF4\r\n");

    ice_core_init();
    printf("proto  : ICE-2000 core ready (fw 0x%04X)\r\n", ICE_FW_VERSION);

    usb_glue_reset();
    usbhs_dev_init();
    printf("usbhs  : waiting for host ...\r\n");

    for (;;)
    {
        usbhs_dev_poll();

        /* 还没枚举上就每 2 秒点一个点，方便确认 V5F 没跑飞。
         * 枚举成功后不再打印，免得 115200 的打印抢 USB 中断的时间。 */
        if (!usbhs_dev_configured())
        {
            if (++idle_tick >= 200000u)
            {
                idle_tick = 0;
                printf(".");
            }
        }
        else
        {
            idle_tick = 0;
        }
    }
}

#else   /* Core_V3F */

/*********************************************************************
 * @fn      Hardware
 *
 * @brief   V3F 侧：不碰 USB、不碰 JTAG，只保持存活。
 *
 * @return  none
 */
void Hardware(void)
{
    for (;;)
    {
        __WFI();
    }
}

#endif
