/* ==========================================================================
 * dbg_uart.h —— 极简 USART1 调试输出（PA9 = TX，115200 8N1）
 *
 * 用途：把 USB 状态机的每一步（bus reset / setup 请求 / 命令行）打到串口，
 * 这样"枚举到哪一步断掉"不用猜。ICE_DEBUG_UART = 0 时全部退化为空操作。
 * ========================================================================== */
#ifndef DBG_UART_H
#define DBG_UART_H

#include <stdint.h>
#include "board_cfg.h"

#if ICE_DEBUG_UART
void dbg_init(void);
void dbg_putc(char c);
void dbg_puts(const char *s);
void dbg_hex32(uint32_t v);      /* 8 位十六进制，无前缀 */
void dbg_dec(uint32_t v);
#else
#define dbg_init()              do { } while (0)
#define dbg_putc(c)             do { } while (0)
#define dbg_puts(s)             do { } while (0)
#define dbg_hex32(v)            do { } while (0)
#define dbg_dec(v)              do { } while (0)
#endif

#endif /* DBG_UART_H */
