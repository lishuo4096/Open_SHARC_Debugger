/* ==========================================================================
 * usb_glue.h —— 与 SIE（USBHS / USBFS）无关的协议胶水层
 *
 * 职责：
 *   · 把 EP6 OUT 收到的字节流按 [12 字节 usb_command_block][payload] 拆解；
 *   · payload 分片直喂 ice2000_proto 的流式接口（不整包缓存）；
 *   · 从 ice2000_proto 的应答 FIFO 里取出要经 EP5 IN 上行的一包。
 * ========================================================================== */
#ifndef USB_GLUE_H
#define USB_GLUE_H

#include <stddef.h>
#include <stdint.h>

/* 新的总线复位 / 枚举开始时调用 */
void usb_glue_reset(void);

/* EP6 OUT 收到 n 字节：n 可以是任意长度（可能一个包里含命令块尾 + payload 头 +
 * 下一个命令块），本函数逐字节推进状态机。 */
void usb_glue_ep6_out(const uint8_t *p, uint32_t n);

/* 取下一包上行数据；返回 0 表示当前没有待发数据（EP5 保持 NAK）。 */
size_t usb_glue_ep5_fetch(uint8_t *dst, size_t max);

#endif /* USB_GLUE_H */
