/* ==========================================================================
 * ice2000_proto.h —— ICE-2000 协议模型（CH32V305 二进制兼容替身）
 *
 * 全部常量与语义来自两处权威来源：
 *   [A] Ice2000.bin 反汇编（Blackfin BF525 固件，见 _tools/da.py 抽取）
 *   [B] ADI 官方 OpenOCD 驱动 src/jtag/drivers/ice1000.c（GPL-2.0，ADI fork）
 *
 * 地址约定：本文件所有"固件侧地址"仅作注释，CH32 侧使用自己的 SRAM。
 * ========================================================================== */
#ifndef ICE2000_PROTO_H
#define ICE2000_PROTO_H

#include <stdint.h>
#include <stddef.h>

/* ---------------------------------------------------------------- USB 身份 */
#define ICE_VID               0x064B   /* Analog Devices */
#define ICE2000_PID           0x0283
#define ICE_FW_VERSION        0x0102   /* 1.0.2；<= 0x0101 主机会报 obsolete */
void ice_trace_read(uint32_t index,uint8_t out[56]);
uint32_t jtag_diagnostic(uint32_t action,const uint8_t *p,uint16_t n,uint8_t out[56]);
void jtag_pin_trace_read(uint32_t offset,uint8_t out[56]);

#define ICE_EP_WRITE          0x06     /* OUT: 主机 -> ICE */
#define ICE_EP_READ           0x05     /* IN : ICE -> 主机 */
#define ICE_WR_BUF_SZ         0x9800
#define ICE_RD_BUF_SZ         0x8000
#define ICE_EP_MAX_PKT_HS     512      /* HS 批量端点包长（EP0 = 64） */

/* ------------------------------------------------------------ HOST_* 命令码 */
enum ice_host_cmd {
    HOST_GET_FW_VERSION        = 0x01,
    HOST_REQUEST_RX_DATA       = 0x02,
    HOST_REQUEST_TX_DATA       = 0x04,
    HOST_GET_SINGLE_REG        = 0x08,
    HOST_SET_SINGLE_REG        = 0x09,
    HOST_DO_RAW_SCAN           = 0x0A,
    HOST_PROGRAM_FLASH         = 0x0C,
    HOST_HARD_RESET_JTAG_CTRLR = 0x0E,
    HOST_HARD_RESET_KIT        = 0x14,
    HOST_SET_TRST              = 0x1F,
    HOST_GET_TRST              = 0x20,
    HOST_DO_SELECTIVE_RAW_SCAN = 0x21,
    HOST_SET_2000_VOLTAGE      = 0x24,
    HOST_SET_INTERFACE_MODE    = 0x25,
    HOST_DISCONNECT            = 0x27,
    HOST_CMD_MAX               = 0x27,   /* 固件判据：R0 = 0x27; CC = idx < R0 */
};

/* --------------------------------------------------------------- 寄存器模型 */
#define REG_AUX               0x00
#define REG_SCR               0x04
#define REG_FREQ              0x40

#define SCR_DEFAULT           0x030A0461u  /* 固件内唯一常量，实机指纹 */
#define SCR_TRST_BIT          0x00000040u

/* REG_FREQ 值 = freq | (delay << 8) | (voltage << 16) */
#define FREQ_ENC(f, d, v)     (((uint32_t)(f) & 0xFFu) | (((uint32_t)(d) & 0xFFu) << 8) | \
                               (((uint32_t)(v) & 0xFFu) << 16))
#define FREQ_DEC_F(v)         ((v) & 0xFFu)
#define FREQ_DEC_D(v)         (((v) >> 8) & 0xFFu)
#define FREQ_DEC_V(v)         (((v) >> 16) & 0xFFu)

/* ------------------------------------------------- 命令记录（固件 0x00110000） */
/* 布局已由 ice1000.c 的组包代码逐字段对齐：
 *   raw scan : [0]=firstpkt [1]=lastpkt [2]=0x21 [3]=collect_dof
 *              [4:5]=u16 dif_cnt/4  [6:7]=u16 scan_elems/4  [8:11]=u32 dof_start
 *   host cmd : [0]=param 仅当 SET_TRST，否则 [4]=param，[2]=opcode
 *   reg 操作 : [0]=1 [2]=GET/SET_SINGLE_REG [3]=reg [4:7]=u32 data
 */
typedef struct __attribute__((packed)) {
    uint8_t  b0;
    uint8_t  b1;
    uint8_t  opcode;
    uint8_t  b3;
    uint16_t w4;
    uint16_t w6;
    uint32_t dw8;
    uint8_t  payload[];      /* raw scan: tap_pairs（2 字节/元素：tms,tdi） */
} ice_cmd_t;

#define ICE_SCAN_HDR_SZ       12      /* SELECTIVE_RAW_SCAN_HDR_SZ */
#define ICE_LEGACY_SCAN_HDR_SZ 8      /* CCES HOST_DO_RAW_SCAN */
#define ICE_SCAN_MAX_LEN      0x7FF0  /* ICE_DEFAULT_SCAN_LEN（元素数上限，主机侧） */
#define ICE_SCAN_ELEM_MAX     0x7FF0  /* 本替身接受的元素数上限 */
#define ICE_TRIGGER_SCAN_LEN  0x7FD8
#define ICE_MAX_DIF           0x2AAA8

/* ------------------------------------------------- 本地缓冲预算（CH32V305 = 32 KB SRAM）
 * 主机侧常量（ICE_WR_BUF_SZ / ICE_RD_BUF_SZ）是"主机自己的缓冲尺寸"，
 * 不是设备侧必须的数组长度 —— ice1000.c 的读取循环允许短读、且按
 * max_raw_data_tx_items 分包，所以设备侧改为流式处理。
 * 实测：一次性静态分配 32K+32K+3*32K+38K ≈ 200 KB → .bss 溢出 RAM（203,091 B）。
 */
#define ICE_FIFO_SZ           1024    /* 小应答 FIFO（fw version / reg / trst 等）*/
#define ICE_TDO_RING_SZ       32768   /* 一次扫描可缓存的 TDO 字节（覆盖 ICE_SCAN_ELEM_MAX = 0x7FF0） */
#define ICE_SCAN_STREAM_MAX   0x20000 /* 单次 raw scan 下行流字节上限（护栏）*/

/* 接收缓冲 12 字节头的字节 0 = 状态；只有值 2 会被主机接受 */
#define ICE_SCAN_STATUS_OK    2

/* =============================================================== 对外 API */

/* 状态（对应固件 L1 D-SRAM 里的运行时全局） */
typedef struct {
    uint16_t fw_version;
    uint8_t  reg_aux;
    uint32_t reg_scr;
    uint32_t reg_freq_raw;      /* 编码后的 freq/delay/voltage */
    uint8_t io_power_enabled;   /* 0x24 enables the front end, not a voltage code */
    uint8_t  interface_mode;    /* 0 = JTAG, 1 = SWD（固件 B[0xFF800585]） */
    uint8_t  trst;              /* 当前 TRST 驱动电平 */
    uint8_t  last_status;       /* 固件 [0xFF800580] 状态机值 */
} ice_state_t;

extern ice_state_t g_ice;

/* 命令处理：入参为完整 payload（含 12 字节头），返回要回给主机的字节数，
 * 数据写入 out（容量 ICE_FIFO_SZ）。返回 0 表示无返回数据。 */
size_t ice_dispatch(const uint8_t *payload, size_t len, uint8_t *out, size_t out_cap);

void   ice_core_init(void);

/* 传输层握手（由 usbhs_dev.c 调用）
 *   ice_on_command_block : 收到 12 字节 usb_command_block 后调用
 *   ice_on_payload_chunk : 下行 payload 的**流式**分片（可任意切分）
 *   ice_on_payload_end   : 本次 payload（block.count 字节）已全部送达
 */
void   ice_on_command_block(uint32_t command, uint32_t buffer, uint32_t count);
void   ice_on_payload_chunk(const uint8_t *buf, size_t n);
void   ice_on_payload_end(void);
int    ice_expect_result(void);

/* IN（ICE -> 主机）FIFO：小应答走内存 FIFO，raw scan 应答直接由 TDO 环形缓冲流式送出 */
size_t ice_fifo_pending(void);
size_t ice_fifo_take(uint8_t *dst, size_t max);

/* JTAG 位翻转引擎（jtag_bitbang.c） */
void     jtag_init(void);
void     jtag_set_speed_div(uint32_t divider);   /* TCK = SCLK/(divider+1) */
void     jtag_set_delay(uint32_t delay_units);
void     jtag_set_voltage(uint32_t voltage_code); /* 1 = 1.8V, 2 = 2.5V, 3 = 3.3V */
void     jtag_set_trst(int assert_low);
int      jtag_get_trst(void);                     /* 返回实际引脚电平 */
void     jtag_hard_reset_kit(void);
void     jtag_hard_reset_kit_ms(uint32_t ms);    /* cmd 0x14 的 payload[4] 时长 */
void     jtag_hard_reset_ctrlr(void);
/* 核心移位：tms/tdi 各 elems 字节（元素 = 8 个 JTAG 时钟，bit7 为最先输出的一位）。
 * tdo 为 null 时不采集。返回 0 成功。 */
int      jtag_shift_pairs(const uint8_t *tms, const uint8_t *tdi,
                          uint8_t *tdo, size_t elems);

#endif /* ICE2000_PROTO_H */
