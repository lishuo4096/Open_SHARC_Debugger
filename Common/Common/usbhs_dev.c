/* ==========================================================================
 * usbhs_dev.c —— CH32H417 USBHS 设备驱动（ICE-2000 替身专用）
 *
 * 结构照官方 EXAM\USBHS\DEVICE\SimulateCDC 的 ch32h417_usbhs_device.c 走，
 * 只把 CDC 那一套换成本工程要的 2 组 bulk：
 *
 *   EP0   控制     64 B   —  标准请求（GET_DESCRIPTOR / SET_ADDRESS / SET_CONFIG …）
 *   EP1   0x81 IN  512 B  —  应答上行（ADI 私有栈）
 *   EP2   0x02 OUT 512 B  —  命令下行（ADI 私有栈）
 *   EP5   0x85 IN  512 B  —  应答上行（openocd ice1000.c）
 *   EP6   0x06 OUT 512 B  —  命令下行（openocd ice1000.c）
 *
 * ── 三个容易被例程带错的点 ────────────────────────────────────────────
 * 1) UEPx_DMA 里写的是**绝对地址**。例程里那个 `USBHSD_UEP_RXBUF(N) = 寄存器值
 *    + 0x20000000` 的宏只用于读回，写的时候直接给 &buf。别自作聪明减 0x2000_0000。
 * 2) 这些缓冲必须在主 SRAM（.usb_dma 段）。V5F 的 .data/.bss 落在 DTCM
 *    (0x200C_0000)，那是核私有 TCM，USB 的 DMA 主机口够不到 —— 现象是枚举
 *    一路正常，一开始传数据就整包垃圾。
 * 3) EP0 的 TOG 不自动翻转（UEP_TX_TOG_AUTO 只给 EP1/EP5 打开），所以每发一包
 *    数据都要自己 DATA1/DATA0 交替；bulk 端点靠硬件自动翻，别去碰 TOG 位。
 * ========================================================================== */
#include "board_cfg.h"
#include "ch32h417_conf.h"
#include "debug.h"
#include "usb_desc.h"
#include "usb_glue.h"
#include "usbhs_dev.h"
#include <string.h>

/* ------------------------------------------------------------ USB 侧缓冲 */
__attribute__((section(".usb_dma"), aligned(64))) uint8_t ice_ep0_buf[ICE_EP0_SIZE];
__attribute__((section(".usb_dma"), aligned(64))) uint8_t ice_out_a_buf[ICE_EP_BULK_SIZE];
__attribute__((section(".usb_dma"), aligned(64))) uint8_t ice_out_b_buf[ICE_EP_BULK_SIZE];
__attribute__((section(".usb_dma"), aligned(64))) uint8_t ice_in_buf[ICE_EP_BULK_SIZE];

/* ------------------------------------------------------------- SETUP 包 */
typedef struct __attribute__((packed)) {
    uint8_t  bRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
} ice_setup_req_t;

/* 标准请求码 */
#define REQ_GET_STATUS         0x00
#define REQ_CLEAR_FEATURE      0x01
#define REQ_SET_FEATURE        0x03
#define REQ_SET_ADDRESS        0x05
#define REQ_GET_DESCRIPTOR     0x06
#define REQ_GET_CONFIGURATION  0x08
#define REQ_SET_CONFIGURATION  0x09
#define REQ_GET_INTERFACE      0x0A
#define REQ_SET_INTERFACE      0x0B

#define DESC_DEVICE            0x01
#define DESC_CONFIG            0x02
#define DESC_STRING            0x03
#define DESC_QUALIFIER         0x06

/* --------------------------------------------------------------- 状态量 */
static volatile uint8_t  s_dev_addr;
static volatile uint8_t  s_dev_config;

/* EP0 数据阶段 */
static const uint8_t    *s_ep0_ptr;
static uint16_t          s_ep0_rem;
static uint8_t           s_ep0_tog;          /* 1 = 下一包 DATA1（数据阶段首包恒 DATA1）*/
static uint8_t           s_ep0_addr_pending; /* SET_ADDRESS 等状态阶段结束再落地 */
static uint16_t          s_ep0_out_rem;      /* 未支持的 OUT 数据阶段：先吞掉 */

/* bulk IN 应答包缓存（两个 IN 端点共用同一包内容） */
static uint8_t           s_in_have;
static uint8_t           s_in_armed;
static uint16_t          s_in_len;

/* ==========================================================================
 * 小工具
 * ========================================================================== */
static void usbhs_rcc_init(void)
{
    if ((RCC->PLLCFGR & RCC_SYSPLL_SEL) != RCC_SYSPLL_USBHS) {
        /* USBHS 自带一路 480M PLL，和 SYSCLK 无关 */
        RCC_USBHS_PLLCmd(DISABLE);
        RCC_USBHSPLLCLKConfig(RCC_USBHSPLLSource_HSE);
        RCC_USBHSPLLReferConfig(RCC_USBHSPLLRefer_25M);
        RCC_USBHSPLLClockSourceDivConfig(RCC_USBHSPLL_IN_Div1);
        RCC_USBHS_PLLCmd(ENABLE);
        while (!(RCC->CTLR & RCC_USBHS_PLLRDY)) {
        }
    }
    RCC_UTMIcmd(ENABLE);
    RCC_HBPeriphClockCmd(RCC_HBPeriph_USBHS, ENABLE);
}

static void ep0_stall(void)
{
    s_ep0_rem        = 0;
    s_ep0_out_rem    = 0;
    s_ep0_addr_pending = 0;
    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_RES_STALL;
    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_RES_STALL;
}

/* 发下一包 EP0 IN（≤64 字节，从 s_ep0_ptr 拷进 EP0 缓冲） */
static void ep0_in_send(void)
{
    uint16_t n = (s_ep0_rem > ICE_EP0_SIZE) ? ICE_EP0_SIZE : s_ep0_rem;

    if (n) {
        memcpy(ice_ep0_buf, s_ep0_ptr, n);
        s_ep0_ptr += n;
        s_ep0_rem -= n;
    }
    USBHSD->UEP0_TX_LEN  = n;
    USBHSD->UEP0_TX_CTRL = (uint8_t)((s_ep0_tog ? USBHS_UEP_T_TOG_DATA1
                                               : USBHS_UEP_T_TOG_DATA0) |
                                     USBHS_UEP_T_RES_ACK);
    /* 有数据时下一包翻到对侧；0 长度这一包是状态阶段，翻不翻都行 */
    if (n) {
        s_ep0_tog ^= 1u;
    }
}

/* 无数据阶段请求 → 用 IN ZLP 收尾 */
static void ep0_status_in(void)
{
    s_ep0_rem = 0;
    USBHSD->UEP0_TX_LEN  = 0;
    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_ACK;
}

/* ==========================================================================
 * 端点初始化 / 总线复位
 * ========================================================================== */
static void endp_init(void)
{
    /* 使能：TX = EP0/EP1/EP5，RX = EP0/EP2/EP6 */
    USBHSD->UEP_TX_EN = (uint16_t)((1u << 0) | (1u << ICE_EP_IN_A) | (1u << ICE_EP_IN_B));
    USBHSD->UEP_RX_EN = (uint16_t)((1u << 0) | (1u << ICE_EP_OUT_A) | (1u << ICE_EP_OUT_B));

    /* bulk 端点 TOG 自动翻转；EP0 留给软件 */
    USBHSD->UEP_TX_TOG_AUTO = (uint16_t)((1u << ICE_EP_IN_A) | (1u << ICE_EP_IN_B));
    USBHSD->UEP_RX_TOG_AUTO = (uint16_t)((1u << ICE_EP_OUT_A) | (1u << ICE_EP_OUT_B));

    USBHSD->UEP0_MAX_LEN = ICE_EP0_SIZE;
    USBHSD->UEP1_MAX_LEN = ICE_EP_BULK_SIZE;
    USBHSD->UEP2_MAX_LEN = ICE_EP_BULK_SIZE;
    USBHSD->UEP5_MAX_LEN = ICE_EP_BULK_SIZE;
    USBHSD->UEP6_MAX_LEN = ICE_EP_BULK_SIZE;

    USBHSD->UEP0_DMA     = (uint32_t)(uint8_t *)ice_ep0_buf;
    USBHSD->UEP1_TX_DMA  = (uint32_t)(uint8_t *)ice_in_buf;
    USBHSD->UEP2_RX_DMA  = (uint32_t)(uint8_t *)ice_out_a_buf;
    USBHSD->UEP5_TX_DMA  = (uint32_t)(uint8_t *)ice_in_buf;
    USBHSD->UEP6_RX_DMA  = (uint32_t)(uint8_t *)ice_out_b_buf;

    USBHSD->UEP0_TX_LEN  = 0;
    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_RES_NAK;
    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_RES_ACK;   /* SETUP 包总得收 */

    USBHSD->UEP1_TX_LEN  = 0;
    USBHSD->UEP1_TX_CTRL = USBHS_UEP_T_RES_NAK;

    USBHSD->UEP2_RX_CTRL = USBHS_UEP_R_RES_NAK;

    USBHSD->UEP5_TX_LEN  = 0;
    USBHSD->UEP5_TX_CTRL = USBHS_UEP_T_RES_NAK;

    USBHSD->UEP6_RX_CTRL = USBHS_UEP_R_RES_NAK;

    s_in_have  = 0;
    s_in_armed = 0;
    s_in_len   = 0;
}

/* ==========================================================================
 * 应答上行：从协议 FIFO 取一包挂到两个 IN 端点
 * ========================================================================== */
static void in_arm(void)
{
    if (!s_dev_config) {
        return;
    }
    if (s_in_armed) {
        return;                          /* 已经挂着 ACK，重复写会把在途包搞乱 */
    }
    if (!s_in_have) {
        s_in_len  = (uint16_t)usb_glue_ep5_fetch(ice_in_buf, ICE_EP_BULK_SIZE);
        s_in_have = (s_in_len > 0) ? 1u : 0u;
    }
    if (!s_in_have) {
        USBHSD->UEP1_TX_CTRL = USBHS_UEP_T_RES_NAK;
        USBHSD->UEP5_TX_CTRL = USBHS_UEP_T_RES_NAK;
        return;
    }

    USBHSD->UEP1_TX_DMA  = (uint32_t)(uint8_t *)ice_in_buf;
    USBHSD->UEP1_TX_LEN  = s_in_len;
    USBHSD->UEP1_TX_CTRL = USBHS_UEP_T_RES_ACK;

    USBHSD->UEP5_TX_DMA  = (uint32_t)(uint8_t *)ice_in_buf;
    USBHSD->UEP5_TX_LEN  = s_in_len;
    USBHSD->UEP5_TX_CTRL = USBHS_UEP_T_RES_ACK;

    s_in_armed = 1;
}

/* ==========================================================================
 * EP0：SETUP 请求
 * ========================================================================== */
static void handle_setup(void)
{
    ice_setup_req_t r;
    const uint8_t  *p = NULL;
    uint16_t        n = 0;
    uint8_t         std = ((ice_ep0_buf[0] & 0x60u) == 0x00u);

    memcpy(&r, ice_ep0_buf, sizeof(r));   /* 先把请求抄出来，后面缓冲要复用 */

    s_ep0_tog          = 1;               /* 数据阶段首包恒 DATA1 */
    s_ep0_addr_pending = 0;
    s_ep0_out_rem      = 0;

    if (std) {
        switch (r.bRequest) {
        case REQ_GET_DESCRIPTOR:
            switch (r.wValue >> 8) {
            case DESC_DEVICE:    p = usb_dev_desc;    n = sizeof(usb_dev_desc);    break;
            case DESC_CONFIG:    p = usb_cfg_desc;    n = sizeof(usb_cfg_desc);    break;
            case DESC_QUALIFIER: p = usb_qual_desc;   n = sizeof(usb_qual_desc);   break;
            case DESC_STRING:    p = usb_langid_desc; n = sizeof(usb_langid_desc); break;
            default: break;
            }
            if (!p) {
                ep0_stall();
                return;
            }
            if (n > r.wLength) {          /* 主机只要前 wLength 字节 */
                n = r.wLength;
            }
            break;

        case REQ_SET_ADDRESS:
            /* 地址要等状态阶段结束才生效，否则主机还没确认就换地址了 */
            s_ep0_addr_pending = (uint8_t)(r.wValue & 0x7Fu);
            n = 0;
            break;

        case REQ_SET_CONFIGURATION:
            s_dev_config = (uint8_t)(r.wValue & 0xFFu);
            if (s_dev_config) {
                usb_glue_reset();
                endp_init();                       /* 重新挂上端点（含 EP0 ACK）*/
                USBHSD->UEP2_RX_CTRL = USBHS_UEP_R_RES_ACK;
                USBHSD->UEP6_RX_CTRL = USBHS_UEP_R_RES_ACK;
                in_arm();
            }
            n = 0;
            break;

        case REQ_GET_CONFIGURATION:
            static uint8_t cfg_val;                /* 静态：返回长度只有 1 字节 */
            cfg_val = s_dev_config;
            p = &cfg_val;
            n = 1;
            break;

        case REQ_GET_STATUS:
            {
                static const uint8_t zero2[2] = { 0, 0 };
                p = zero2;
                n = 2;
            }
            break;

        case REQ_CLEAR_FEATURE:                    /* 目前只可能是 ENDPOINT_HALT */
            switch (r.wIndex & 0xFFu) {
            case 0x81: USBHSD->UEP1_TX_CTRL = USBHS_UEP_T_RES_NAK; s_in_armed = 0; break;
            case 0x02: USBHSD->UEP2_RX_CTRL = USBHS_UEP_R_RES_ACK; break;
            case 0x85: USBHSD->UEP5_TX_CTRL = USBHS_UEP_T_RES_NAK; s_in_armed = 0; break;
            case 0x06: USBHSD->UEP6_RX_CTRL = USBHS_UEP_R_RES_ACK; break;
            default: break;
            }
            n = 0;
            break;

        case REQ_SET_FEATURE:                      /* TEST_MODE 等：接受但不动 */
            n = 0;
            break;

        case REQ_GET_INTERFACE:
            {
                static const uint8_t zero1 = 0;
                p = &zero1;
                n = 1;
            }
            break;

        case REQ_SET_INTERFACE:
            n = 0;
            break;

        default:
            ep0_stall();
            return;
        }
    } else {
        /* vendor / class 请求：本替身不提供控制通道上的功能。
         * 有 OUT 数据阶段的就先把数据吞掉再回状态，比直接 STALL 更耐主机。 */
        if (!(r.bRequestType & 0x80u) && r.wLength) {
            s_ep0_out_rem = r.wLength;
            USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_ACK;
            return;
        }
        n = 0;
    }

    if (n == 0) {
        ep0_status_in();
    } else {
        s_ep0_ptr = p;
        s_ep0_rem = n;
        ep0_in_send();
    }
}

/* ==========================================================================
 * 中断
 * ========================================================================== */
void USBHS_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));

static void bus_reset(void)
{
    s_dev_addr         = 0;
    s_dev_config       = 0;
    s_ep0_rem          = 0;
    s_ep0_out_rem      = 0;
    s_ep0_addr_pending = 0;
    USBHSD->DEV_AD     = 0;
    usb_glue_reset();
    endp_init();
}

static void ep0_out_isr(void)
{
    uint8_t rx = USBHSD->UEP0_RX_CTRL;

    USBHSD->UEP0_RX_CTRL = (uint8_t)(rx & ~USBHS_UEP_R_DONE);

    if (rx & USBHS_UEP_R_SETUP_IS) {
        handle_setup();
        return;
    }

    /* 非 SETUP 的 OUT：可能是数据阶段，也可能是读传送的状态阶段 ZLP */
    if (s_ep0_out_rem) {
        uint16_t got = USBHSD->UEP0_RX_LEN;
        s_ep0_out_rem = (got >= s_ep0_out_rem) ? 0 : (uint16_t)(s_ep0_out_rem - got);
        if (s_ep0_out_rem == 0) {
            ep0_status_in();                  /* 数据吞完了，回 IN ZLP */
            return;
        }
    }
    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_ACK;
}

static void ep0_in_isr(void)
{
    USBHSD->UEP0_TX_CTRL &= (uint8_t)~USBHS_UEP_T_DONE;

    if (s_ep0_rem) {
        ep0_in_send();
        return;
    }
    if (s_ep0_addr_pending) {                 /* 状态阶段过了，地址现在生效 */
        s_dev_addr       = s_ep0_addr_pending;
        USBHSD->DEV_AD   = s_ep0_addr_pending;
        s_ep0_addr_pending = 0;
    }
}

static void bulk_out_isr(uint8_t ep)
{
    uint8_t *buf;
    uint16_t len;
    volatile uint8_t *ctrl;

    if (ep == ICE_EP_OUT_A) {
        buf  = ice_out_a_buf;
        len  = USBHSD->UEP2_RX_LEN;
        ctrl = &USBHSD->UEP2_RX_CTRL;
    } else {
        buf  = ice_out_b_buf;
        len  = USBHSD->UEP6_RX_LEN;
        ctrl = &USBHSD->UEP6_RX_CTRL;
    }

    *ctrl = USBHS_UEP_R_RES_NAK;              /* 清 DONE，处理期间不再收 */

    if (len && len <= ICE_EP_BULK_SIZE) {
        usb_glue_ep6_out(buf, len);           /* 两组 OUT 喂同一个状态机 */
    }

    if (ep == ICE_EP_OUT_A) {
        USBHSD->UEP2_RX_DMA  = (uint32_t)(uint8_t *)ice_out_a_buf;
        USBHSD->UEP2_RX_CTRL = USBHS_UEP_R_RES_ACK;
    } else {
        USBHSD->UEP6_RX_DMA  = (uint32_t)(uint8_t *)ice_out_b_buf;
        USBHSD->UEP6_RX_CTRL = USBHS_UEP_R_RES_ACK;
    }

    s_in_armed = 0;                            /* 让 in_arm 重新评估（可能有新应答）*/
    in_arm();
}

static void bulk_in_isr(uint8_t ep)
{
    if (ep == ICE_EP_IN_A) {
        USBHSD->UEP1_TX_CTRL = USBHS_UEP_T_RES_NAK;
    } else {
        USBHSD->UEP5_TX_CTRL = USBHS_UEP_T_RES_NAK;
    }
    s_in_have  = 0;                            /* 这一包已经被主机取走 */
    s_in_armed = 0;
    in_arm();                                  /* 立刻挂下一包（没有就 NAK）*/
}

void USBHS_IRQHandler(void)
{
    uint8_t intflag = USBHSD->INT_FG;
    uint8_t intst   = USBHSD->INT_ST;

    if (intflag & USBHS_UDIF_TRANSFER) {
        uint8_t ep  = (uint8_t)(intst & USBHS_UDIS_EP_ID_MASK);
        uint8_t dir = (uint8_t)(intst & USBHS_UDIS_EP_DIR);

        if (!dir) {                            /* SETUP / OUT */
            if (ep == 0) {
                ep0_out_isr();
            } else if (ep == ICE_EP_OUT_A || ep == ICE_EP_OUT_B) {
                bulk_out_isr(ep);
            } else {
                USBHSD->INT_FG = USBHS_UDIF_TRANSFER;
            }
        } else {                               /* IN */
            if (ep == 0) {
                ep0_in_isr();
            } else if (ep == ICE_EP_IN_A || ep == ICE_EP_IN_B) {
                bulk_in_isr(ep);
            } else {
                USBHSD->INT_FG = USBHS_UDIF_TRANSFER;
            }
        }
    } else if (intflag & USBHS_UDIF_LINK_RDY) {
        USBHSD->INT_FG = USBHS_UDIF_LINK_RDY;
    } else if (intflag & USBHS_UDIF_SUSPEND) {
        USBHSD->INT_FG = USBHS_UDIF_SUSPEND;
    } else if (intflag & USBHS_UDIF_BUS_RST) {
        bus_reset();
        USBHSD->INT_FG = USBHS_UDIF_BUS_RST;
    } else {
        USBHSD->INT_FG = 0xFF;
    }
}

/* ==========================================================================
 * 对外接口
 * ========================================================================== */
void usbhs_dev_init(void)
{
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_AFIO, ENABLE);

    usbhs_rcc_init();

    USBHSD->CONTROL  = USBHS_UD_RST_LINK | USBHS_UD_PHY_SUSPENDM;
    USBHSD->INT_EN   = USBHS_UDIE_BUS_RST | USBHS_UDIE_SUSPEND | USBHS_UDIE_BUS_SLEEP |
                       USBHS_UDIE_LPM_ACT | USBHS_UDIE_TRANSFER | USBHS_UDIE_LINK_RDY;
    endp_init();
    USBHSD->BASE_MODE = USBHS_UD_SPEED_HIGH;   /* 本板只走 480M */
    USBHSD->CONTROL   = USBHS_UD_DEV_EN | USBHS_UD_DMA_EN |
                        USBHS_UD_LPM_EN | USBHS_UD_PHY_SUSPENDM;

    /* USBHS 中断号 56 > 31，必须显式指派给本核（默认归 V3F）。
     * 这里写的是"我（V5F）要"，不写就会永远进不了中断。 */
    NVIC_SetAllocateIRQ(USBHS_IRQn, Core_ID_V5F);
    NVIC_EnableIRQ(USBHS_IRQn);
}

void usbhs_dev_poll(void)
{
    in_arm();
}

int usbhs_dev_configured(void)
{
    return s_dev_config ? 1 : 0;
}
