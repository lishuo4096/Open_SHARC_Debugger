/* ==========================================================================
 * usb_glue.c —— 协议胶水层（SIE 无关）
 *
 * 真机（BF525）把整包下行数据缓存在 L1 D-SRAM 里再处理；CH32V307 的 SRAM
 * 装不下（一包 raw scan 可达 38,900 字节），因此这里必须流式：
 * 每收到 payload 的一个分片就立刻喂给 jtag_shift_pairs，不落大缓冲。
 * ========================================================================== */
#include "usb_glue.h"
#include "dbg_uart.h"
#include "ice2000_proto.h"
#include <string.h>

static void dbg_log_cmd(void);   /* 定义在文件末尾 */

/* 12 字节 usb_command_block { u32 command; u32 buffer; u32 count; } 的累积器 */
static uint8_t  s_blk[12];
static uint32_t s_blk_got;

/* payload 流式状态 */
static uint32_t s_payload_need;
static uint32_t s_payload_have;
static int      s_in_payload;

void usb_glue_reset(void)
{
    s_blk_got      = 0;
    s_payload_need = 0;
    s_payload_have = 0;
    s_in_payload   = 0;
}

void usb_glue_ep6_out(const uint8_t *p, uint32_t n)
{
#ifdef ICE_SCOPE_TOGGLE
    return; /* Scope test owns all six pads; ignore automatic ADI traffic. */
#endif
    uint32_t off = 0;

    while (off < n) {
        if (s_in_payload) {
            uint32_t room = s_payload_need - s_payload_have;
            uint32_t take = (n - off > room) ? room : (n - off);

            ice_on_payload_chunk(p + off, take);      /* 流式：立即移位 */
            s_payload_have += take;
            off            += take;

            if (s_payload_have >= s_payload_need) {
                s_in_payload   = 0;
                s_payload_have = 0;
                s_payload_need = 0;
                ice_on_payload_end();                 /* 本 payload 收齐 → 出应答 */
            }
            continue;
        }

        {
            uint32_t take = 12u - s_blk_got;
            if (take > n - off) {
                take = n - off;
            }
            memcpy(s_blk + s_blk_got, p + off, take);
            s_blk_got += take;
            off       += take;

            if (s_blk_got < 12u) {
                break;                                /* 包已用完，等下一包 */
            }

            {
                uint32_t command, buffer, count;
                memcpy(&command, s_blk + 0, 4);
                memcpy(&buffer,  s_blk + 4, 4);
                memcpy(&count,   s_blk + 8, 4);
                s_blk_got = 0;

                dbg_log_cmd();

                ice_on_command_block(command, buffer, count);

                /* ★ 只有"带数据的命令"才等 payload。
                 *   {0x02,0,out_len}（HOST_REQUEST_RX_DATA 取结果）的 count 是
                 *   主机要读走的字节数，它后面没有 payload；若在这里等 payload，
                 *   就会把下一条命令的 12 字节命令块吃掉 2 字节当 payload，
                 *   造成命令块解析永久错位（流脱同步）。 */
                if (count && command != HOST_REQUEST_RX_DATA) {
                    if (count > ICE_SCAN_STREAM_MAX) {
                        count = ICE_SCAN_STREAM_MAX;  /* 护栏：不让主机把状态机拖死 */
                    }
                    s_in_payload   = 1;
                    s_payload_need = count;
                    s_payload_have = 0;
                }
            }
        }
    }
}

size_t usb_glue_ep5_fetch(uint8_t *dst, size_t max)
{
    if (!ice_fifo_pending()) {
        return 0;
    }
    return ice_fifo_take(dst, max);
}

/* 调试用：把命令块内容打一行（dbg_uart 关掉时是空操作）*/
static void dbg_log_cmd(void)
{
#if ICE_DEBUG_UART
    dbg_puts("[G] cmd=");   dbg_hex32((uint32_t)s_blk[0] | ((uint32_t)s_blk[1] << 8) |
                                      ((uint32_t)s_blk[2] << 16) | ((uint32_t)s_blk[3] << 24));
    dbg_puts(" buf=");      dbg_hex32((uint32_t)s_blk[4] | ((uint32_t)s_blk[5] << 8) |
                                      ((uint32_t)s_blk[6] << 16) | ((uint32_t)s_blk[7] << 24));
    dbg_puts(" cnt=");      dbg_dec ((uint32_t)s_blk[8] | ((uint32_t)s_blk[9] << 8) |
                                     ((uint32_t)s_blk[10] << 16) | ((uint32_t)s_blk[11] << 24));
    dbg_putc('\n');
#endif
}

