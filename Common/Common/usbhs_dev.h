/* ==========================================================================
 * usbhs_dev.h —— CH32H417 USBHS 设备驱动（ICE-2000 替身专用）
 *
 * 和官方 SimulateCDC 例程的驱动相比，这里只保留"控制端点 + 2 组批量端点"，
 * 因为 ICE-2000 就是纯 vendor 接口 + 两组 bulk：
 *
 *   0x81 IN  / 0x02 OUT   ← ADI  emu_adi_ice.dll（ICE Test / CCES 走这条）
 *   0x85 IN  / 0x06 OUT   ← openocd ice1000.c（开源工具链走这条）
 *
 * 两组 OUT 进来的字节喂同一个 usb_glue 状态机；一份应答同时挂到两个 IN 端点，
 * 谁的包被主机取走就以谁为准（另一路的 ACK 会被重新挂上下一包）。
 * ========================================================================== */
#ifndef USBHS_DEV_H
#define USBHS_DEV_H

#include <stdint.h>

/* 端点编号（与 usb_desc.c 的配置描述符逐字节对应，改这里就要改那里） */
#define ICE_EP_IN_A        1      /* 0x81 IN   ADI 私有栈 */
#define ICE_EP_OUT_A       2      /* 0x02 OUT  ADI 私有栈 */
#define ICE_EP_IN_B        5      /* 0x85 IN   openocd ice1000.c */
#define ICE_EP_OUT_B       6      /* 0x06 OUT  openocd ice1000.c */

#define ICE_EP0_SIZE       64
#define ICE_EP_BULK_SIZE   512    /* HS 批量端点包长 */

/* 初始化并使能 USBHS 设备（含 480M PLL / UTMI 时钟 / 端点 / 中断） */
void usbhs_dev_init(void);

/* 主循环里调用：把协议引擎新产出的应答挂到 IN 端点（幂等，未配置时是空操作） */
void usbhs_dev_poll(void);

/* 1 = 主机已经 SET_CONFIGURATION，可以传数据了 */
int  usbhs_dev_configured(void);

#endif /* USBHS_DEV_H */
