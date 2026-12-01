/* ==========================================================================
 * jtag_spi.c —— CH32H417 硬件 SPI 版 JTAG 引擎（替代 CH32V307 的 jtag_bitbang.c）
 *
 * 接口与 jtag_bitbang.c 完全一致（声明在 ice2000_proto.h 里），上层协议代码
 * 一行都不用改。
 *
 * ── 为什么不是"四个脚全交给 SPI" ─────────────────────────────────────────
 * CH32 的 SPI 帧长只有 8/16 位，先出的永远是"同一条 MOSI 上的 8 个位"。
 * JTAG 需要的却是每一拍同时给出 TDI 和 TMS 两个位 —— 一条数据线装不下。
 * 所以这里按信号性质分工：
 *
 *   TCK / TDI / TDO   → 真·硬件 SPI（SPI1），时钟与数据由外设产生和采样，
 *                       CPU 只在每个字节上做两次寄存器读写。
 *   TMS               → 普通 GPIO 输出。TMS 在一条扫描里绝大多数时间是常量
 *                       （0x00 表示停在 Shift-DR 里连续送数据，0xFF 表示连打
 *                       复位），所以按"同值连续段"整段静态驱动即可。
 *
 * 只在那一段里出现混合值（例如 0xC0 = 两个 1 两个 0，用于 IR→DR 的换态）时，
 * 才把 TCK/TDI 临时切回 GPIO 逐位敲——这段最多 8 个时钟，代价可以忽略，
 * 而正确的 TAP 时序保住了。切回来继续用 SPI。
 *
 * ── 相位（和 JTAG 规范对齐）────────────────────────────────────────────
 * SPI mode 0（CPOL=0, CPHA=1Edge）：
 *   MOSI 在 SCK 下降沿更新 → 正好是 JTAG 要求的"TDI/TMS 在下降沿换值"；
 *   MISO 在 SCK 上升沿采样 → 正好是 JTAG 的"目标在上升沿前给出 TDO"。
 * 位序 MSB first：JTAG 每个字节也是 bit7 最先出。
 * ========================================================================== */
#include "board_cfg.h"
#include "ch32h417_conf.h"
#include "debug.h"
#include "ice2000_proto.h"
#include <string.h>

/* 引脚 -> 端口/位（都是常量，编译器会折成立即数） */
#define TMS_PORT    JTAG_TMS_PORT
#define TMS_PIN     (uint32_t)JTAG_TMS_PIN
#define TDI_PORT    JTAG_TDI_PORT
#define TDI_PIN     (uint32_t)JTAG_TDI_PIN
#define TDO_PORT    JTAG_TDO_PORT
#define TDO_PIN     (uint32_t)JTAG_TDO_PIN
#define TCK_PORT    JTAG_TCK_PORT
#define TCK_PIN     (uint32_t)JTAG_TCK_PIN
#define TRST_PORT   JTAG_TRST_PORT
#define TRST_PIN    (uint32_t)JTAG_TRST_PIN
#define SRST_PORT   JTAG_SRST_PORT
#define SRST_PIN    (uint32_t)JTAG_SRST_PIN
#define V0_PORT     JTAG_VOLT0_PORT
#define V0_PIN      (uint32_t)JTAG_VOLT0_PIN
#define V1_PORT     JTAG_VOLT1_PORT
#define V1_PIN      (uint32_t)JTAG_VOLT1_PIN

/* BSHR 低 16 位 = 置位，高 16 位 = 复位（WCH 的位带替代写法） */
#define PIN_HIGH(port, pin)   ((port)->BSHR = (pin))
#define PIN_LOW(port, pin)    ((port)->BSHR = ((pin) << 16))
#define PIN_READ(port, pin)   (((port)->INDR & (pin)) ? 1 : 0)

static uint8_t  s_pins_in_gpio;         /* 0 = TCK/TDI 归 SPI，1 = 归 GPIO */
static uint32_t s_delay_units;
static uint32_t s_voltage_code = 3;     /* 默认 3.3 V */
static uint8_t  s_voltage_inited;
static uint8_t  s_force_gpio, s_half_us = 1, s_trace_armed;
static uint32_t s_spi_errors, s_trace_count;
static struct { uint32_t tick, levels; } s_pin_trace[512];
#ifdef ICE_DEVKIT_KEYS
static uint32_t s_fast_pin_mask, s_spi_cfg_bits, s_spi_af_bits, s_gpio_cfg_bits, s_gpio_af_bits;
static uint8_t  s_fast_pin_ready;
#endif

static inline void bb_delay_cycles(uint32_t cycles)
{
    uint32_t start, now;
    __asm volatile("csrr %0, cycle" : "=r"(start));
    do {
        __asm volatile("csrr %0, cycle" : "=r"(now));
    } while ((uint32_t)(now - start) < cycles);
}

static uint32_t pin_levels(void)
{
    uint32_t v = PIN_READ(TCK_PORT,TCK_PIN) |
        (PIN_READ(TMS_PORT,TMS_PIN)<<1) | (PIN_READ(TDI_PORT,TDI_PIN)<<2) |
        (PIN_READ(TDO_PORT,TDO_PIN)<<3) | (PIN_READ(TRST_PORT,TRST_PIN)<<4);
#ifdef JTAG_EMU_PORT
    v |= (uint32_t)PIN_READ(JTAG_EMU_PORT,JTAG_EMU_PIN)<<5;
#endif
    return v;
}

static void sample_pins(void)
{
    if(s_trace_armed && s_trace_count < 512) {
        uint32_t tick;
        /* WCH startup mret enters user mode: use UCYCLE, not machine CSR. */
        __asm volatile("csrr %0, cycle" : "=r"(tick));
        s_pin_trace[s_trace_count].tick = tick;
        s_pin_trace[s_trace_count++].levels = pin_levels();
    }
}

/* ---------------------------------------------------------------- SPI 时钟 */
/* 主机写 freq 寄存器时会给一个分频值，映射到 SPI1 的 BR[2:0]。
 * HCLK = 100 MHz → /2=50M /4=25M /8=12.5M /16=6.25M /32=3.125M /64=1.56M
 * 最后用 ICE_TCK_CAP_MODE 封顶：宁可慢（Scan 多花几十毫秒），也别让 SHARC
 * 的 TDO 建立时间不够导致读回随机错。 */
static const uint16_t s_br_mode[8] = {
    SPI_BaudRatePrescaler_Mode0, SPI_BaudRatePrescaler_Mode1,
    SPI_BaudRatePrescaler_Mode2, SPI_BaudRatePrescaler_Mode3,
    SPI_BaudRatePrescaler_Mode4, SPI_BaudRatePrescaler_Mode5,
    SPI_BaudRatePrescaler_Mode6, SPI_BaudRatePrescaler_Mode7
};

static void spi_apply_br(uint16_t mode)
{
    uint16_t cap = ICE_TCK_CAP_MODE;               /* 只允许"不快于"封顶值 */
    if (mode < cap) {
        mode = cap;
    }
    SPI_Cmd(JTAG_SPI, DISABLE);
    JTAG_SPI->CTLR1 = (uint16_t)((JTAG_SPI->CTLR1 & 0xFFC7) | mode);
    SPI_Cmd(JTAG_SPI, ENABLE);
}

void jtag_set_speed_div(uint32_t divider)
{
    uint8_t idx;
    if (divider <= 2)       idx = 1;    /* /4  */
    else if (divider <= 4)  idx = 2;    /* /8  */
    else if (divider <= 8)  idx = 3;    /* /16 */
    else if (divider <= 16) idx = 4;    /* /32 */
    else if (divider <= 32) idx = 5;    /* /64 */
    else                    idx = 6;    /* /128 */
    spi_apply_br(s_br_mode[idx]);
}

void jtag_set_delay(uint32_t delay_units)
{
    /* 硬件 SPI 下不需要插空指令，只记下来供调试查看 */
    s_delay_units = delay_units;
}

/* ------------------------------------------------------------ 引脚模式切换 */
static void pins_to_spi(void)
{
    if (!s_pins_in_gpio) {
        return;
    }
#ifdef ICE_DEVKIT_KEYS
    if (s_fast_pin_ready) {
        JTAG_SPI->CTLR1 &= (uint16_t)~SPI_CTLR1_SPE;
        AFIO->GPIOC_AFHR = (AFIO->GPIOC_AFHR & ~s_fast_pin_mask) | s_spi_af_bits;
        GPIOC->CFGHR     = (GPIOC->CFGHR     & ~s_fast_pin_mask) | s_spi_cfg_bits;
        JTAG_SPI->CTLR1 |= (uint16_t)SPI_CTLR1_SPE;
        s_pins_in_gpio = 0;
        return;
    }
#endif
    {
        GPIO_InitTypeDef g;
        SPI_Cmd(JTAG_SPI, DISABLE);

        memset(&g, 0, sizeof(g));
        g.GPIO_Speed = GPIO_Speed_Very_High;

        GPIO_PinAFConfig(JTAG_TCK_PORT, JTAG_TCK_SRC, JTAG_TCK_AF);
        g.GPIO_Pin  = JTAG_TCK_PIN;
        g.GPIO_Mode = GPIO_Mode_AF_PP;
        GPIO_Init(JTAG_TCK_PORT, &g);

        GPIO_PinAFConfig(JTAG_TDI_PORT, JTAG_TDI_SRC, JTAG_TDI_AF);
        g.GPIO_Pin  = JTAG_TDI_PIN;
        g.GPIO_Mode = GPIO_Mode_AF_PP;
        GPIO_Init(JTAG_TDI_PORT, &g);

        SPI_Cmd(JTAG_SPI, ENABLE);
        s_pins_in_gpio = 0;
    }
}

static void pins_to_gpio(void)
{
    if (s_pins_in_gpio) {
        return;
    }
#ifdef ICE_DEVKIT_KEYS
    if (s_fast_pin_ready) {
        JTAG_SPI->CTLR1 &= (uint16_t)~SPI_CTLR1_SPE;
        PIN_LOW(TCK_PORT, TCK_PIN); /* preload ODR before changing pad ownership */
        AFIO->GPIOC_AFHR = (AFIO->GPIOC_AFHR & ~s_fast_pin_mask) | s_gpio_af_bits;
        GPIOC->CFGHR     = (GPIOC->CFGHR     & ~s_fast_pin_mask) | s_gpio_cfg_bits;
        PIN_LOW(TCK_PORT, TCK_PIN);
        s_pins_in_gpio = 1;
        return;
    }
#endif
    {
        GPIO_InitTypeDef g;
        SPI_Cmd(JTAG_SPI, DISABLE);

        memset(&g, 0, sizeof(g));
        g.GPIO_Speed = GPIO_Speed_Very_High;
        g.GPIO_Mode  = GPIO_Mode_Out_PP;
        /* Explicitly disconnect the SPI mux for GPIO diagnostic phases. */
        GPIO_PinAFConfig(JTAG_TCK_PORT,JTAG_TCK_SRC,GPIO_AF0);
        GPIO_PinAFConfig(JTAG_TDI_PORT,JTAG_TDI_SRC,GPIO_AF0);

        PIN_LOW(TCK_PORT, TCK_PIN); /* preload ODR before changing pad ownership */
        g.GPIO_Pin = JTAG_TCK_PIN;
        GPIO_Init(JTAG_TCK_PORT, &g);
        g.GPIO_Pin = JTAG_TDI_PIN;
        GPIO_Init(JTAG_TDI_PORT, &g);

        PIN_LOW(TCK_PORT, TCK_PIN);        /* JTAG 空闲时钟为低 */
        s_pins_in_gpio = 1;
    }
}

/* ------------------------------------------------------------- 字节级搬移 */
/* 硬件 SPI 全双工背靠背流水线：最多保持 2 字节在飞（1 字节在移位寄存器 +
 * 1 字节在 TX 缓冲），先排空 RXNE 再预装下一字节，消除字节间死区且绝不溢出。 */
static int spi_xfer(const uint8_t *tx, uint32_t n, uint8_t *rx)
{
    SPI_TypeDef *spi = JTAG_SPI;
    uint32_t tx_i = 0, rx_i = 0;
    uint32_t budget;
    int rc = 0;
#if defined(ICE_APP) && defined(Core_V5F) && ICE_ENABLE_USBSS_UHSIF
    extern int uhsif_capture_is_active(void);
    int mask_uhsif = uhsif_capture_is_active();
    if (mask_uhsif) NVIC_DisableIRQ(UHSIF_IRQn);
#endif

    if (!n) goto done;

    budget = 1000000u;
    while (!(spi->STATR & SPI_I2S_FLAG_TXE)) {
        if (!--budget) { ++s_spi_errors; rc = -1; goto done; }
    }
    spi->DATAR = tx ? (uint16_t)tx[tx_i++] : 0x0000u;

    budget = 1000000u;
    while (rx_i < n) {
        uint16_t st = spi->STATR;
        if (st & SPI_I2S_FLAG_RXNE) {
            uint8_t v = (uint8_t)spi->DATAR;
            if (rx) {
                rx[rx_i] = v;
            }
            rx_i++;
            budget = 1000000u;
            st = spi->STATR;
        }
        if (tx_i < n && (tx_i - rx_i) < 2u && (st & SPI_I2S_FLAG_TXE)) {
            spi->DATAR = tx ? (uint16_t)tx[tx_i++] : 0x0000u;
            budget = 1000000u;
        } else if (!--budget) {
            ++s_spi_errors;
            rc = -1;
            goto done;
        }
    }

    budget = 1000000u;
    while (spi->STATR & SPI_I2S_FLAG_BSY) {
        if (!--budget) { ++s_spi_errors; rc = -1; goto done; }
    }

done:
#if defined(ICE_APP) && defined(Core_V5F) && ICE_ENABLE_USBSS_UHSIF
    if (mask_uhsif) NVIC_EnableIRQ(UHSIF_IRQn);
#endif
    return rc;
}

/* 逐位敲一个元素（8 个时钟）。tdo 为 NULL 时不采集。 */
static void bb_element(uint8_t tms, uint8_t tdi, uint8_t *tdo)
{
    uint8_t v = 0;
    int     b;
    const int fast_bb = (!s_force_gpio && s_half_us <= 1u);

    for (b = 7; b >= 0; b--) {                     /* bit7 最先出 */
        if ((tms >> b) & 1u) {
            PIN_HIGH(TMS_PORT, TMS_PIN);
        } else {
            PIN_LOW(TMS_PORT, TMS_PIN);
        }
        if ((tdi >> b) & 1u) {
            PIN_HIGH(TDI_PORT, TDI_PIN);
        } else {
            PIN_LOW(TDI_PORT, TDI_PIN);
        }

        if (fast_bb) bb_delay_cycles(40u);         /* 100 ns @ 400 MHz -> ~5 MHz */
        else         Delay_Us(s_half_us);
        if (s_trace_armed) sample_pins();
        PIN_HIGH(TCK_PORT, TCK_PIN);               /* 上升沿：目标在此采样 TMS/TDI */
        if (fast_bb) bb_delay_cycles(40u);
        else         Delay_Us(s_half_us);
        if (s_trace_armed) sample_pins();
        if (tdo) {
            v = (uint8_t)((v << 1) | PIN_READ(TDO_PORT, TDO_PIN));
        }
        PIN_LOW(TCK_PORT, TCK_PIN);                /* 下降沿：目标换 TDO */
    }
    if (tdo) {
        *tdo = v;
    }
}

static void tms_write(uint8_t level)
{
    if (level) {
        PIN_HIGH(TMS_PORT, TMS_PIN);
    } else {
        PIN_LOW(TMS_PORT, TMS_PIN);
    }
}

/* ==========================================================================
 * 对外：初始化
 * ========================================================================== */
void jtag_init(void)
{
    GPIO_InitTypeDef g;
    SPI_InitTypeDef  s;

    memset(&g, 0, sizeof(g));
    memset(&s, 0, sizeof(s));

    RCC_HB2PeriphClockCmd(JTAG_GPIO_CLK, ENABLE);
    JTAG_SPI_CLOCK_ENABLE();
    jtag_set_voltage(3);

    g.GPIO_Speed = GPIO_Speed_Very_High;

    /* TCK / TDI：AF 推挽（SPI 主） */
    GPIO_PinAFConfig(JTAG_TCK_PORT, JTAG_TCK_SRC, JTAG_TCK_AF);
    g.GPIO_Pin  = JTAG_TCK_PIN;
    g.GPIO_Mode = GPIO_Mode_AF_PP;
    GPIO_Init(JTAG_TCK_PORT, &g);

    GPIO_PinAFConfig(JTAG_TDI_PORT, JTAG_TDI_SRC, JTAG_TDI_AF);
    g.GPIO_Pin  = JTAG_TDI_PIN;
    g.GPIO_Mode = GPIO_Mode_AF_PP;
    GPIO_Init(JTAG_TDI_PORT, &g);

    /* TDO：浮空输入（SPI 采样，同时 INDR 也能读） */
    GPIO_PinAFConfig(JTAG_TDO_PORT, JTAG_TDO_SRC, JTAG_TDO_AF);
    g.GPIO_Pin  = JTAG_TDO_PIN;
    g.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(JTAG_TDO_PORT, &g);

    /* TMS / TRST / SRST / VOLT：推挽输出 */
    g.GPIO_Mode = GPIO_Mode_Out_PP;
    g.GPIO_Pin  = JTAG_TMS_PIN;
    GPIO_Init(JTAG_TMS_PORT, &g);
    g.GPIO_Pin  = JTAG_TRST_PIN;
    GPIO_Init(JTAG_TRST_PORT, &g);
#if JTAG_SRST_ENABLE
    g.GPIO_Pin  = JTAG_SRST_PIN;
    GPIO_Init(JTAG_SRST_PORT, &g);
#endif
#ifdef JTAG_EMU_PORT
    g.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    g.GPIO_Pin = JTAG_EMU_PIN;
    GPIO_Init(JTAG_EMU_PORT, &g);
#endif
#if ICE_VOLTAGE_GPIO_ENABLE
    g.GPIO_Pin  = JTAG_VOLT0_PIN;
    GPIO_Init(JTAG_VOLT0_PORT, &g);
    g.GPIO_Pin  = JTAG_VOLT1_PIN;
    GPIO_Init(JTAG_VOLT1_PORT, &g);
#endif

    /* 初值：TMS=1（打完 5 拍即回 Test-Logic-Reset）、TRST 放开、SRST 放开 */
    tms_write(1);
    PIN_HIGH(TRST_PORT, TRST_PIN);
#if JTAG_SRST_ENABLE
    PIN_HIGH(SRST_PORT, SRST_PIN);
#endif
#if ICE_VOLTAGE_GPIO_ENABLE
    PIN_HIGH(V0_PORT, V0_PIN);
    PIN_HIGH(V1_PORT, V1_PIN);
#endif

    /* SPI1：主机 / 8 位 / mode0 / 软件 NSS / MSB first */
    s.SPI_Direction         = SPI_Direction_2Lines_FullDuplex;
    s.SPI_Mode              = SPI_Mode_Master;
    s.SPI_DataSize          = SPI_DataSize_8b;
    s.SPI_CPOL              = SPI_CPOL_Low;
    s.SPI_CPHA              = SPI_CPHA_1Edge;
    s.SPI_NSS               = SPI_NSS_Soft;
    s.SPI_BaudRatePrescaler = ICE_TCK_CAP_MODE;
    s.SPI_FirstBit          = SPI_FirstBit_MSB;
    s.SPI_CRCPolynomial     = 7;
    SPI_Init(JTAG_SPI, &s);

    /* 软件 NSS 必须把内部 SSI 拉高，否则主模式立刻进 MODF 停摆 */
    SPI_NSSInternalSoftwareConfig(JTAG_SPI, SPI_NSSInternalSoft_Set);
    SPI_Cmd(JTAG_SPI, ENABLE);

    s_pins_in_gpio = 0;
#ifdef ICE_DEVKIT_KEYS
    /* 缓存 PC10(TCK)/PC12(TDI) 在 SPI 与 GPIO 两种模式下的 CFGHR/AFHR 位段 */
    s_fast_pin_ready = 0;
    s_fast_pin_mask = (0xFu << ((JTAG_TCK_SRC - 8u) * 4u)) |
                      (0xFu << ((JTAG_TDI_SRC - 8u) * 4u));
    s_spi_cfg_bits  = GPIOC->CFGHR     & s_fast_pin_mask;
    s_spi_af_bits   = AFIO->GPIOC_AFHR & s_fast_pin_mask;
    pins_to_gpio();
    s_gpio_cfg_bits = GPIOC->CFGHR     & s_fast_pin_mask;
    s_gpio_af_bits  = AFIO->GPIOC_AFHR & s_fast_pin_mask;
    pins_to_spi();
    s_fast_pin_ready = 1;
#endif
    jtag_hard_reset_ctrlr();          /* 顺手把 TAP 打进复位态 */
}

/* ==========================================================================
 * 对外：电压 / TRST
 * ========================================================================== */
#if JTAG_NATIVE_VIO
static void vio18_apply_sel(uint32_t sel)
{
    uint32_t prev_sel = (PWR->CTLR & PWR_CTLR_VSEL_VIO18) >> 10;
    uint32_t reset_mask = EXTI->INTENR & EXTI_Line2;

    RCC_HB1PeriphClockCmd(RCC_HB1Periph_PWR, ENABLE);
    /* PF2 (SOFT_RESET_N) sits on VIO18: guard EXTI2 during rail transition. */
    EXTI->INTENR &= ~EXTI_Line2;

    /* DS p.91: VIO18_IO_HSLV MUST be 0 before raising VIO18 above 2.7 V. */
    if (sel >= 3u) {
        AFIO->PCFR1 &= ~AFIO_PCFR1_VIO18_IO_HSLV;
    }

    /* Internal VIO18 LDO cannot sink current; pulse 100b (10 mA discharge)
     * briefly when stepping DOWN so the 2.4 uF rail drops promptly. */
    if (s_voltage_inited && (PWR->CTLR & PWR_CTLR_VIO_SWCR) && sel < prev_sel && prev_sel <= 3u) {
        uint32_t disc_us = (prev_sel - sel >= 2u) ? 250u : 120u;
        PWR->CTLR = (PWR->CTLR & ~PWR_CTLR_VSEL_VIO18) | PWR_CTLR_VIO_SWCR | (4u << 10);
        Delay_Us(disc_us);
    }

    PWR->CTLR = (PWR->CTLR & ~PWR_CTLR_VSEL_VIO18) |
        PWR_CTLR_VIO_SWCR | ((sel & 7u) << 10);
    Delay_Ms(2);

    /* Enable HSLV for 1.8 V / 2.5 V high-speed JTAG signaling; keep 0 at 3.3 V. */
    if (sel == 1u || sel == 2u) {
        AFIO->PCFR1 |= AFIO_PCFR1_VIO18_IO_HSLV;
    } else {
        AFIO->PCFR1 &= ~AFIO_PCFR1_VIO18_IO_HSLV;
    }

    EXTI_ClearITPendingBit(EXTI_Line2);
    EXTI->INTENR |= reset_mask;
}
#endif

void jtag_set_voltage(uint32_t voltage_code)
{
    if(voltage_code<1 || voltage_code>3) return;
    if(s_voltage_inited && voltage_code == s_voltage_code) return;
#if JTAG_NATIVE_VIO
    vio18_apply_sel(voltage_code);
#endif
    s_voltage_code = voltage_code;
    s_voltage_inited = 1;
#if ICE_VOLTAGE_GPIO_ENABLE
    /* 1 = 1.8 V → 00，2 = 2.5 V → 10，3 = 3.3 V → 11
     * ⚠ 这两个脚在 CH32H417 板上的实际去向取决于电平转换电路；若拿到的是
     *   官方评估板丝印之外的板子，按原理图改这里即可（协议层不关心）。*/
    switch (voltage_code) {
    case 1:  PIN_LOW(V0_PORT, V0_PIN);  PIN_LOW(V1_PORT, V1_PIN);  break;
    case 2:  PIN_HIGH(V0_PORT, V0_PIN); PIN_LOW(V1_PORT, V1_PIN);  break;
    default: PIN_HIGH(V0_PORT, V0_PIN); PIN_HIGH(V1_PORT, V1_PIN); break;
    }
#endif
}

void jtag_set_trst(int assert_low)
{
    if (assert_low) {
        PIN_LOW(TRST_PORT, TRST_PIN);
    } else {
        PIN_HIGH(TRST_PORT, TRST_PIN);
    }
}

int jtag_get_trst(void)
{
    return PIN_READ(TRST_PORT, TRST_PIN);          /* 返回引脚实际电平 */
}

/* ==========================================================================
 * 对外：复位
 * ========================================================================== */
/* TCK 连打 TMS=1 ≥5 拍 → TAP 回 Test-Logic-Reset。
 * 用硬件 SPI 一次送 1 字节 = 8 拍，多出来的 3 拍仍停在复位态，无害。 */
void jtag_hard_reset_ctrlr(void)
{
    uint8_t z = 0x00;

    jtag_set_trst(0);
    tms_write(1);
    if(s_force_gpio) { pins_to_gpio(); bb_element(0xff,0,NULL); return; }
    pins_to_spi();
    spi_xfer(&z, 1, NULL);
}

void jtag_hard_reset_kit(void)
{
    jtag_hard_reset_kit_ms(0);
}

void jtag_hard_reset_kit_ms(uint32_t ms)
{
    if (ms == 0) {
        ms = 140;
    }
    if (ms > 5000) {
        ms = 5000;
    }
#if JTAG_SRST_ENABLE
    PIN_LOW(SRST_PORT, SRST_PIN);
    Delay_Ms(ms);
    PIN_HIGH(SRST_PORT, SRST_PIN);
    Delay_Ms(2);
#else
    (void)ms; /* ADI 14-pin connector exposes TAP reset only. */
#endif
}

/* ==========================================================================
 * 对外：核心移位
 *   tms/tdi 每个字节 = 8 个 JTAG 时钟，bit7 最先出；tdo 为 NULL 时不采集。
 *   返回 0 表示成功。
 * ========================================================================== */
int jtag_shift_pairs(const uint8_t *tms, const uint8_t *tdi,
                     uint8_t *tdo, size_t elems)
{
    size_t i = 0;

    while (i < elems) {
        uint8_t t = tms[i];
        size_t  j = i + 1;

        /* 找出 TMS 同值的最长连续段 */
        while (j < elems && tms[j] == t) {
            j++;
        }

        if (!s_force_gpio && (t == 0x00 || t == 0xFF)) {
            /* 常量 TMS：整段交给硬件 SPI（这是 99% 的数据量） */
            tms_write(t);
            pins_to_spi();
            if(spi_xfer(tdi ? (tdi + i) : NULL, (uint32_t)(j - i),
                     tdo ? (tdo + i) : NULL)) return -1;
        } else {
            /* 混合 TMS：切回 GPIO 逐位敲（只在这几个换态字节上发生） */
            pins_to_gpio();
            {
                size_t k;
                for (k = i; k < j; k++) {
                    bb_element(tms[k], tdi ? tdi[k] : 0x00,
                               tdo ? &tdo[k] : NULL);
                }
            }
        }
        i = j;
    }
    return 0;
}

/* Management diagnostics, independent of CCES scan packet parsing.
 * Samples are sequential GPIOC/GPIOD pad readbacks at bit-bang phases;
 * they are NOT an asynchronous UHSIF capture of SPI traffic. */
static uint8_t diag_clock(unsigned tms, unsigned tdi)
{
    if(tms) PIN_HIGH(TMS_PORT,TMS_PIN); else PIN_LOW(TMS_PORT,TMS_PIN);
    if(tdi) PIN_HIGH(TDI_PORT,TDI_PIN); else PIN_LOW(TDI_PORT,TDI_PIN);
    Delay_Us(s_half_us); sample_pins();
    PIN_HIGH(TCK_PORT,TCK_PIN); Delay_Us(s_half_us); sample_pins();
    uint8_t v=PIN_READ(TDO_PORT,TDO_PIN);
    PIN_LOW(TCK_PORT,TCK_PIN); return v;
}

uint32_t jtag_diagnostic(uint32_t action,const uint8_t *p,uint16_t n,uint8_t out[56])
{
    uint32_t words[14]={0};
    if(action==0) {
        words[0]=0x3347544a; words[1]=SystemCoreClock;
        words[2]=pin_levels(); words[3]=PWR->CTLR; words[4]=AFIO->PCFR1;
        words[5]=JTAG_SPI->CTLR1; words[6]=JTAG_SPI->STATR;
        words[7]=s_spi_errors; words[8]=s_force_gpio; words[9]=s_half_us;
        words[10]=s_trace_count; words[11]=s_voltage_code;
        words[12]=GPIOC->INDR; words[13]=GPIOD->INDR;
        memcpy(out,words,56); return 0;
    }
    if(action==1) {
        uint32_t id=0;
        pins_to_gpio(); jtag_set_trst(0);
        s_trace_count=0; s_trace_armed=1;
        for(unsigned i=0;i<8;i++) diag_clock(1,0);
        diag_clock(0,0); /* Run-Test/Idle */
        diag_clock(1,0); diag_clock(0,0); diag_clock(0,0); /* Shift-DR */
        for(unsigned i=0;i<32;i++) id|=(uint32_t)diag_clock(i==31,0)<<i;
        diag_clock(1,0); diag_clock(0,0); /* Update-DR -> Idle */
        s_trace_armed=0;
        memcpy(out,&id,4); memcpy(out+4,&s_trace_count,4);
        return 0;
    }
    if(action==2) {
        if(n!=2 || p[0]>1 || !p[1] || p[1]>100) return 2;
        s_force_gpio=p[0]; s_half_us=p[1]; return 0;
    }
    if(action==3) {
        if(n!=1 || p[0]>1) return 2;
        s_trace_armed=p[0]; if(p[0]) s_trace_count=0; return 0;
    }
    if(action==4) {
        uint8_t tms[27],tdi[27];
        if(!n || (n&1) || n>54) return 2;
        for(unsigned i=0;i<n/2;i++) { tms[i]=p[i*2]; tdi[i]=p[i*2+1]; }
        return jtag_shift_pairs(tms,tdi,out,n/2)?4:0;
    }
    if(action==8) {
        if(n!=1 || p[0]>3) return 2;
#if JTAG_NATIVE_VIO
        vio18_apply_sel(p[0]);
#endif
        s_voltage_code = p[0];
        s_voltage_inited = 1;
        words[0]=PWR->CTLR; words[1]=PWR->CSR; words[2]=AFIO->PCFR1; words[3]=s_voltage_code;
        memcpy(out,words,56); return 0;
    }
    if(action==7) {
        GPIO_InitTypeDef g={0};
        pins_to_gpio(); g.GPIO_Pin=JTAG_TCK_PIN;
        g.GPIO_Mode=GPIO_Mode_IN_FLOATING; GPIO_Init(JTAG_TCK_PORT,&g);
        g.GPIO_Mode=GPIO_Mode_IPU; GPIO_Init(JTAG_TCK_PORT,&g);
        Delay_Us(100); words[0]=JTAG_TCK_PORT->INDR; words[1]=pin_levels();
        g.GPIO_Mode=GPIO_Mode_IPD; GPIO_Init(JTAG_TCK_PORT,&g);
        Delay_Us(100); words[2]=JTAG_TCK_PORT->INDR; words[3]=pin_levels();
        g.GPIO_Mode=GPIO_Mode_IN_FLOATING; GPIO_Init(JTAG_TCK_PORT,&g);
        Delay_Us(100); words[4]=JTAG_TCK_PORT->INDR; words[5]=pin_levels();
        PIN_LOW(TCK_PORT,TCK_PIN);
        g.GPIO_Mode=GPIO_Mode_Out_PP;g.GPIO_Speed=GPIO_Speed_Very_High;
        GPIO_Init(JTAG_TCK_PORT,&g); /* return to a safe low output */
        memcpy(out,words,56); return 0;
    }
    if(action==6) {
        if(n!=1 || p[0]>7) return 2;
        pins_to_gpio();
        if(p[0]&1) PIN_HIGH(TCK_PORT,TCK_PIN); else PIN_LOW(TCK_PORT,TCK_PIN);
        if(p[0]&2) PIN_HIGH(TMS_PORT,TMS_PIN); else PIN_LOW(TMS_PORT,TMS_PIN);
        if(p[0]&4) PIN_HIGH(TDI_PORT,TDI_PIN); else PIN_LOW(TDI_PORT,TDI_PIN);
        Delay_Us(10);
    }
    if(action==5 || action==6) {
        words[0]=GPIOC->CFGHR; words[1]=AFIO->GPIOC_AFHR;
        words[2]=GPIOC->OUTDR; words[3]=GPIOC->INDR;
        words[4]=GPIOD->CFGHR; words[5]=AFIO->GPIOD_AFHR;
        words[6]=GPIOD->OUTDR; words[7]=GPIOD->INDR;
        words[8]=RCC->HB1PCENR; words[9]=RCC->HB2PCENR;
        words[10]=AFIO->PCFR1; words[11]=GPIOC->LCKR;
        words[12]=PWR->CTLR; words[13]=pin_levels();
        memcpy(out,words,56); return 0;
    }
    return 1;
}

void jtag_pin_trace_read(uint32_t offset,uint8_t out[56])
{
    memcpy(out,&s_trace_count,4); memcpy(out+4,&offset,4);
    for(unsigned i=0;i<6 && offset+i<s_trace_count;i++)
        memcpy(out+8+i*8,&s_pin_trace[offset+i],8);
}

#ifdef ICE_SCOPE_TOGGLE
/* Scope-only APP. DSP disconnected: even TDO/EMU temporarily become outputs.
 * GPIO owns every pad; neither SPI3 nor UHSIF is used for this waveform. */
static uint32_t scope_tick,scope_edges,scope_level,scope_high_seen,scope_low_seen;
static uint32_t scope_cycle(void)
{
    uint32_t v; __asm volatile("rdcycle %0":"=r"(v)); return v;
}
void jtag_scope_init(void)
{
    GPIO_InitTypeDef g={0};
    SPI_Cmd(JTAG_SPI,DISABLE);
    g.GPIO_Mode=GPIO_Mode_Out_PP;g.GPIO_Speed=GPIO_Speed_Very_High;
    GPIOC->BCR=GPIO_Pin_10|GPIO_Pin_11|GPIO_Pin_12;
    GPIOD->BCR=GPIO_Pin_10|GPIO_Pin_11|GPIO_Pin_12;
    for(unsigned i=10;i<=12;i++) {
        GPIO_PinAFConfig(GPIOC,i,GPIO_AF0);
        GPIO_PinAFConfig(GPIOD,i,GPIO_AF0);
    }
    g.GPIO_Pin=GPIO_Pin_10|GPIO_Pin_11|GPIO_Pin_12;
    GPIO_Init(GPIOC,&g);GPIO_Init(GPIOD,&g);
    scope_edges=scope_level=scope_high_seen=scope_low_seen=0;
    scope_tick=scope_cycle();
}
void jtag_scope_poll(void)
{
    uint32_t now=scope_cycle();
    if((uint32_t)(now-scope_tick)<SystemCoreClock/2000u) return;
    uint32_t levels=pin_levels();
    scope_high_seen|=levels;scope_low_seen|=(~levels)&63u;
    /* Reschedule from now: no burst of catch-up edges after USB management. */
    scope_tick=now;scope_level^=1;++scope_edges;
    if(scope_level) {
        GPIOC->BSHR=GPIO_Pin_10|GPIO_Pin_11|GPIO_Pin_12;
        GPIOD->BSHR=GPIO_Pin_10|GPIO_Pin_11|GPIO_Pin_12;
    } else {
        GPIOC->BCR=GPIO_Pin_10|GPIO_Pin_11|GPIO_Pin_12;
        GPIOD->BCR=GPIO_Pin_10|GPIO_Pin_11|GPIO_Pin_12;
    }
}
void jtag_scope_status(uint8_t out[56])
{
    uint32_t w[14]={0x504f4353,SystemCoreClock,500,scope_edges,scope_level,
        scope_high_seen,scope_low_seen,GPIOC->OUTDR,GPIOC->INDR,
        GPIOD->OUTDR,GPIOD->INDR,GPIOC->CFGHR,GPIOD->CFGHR,JTAG_SPI->CTLR1};
    memcpy(out,w,56);
}
#endif
