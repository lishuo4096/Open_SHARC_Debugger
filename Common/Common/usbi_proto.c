/* ==========================================================================
 * usbi_proto.c —— Analog Devices USBi (EVAL-ADUSB2EBZ) 兼容模式（CH32H417 版）
 *
 * 复用 14P 排针（与硬件原理图 U5 完全一致，VIO18 可调域）：
 *   PC10 = USBI_SCLK (SPI3_SCK  AF6)
 *   PC11 = USBI_MISO (SPI3_MISO AF6)
 *   PC12 = USBI_MOSI (SPI3_MOSI AF6)
 *   PD11 = USBI_CS   (GPIO 推挽输出，低有效软件片选，空闲高)
 *   PD12 = USBI_RST  (GPIO 推挽输出，低有效复位，空闲高，固件绝不主动拉低)
 *   PD10 = 浮空输入
 *
 * 协议：
 *   - 兼容 SigmaStudio CyUSB.sys (VID 0456 / PID 7031, 单接口 0xFF 零端点)
 *   - EP0 Vendor 请求 0xB2~0xB6 完整支持（0xB2 采用流式直写 SPI3，支持任意
 *     长度如 12.5 KB EEPROM 烧录块，零大缓存占用）
 *   - 额外提供非冲突管理请求 0xD0~0xD3，供上位机经 CyUSB.sys 直接查询状态、
 *     切换 ICE-2000/USBI 模式或进入 USB IAP 升级模式
 * ========================================================================== */
#include "usbi_proto.h"
#include "board_cfg.h"
#include "ch32h417_conf.h"
#include "debug.h"
#include "ice2000_proto.h"
#include "recovery.h"
#include "mode_cfg.h"
#include "ws2812_led.h"
#include <string.h>

#define USBI_ST_SUCCESS         1u
#define USBI_ST_FAILED          3u
#define USBI_READ_BUF_SIZE      1024u

#define USBI_BURN_PAGE_REG      0x0040u
#define USBI_BURN_PAGE_MIN_LEN  128u
#define USBI_BURN_IMAGE_MIN_LEN 1024u
#define USBI_BURN_IDLE_MS       1500u

#define USBI_REG_HIBERNATE      0xF400u
#define USBI_REG_START_PULSE    0xF401u
#define USBI_REG_START_CORE     0xF402u
#define USBI_REG_KILL_CORE      0xF403u
#define USBI_REG_START_ADDR     0xF404u

#define USBI_CS_HIGH()   (JTAG_TMS_PORT->BSHR = (uint32_t)JTAG_TMS_PIN)
#define USBI_CS_LOW()    (JTAG_TMS_PORT->BSHR = ((uint32_t)JTAG_TMS_PIN << 16))
#define USBI_RST_HIGH()  (JTAG_TRST_PORT->BSHR = (uint32_t)JTAG_TRST_PIN)
#define USBI_RST_LOW()   (JTAG_TRST_PORT->BSHR = ((uint32_t)JTAG_TRST_PIN << 16))

static uint8_t  s_read_buf[USBI_READ_BUF_SIZE] __attribute__((aligned(4)));
static uint8_t  s_info_buf[64] __attribute__((aligned(4)));
static uint8_t  s_write_status = USBI_ST_SUCCESS;
static uint8_t  s_read_status  = USBI_ST_SUCCESS;
static uint16_t s_pending_read_reg;
static uint8_t  s_pending_read_valid;
static uint8_t  s_vio_code = 3u;
static uint32_t s_tx_count;

/* Streaming EP0 OUT state */
static uint8_t  s_out_req;
static uint16_t s_out_total;
static uint16_t s_out_got;
static uint8_t  s_out_hdr[2];
static uint8_t  s_out_hdr_got;
static uint16_t s_out_reg;
static uint8_t  s_spi_active;

/* Burn / DSP-boot detection for WS2812 indicator (never triggers RST) */
static uint8_t  s_burn_active;
static uint8_t  s_boot_step;
static uint32_t s_burn_last_cycle;
static uint8_t  s_reset_pulse_pending;

static inline uint32_t rd_cycle(void)
{
    uint32_t c;
    __asm volatile("csrr %0, cycle" : "=r"(c));
    return c;
}

static void put32(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, 4u);
}

static inline uint8_t spi3_byte(uint8_t tx)
{
    uint32_t guard = 200000u;
    while (!(JTAG_SPI->STATR & SPI_I2S_FLAG_TXE) && --guard) {}
    JTAG_SPI->DATAR = tx;
    guard = 200000u;
    while (!(JTAG_SPI->STATR & SPI_I2S_FLAG_RXNE) && --guard) {}
    return (uint8_t)JTAG_SPI->DATAR;
}

static inline void spi3_flush_busy(void)
{
    uint32_t guard = 200000u;
    while ((JTAG_SPI->STATR & SPI_I2S_FLAG_BSY) && --guard) {}
}

static void usbi_spi_begin_write(uint16_t reg)
{
    USBI_CS_LOW();
    s_spi_active = 1u;
    (void)spi3_byte(0x00u);
    (void)spi3_byte((uint8_t)(reg >> 8));
    (void)spi3_byte((uint8_t)(reg & 0xFFu));
}

static void usbi_spi_end(void)
{
    if (s_spi_active) {
        spi3_flush_busy();
        USBI_CS_HIGH();
        s_spi_active = 0u;
    }
}

static void usbi_spi_read(uint16_t reg, uint8_t *dst, uint16_t len)
{
    USBI_CS_LOW();
    (void)spi3_byte(0x01u);
    (void)spi3_byte((uint8_t)(reg >> 8));
    (void)spi3_byte((uint8_t)(reg & 0xFFu));
    for (uint16_t i = 0; i < len; i++) {
        dst[i] = spi3_byte(0x00u);
    }
    spi3_flush_busy();
    USBI_CS_HIGH();
}

static void boot_seq_track(uint16_t reg)
{
    if (reg == USBI_REG_KILL_CORE) {
        s_boot_step = 1u;
    } else if (reg == USBI_REG_START_CORE) {
        if (s_boot_step == 1u) {
            s_boot_step = 2u;
        }
    } else if (reg == USBI_REG_START_PULSE) {
        if (s_boot_step == 2u) {
            s_boot_step = 0u;
            s_burn_active = 0u;
            ws2812_set_burn(0);
        }
    } else if (reg != USBI_REG_HIBERNATE && reg != USBI_REG_START_ADDR) {
        s_boot_step = 0u;
    }
}

static void flash_track(uint16_t reg, uint16_t data_len)
{
    if ((reg < 0x0100u && data_len >= USBI_BURN_IMAGE_MIN_LEN) ||
        (reg == USBI_BURN_PAGE_REG && data_len >= USBI_BURN_PAGE_MIN_LEN)) {
        s_burn_active = 1u;
        s_burn_last_cycle = rd_cycle();
        ws2812_set_burn(1);
        return;
    }
    if (s_burn_active) {
        s_burn_last_cycle = rd_cycle();
    }
    if (reg >= 0xF000u) {
        boot_seq_track(reg);
    }
}

void usbi_init(uint8_t vio_code)
{
    GPIO_InitTypeDef g;
    SPI_InitTypeDef  s;

    if (vio_code < 1u || vio_code > 3u) {
        vio_code = 3u;
    }
    s_vio_code = vio_code;
    jtag_set_voltage(vio_code);

    RCC_HB2PeriphClockCmd(JTAG_GPIO_CLK, ENABLE);
    JTAG_SPI_CLOCK_ENABLE();

    /* Set safe idle levels BEFORE enabling push-pull outputs. */
    USBI_CS_HIGH();
    USBI_RST_HIGH();

    /* PD11 = USBI_CS (PP, idle HIGH), PD12 = USBI_RST (PP, idle HIGH) */
    memset(&g, 0, sizeof(g));
    g.GPIO_Pin   = JTAG_TMS_PIN | JTAG_TRST_PIN;
    g.GPIO_Mode  = GPIO_Mode_Out_PP;
    g.GPIO_Speed = GPIO_Speed_Very_High;
    GPIO_Init(JTAG_TMS_PORT, &g);
    USBI_CS_HIGH();
    USBI_RST_HIGH();

#ifdef JTAG_EMU_PORT
    memset(&g, 0, sizeof(g));
    g.GPIO_Pin  = JTAG_EMU_PIN;
    g.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(JTAG_EMU_PORT, &g);
#endif

    /* PC10 = SPI3_SCK, PC12 = SPI3_MOSI (AF6 PP), PC11 = SPI3_MISO (AF6 floating) */
    GPIO_PinAFConfig(JTAG_TCK_PORT, JTAG_TCK_SRC, JTAG_TCK_AF);
    GPIO_PinAFConfig(JTAG_TDI_PORT, JTAG_TDI_SRC, JTAG_TDI_AF);
    GPIO_PinAFConfig(JTAG_TDO_PORT, JTAG_TDO_SRC, JTAG_TDO_AF);

    memset(&g, 0, sizeof(g));
    g.GPIO_Pin   = JTAG_TCK_PIN | JTAG_TDI_PIN;
    g.GPIO_Mode  = GPIO_Mode_AF_PP;
    g.GPIO_Speed = GPIO_Speed_Very_High;
    GPIO_Init(JTAG_TCK_PORT, &g);

    memset(&g, 0, sizeof(g));
    g.GPIO_Pin  = JTAG_TDO_PIN;
    g.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(JTAG_TDO_PORT, &g);

    /* SPI3 Mode 0 (CPOL=0, CPHA=1Edge), 8-bit, MSB first, 100MHz/32 = 3.125 MHz */
    SPI_I2S_DeInit(JTAG_SPI);
    memset(&s, 0, sizeof(s));
    s.SPI_Direction         = SPI_Direction_2Lines_FullDuplex;
    s.SPI_Mode              = SPI_Mode_Master;
    s.SPI_DataSize          = SPI_DataSize_8b;
    s.SPI_CPOL              = SPI_CPOL_Low;
    s.SPI_CPHA              = SPI_CPHA_1Edge;
    s.SPI_NSS               = SPI_NSS_Soft;
    s.SPI_BaudRatePrescaler = SPI_BaudRatePrescaler_Mode4; /* /32 = 3.125 MHz */
    s.SPI_FirstBit          = SPI_FirstBit_MSB;
    s.SPI_CRCPolynomial     = 7u;
    SPI_Init(JTAG_SPI, &s);
    SPI_Cmd(JTAG_SPI, ENABLE);

    s_write_status = USBI_ST_SUCCESS;
    s_read_status  = USBI_ST_SUCCESS;
    s_pending_read_valid = 0u;
    s_spi_active = 0u;
    s_burn_active = 0u;
    s_boot_step = 0u;
    s_tx_count = 0u;
    s_reset_pulse_pending = 0u;
}

void usbi_usb_reset(void)
{
    usbi_spi_end();
    s_out_req = 0u;
    s_out_total = 0u;
    s_out_got = 0u;
    s_out_hdr_got = 0u;
}

void usbi_target_reset_pulse(void)
{
    usbi_spi_end();
    USBI_RST_LOW();
    Delay_Ms(20);
    USBI_RST_HIGH();
    Delay_Ms(100);
}

void usbi_poll(void)
{
    if (s_reset_pulse_pending) {
        s_reset_pulse_pending = 0u;
        usbi_target_reset_pulse();
    }
    if (s_burn_active) {
        uint32_t cyc_per_ms = SystemCoreClock / 1000u;
        if ((uint32_t)(rd_cycle() - s_burn_last_cycle) > USBI_BURN_IDLE_MS * cyc_per_ms) {
            s_burn_active = 0u;
            ws2812_set_burn(0);
        }
    }
}

static void fill_info_packet(void)
{
    uint8_t saved_vio = 3u;
    uint8_t saved_mode = mode_cfg_read(&saved_vio);

    memset(s_info_buf, 0, sizeof(s_info_buf));
    s_info_buf[0]  = 'S';
    s_info_buf[1]  = 'H';
    s_info_buf[2]  = (uint8_t)(OP_INFO | 0x80u);
    s_info_buf[3]  = 0u;
    put32(s_info_buf + 4,  ST_OK);
    s_info_buf[8]  = 2u; /* APP */
    s_info_buf[9]  = 1u; /* protocol v1 */
    s_info_buf[10] = (uint8_t)recovery_app_valid();
    s_info_buf[11] = APP_MODE_USBI;
    put32(s_info_buf + 12, APP_BASE);
    put32(s_info_buf + 16, APP_LIMIT - APP_BASE);
    put32(s_info_buf + 20, 0u);
    put32(s_info_buf + 24, 0u);
    put32(s_info_buf + 28, FW_VERSION_U32);
    s_info_buf[32] = saved_mode;
    s_info_buf[33] = s_vio_code;
    put32(s_info_buf + 36, s_tx_count);
}

int usbi_vendor_setup(uint8_t bmReqType, uint8_t bRequest,
                      uint16_t wValue, uint16_t wIndex, uint16_t wLength,
                      const uint8_t **out_ptr, uint16_t *out_len,
                      uint16_t *need_out)
{
    *out_ptr  = NULL;
    *out_len  = 0u;
    *need_out = 0u;

    /* ---------------- Host -> Device (OUT) ---------------- */
    if ((bmReqType & 0x80u) == 0u) {
        switch (bRequest) {
        case USBI_REQ_WRITE_REGISTER:
            if (wLength < 2u) {
                return -1;
            }
            usbi_spi_end();
            s_out_req     = bRequest;
            s_out_total   = wLength;
            s_out_got     = 0u;
            s_out_hdr_got = 0u;
            s_write_status = USBI_ST_SUCCESS;
            *need_out     = wLength;
            return 0;

        case USBI_REQ_READ_REGISTER:
            if (wLength < 2u || wLength > 64u) {
                return -1;
            }
            usbi_spi_end();
            s_out_req     = bRequest;
            s_out_total   = wLength;
            s_out_got     = 0u;
            s_out_hdr_got = 0u;
            *need_out     = wLength;
            return 0;

        case SHARC_USBI_REQ_SET_MODE:
            if (wLength != 0u || wValue > APP_MODE_USBI) {
                return -1;
            }
            if (mode_cfg_write((uint8_t)wValue, (uint8_t)(wIndex & 0xFFu)) != 0) {
                return -1;
            }
            recovery_schedule_reboot(0);
            return 0;

        case SHARC_USBI_REQ_ENTER_IAP:
            if (wLength != 0u) {
                return -1;
            }
            recovery_schedule_reboot(1);
            return 0;

        case SHARC_USBI_REQ_CTRL:
            if (wLength != 0u) {
                return -1;
            }
            if (wValue == 1u) {
                s_reset_pulse_pending = 1u;
                return 0;
            }
            if (wValue == 2u && wIndex >= 1u && wIndex <= 3u) {
                s_vio_code = (uint8_t)wIndex;
                jtag_set_voltage(s_vio_code);
                (void)mode_cfg_write(APP_MODE_USBI, s_vio_code);
                return 0;
            }
            return -1;

        default:
            return -1;
        }
    }

    /* ---------------- Device -> Host (IN) ---------------- */
    switch (bRequest) {
    case USBI_REQ_READ_REGISTER_RESPONSE: {
        uint16_t rd_len = wLength;
        if (!s_pending_read_valid) {
            return -1;
        }
        if (rd_len > USBI_READ_BUF_SIZE) {
            rd_len = USBI_READ_BUF_SIZE;
        }
        if (rd_len > 0u) {
            usbi_spi_read(s_pending_read_reg, s_read_buf, rd_len);
            s_read_status = USBI_ST_SUCCESS;
            s_tx_count++;
            ws2812_notify_activity();
        }
        s_pending_read_valid = 0u;
        *out_ptr = s_read_buf;
        *out_len = rd_len;
        return 0;
    }

    case USBI_REQ_READ_REGISTER_ACK:
        *out_ptr = &s_write_status;
        *out_len = 1u;
        return 0;

    case USBI_REQ_READ_REGISTER_RESPONSE_ACK:
        *out_ptr = &s_read_status;
        *out_len = 1u;
        return 0;

    case SHARC_USBI_REQ_INFO:
        fill_info_packet();
        *out_ptr = s_info_buf;
        *out_len = 64u;
        return 0;

    default:
        return -1;
    }
}

int usbi_ep0_out_chunk(const uint8_t *buf, uint16_t len)
{
    uint16_t i = 0u;

    if (s_out_req == USBI_REQ_WRITE_REGISTER) {
        while (i < len && s_out_hdr_got < 2u) {
            s_out_hdr[s_out_hdr_got++] = buf[i++];
            if (s_out_hdr_got == 2u) {
                s_out_reg = (uint16_t)(((uint16_t)s_out_hdr[0] << 8) | s_out_hdr[1]);
                usbi_spi_begin_write(s_out_reg);
            }
        }
        while (i < len) {
            (void)spi3_byte(buf[i++]);
        }
        s_out_got = (uint16_t)(s_out_got + len);
        return 0;
    }

    if (s_out_req == USBI_REQ_READ_REGISTER) {
        while (i < len && s_out_hdr_got < 2u) {
            s_out_hdr[s_out_hdr_got++] = buf[i++];
        }
        s_out_got = (uint16_t)(s_out_got + len);
        return 0;
    }

    return -1;
}

int usbi_ep0_out_finish(void)
{
    if (s_out_req == USBI_REQ_WRITE_REGISTER) {
        usbi_spi_end();
        s_write_status = USBI_ST_SUCCESS;
        s_tx_count++;
        ws2812_notify_activity();
        if (s_out_got >= 2u) {
            flash_track(s_out_reg, (uint16_t)(s_out_got - 2u));
        }
        s_out_req = 0u;
        return 0;
    }

    if (s_out_req == USBI_REQ_READ_REGISTER) {
        if (s_out_hdr_got < 2u) {
            s_out_req = 0u;
            return -1;
        }
        s_pending_read_reg   = (uint16_t)(((uint16_t)s_out_hdr[0] << 8) | s_out_hdr[1]);
        s_pending_read_valid = 1u;
        s_out_req = 0u;
        return 0;
    }

    return -1;
}
