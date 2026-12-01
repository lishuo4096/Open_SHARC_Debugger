/* ==========================================================================
 * ice2000_proto.c —— 命令分发表 + 逐命令语义 + 原始扫描引擎（流式）+ 寄存器模型
 *
 * 与固件的对应关系（地址为 objdump 址，real = objdump + 0xFF9F95E0）：
 *   派发器              0xBDC4..0xBE10（idx = opcode-1, 上限 0x27, 表 @0xFF9006D0）
 *   GET_FW_VERSION      0xBE14
 *   REQUEST_RX_DATA     0xBE28（纯应答，也是越界出口）
 *   GET_SINGLE_REG      0xBE54 -> CALL 0xD3FC
 *   SET_SINGLE_REG      0xBE5C -> CALL 0xD43C
 *   PROGRAM_FLASH       0xBE74 -> CALL 0xCDD0（替身：接受并忽略）
 *   HARD_RESET_JTAG     0xBE7C -> CALL 0x101BC
 *   HARD_RESET_KIT      0xBE90（拉低 PORTH bit14）
 *   SET_TRST            0xBEE0（PORTG bit5；读回写 [P4]）
 *   GET_TRST            0xBF02
 *   RAW_SCAN            0xBF1C -> CALL 0xD6FC（扫描引擎）
 *   SET_VOLTAGE         0xBF54     SET_INTERFACE_MODE 0xBFAC
 *   DISCONNECT          0xBFF0
 *
 * ★ 内存策略（CH32V305 只有 32 KB SRAM）：
 *   真机固件把整包扫进 L1 SRAM（0xFF9014C0 处的 DMA 描述符链 + 0x7FF0 长度钳位），
 *   因为 BF525 的 L1 D-SRAM 有 32+32 KB 可用。CH32 上不能照搬：
 *     · 下行 raw scan 改为**流式**（每收到一个 {tms,tdi} 元素立即移位）；
 *     · 上行 TDO 只保留从 dof_start 起的 ICE_TDO_RING_SZ(8 KB) 字节；
 *     · 小应答（≤ 12 字节）走 ICE_FIFO_SZ(1 KB) 的普通 FIFO。
 *   主机侧允许这种流式：ice1000.c 的读取循环按 r_buf_sz 分多次读，短读可接受；
 *   且 perform_scan() 自己就会按 max_raw_data_tx_items 分包下发。
 * ========================================================================== */
#include "ice2000_proto.h"
#include "dbg_uart.h"
#include <string.h>

ice_state_t g_ice;

/* Retrospective RAM trace: no USB log reader is needed while ADI owns WinUSB. */
typedef struct {
    uint32_t seq,command,count,received;
    uint8_t prefix[16];
    uint32_t response,taken;
} ice_trace_t;
#define TRACE_COUNT 256u
static ice_trace_t s_trace[TRACE_COUNT];
static uint32_t s_trace_total;
static ice_trace_t *s_trace_current;
void ice_trace_read(uint32_t index,uint8_t out[56])
{
    uint32_t count=s_trace_total<TRACE_COUNT?s_trace_total:TRACE_COUNT;
    uint32_t size=sizeof(ice_trace_t),start=s_trace_total-count;
    memset(out,0,56); memcpy(out,&count,4); memcpy(out+4,&size,4); memcpy(out+8,&start,4);
    if(index<count) memcpy(out+12,&s_trace[(start+index)%TRACE_COUNT],sizeof(ice_trace_t));
}

/* ------------------------------------------------------------ 小工具 */
static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* ============================================================ 上行应答通道
 * kind 1 = 小应答（内存 FIFO）；kind 2 = raw scan（12 字节头 + TDO 流）
 */
enum { RES_NONE = 0, RES_FIFO = 1, RES_RAW = 2, RES_SOM = 3 };

static uint8_t s_fifo[ICE_FIFO_SZ];
static size_t  s_fifo_len;

/* RES_SOM：按需生成的流式应答（ICEPAC 虚拟内存读回）。可达 38,896 字节，
 * 既不能进 1 KB 的 FIFO，也不带 raw scan 的 12 字节头，所以单列一种 kind。 */
static size_t  s_som_need;

static uint8_t s_raw_hdr[ICE_SCAN_HDR_SZ];
static size_t s_raw_hdr_size;
static uint8_t s_tdo[ICE_TDO_RING_SZ];      /* 本次扫描的 TDO，索引 0 对应元素 dof_start */
static size_t  s_tdo_len;
static size_t  s_raw_need;                  /* 主机期望的 TDO 字节数 */

static int     s_resp_kind;
static int     s_resp_wait_request;
static size_t  s_resp_pos;                  /* 已送出的应答字节数 */

static size_t resp_total(void)
{
    if (s_resp_kind == RES_RAW)  return s_raw_hdr_size + s_raw_need;
    if (s_resp_kind == RES_FIFO) return s_fifo_len;
    if (s_resp_kind == RES_SOM)  return s_som_need;
    return 0;
}

static void resp_reset(void) { s_resp_kind = RES_NONE; s_resp_wait_request=0; s_resp_pos = 0; s_fifo_len = 0; }

static void resp_fifo_put(const uint8_t *src, size_t n)
{
    if (n > sizeof(s_fifo)) n = sizeof(s_fifo);
    memcpy(s_fifo, src, n);
    s_fifo_len = n;
    s_resp_kind = RES_FIFO;
    s_resp_wait_request=0;
    s_resp_pos = 0;
}

static void resp_raw_arm(size_t need)
{
    s_raw_need = need;
    s_resp_kind = RES_RAW;
    s_resp_wait_request=0;
    s_resp_pos = 0;
}

/* Real SOM RAM. The captured CCES test reads exactly 0x55550 bytes.
 * Multi-write layout is header[3], then {reg,value LE32,pad[3]}.
 * The last entry omits its three padding bytes: total payload = 8*N. */
#define SOM_SIZE         0x55550u
#define HOST_REG_SOM     0x18u
#define HOST_REG_SOMDATA 0x20u
#define HOST_WRITE_MULTI 0x07u
#define HOST_READ_MULTI  0x06u
#define SOM_MAX_REGS     65536u
#if defined(ICE_APP) && defined(Core_V5F)
__attribute__((section(".som_mem"),aligned(4)))
#endif
static uint8_t s_som_mem[SOM_SIZE];
static uint32_t s_som_rd,s_som_wr;
static uint32_t s_regs[256];
static uint8_t s_rmr_regs[SOM_MAX_REGS];
static uint32_t s_rmr_value;
static uint32_t reg_read(uint8_t reg);

static void som_arm_read(uint32_t nregs)
{
    if (!nregs || nregs > SOM_MAX_REGS) nregs = 0;
    s_som_need     = (size_t)nregs * 4u;
    s_resp_kind    = RES_SOM;
    s_resp_wait_request=0;
    s_resp_pos     = 0;
}

size_t ice_fifo_pending(void)
{
    if(s_resp_wait_request) return 0;
    size_t t = resp_total();
    return (s_resp_pos < t) ? (t - s_resp_pos) : 0;
}

size_t ice_fifo_take(uint8_t *dst, size_t max)
{
    size_t n = ice_fifo_pending();
    if (n > max) n = max;

    for (size_t i = 0; i < n; i++) {
        size_t p = s_resp_pos + i;
        if (s_resp_kind == RES_RAW) {
            if (p < s_raw_hdr_size) {
                dst[i] = s_raw_hdr[p];
            } else {
                size_t k = p - s_raw_hdr_size;
                dst[i] = (k < s_tdo_len) ? s_tdo[k] : 0x00;   /* 超出环形缓冲：补 0 */
            }
        } else if (s_resp_kind == RES_SOM) {
            if((p&3u)==0) s_rmr_value=reg_read(s_rmr_regs[p/4u]);
            dst[i]=(uint8_t)(s_rmr_value>>(8u*(p&3u)));
        } else {
            dst[i] = (p < s_fifo_len) ? s_fifo[p] : 0x00;
        }
    }

    s_resp_pos += n;
    if(s_trace_current) s_trace_current->taken+=(uint32_t)n;
    if (s_resp_pos >= resp_total()) { s_resp_kind = RES_NONE; s_resp_pos = 0; s_fifo_len = 0; }
    return n;
}

/* ============================================================ 原始扫描引擎
 * 下行（主机 -> ICE）字节流：
 *   每包头部 12 字节：[0]=firstpkt [1]=lastpkt [2]=0x21 [3]=collect_dof
 *                     [4:5]=u16 本包 pair 字节数/4  [6:7]=u16 全程元素数/4
 *                     [8:11]=u32 dof_start
 *   随后 payload：每元素 2 字节 {tms, tdi}，字节内 bit7 是**最先**输出的一位。
 * 上行（ICE -> 主机）：[12 字节头，byte0 必须 = 2][每元素 1 字节 TDO，bit7 先出]
 *   长度 = 12 + (全程元素数 − dof_start)
 */
static uint8_t s_sc_hdr[ICE_SCAN_HDR_SZ];
static size_t  s_sc_hdr_got;
static size_t  s_sc_hdr_size;
static size_t  s_sc_packet_need, s_sc_packet_got;
static int     s_sc_parsed;

static uint8_t s_sc_first, s_sc_last, s_sc_collect;
static size_t  s_sc_total;          /* 全程元素数（8 clk = 1 元素） */
static size_t  s_sc_dof;            /* dof_start（元素为单位）*/
static size_t  s_sc_seen;           /* 已移位的元素数 */
static uint8_t s_sc_pend;           /* 跨包残留的半个元素 */
static int     s_sc_pend_valid;
static int     s_sc_overflow;       /* TDO 超出 ICE_TDO_RING_SZ */
static int     s_sc_error;

static void sc_run_reset(void)
{
    s_sc_seen = 0;
    s_tdo_len = 0;
    s_sc_overflow = 0;
    s_sc_error = 0;
    s_sc_pend_valid = 0;
    s_sc_pend = 0;
    g_ice.last_status = 1;          /* 固件 [0xFF800580] 状态机：1 = 进行中 */
}

#define SC_BATCH_MAX 256u
static void sc_shift_batch(const uint8_t *tms, const uint8_t *tdi, size_t n)
{
    uint8_t tdo[SC_BATCH_MAX];
    if (!n || s_sc_seen >= s_sc_total) return;
    if (n > s_sc_total - s_sc_seen) n = s_sc_total - s_sc_seen;
#if defined(ICE_APP) && defined(Core_V5F)
    if (s_sc_seen == 0) {
#if ICE_ENABLE_USBSS_UHSIF
        extern void uhsif_on_jtag_scan_start(void);
        uhsif_on_jtag_scan_start();
#endif
        extern void ws2812_set_scan_busy(int busy);
        extern void ws2812_notify_activity(void);
        ws2812_set_scan_busy(1);
        ws2812_notify_activity();
    }
#endif
    if (jtag_shift_pairs(tms, tdi, s_sc_collect ? tdo : NULL, n) != 0) s_sc_error = 1;
    if (s_sc_collect) {
        for (size_t k = 0; k < n; k++) {
            if (s_sc_seen + k >= s_sc_dof) {
                if (s_tdo_len < sizeof(s_tdo)) s_tdo[s_tdo_len++] = tdo[k];
                else s_sc_overflow = 1;
            }
        }
    }
    s_sc_seen += n;
}

static void sc_shift_one(uint8_t tms, uint8_t tdi)
{
    sc_shift_batch(&tms, &tdi, 1);
}

static size_t h_raw_scan(const uint8_t *p, size_t len, uint8_t *out, size_t cap)
{
    (void)out; (void)cap;
    size_t i = 0;

    /* ---- 头部（可能跨包）---- */
    if (!s_sc_parsed) {
        if(!s_sc_hdr_got) s_sc_hdr_size=(len>=3 && p[2]==HOST_DO_RAW_SCAN)?ICE_LEGACY_SCAN_HDR_SZ:ICE_SCAN_HDR_SZ;
        size_t take = s_sc_hdr_size - s_sc_hdr_got;
        if (take > len) take = len;
        memcpy(s_sc_hdr + s_sc_hdr_got, p, take);
        s_sc_hdr_got += take;
        i = take;
        if (s_sc_hdr_got < s_sc_hdr_size) return 0;

        s_sc_parsed  = 1;
        s_sc_first   = s_sc_hdr[0];
        s_sc_last    = s_sc_hdr[1];
        s_sc_collect = s_sc_hdr[3];
        s_sc_packet_need=(size_t)rd16(s_sc_hdr+4)*4u;
        s_sc_packet_got=0;
        {
            uint32_t ele_longs = rd16(s_sc_hdr + 6);
            s_sc_dof = s_sc_hdr_size==ICE_LEGACY_SCAN_HDR_SZ?0u:rd32(s_sc_hdr + 8);
            if (s_sc_first) {
                s_sc_total = (size_t)ele_longs * 4u;
                resp_reset();
                sc_run_reset();
                if(s_sc_total>ICE_SCAN_ELEM_MAX || s_sc_dof>s_sc_total) s_sc_error=1;
            }
        }
    }

    /* ---- 元素流（每批最多 64 元素送硬件 SPI 连续搬移）---- */
    while (i < len) {
        if(s_sc_packet_got>=s_sc_packet_need) { s_sc_error=1; break; }
        if (s_sc_pend_valid) {
            sc_shift_one(s_sc_pend, p[i]);
            s_sc_pend_valid = 0;
            i++;
            s_sc_packet_got++;
        } else if (i + 1 < len) {
            uint8_t tms_b[SC_BATCH_MAX], tdi_b[SC_BATCH_MAX];
            size_t avail_bytes = len - i;
            size_t need_bytes = s_sc_packet_need - s_sc_packet_got;
            if (avail_bytes > need_bytes) avail_bytes = need_bytes;
            size_t elems = avail_bytes / 2u;
            if (elems > SC_BATCH_MAX) elems = SC_BATCH_MAX;
            if (elems == 0) {
                s_sc_pend = p[i];
                s_sc_pend_valid = 1;
                i++;
                s_sc_packet_got++;
            } else {
                for (size_t k = 0; k < elems; k++) {
                    tms_b[k] = p[i + k * 2u];
                    tdi_b[k] = p[i + k * 2u + 1u];
                }
                sc_shift_batch(tms_b, tdi_b, elems);
                i += elems * 2u;
                s_sc_packet_got += elems * 2u;
            }
        } else {
            s_sc_pend = p[i];
            s_sc_pend_valid = 1;
            i++;
            s_sc_packet_got++;
        }
    }
    return 0;
}

/* 本次 payload（block.count 字节）全部送达 */
static void raw_scan_end(void)
{
    if (!s_sc_parsed) { s_sc_hdr_got=0; return; }
    if(s_sc_packet_got!=s_sc_packet_need || s_sc_pend_valid) s_sc_error=1;
    s_sc_parsed = 0;
    s_sc_hdr_got = 0;
    s_sc_pend_valid = 0;                        /* 半个元素直接丢弃 */

    if (!s_sc_last) { g_ice.last_status = 1; return; }   /* 还有后续包 */

    size_t need = s_sc_collect && s_sc_total>s_sc_dof ? s_sc_total-s_sc_dof : 0;
    if(s_sc_seen!=s_sc_total || s_sc_overflow || s_tdo_len<need) s_sc_error=1;
    g_ice.last_status=s_sc_error?0:ICE_SCAN_STATUS_OK;
#if defined(ICE_APP) && defined(Core_V5F)
    {
        extern void ws2812_set_scan_busy(int busy);
        extern void ws2812_notify_error(void);
        ws2812_set_scan_busy(0);
        if (s_sc_error) ws2812_notify_error();
    }
#endif

    memset(s_raw_hdr, 0, sizeof(s_raw_hdr));
    /* byte0 是主机唯一检查的字节；环形缓冲装不下时置 0 让主机明确报 Scan Error */
    s_raw_hdr[0] = g_ice.last_status;
    s_raw_hdr_size=s_sc_hdr_size;
    wr16(s_raw_hdr + 4, (uint16_t)((need >> 1) & 0xFFFFu));   /* 诊断字段 */
    wr16(s_raw_hdr + 6, (uint16_t)((s_sc_total / 4u) & 0xFFFFu));
    wr32(s_raw_hdr + 8, (uint32_t)s_sc_dof);

    /* Both firmware D560 (0x0A) and D6FC (0x21) return their header on
     * lastpkt even when collect_dof is zero; otherwise CCES reset times out. */
    resp_raw_arm(s_sc_error?0u:need);
}

/* =============================================================== 寄存器读写 */
static uint32_t reg_read(uint8_t reg)
{
    switch (reg) {
        case HOST_REG_SOMDATA: {
            uint32_t v=0;
            if(s_som_rd<=SOM_SIZE-4u) { v=rd32(s_som_mem+s_som_rd); s_som_rd+=4; }
            return v;
        }
        case HOST_REG_SOM: return s_som_wr;
        case REG_AUX:  return g_ice.reg_aux;
        case REG_SCR:  return g_ice.reg_scr;
        case REG_FREQ: return g_ice.reg_freq_raw;
        default:       return s_regs[reg];
    }
}

static void reg_write(uint8_t reg, uint32_t v)
{
    s_regs[reg]=v;
    switch (reg) {
        case HOST_REG_SOM:
            s_som_wr=s_som_rd=v<=SOM_SIZE?v:SOM_SIZE;
            break;
        case HOST_REG_SOMDATA:
            if(s_som_wr<=SOM_SIZE-4u) { wr32(s_som_mem+s_som_wr,v); s_som_wr+=4; }
            break;
        case REG_AUX:
            g_ice.reg_aux = (uint8_t)v;
            break;
        case REG_SCR:
            g_ice.reg_scr = v;
            break;
        case REG_FREQ:
            g_ice.reg_freq_raw = v;
            jtag_set_speed_div(FREQ_DEC_F(v));
            jtag_set_delay(FREQ_DEC_D(v));
            jtag_set_voltage(FREQ_DEC_V(v));
            break;
        default:
            break;
    }
}

/* ================================================================== handler */
typedef size_t (*ice_handler_fn)(const uint8_t *, size_t, uint8_t *, size_t);

static size_t h_nop(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{ (void)p; (void)l; (void)o; (void)c; return 0; }

static size_t h_fw_version(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{
    (void)p; (void)l;
    if (c < 2) return 0;
    wr16(o, g_ice.fw_version);
    return 2;
}

static size_t h_get_reg(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{
    if (l < 4 || c < 4) return 0;
    wr32(o, reg_read(p[3]));
    return 4;
}

static size_t h_set_reg(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{
    uint32_t v;

    if (l < 8) return 0;
    v = rd32(p + 4);
    reg_write(p[3], v);

    /* ★ v0.8 关键修复：必须回 4 字节。
     *   主机（WmSonar CUsbJtagController::WriteSingleJtagReg @0x10008570 /
     *   openocd ice1000.c:1691）写完 8 字节 payload 后会**裸读 4 字节**：
     *     0x10008684  call 0x10007b50(this, &dest, 4, &tr, 1)   无 {02,0,4} 请求块
     *     ice1000.c   if (r_data) adi_usb_read_or_ret(&count, 4);
     *   旧实现 return 0 ⇒ 不产生应答 ⇒ 该次读失败并置粘滞错误 ⇒
     *   WmSonar::FInit 返回 0x80048019 ⇒ ICE Test 报
     *   "Could not open emulator interface.  Check driver and I/O settings."
     *   这里按真实硬件语义回读刚写入的值。 */
    if (c < 4) return 0;
    wr32(o, v);

    return 4;
}

static size_t h_reset_ctrlr(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{ (void)p; (void)l; (void)o; (void)c; jtag_hard_reset_ctrlr(); return 0; }

static size_t h_reset_kit(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{
    (void)l; (void)o; (void)c;
    /* 固件 0xBE90 读 payload[4]（主机 do_host_cmd 的 b[4]）作为复位保持时长 */
    jtag_hard_reset_kit_ms((l >= 5) ? p[4] : 0u);
    return 0;
}

/* 固件：读 payload[0] 做驱动，随后把引脚实际电平写回 */
static size_t h_set_trst(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{
    (void)l;
    if (c < 2) return 0;
    /* 实测 CCES_runner 连接前先发 p[0]=0 再发 p[0]=1：p[0] 即 TRST_N 直接电平（0=拉低复位，1=拉高释放） */
    jtag_set_trst(p[0] ? 0 : 1);
    g_ice.trst = (uint8_t)jtag_get_trst();
    wr16(o, g_ice.trst);
    return 2;
}

static size_t h_get_trst(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{
    (void)p; (void)l;
    if (c < 2) return 0;
    g_ice.trst = (uint8_t)jtag_get_trst();
    wr16(o, g_ice.trst);
    return 2;
}

static size_t h_set_voltage(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{
    (void)l; (void)o; (void)c;
    if(l>=5) g_ice.io_power_enabled=p[4]?1u:0u;
    return 0;
}

static size_t h_set_iface_mode(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{
    (void)l; (void)o; (void)c;
    g_ice.interface_mode = p[4];          /* 固件 B[0xFF800585] */
    return 0;
}

static size_t h_disconnect(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{
    (void)p; (void)l; (void)o; (void)c;
    resp_reset();
    g_ice.interface_mode = 0;
    g_ice.io_power_enabled=0;
    return 0;
}

/* cmd 0x23 —— 仿真子系统控制（CCES 路径；OpenOCD 从不发）。
 * 固件反汇编（fileoff 0x9F30 / real 0xFFA09F30 / decomp 0xBF30）：
 *     R0 = B[P1+2]; CC = R0 == 0; P1 = 0xFFE00004; IF CC JUMP 0xBF48;
 *     R0 = 0x100B; [P1] = R0; SSYNC;
 * 0xBF48: R0 = 0x1001; [P1] = R0; SSYNC;
 * 即按 param(=payload[4]) 是否为 0，向 Blackfin Core MMR 0xFFE00004 写
 * 0x100B / 0x1001。CH32 无此寄存器，这里只做**行为等价**的状态记录。 */
static uint32_t s_mmr_ffe00004;

static size_t h_emu_ctrl(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{
    (void)o; (void)c;
    s_mmr_ffe00004 = ((l >= 5 && p[4] != 0) ? 0x100Bu : 0x1001u);
    return 0;
}

/* Incremental three-byte headers and padded entries, including tiny writes. */
static uint8_t s_wmr_hdr[3],s_wmr_ent[5],s_rmr_hdr[3];
static uint32_t s_wmr_pos,s_wmr_n,s_wmr_done,s_rmr_pos,s_rmr_n;
static void wmr_feed(const uint8_t *p, size_t n, int first)
{
    if(first) s_wmr_pos=s_wmr_n=s_wmr_done=0;
    for(size_t i=0;i<n;i++,s_wmr_pos++) {
        if(s_wmr_pos<3) {
            s_wmr_hdr[s_wmr_pos]=p[i]; if(s_wmr_pos==2) s_wmr_n=rd16(s_wmr_hdr);
        } else {
            uint32_t entry=(s_wmr_pos-3)/8u,part=(s_wmr_pos-3)%8u;
            if(entry<s_wmr_n && part<5u) {
                s_wmr_ent[part]=p[i];
                if(part==4u) { reg_write(s_wmr_ent[0],rd32(s_wmr_ent+1)); s_wmr_done++; }
            }
        }
    }
}
static void rmr_feed(const uint8_t *p, size_t n, int first)
{
    if(first) s_rmr_pos=s_rmr_n=0;
    for(size_t i=0;i<n;i++,s_rmr_pos++) {
        if(s_rmr_pos<3) { s_rmr_hdr[s_rmr_pos]=p[i]; if(s_rmr_pos==2) s_rmr_n=rd16(s_rmr_hdr); }
        else if(s_rmr_pos-3u<s_rmr_n) s_rmr_regs[s_rmr_pos-3u]=p[i];
    }
}

/* cmd 0x07 —— WRITE_MULTI_JTAG_REGS
 * 主机：WmSonar.dll CUsbJtagController::WriteMultiJtagRegs（sub_10008240 @0x10008240）
 *   块 {04, 0, 8N} + payload {N_lo, N_hi, 0x07, 0x00} + N 条 8 字节条目
 *   → 0x1000837c 附近 call 0x10007b50(..., 4, ...) **裸读 4 字节**
 * 旧实现落 h_nop（return 0）⇒ 无应答 ⇒ 主机把错误写进粘滞字段 [this+0x981C]=0x1001C824，
 * 之后每条命令都在开头直接返回该错误 ⇒ ICEPAC 内存测试（Test 第 3 步）整段失败。
 * 本次只做"应答正确、条目忽略"：条目是 JTAG 扫描数据，替身有自己的引擎，不需要它。 */
static size_t h_write_multi_reg(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{
    uint32_t n;

    if (l < 3) return 0;
    n = rd16(p);                       /* payload[0..1] = 寄存器条目数 */
    (void)n;
    if (c < 4) return 0;
    wr32(o, 0);
    return 4;
}

/* cmd 0x06 —— READ_MULTI_JTAG_REGS
 * 主机：WmSonar.dll CUsbJtagController::ReadMultiJtagRegs（sub_10007640 @0x10007640）
 *   块 {04, 0, N+3} + payload {N_lo, N_hi, 0x06} + N 个寄存器号（各 1 字节）
 *   → 随后按 4N 字节循环裸读（分片上限 0x8000），即"每个寄存器 4 字节"。
 * 返回 4N 字节（受上行 FIFO 容量限制）。 */
static size_t h_read_multi_reg(const uint8_t *p, size_t l, uint8_t *o, size_t c)
{
    size_t n, k, lim;

    if (l < 3) return 0;
    n = (size_t)rd16(p);
    lim = c / 4u;                      /* 上行 FIFO 只有 ICE_FIFO_SZ 字节 */
    if (n > lim) n = lim;
    for (k = 0; k < n; k++) {
        size_t off = 3u + k;
        uint32_t v = (off < l) ? reg_read(p[off]) : 0u;
        wr32(o + 4u * k, v);
    }
    return 4u * n;
}

/* 39 项分发表：table[opcode - 1]，与固件 @0xFF9006D0 一一对应 */
static const ice_handler_fn s_dispatch[HOST_CMD_MAX] = {
    /* 0x01 */ h_fw_version,
    /* 0x02 */ h_nop,          /* REQUEST_RX_DATA：数据由传输层自动回，纯应答 */
    /* 0x03 */ h_nop,
    /* 0x04 */ h_nop,          /* REQUEST_TX_DATA：payload 由传输层收 */
    /* 0x05 */ h_nop,
    /* 0x06 */ h_read_multi_reg,   /* READ_MULTI_JTAG_REGS  */
    /* 0x07 */ h_write_multi_reg,  /* WRITE_MULTI_JTAG_REGS */
    /* 0x08 */ h_get_reg,      /* GET_SINGLE_REG */
    /* 0x09 */ h_set_reg,      /* SET_SINGLE_REG */
    /* 0x0A */ h_raw_scan,     /* legacy raw scan, eight-byte header */
    /* 0x0B */ h_nop,          /* 固件 CALL 0xD8AC */
    /* 0x0C */ h_nop,
    /* 0x0D */ h_nop,
    /* 0x0E */ h_reset_ctrlr,  /* HARD_RESET_JTAG_CTRLR */
    /* 0x0F */ h_nop,
    /* 0x10 */ h_nop,
    /* 0x11 */ h_nop,
    /* 0x12 */ h_nop,          /* 固件 CALL 0x86C8 */
    /* 0x13 */ h_nop,
    /* 0x14 */ h_reset_kit,    /* HARD_RESET_KIT */
    /* 0x15 */ h_nop,
    /* 0x16 */ h_nop,
    /* 0x17 */ h_nop,
    /* 0x18 */ h_nop,
    /* 0x19 */ h_nop,
    /* 0x1A */ h_nop,
    /* 0x1B */ h_nop,
    /* 0x1C */ h_nop,
    /* 0x1D */ h_nop,          /* 固化复用 0x02 的 handler */
    /* 0x1E */ h_nop,
    /* 0x1F */ h_set_trst,     /* SET_TRST */
    /* 0x20 */ h_get_trst,     /* GET_TRST */
    /* 0x21 */ h_raw_scan,     /* DO_SELECTIVE_RAW_SCAN */
    /* 0x22 */ h_nop,
    /* 0x23 */ h_emu_ctrl,     /* 固件写 Core MMR 0xFFE00004 = 0x100B/0x1001 */
    /* 0x24 */ h_set_voltage,  /* SET_2000_VOLTAGE */
    /* 0x25 */ h_set_iface_mode, /* SET_INTERFACE_MODE */
    /* 0x26 */ h_nop,
    /* 0x27 */ h_disconnect,   /* DISCONNECT */
};

/* ============================================================ 传输层对接 */
/* 本次 payload 的操作码（首个 chunk 里读出）；只有 raw scan 需要流式续喂 */
static uint8_t s_cur_op;
static int     s_cur_op_valid;
static uint8_t s_cmd_head[32];
static size_t s_cmd_head_got;

void ice_on_command_block(uint32_t command, uint32_t buffer, uint32_t count)
{
    s_trace_current=&s_trace[s_trace_total%TRACE_COUNT];
    memset(s_trace_current,0,sizeof(*s_trace_current));
    s_trace_current->seq=s_trace_total++; s_trace_current->command=command; s_trace_current->count=count;
    (void)buffer;
    s_cur_op_valid = 0;
    s_cmd_head_got=0;

    /* 主机取结果的请求：应答已在 ice_on_payload_* 里准备好，这里什么都不做，
     * 等 EP5 IN 来取（固件在收到 HOST_REQUEST_RX_DATA 时才把数据放进上行缓冲）。 */
    if (command == HOST_REQUEST_RX_DATA) { s_resp_wait_request=0; return; }
#if defined(ICE_APP) && defined(Core_V5F)
    {
        extern void ws2812_notify_activity(void);
        ws2812_notify_activity();
    }
#endif
    /* Host commands such as SET_TRST can intentionally omit a read request.
     * Their saved return value must never leak into the next FW-version read. */
    if(s_resp_wait_request) resp_reset();
}

void ice_on_payload_chunk(const uint8_t *buf, size_t n)
{
    if (!buf || !n) return;
    if(s_trace_current) {
        uint32_t got=s_trace_current->received;
        if(got<16u) { size_t take=16u-got; if(take>n) take=n; memcpy(s_trace_current->prefix+got,buf,take); }
        s_trace_current->received+=(uint32_t)n;
    }

    if(!s_cur_op_valid) {
        size_t take=3-s_cmd_head_got; if(take>n) take=n;
        memcpy(s_cmd_head+s_cmd_head_got,buf,take); s_cmd_head_got+=take; buf+=take; n-=take;
        if(s_cmd_head_got<3) return;
        s_cur_op=s_cmd_head[2]; s_cur_op_valid=1;
        if(s_cur_op==HOST_WRITE_MULTI) wmr_feed(s_cmd_head,3,1);
        else if(s_cur_op==HOST_READ_MULTI) rmr_feed(s_cmd_head,3,1);
        else if(s_cur_op==HOST_DO_SELECTIVE_RAW_SCAN || s_cur_op==HOST_DO_RAW_SCAN) h_raw_scan(s_cmd_head,3,0,0);
    }
    if(s_cur_op==HOST_WRITE_MULTI) wmr_feed(buf,n,0);
    else if(s_cur_op==HOST_READ_MULTI) rmr_feed(buf,n,0);
    else if(s_cur_op==HOST_DO_SELECTIVE_RAW_SCAN || s_cur_op==HOST_DO_RAW_SCAN) h_raw_scan(buf,n,0,0);
    else {
        size_t take=sizeof(s_cmd_head)-s_cmd_head_got; if(take>n) take=n;
        memcpy(s_cmd_head+s_cmd_head_got,buf,take); s_cmd_head_got+=take;
    }
}

void ice_on_payload_end(void)
{
    if (s_cur_op_valid && (s_cur_op == HOST_DO_SELECTIVE_RAW_SCAN || s_cur_op == HOST_DO_RAW_SCAN)) {
        raw_scan_end();
    } else if (s_cur_op_valid && s_cur_op == HOST_WRITE_MULTI) {
        uint8_t o[4];
        wr32(o,(s_wmr_done==s_wmr_n && s_wmr_pos==8u*s_wmr_n)?0u:0x40000002u);
        resp_fifo_put(o, 4);            /* 主机随后裸读 4 字节 */
    } else if (s_cur_op_valid && s_cur_op == HOST_READ_MULTI) {
        som_arm_read(s_rmr_pos==s_rmr_n+3u?s_rmr_n:0u);
    } else if(s_cur_op_valid) {
        uint8_t o[ICE_FIFO_SZ];
        size_t n=ice_dispatch(s_cmd_head,s_cmd_head_got,o,sizeof(o));
        if(n) {
            resp_fifo_put(o,n);
            if(s_cur_op==HOST_GET_FW_VERSION || s_cur_op==HOST_SET_TRST || s_cur_op==HOST_GET_TRST)
                s_resp_wait_request=1;
        }
    }
    if(s_trace_current) s_trace_current->response=(uint32_t)ice_fifo_pending();
    s_cur_op_valid = 0;
}

/* 统一入口：payload = NULL 表示本次 payload 已经结束（raw scan 收尾） */
size_t ice_dispatch(const uint8_t *payload, size_t len, uint8_t *out, size_t out_cap)
{
    if (!payload) return 0;

    if (len < 3) return 0;

    const uint8_t opcode = payload[2];
    if (opcode == 0 || opcode > HOST_CMD_MAX) {
        /* 固件：越界/操作码 0 -> 走默认出口（0xBE28，纯应答） */
        return 0;
    }
    return s_dispatch[opcode - 1](payload, len, out, out_cap);
}

int ice_expect_result(void)
{
    return (s_resp_kind != RES_NONE);
}

void ice_core_init(void)
{
    s_trace_total=0; s_trace_current=0;
    memset(&g_ice, 0, sizeof(g_ice));
    g_ice.fw_version   = ICE_FW_VERSION;
    g_ice.reg_scr      = SCR_DEFAULT;
    g_ice.reg_freq_raw = FREQ_ENC(4 /*9 MHz 档，见 README 档位表*/, 0x40, 3);

    resp_reset();
    s_som_need     = 0;
    memset(s_som_mem,0,sizeof(s_som_mem)); memset(s_regs,0,sizeof(s_regs));
    s_som_rd=s_som_wr=s_rmr_value=0;
    s_wmr_pos=s_wmr_n=s_wmr_done=s_rmr_pos=s_rmr_n=0;
    s_cmd_head_got=0;
    s_sc_parsed = 0;
    s_sc_hdr_got = 0;
    s_sc_first = s_sc_last = s_sc_collect = 0;
    s_sc_total = s_sc_dof = s_sc_seen = 0;
    s_sc_pend_valid = 0;
    s_sc_overflow = 0;
    s_cur_op_valid = 0;
}
