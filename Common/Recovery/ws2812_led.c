/* Single WS2812 status LED driven by hardware TIM8_CH1N on PA5 (AF3, VDDIO 3.3V).
 *
 * Linked with ICE_ENABLE_USBSS_UHSIF:
 * - Default V1.0 (ICE_ENABLE_USBSS_UHSIF == 0): pure hardware TIM8_UP + DMA1_Channel1
 *   streaming from shared SRAM (.usb_dma). CPU only fills 26 uint16_t duty slots
 *   (< 0.5 us) and returns immediately, enabling smooth 40 Hz flashing effects
 *   even during 25 MHz JTAG traffic with zero CPU blocking.
 * - Diagnostic build (ICE_ENABLE_USBSS_UHSIF == 1): zero-DMA polling fallback
 *   that stays silent during active scans to avoid bus contention with UHSIF.
 */
#include "ws2812_led.h"
#include "board_cfg.h"
#include "ch32h417_conf.h"
#include "debug.h"
#include "recovery.h"

#if defined(Core_V5F) && defined(ICE_DEVKIT_KEYS)

#define WS2812_USE_DMA (!ICE_ENABLE_USBSS_UHSIF)

static uint16_t s_period = 125u;
static uint16_t s_t0h    = 35u;
static uint16_t s_t1h    = 80u;
static uint8_t  s_ready;
#if !WS2812_USE_DMA
static uint8_t  s_scan_busy;
#endif

static uint32_t s_boot_cycle;
static uint32_t s_last_frame_cycle;
static uint32_t s_last_act_cycle;
static uint32_t s_last_err_cycle;
static uint8_t  s_has_act;
static uint8_t  s_has_err;
#if !WS2812_USE_DMA
static uint8_t  s_act_latched;
#else
/* 24 GRB bits + 2 trailing 0 slots (idle LOW). Must live in shared main SRAM
 * (.usb_dma) because DMA1 cannot access V5F private DTCM. */
#define WS2812_DMA_SLOTS     26u
#define DMAMUX_REQ_TIM8_UP   36u
static __attribute__((section(".usb_dma"), aligned(4))) uint16_t s_dma_buf[WS2812_DMA_SLOTS];
#endif
static uint32_t s_frame_ms;
static uint8_t  s_led_mode;
static uint8_t  s_burn;

static inline uint32_t rd_cycle(void)
{
    uint32_t v;
    __asm volatile("csrr %0, cycle" : "=r"(v));
    return v;
}

/* Smooth 0..255 quadratic ease-in-out breathing curve (no float math). */
static uint8_t breath_curve(uint32_t phase_256)
{
    uint32_t x = phase_256 & 0xFFu;
    if (x >= 128u) x = 255u - x;        /* 0..127 */
    uint32_t y;
    if (x < 64u) {
        y = (x * x) >> 5;               /* 0..128 */
    } else {
        uint32_t t = 127u - x;
        y = 255u - ((t * t) >> 5);      /* 128..255 */
    }
    return (uint8_t)y;
}

/* Integer HSV (h: 0..255, s: 0..255, v: 0..255) -> RGB */
static void hsv_to_rgb(uint8_t h, uint8_t s, uint8_t v,
                       uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (!s) { *r = *g = *b = v; return; }
    uint32_t region = h / 43u;
    uint32_t rem    = (h - region * 43u) * 6u;
    uint32_t p = ((uint32_t)v * (255u - s)) >> 8;
    uint32_t q = ((uint32_t)v * (255u - (((uint32_t)s * rem) >> 8))) >> 8;
    uint32_t t = ((uint32_t)v * (255u - (((uint32_t)s * (255u - rem)) >> 8))) >> 8;
    switch (region) {
        case 0:  *r = v; *g = (uint8_t)t; *b = (uint8_t)p; break;
        case 1:  *r = (uint8_t)q; *g = v; *b = (uint8_t)p; break;
        case 2:  *r = (uint8_t)p; *g = v; *b = (uint8_t)t; break;
        case 3:  *r = (uint8_t)p; *g = (uint8_t)q; *b = v; break;
        case 4:  *r = (uint8_t)t; *g = (uint8_t)p; *b = v; break;
        default: *r = v; *g = (uint8_t)p; *b = (uint8_t)q; break;
    }
}

#if WS2812_USE_DMA
static void ws2812_send_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_ready) return;

    uint32_t grb = ((uint32_t)g << 16) | ((uint32_t)r << 8) | (uint32_t)b;
    TIM_TypeDef *tim = TIM8;

    /* Stop previous transfer (completed ~24.9 ms ago at 40 Hz) */
    tim->CTLR1     &= (uint16_t)~TIM_CEN;
    tim->DMAINTENR &= (uint16_t)~TIM_UDE;
    DMA1_Channel1->CFGR &= (uint32_t)~DMA_CFGR1_EN;

    for (unsigned i = 0; i < 24u; i++) {
        s_dma_buf[i] = (grb & (1u << (23u - i))) ? s_t1h : s_t0h;
    }
    s_dma_buf[24] = 0u;
    s_dma_buf[25] = 0u;
    __asm volatile("fence rw,rw" ::: "memory");

    /* Latch shadow CH1CVR = 0 with UDE masked so UG does not trigger DMA */
    tim->CH1CVR = 0u;
    tim->CNT    = 0u;
    tim->SWEVGR = TIM_UG;
    tim->INTFR  = 0u;

    /* One-shot 16-bit M2P DMA: TIM8_UP -> DMA1_Channel1 -> TIM8->CH1CVR */
    DMA1->INTFCR        = DMA_GIF1 | DMA_TCIF1 | DMA_HTIF1 | DMA_TEIF1;
    DMA1_Channel1->CNTR = WS2812_DMA_SLOTS;
    DMA1_Channel1->CFGR = DMA_DIR_PeripheralDST |
                          DMA_MemoryInc_Enable |
                          DMA_PeripheralDataSize_HalfWord |
                          DMA_MemoryDataSize_HalfWord |
                          DMA_Mode_Normal |
                          DMA_Priority_Low |
                          DMA_CFGR1_EN;

    tim->DMAINTENR |= TIM_UDE;
    tim->CTLR1     |= TIM_CEN;
}
#else
static void ws2812_send_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_ready) return;

    uint32_t grb = ((uint32_t)g << 16) | ((uint32_t)r << 8) | (uint32_t)b;
    TIM_TypeDef *tim = TIM8;

    /* Start from a clean LOW slot so bit 23 begins on an exact hardware UEV. */
    tim->CTLR1 &= (uint16_t)~TIM_CEN;
    tim->CH1CVR = 0u;
    tim->CNT    = 0u;
    tim->SWEVGR = TIM_UG;
    tim->INTFR  = (uint16_t)~TIM_UIF;

    tim->CH1CVR = (grb & (1u << 23)) ? s_t1h : s_t0h;
    tim->CTLR1 |= TIM_CEN;

    for (int bit = 22; bit >= 0; bit--) {
        uint32_t budget = 20000u;
        while (!(tim->INTFR & TIM_UIF)) {
            if (!--budget) { tim->CH1CVR = 0u; tim->CTLR1 &= (uint16_t)~TIM_CEN; return; }
        }
        tim->INTFR  = (uint16_t)~TIM_UIF;
        tim->CH1CVR = (grb & (1u << bit)) ? s_t1h : s_t0h;
    }

    {
        uint32_t budget = 20000u;
        while (!(tim->INTFR & TIM_UIF)) {
            if (!--budget) { tim->CH1CVR = 0u; tim->CTLR1 &= (uint16_t)~TIM_CEN; return; }
        }
        tim->INTFR  = (uint16_t)~TIM_UIF;
        tim->CH1CVR = 0u;
    }

    {
        uint32_t budget = 20000u;
        while (!(tim->INTFR & TIM_UIF)) {
            if (!--budget) break;
        }
        tim->INTFR  = (uint16_t)~TIM_UIF;
        tim->CTLR1 &= (uint16_t)~TIM_CEN;
    }
}
#endif

void ws2812_init(void)
{
    GPIO_InitTypeDef g;

    RCC_HB2PeriphClockCmd(RCC_HB2Periph_GPIOA | RCC_HB2Periph_AFIO | RCC_HB2Periph_TIM8, ENABLE);

    /* PA5 -> TIM8_CH1N (AF3, VDDIO 3.3V domain) */
    GPIO_PinAFConfig(GPIOA, GPIO_PinSource5, GPIO_AF3);
    g.GPIO_Pin   = GPIO_Pin_5;
    g.GPIO_Mode  = GPIO_Mode_AF_PP;
    g.GPIO_Speed = GPIO_Speed_Very_High;
    GPIO_Init(GPIOA, &g);

    /* Self-calibrate TIM8 clock against V5F 400 MHz cycle counter (~10 us). */
    TIM8->CTLR1  = 0u;
    TIM8->PSC    = 0u;
    TIM8->ATRLR  = 0xFFFFu;
    TIM8->CNT    = 0u;
    TIM8->SWEVGR = TIM_UG;
    TIM8->CTLR1  = TIM_CEN;

    uint32_t c0 = rd_cycle();
    uint16_t t0 = TIM8->CNT;
    while ((uint32_t)(rd_cycle() - c0) < 4000u) {}
    uint16_t t1 = TIM8->CNT;
    uint32_t c1 = rd_cycle();
    TIM8->CTLR1 = 0u;

    uint32_t dt = (uint16_t)(t1 - t0);
    uint32_t dc = c1 - c0;
    uint32_t period = (dc && dt) ? ((dt * (SystemCoreClock / 800000u) + (dc >> 1)) / dc) : 125u;
    if (period < 40u || period > 1000u) period = 125u;

    s_period = (uint16_t)period;
    s_t0h    = (uint16_t)((period * 28u) / 100u);   /* ~350 ns */
    s_t1h    = (uint16_t)((period * 64u) / 100u);   /* ~800 ns */

    /* Configure TIM8 CH1N in PWM1 mode with preload + MOE, idle LOW. */
    TIM8->PSC     = 0u;
    TIM8->ATRLR   = (uint16_t)(s_period - 1u);
    TIM8->CH1CVR  = 0u;
    TIM8->CHCTLR1 = (uint16_t)(TIM_OC1PE | TIM_OC1M_2 | TIM_OC1M_1); /* PWM1 + OC1PE */
    TIM8->CCER    = TIM_CC1NE;                                       /* CC1E=0, CC1NE=1, CC1NP=0 */
    TIM8->BDTR    = TIM_MOE;
    TIM8->CTLR1   = TIM_ARPE;
    TIM8->DMAINTENR = 0u;
    TIM8->SWEVGR  = TIM_UG;
    TIM8->INTFR   = 0u;

    /* Guard against polarity inversion: if idle PA5 reads HIGH, flip CC1NP. */
    Delay_Us(2);
    if (GPIOA->INDR & GPIO_Pin_5) {
        TIM8->CCER |= TIM_CC1NP;
    }

#if WS2812_USE_DMA
    RCC_HBPeriphClockCmd(RCC_HBPeriph_DMA1, ENABLE);
    /* DMAMUX channel 0 (DMA1_Channel1) <- TIM8_UP (request 36, stored as 35) */
    DMAMUX->CFGR0_3 = (DMAMUX->CFGR0_3 & ~0x7Fu) | (DMAMUX_REQ_TIM8_UP - 1u);
    DMA1_Channel1->CFGR  = 0u;
    DMA1_Channel1->PADDR = (uint32_t)&TIM8->CH1CVR;
    DMA1_Channel1->MADDR = (uint32_t)s_dma_buf;
#endif

    s_ready = 1u;
    s_boot_cycle = rd_cycle();
    s_last_frame_cycle = s_boot_cycle;
    s_frame_ms = 0u;
    ws2812_send_rgb(0u, 0u, 0u);
}

void ws2812_notify_activity(void)
{
    s_last_act_cycle = rd_cycle();
    s_has_act = 1u;
}

void ws2812_notify_error(void)
{
    s_last_err_cycle = rd_cycle();
    s_has_err = 1u;
}

void ws2812_set_scan_busy(int busy)
{
#if !WS2812_USE_DMA
    s_scan_busy = busy ? 1u : 0u;
#else
    (void)busy;
#endif
}

void ws2812_set_mode(uint8_t mode)
{
    s_led_mode = mode;
}

void ws2812_set_burn(uint8_t active)
{
    s_burn = active ? 1u : 0u;
}

void ws2812_poll(void)
{
    if (!s_ready) return;
#if !WS2812_USE_DMA
    if (s_scan_busy) return;
#endif

    uint32_t now = rd_cycle();
    /* Refresh every 25 ms (~40 Hz) = 10,000,000 cycles @ 400 MHz */
    uint32_t interval = SystemCoreClock / 40u;
    if ((uint32_t)(now - s_last_frame_cycle) < interval) return;
    s_last_frame_cycle = now;
    s_frame_ms += 25u;

    uint8_t r = 0, g = 0, b = 0;

    /* Expire transient error (1.5 s) and activity (250 ms) windows */
    uint32_t cyc_per_ms = SystemCoreClock / 1000u;
    if (s_has_err && (uint32_t)(now - s_last_err_cycle) > 1500u * cyc_per_ms) {
        s_has_err = 0u;
    }
    if (s_has_act && (uint32_t)(now - s_last_act_cycle) > 250u * cyc_per_ms) {
        s_has_act = 0u;
    }

#if !WS2812_USE_DMA
    /* Non-DMA UHSIF diagnostic build: latch activity color once and stay quiet. */
    if (s_has_act && !s_has_err) {
        if (!s_act_latched) {
            s_act_latched = 1u;
            hsv_to_rgb(108u, 220u, 42u, &r, &g, &b);
            ws2812_send_rgb(r, g, b);
        }
        return;
    }
    s_act_latched = 0u;
#endif

    if (s_frame_ms < 1200u) {
        /* 1. Power-on rainbow sweep (1.2 s) */
        uint8_t hue = (uint8_t)((s_frame_ms * 255u) / 1200u);
        uint8_t val = (s_frame_ms < 200u) ? (uint8_t)((s_frame_ms * 36u) / 200u) : 36u;
        hsv_to_rgb(hue, 240u, val, &r, &g, &b);
    } else if (s_has_err) {
        /* 2. Error alert: red double-pulse */
        uint32_t phase = (s_frame_ms / 100u) & 3u;
        r = (phase == 0u || phase == 2u) ? 48u : 4u;
    } else if (s_burn) {
        /* 2b. USBI EEPROM burn: amber-crimson rapid pulse (~6 Hz) */
        uint8_t br  = breath_curve((s_frame_ms * 3u / 2u) & 0xFFu);
        uint8_t val = (uint8_t)(10u + ((uint32_t)br * 44u) / 255u);
        hsv_to_rgb(6u, 245u, val, &r, &g, &b);
    } else if (s_has_act) {
        /* 3. Active traffic (DMA mode): emerald-cyan (ICE-2000) or magenta (USBI) */
        uint8_t br  = breath_curve((s_frame_ms * 2u) & 0xFFu);
        uint8_t val = (uint8_t)(12u + ((uint32_t)br * 42u) / 255u);
        hsv_to_rgb(s_led_mode ? 212u : 108u, 220u, val, &r, &g, &b);
    } else if (!composite_configured()) {
        /* 4. Waiting for USB enumeration: warm amber breathing (~2.5 s) */
        uint8_t br  = breath_curve((s_frame_ms / 10u) & 0xFFu);
        uint8_t val = (uint8_t)(2u + ((uint32_t)br * 28u) / 255u);
        hsv_to_rgb(24u, 245u, val, &r, &g, &b);
    } else if (s_led_mode) {
        /* 5b. USBI ready & idle: royal violet-to-indigo breathing (~3.2 s) */
        uint8_t br  = breath_curve((s_frame_ms / 13u) & 0xFFu);
        uint8_t hue = (uint8_t)(192u + (((uint32_t)breath_curve((s_frame_ms / 25u) & 0xFFu) * 28u) >> 8));
        uint8_t val = (uint8_t)(4u + ((uint32_t)br * 28u) / 255u);
        hsv_to_rgb(hue, 235u, val, &r, &g, &b);
    } else {
        /* 5a. ICE-2000 ready & idle: calm aurora cyan-to-blue breathing (~3.2 s) */
        uint8_t br  = breath_curve((s_frame_ms / 13u) & 0xFFu);
        uint8_t hue = (uint8_t)(132u + (((uint32_t)breath_curve((s_frame_ms / 25u) & 0xFFu) * 38u) >> 8));
        uint8_t val = (uint8_t)(4u + ((uint32_t)br * 28u) / 255u);
        hsv_to_rgb(hue, 235u, val, &r, &g, &b);
    }

    ws2812_send_rgb(r, g, b);
}

#else

void ws2812_init(void) {}
void ws2812_poll(void) {}
void ws2812_notify_activity(void) {}
void ws2812_notify_error(void) {}
void ws2812_set_scan_busy(int busy) { (void)busy; }
void ws2812_set_mode(uint8_t mode) { (void)mode; }
void ws2812_set_burn(uint8_t active) { (void)active; }

#endif
