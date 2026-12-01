/* ==========================================================================
 * dbg_uart.c —— 调试输出（CH32H417WEU6 版）
 *
 * V3F：USART1 TX = PD13(AF14)   pin36
 * V5F：USART8 TX = PA15(AF11)   pin48
 *
 * 改这两处的原因：官方 debug.c 里 UART1 固定 PA9(AF7)、UART8 固定 PB4(AF11)，
 * 而 CH32H417WEU6 的 QFN68 上根本没有 PA9 / PB4 —— 照抄官方会把引脚配到空气上。
 * （debug.c 里已按本文件同样的映射改过，printf 与 dbg_* 走同一个外设。）
 *
 * 只读寄存器轮询，不用中断、不用 DMA，插到 USB 中断里也安全（一字节约 87 µs
 * @115200，所以中断里仍然只打"短标记"，不要打整包 hex）。
 * ========================================================================== */
#include "board_cfg.h"

#if ICE_DEBUG_UART

#include "ch32h417_conf.h"
#include "dbg_uart.h"
#include <string.h>

#ifdef Core_V5F
#  define DBG_USART        USART8
#  define DBG_TX_PORT      GPIOA
#  define DBG_TX_PIN       GPIO_Pin_15
#  define DBG_TX_SRC       GPIO_PinSource15
#  define DBG_TX_AF        GPIO_AF11
#else
#  define DBG_USART        USART1
#  define DBG_TX_PORT      GPIOD
#  define DBG_TX_PIN       GPIO_Pin_13
#  define DBG_TX_SRC       GPIO_PinSource13
#  define DBG_TX_AF        GPIO_AF14
#endif

void dbg_init(void)
{
    GPIO_InitTypeDef  gpio;
    USART_InitTypeDef usart;

    RCC_HB2PeriphClockCmd(RCC_HB2Periph_AFIO, ENABLE);

    memset(&gpio, 0, sizeof(gpio));
#ifdef Core_V5F
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_GPIOA, ENABLE);
    RCC_HB1PeriphClockCmd(RCC_HB1Periph_USART8, ENABLE);
#else
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_GPIOD | RCC_HB2Periph_USART1, ENABLE);
#endif

    GPIO_PinAFConfig(DBG_TX_PORT, DBG_TX_SRC, DBG_TX_AF);
    gpio.GPIO_Pin   = DBG_TX_PIN;
    gpio.GPIO_Speed = GPIO_Speed_Very_High;
    gpio.GPIO_Mode  = GPIO_Mode_AF_PP;
    GPIO_Init(DBG_TX_PORT, &gpio);

    memset(&usart, 0, sizeof(usart));             /* 未用字段清零，避免写进 CR2 怪位 */
    usart.USART_BaudRate            = ICE_DEBUG_BAUD;
    usart.USART_WordLength          = USART_WordLength_8b;
    usart.USART_StopBits            = USART_StopBits_1;
    usart.USART_Parity              = USART_Parity_No;
    usart.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    usart.USART_Mode                = USART_Mode_Tx;
    USART_Init(DBG_USART, &usart);
    USART_Cmd(DBG_USART, ENABLE);
}

void dbg_putc(char c)
{
    while (USART_GetFlagStatus(DBG_USART, USART_FLAG_TXE) == RESET) {
    }
    USART_SendData(DBG_USART, (uint16_t)(uint8_t)c);
}

void dbg_puts(const char *s)
{
    while (s && *s) {
        if (*s == '\n') {
            dbg_putc('\r');
        }
        dbg_putc(*s++);
    }
}

void dbg_hex32(uint32_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    int i;
    for (i = 7; i >= 0; i--) {
        dbg_putc(hex[(v >> (i * 4)) & 0xFu]);
    }
}

void dbg_dec(uint32_t v)
{
    char b[11];
    int  i = 0;
    if (v == 0) {
        dbg_putc('0');
        return;
    }
    while (v && i < 10) {
        b[i++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (i--) {
        dbg_putc(b[i]);
    }
}

#else  /* ICE_DEBUG_UART == 0：头文件里已把这些名子定义成空宏，这里不再定义 */

#endif /* ICE_DEBUG_UART */
