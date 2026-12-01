/* Diagnostic acquisition using WCH's supplied UHSIF object, not CPU samples.
 * Scratch SRAM 0x20164000..0x2016bfff is outside USB, ICEPAC and reset cookie.
 * No rearming: each DMA socket can be filled once, so host latency cannot
 * overwrite a completed capture. DSP must be disconnected for stimulus. */
#include "uhsif_capture.h"
#include "ch32h417_conf.h"
#include "debug.h"
#include "ice2000_proto.h"
#include "../Vendor/UHSIF/ch32h417_uhsif.h"
#include <string.h>
#if defined(Core_V5F)
#define CAP ((uint8_t *)0x20164000u)
static volatile uint32_t done[2],calls[2];
static uint32_t valid,err,divider;
static uint8_t s_armed,s_running,s_ready,s_target_scan,s_scan_seen;
static uint32_t s_start_cycle;
static inline uint32_t read_cycle(void)
{
    uint32_t v;
    __asm volatile("csrr %0, cycle" : "=r"(v));
    return v;
}
void UHSIF_Line0_IN_Callback(uint32_t n) { done[0]=n; ++calls[0]; }
void UHSIF_Line1_IN_Callback(uint32_t n) { done[1]=n; ++calls[1]; }
void UHSIF_Line2_IN_Callback(uint32_t n) { (void)n; }
void UHSIF_Line3_IN_Callback(uint32_t n) { (void)n; }
void UHSIF_Line0_OUT_Callback(void) {}
void UHSIF_Line1_OUT_Callback(void) {}
void UHSIF_Line2_OUT_Callback(void) {}
void UHSIF_Line3_OUT_Callback(void) {}

static void report(uint8_t out[56])
{
    uint32_t w[14]={0x31414855,32,divider,valid,done[0],done[1],calls[0],calls[1],err,
        GPIOC->INDR,GPIOD->INDR,AFIO->PCFR1,UHSIF_Para.Width_Bit,UHSIF_Get_Ver()};
    memcpy(out,w,56);
}
static uint32_t setup_uhsif_preserve_pads(uint8_t clk_div)
{
    /* Preserve pads in use by the application. UHSIF's generic library GPIO
     * setup includes all width-dependent pads and would otherwise steal them. */
    uint32_t cc=GPIOC->CFGHR,dc=GPIOD->CFGHR,fl=GPIOF->CFGLR,al=GPIOA->CFGLR,ah=GPIOA->CFGHR;
    uint32_t c_af=AFIO->GPIOC_AFHR,d_af=AFIO->GPIOD_AFHR,a_afl=AFIO->GPIOA_AFLR;
    uint32_t reset_mask=EXTI->INTENR & EXTI_Line2;
    done[0]=done[1]=calls[0]=calls[1]=0; valid=err=0; divider=clk_div+1;
    s_armed=s_running=s_ready=0; s_scan_seen=0;
    memset(CAP,0xa5,32768);
    UHSIF_Start(DISABLE);
    /* PF2 is among the library's generic width-dependent pads. Mask its
     * cross-core software-reset interrupt during GPIO reconfiguration. */
    EXTI->INTENR &= ~EXTI_Line2;
    err=UHSIF_GPIO_Init(DEF_UHSIF_SLAVE_FPGA_MODE,DEF_UHSIF_PINREMAP2,
        DEF_UHSIF_CLKREMAP1,clk_div,DEF_UHSIF_DATA_BIT32);
    if(err) {
        GPIOF->CFGLR=fl; EXTI_ClearITPendingBit(EXTI_Line2);
        EXTI->INTENR|=reset_mask; return 4;
    }
    UHSIF_Cfg();
    err=UHSIF_Line_Cfg(DEF_LINE0,DEF_LINE_DIR_IN,DEF_BUFF_COUNT_1,CAP,1);
    if(!err) err=UHSIF_Line_Cfg(DEF_LINE1,DEF_LINE_DIR_IN,DEF_BUFF_COUNT_1,CAP+16384,1);
    /* Restore only data pads used by this board; leave the library's handshake
     * GPIOs and PC0 acquisition clock intact. Preserve PF2 soft reset. */
    GPIOC->CFGHR=cc; GPIOD->CFGHR=dc; GPIOF->CFGLR=fl; GPIOA->CFGLR=al; GPIOA->CFGHR=ah;
    AFIO->GPIOC_AFHR=c_af; AFIO->GPIOD_AFHR=d_af; AFIO->GPIOA_AFLR=a_afl;
    EXTI_ClearITPendingBit(EXTI_Line2); EXTI->INTENR|=reset_mask;
    if(err) return 4;
    NVIC_SetAllocateIRQ(UHSIF_IRQn,Core_ID_V5F); NVIC_EnableIRQ(UHSIF_IRQn);
    return 0;
}
void uhsif_capture_abort(void)
{
    if(s_armed || s_running) {
        UHSIF_Start(DISABLE);
        NVIC_DisableIRQ(UHSIF_IRQn);
    }
    s_armed=s_running=s_ready=0;
}
void uhsif_on_jtag_scan_start(void)
{
    if(!s_armed) return;
    if(++s_scan_seen < s_target_scan) return;
    s_armed=0; s_running=1;
    s_start_cycle=read_cycle();
    UHSIF_Start(ENABLE);
}
void uhsif_capture_poll(void)
{
    if(!s_running) return;
    uint32_t elapsed=(uint32_t)(read_cycle()-s_start_cycle);
    /* At 6.25 MS/s, 32 KiB takes 1.31 ms; allow 20 ms (~8M cycles) fallback. */
    if((done[0] && done[1]) || elapsed > 8000000u) {
        UHSIF_Start(DISABLE);
        NVIC_DisableIRQ(UHSIF_IRQn);
        if(done[0]) valid=16384;
        if(done[0] && done[1]) valid=32768;
        s_running=0; s_ready=1;
    }
}
uint32_t uhsif_capture_ready_bytes(void)
{
    return s_ready ? valid : 0;
}
int uhsif_capture_is_active(void)
{
    return (int)s_running;
}
uint32_t uhsif_capture_command(uint32_t action,const uint8_t *p,uint16_t n,uint8_t out[56])
{
    if(action==0) { report(out); return 0; }
    if(action==2) { uhsif_capture_abort(); report(out); return 0; }
    if(action>=0x10000u) {
        uint32_t off=action-0x10000u;
        if(off>=valid) return 2;
        memcpy(out,CAP+off,valid-off<56?valid-off:56); return 0;
    }
    if(action!=1 || n!=2 || p[0]>63 || p[1]>63) return 2;
    /* Transparent passive modes (7 = 1st raw scan, 8 = 2nd, 9 = 3rd, ...):
     * pre-arm UHSIF and immediately return without touching JTAG pads or
     * delaying USBHS polling. Hardware DMA starts at the scan boundary. */
    if(p[1]>=7) {
        uint32_t rc=setup_uhsif_preserve_pads(p[0]);
        if(!rc) { s_target_scan=(uint8_t)(p[1]-6u); s_armed=1; }
        report(out); return rc;
    }
    uint32_t cc=GPIOC->CFGHR;
    uint8_t scratch[56];
    uint32_t rc=setup_uhsif_preserve_pads(p[0]);
    if(!rc) {
        UHSIF_Start(ENABLE);
        if(p[1] && p[1]<=4) {
            /* Six-pad observations are independent of the DMA buffer. */
            for(unsigned i=0;i<24;i++) {
                uint8_t mask=p[1]==1?7:p[1]==2?1:p[1]==3?2:4;
                uint8_t v=(i&1)?mask:0;
                jtag_diagnostic(6,&v,1,scratch);
            }
        } else if(p[1]==5) {
            /* Disconnected TDO input: alternate weak pulls, never drive it. */
            GPIO_InitTypeDef g={0};
            for(unsigned i=0;i<24;i++) {
                g.GPIO_Pin=GPIO_Pin_11;
                g.GPIO_Mode=(i&1)?GPIO_Mode_IPU:GPIO_Mode_IPD;
                GPIO_Init(GPIOC,&g); Delay_Us(10);
            }
            GPIOC->CFGHR=cc;
        } else if(p[1]==6) {
            uint8_t conf[2]={0,5},data[32];
            for(unsigned i=0;i<16;i++) { data[i*2]=0;data[i*2+1]=0xaa; }
            jtag_diagnostic(2,conf,2,scratch);
            jtag_diagnostic(4,data,32,scratch);
        }
        Delay_Ms(3);
        UHSIF_Start(DISABLE);
        NVIC_DisableIRQ(UHSIF_IRQn);
        if(done[0]) valid=16384;
        if(done[0] && done[1]) valid=32768;
        s_ready=1;
    }
    { uint8_t zero=0; jtag_diagnostic(6,&zero,1,scratch); }
    report(out); return rc;
}
#else
uint32_t uhsif_capture_command(uint32_t a,const uint8_t *p,uint16_t n,uint8_t out[56])
{ (void)a;(void)p;(void)n;memset(out,0,56);return 4; }
void uhsif_capture_poll(void) {}
void uhsif_capture_abort(void) {}
void uhsif_on_jtag_scan_start(void) {}
uint32_t uhsif_capture_ready_bytes(void) { return 0; }
int uhsif_capture_is_active(void) { return 0; }
#endif
