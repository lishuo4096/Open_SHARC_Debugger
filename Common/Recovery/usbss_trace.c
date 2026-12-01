/* USBSS side channel, independent of the USBHS ADI device.
 * PHY/link/chain sequences adapted from WCH's ch32h417_usbss_device.c and
 * ch32h417_usbss_it.c in CH32H417_Logic_Analyzer_2v0 (2026/05/18).
 * WCH portions may be used only with Nanjing Qinheng microcontrollers.
 * Endpoint handling is polled; time-critical LMP replies use a V5F IRQ.
 * There is deliberately no USB2 fallback and no access to USBHS registers.
 */
#include "usbss_trace.h"
#include "recovery.h"
#include "descriptors.h"
#include "ch32h417_conf.h"
#include "debug.h"
#include "uhsif_capture.h"
#include <string.h>
#if defined(ICE_APP) && defined(Core_V5F)
#define DMA __attribute__((section(".usb_dma"),aligned(64)))
static DMA uint8_t ep0[512],rx[1024],tx[1024];
static uint8_t analyzer_mode,bulk_part,bulk_busy,bulk_wait_cap,logic_sys=0x18;
static uint8_t stimulus=1;
static uint8_t last[64];
static volatile uint8_t configured,active;
static uint8_t address_pending,address_value,request_type,request_code;
static uint16_t remaining,out_need,iso_delay;
static volatile uint32_t link_events;
static uint32_t setup_count,reports;
static uint8_t idle_rate,protocol=1,iso_pending;
/* Local experimental identity D419 avoids the user's D418 USB Audio board. */
static const uint8_t device[]={18,1,0,3,0,0,0,9,0x09,0x12,0x19,0xd4,1,2,1,2,0,1};
/* Temporary compatibility profile for the installed U3 CH375 WDM driver.
 * Explicitly selected through USBHS; reset returns to the SHARC identity. */
static const uint8_t analyzer_device[]={18,1,0,3,0xff,0xff,0xff,9,0x86,0x1a,0x37,0x55,1,0,1,2,0,1};
static const uint8_t analyzer_config[]={
    9,2,57,0,1,1,0,0x80,13, 9,4,0,0,3,0xff,0xff,0xff,0,
    7,5,0x01,2,0,4,0, 6,0x30,0,0,0,0,
    7,5,0x81,2,0,4,0, 6,0x30,0,0,0,0,
    7,5,0x82,2,0,4,0, 6,0x30,15,0,0,0
};
static const uint8_t config[]={
    9,2,53,0,1,1,0,0x80,13,
    9,4,0,0,2,3,0,0,0,
    9,0x21,0x11,1,0,1,0x22,27,0,
    7,5,0x81,3,64,0,4, 6,0x30,0,0,64,0,
    7,5,0x01,3,64,0,4, 6,0x30,0,0,64,0
};
/* SuperSpeed only: no LPM or lower-speed capabilities advertised here. */
static const uint8_t bos[]={5,15,15,0,1,10,16,3,0,8,0,3,10,0xff,7};
static const uint8_t lang[]={4,3,9,4};
static const uint8_t maker[]={22,3,'O',0,'p',0,'e',0,'n',0,' ',0,'S',0,'H',0,'A',0,'R',0,'C',0};
static const uint8_t product[]={34,3,'S',0,'H',0,'A',0,'R',0,'C',0,' ',0,'U',0,'S',0,'B',0,'3',0,' ',0,'T',0,'r',0,'a',0,'c',0,'e',0};

static void endpoints(void)
{
    configured=0; remaining=out_need=0; address_pending=iso_pending=0;
    USBSSD->USB_CONTROL|=USBSS_USB_CLR_ALL;
    USBSSD->USB_CONTROL&=~USBSS_USB_CLR_ALL;
    USBSSD->UEP_TX_EN=USBSS_EP1_TX_EN|(analyzer_mode?USBSS_EP2_TX_EN:0);
    USBSSD->UEP_RX_EN=USBSS_EP1_RX_EN;
    USBSSD->UEP0_TX_CTRL=USBSSD->UEP0_RX_CTRL=0;
    USBSSD->UEP0_TX_DMA=USBSSD->UEP0_RX_DMA=(uint32_t)ep0;
    USBSSD->EP1_RX.UEP_RX_DMA=(uint32_t)rx;
    USBSSD->EP1_RX.UEP_RX_CHAIN_MAX_NUMP=1;
    USBSSD->EP1_TX.UEP_TX_DMA=(uint32_t)tx;
    USBSSD->EP1_TX.UEP_TX_CHAIN_LEN=64;
    bulk_busy=0;bulk_part=2;bulk_wait_cap=0;
}

static void reset_device(void)
{
    USBSSD->USB_CONTROL|=USBSS_FORCE_RST;
    USBSSD->USB_STATUS=USBSS_UIF_TRANSFER;
    USBSSD->USB_CONTROL=USBSS_UIE_TRANSFER|USBSS_UDIE_SETUP|USBSS_UDIE_STATUS|USBSS_DMA_EN|USBSS_SETUP_FLOW;
    endpoints();
}

void USBSS_LINK_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void USBSS_LINK_IRQHandler(void)
{
    uint32_t f=USBSSD->LINK_INT_FLAG;
    uint32_t state=USBSSD->LINK_STATUS&LINK_STATE_MASK;
    ++link_events;
    if(f&LINK_IF_STATE_CHG) {
        USBSSD->LINK_INT_FLAG=LINK_IF_STATE_CHG;
        if(state==LINK_STATE_DISABLE) USBSSD->LINK_CTRL&=~LINK_GO_DISABLED;
        if(state==LINK_STATE_HOTRST) { reset_device(); USBSSD->LINK_CTRL&=~LINK_HOT_RESET; }
    }
    if(f&LINK_IF_TERM_PRES) USBSSD->LINK_INT_FLAG=LINK_IF_TERM_PRES;
    if(f&LINK_IF_RX_LMP_TOUT) {
        USBSSD->LINK_INT_FLAG=LINK_IF_RX_LMP_TOUT;
        USBSSD->LINK_CTRL|=LINK_GO_DISABLED|LINK_GO_RX_DET;
    }
    if(f&LINK_IF_TX_LMP) {
        USBSSD->LINK_INT_FLAG=LINK_IF_TX_LMP;
        USBSSD->LINK_LMP_TX_DATA0=(1u<<9)|(4u<<5);
        USBSSD->LINK_LMP_TX_DATA1=(2u<<16)|4;
        USBSSD->LINK_LMP_TX_DATA2=0;
    }
    if(f&LINK_IF_RX_LMP) {
        USBSSD->LINK_INT_FLAG=LINK_IF_RX_LMP;
        uint32_t data=USBSSD->LINK_LMP_RX_DATA0;
        if((data&(15u<<5))==(5u<<5)) {
            USBSSD->LINK_LMP_TX_DATA0=(1u<<9)|(6u<<5);
            USBSSD->LINK_LMP_TX_DATA1=USBSSD->LINK_LMP_TX_DATA2=0;
            USBSSD->LINK_LMP_PORT_CAP|=LINK_LMP_TX_CAP_VLD;
        } else if((data&(15u<<5))==(2u<<5)) {
            USBSSD->LINK_U2_INACT_TIMER=(data>>9)&255;
        }
    }
    if(f&LINK_IF_WARM_RST) {
        USBSSD->LINK_INT_FLAG=LINK_IF_WARM_RST;
        if(USBSSD->LINK_STATUS&LINK_RX_WARM_RST) {
            reset_device(); USBSSD->LINK_CTRL|=LINK_GO_DISABLED;
            __NOP(); __NOP(); __NOP(); __NOP();
            USBSSD->LINK_CTRL&=~LINK_GO_DISABLED;
        }
    }
}

static void phy_write(uint8_t reg,uint16_t value)
{
    *(volatile uint32_t *)0x400341f8=(1u<<23)|((uint32_t)reg<<16)|value;
    *(volatile uint32_t *)0x400341fc=1;
}

void usbss_trace_init(void)
{
    uint32_t budget=1000000;
    RCC_USBSSPLLReferConfig(RCC_USBSSPLLRefer_25M);
    RCC_USBSS_PLLCmd(ENABLE);
    while(!(RCC->CTLR&RCC_USBSS_PLLRDY)) if(!--budget) return;
    RCC_HBPeriphClockCmd(RCC_HBPeriph_USBSS,ENABLE);
    RCC_PIPECmd(ENABLE); /* USBHS owns UTMI: do not reset or gate it. */
    USBSSD->LINK_CFG=LINK_RX_EQ_EN|LINK_TX_DEEMPH_MASK|LINK_PHY_RESET;
    USBSSD->LINK_CTRL=LINK_P2_MODE|LINK_GO_DISABLED;
    USBSSD->LINK_CFG=LINK_RX_EQ_EN|LINK_TX_DEEMPH_MASK|LINK_LTSSM_MODE|LINK_TOUT_MODE;
    USBSSD->LINK_LPM_CR|=LINK_LPM_EN;
    USBSSD->LINK_CFG|=LINK_RX_TERM_EN;
    USBSSD->LINK_INT_CTRL=LINK_IE_TX_LMP|LINK_IE_RX_LMP|LINK_IE_RX_LMP_TOUT|
        LINK_IE_STATE_CHG|LINK_IE_WARM_RST|LINK_IE_TERM_PRES;
    USBSSD->LINK_CTRL=LINK_P2_MODE;
    USBSSD->LINK_U1_WKUP_TMR=120; USBSSD->LINK_U1_WKUP_FILTER=50;
    USBSSD->LINK_U2_WKUP_FILTER=USBSSD->LINK_U3_WKUP_FILTER=0;
    reset_device();
    phy_write(3,0x7c12); phy_write(0x0d,0x79aa);
    phy_write(0x15,0x4430); phy_write(0x13,0x0010);
    *(volatile uint32_t *)0x5003c018=0xb0054000;
    NVIC_SetAllocateIRQ(USBSS_LINK_IRQn,Core_ID_V5F);
    NVIC_DisableIRQ(USBSS_IRQn);
    NVIC_EnableIRQ(USBSS_LINK_IRQn); active=1;
}

void usbss_trace_stop(void)
{
    uhsif_capture_abort();
    bulk_wait_cap=0; bulk_part=2; bulk_busy=0;
    if(!active) return;
    NVIC_DisableIRQ(USBSS_LINK_IRQn);
    USBSSD->USB_CONTROL=USBSS_FORCE_RST;
    USBSSD->LINK_CFG|=LINK_PHY_RESET|U3_LINK_RESET;
    active=configured=0;
    /* Leave shared PLL/clocks alone; system reset follows a loader request. */
}

void usbss_trace_mode(uint32_t mode)
{
    usbss_trace_stop(); Delay_Ms(100);
    analyzer_mode=mode!=0; usbss_trace_init();
}

static void bulk_next(void)
{
    if(!analyzer_mode || bulk_busy || bulk_part>=2) return;
    __asm volatile("fence rw,rw" ::: "memory");
    USBSSD->EP2_TX.UEP_TX_DMA=0x20164000u+16384u*bulk_part;
    USBSSD->EP2_TX.UEP_TX_CHAIN_LEN=1024;
    USBSSD->EP2_TX.UEP_TX_CHAIN_EXP_NUMP=16;
    bulk_busy=1; ++bulk_part;
}

static void analyzer_command(const uint8_t *p,uint16_t n)
{
    uint8_t result[56],para[2]; uint32_t rc=0; unsigned len=3;
    if(n<2) return;
    memset(tx,0,64);tx[0]=p[0]|0x10;tx[1]=1;
    switch(p[0]) {
    case 0xac: tx[1]=3;tx[3]=1;tx[4]=1;len=5;break;
    case 0xa0:
        /* This board needs raw 32-bit input, unlike the original 16-bit U3. */
        if(n<4 || p[2]!=32 || (p[3]!=0x18 && p[3]!=0x09)) rc=2;
        else logic_sys=p[3];
        break;
    case 0xaf:
        if(n<3 || p[2]>63) rc=2;
        else stimulus=p[2];
        break;
    case 0xa4:tx[1]=3;tx[3]=32;tx[4]=logic_sys;len=5;break;
    case 0xa2:
        if(bulk_busy) return;
        bulk_wait_cap=0; bulk_part=2;
        para[0]=logic_sys==0x09?3:63;para[1]=stimulus;
        rc=uhsif_capture_command(1,para,2,result);
        if(!rc) {
            if(stimulus>=7) { bulk_wait_cap=1; }
            else if(((uint32_t *)result)[3]==32768) { bulk_part=0;bulk_next(); }
        }
        return; /* START has no EP1 response, as in the U3 skill. */
    case 0xa3:bulk_part=2;bulk_wait_cap=0;uhsif_capture_abort();return;
    default:rc=1;break;
    }
    tx[2]=rc;
    USBSSD->EP1_TX.UEP_TX_DMA=(uint32_t)tx;
    USBSSD->EP1_TX.UEP_TX_CHAIN_LEN=len;
    USBSSD->EP1_TX.UEP_TX_CHAIN_EXP_NUMP=1;
}

static void stall(void)
{
    USBSSD->UEP0_TX_CTRL=USBSS_EP0_TX_STALL;
    USBSSD->UEP0_RX_CTRL=USBSS_EP0_RX_ERDY|USBSS_EP0_RX_STALL;
}

static void reply_report(const uint8_t *p,uint16_t n)
{
    /* This channel cannot reset/update the device, only inspect/echo/JTAG. */
    if(n==64 && (p[2]==1 || p[2]==8 || p[2]==9 || p[2]==10 || p[2]==11 || p[2]==12 || p[2]==13))
        recovery_request(p,n,tx);
    else { memset(tx,0,64); tx[0]='S';tx[1]='H';tx[2]=p[2]|128;tx[3]=p[3];tx[4]=ST_BAD_REQUEST; }
    memcpy(last,tx,64); ++reports;
    __asm volatile("fence rw,rw" ::: "memory");
    USBSSD->EP1_TX.UEP_TX_DMA=(uint32_t)tx;
    USBSSD->EP1_TX.UEP_TX_CHAIN_LEN=64;
    USBSSD->EP1_TX.UEP_TX_CHAIN_EXP_NUMP=1;
}

static void setup(void)
{
    uint16_t value=ep0[2]|ep0[3]<<8,index=ep0[4]|ep0[5]<<8;
    uint16_t want=ep0[6]|ep0[7]<<8,n=0;
    const uint8_t *p=0; static uint8_t small[2];
    request_type=ep0[0]; request_code=ep0[1];
    remaining=out_need=0; address_pending=iso_pending=0; ++setup_count;
    if((request_type&0x60)==0) {
        switch(request_code) {
        case 6:
            if((value>>8)==1) { p=analyzer_mode?analyzer_device:device;n=sizeof(device); }
            else if((value>>8)==2) { p=analyzer_mode?analyzer_config:config;n=analyzer_mode?sizeof(analyzer_config):sizeof(config); }
            else if((value>>8)==15) { p=bos;n=sizeof(bos); }
            else if((value>>8)==0x22 && index==0) { p=hid_report_descriptor;n=27; }
            else if((value>>8)==0x21 && index==0) { p=config+18;n=9; }
            else if((value>>8)==3) {
                if((value&255)==0) { p=lang;n=sizeof(lang); }
                if((value&255)==1) { p=maker;n=sizeof(maker); }
                if((value&255)==2) { p=product;n=sizeof(product); }
            }
            if(!p) { stall(); return; } break;
        case 5:
            if(request_type || value>127 || want || index) { stall();return; }
            address_pending=1;address_value=value; break;
        case 9:
            if(request_type || value>1 || want || index) { stall();return; }
            configured=value; break;
        case 8: small[0]=configured;p=small;n=1;break;
        case 0: small[0]=small[1]=0;p=small;n=2;break;
        case 10: small[0]=0;p=small;n=1;break;
        case 11: if(value || index || want) { stall();return; } break;
        case 1: case 3:
            if((request_type&31)==2) {
                if(index==0x81) USBSSD->EP1_TX.UEP_TX_CR=request_code==3?USBSS_EP_TX_HALT:USBSS_EP_TX_CLR|USBSS_EP_TX_CHAIN_CLR;
                else if(index==1) USBSSD->EP1_RX.UEP_RX_CR=request_code==3?USBSS_EP_RX_HALT:USBSS_EP_RX_CLR|USBSS_EP_RX_CHAIN_CLR;
                else { stall();return; }
            } else if(value!=48 && value!=49) { stall();return; }
            break;
        case 0x30: if(want!=6) { stall();return; } out_need=6;break; /* SET_SEL */
        case 0x31: iso_pending=1;iso_delay=value;break;
        default: stall();return;
        }
    } else if((request_type&0x60)==0x20 && !index) {
        switch(request_code) {
        case 1: if(request_type!=0xa1 || value!=0x100) { stall();return; } p=last;n=64;break;
        case 9: if(request_type!=0x21 || value!=0x200 || want!=64) { stall();return; } out_need=64;break;
        case 0x0a: idle_rate=value>>8;break;
        case 2: small[0]=idle_rate;p=small;n=1;break;
        case 0x0b: if(value>1) { stall();return; } protocol=value;break;
        case 3: small[0]=protocol;p=small;n=1;break;
        default: stall();return;
        }
    } else { stall();return; }
    if(request_type&0x80) {
        if(n>want) n=want;
        if(n) memcpy(ep0,p,n);
        remaining=0; /* all descriptors/reports fit in 512 bytes */
        USBSSD->UEP0_TX_CTRL=USBSS_EP0_TX_DPH|n|USBSS_EP0_TX_ERDY;
    } else if(!want) {
        USBSSD->UEP0_TX_CTRL=USBSS_EP0_TX_DPH|USBSS_EP0_TX_ERDY;
        USBSSD->UEP0_RX_CTRL=USBSS_EP0_RX_ERDY|USBSS_EP0_RX_ACK;
    } else USBSSD->UEP0_RX_CTRL=USBSS_EP0_RX_ERDY|USBSS_EP0_RX_ACK;
}

void usbss_trace_poll(void)
{
    if(!active) return;
    uint32_t status=USBSSD->USB_STATUS;
    if((status&USBSS_UDIF_SETUP) && !(status&USBSS_UDIF_STATUS)) {
        setup(); USBSSD->USB_STATUS=USBSS_UDIF_SETUP;
    } else if(status&USBSS_UDIF_STATUS) {
        USBSSD->USB_STATUS=USBSS_UDIF_STATUS;
        if(address_pending) { USBSSD->USB_CONTROL=(USBSSD->USB_CONTROL&0xffffff)|((uint32_t)address_value<<24);address_pending=0; }
        if(iso_pending) { USBSSD->LINK_ISO_DLY=iso_delay;iso_pending=0; }
        USBSSD->UEP0_TX_CTRL=USBSSD->UEP0_RX_CTRL=0;
    } else if(status&USBSS_UIF_TRANSFER) {
        unsigned ep=(status&USBSS_EP_ID_MASK)>>8;
        if(status&USBSS_EP_DIR_MASK) {
            if(!ep) {
                USBSSD->UEP0_TX_CTRL=USBSS_EP0_TX_DPH;
                USBSSD->UEP0_RX_CTRL=USBSS_EP0_RX_ERDY|USBSS_EP0_RX_ACK;
            } else if(ep==1) USBSSD->EP1_TX.UEP_TX_CHAIN_ST|=USBSS_EP_TX_CHAIN_IF;
            else if(ep==2) { USBSSD->EP2_TX.UEP_TX_CHAIN_ST|=USBSS_EP_TX_CHAIN_IF;bulk_busy=0; }
        } else if(!ep) {
            uint16_t n=USBSSD->UEP0_RX_CTRL&USBSS_EP0_RX_LEN_MASK;
            if(out_need==64 && n==64 && request_code==9) reply_report(ep0,n);
            out_need=0;
            USBSSD->UEP0_TX_CTRL=USBSS_EP0_TX_DPH|USBSS_EP0_TX_ERDY;
            USBSSD->UEP0_RX_CTRL=USBSS_EP0_RX_ERDY|USBSS_EP0_RX_ACK;
        } else if(ep==1) {
            uint16_t n=USBSSD->EP1_RX.UEP_RX_CHAIN_LEN;
            if(configured) { if(analyzer_mode) analyzer_command(rx,n); else if(n==64) reply_report(rx,n); }
            USBSSD->EP1_RX.UEP_RX_DMA=(uint32_t)rx;
            USBSSD->EP1_RX.UEP_RX_CHAIN_MAX_NUMP=1;
            USBSSD->EP1_RX.UEP_RX_CHAIN_ST|=USBSS_EP_RX_CHAIN_IF;
        }
    }
    if(configured) {
        if(bulk_wait_cap && uhsif_capture_ready_bytes()==32768) {
            bulk_wait_cap=0; bulk_part=0;
        }
        bulk_next();
    }
}

void usbss_trace_status(uint8_t out[56])
{
    uint32_t w[14]={active,configured,link_events,setup_count,reports};
    if(active) { w[5]=USBSSD->LINK_STATUS;w[6]=USBSSD->LINK_INT_FLAG;
        w[7]=USBSSD->USB_STATUS;w[8]=USBSSD->USB_CONTROL;w[9]=USBSSD->LINK_CTRL;
        w[11]=RCC->CTLR;w[12]=RCC->PLLCFGR2;w[13]=USBSSD->LINK_CFG; }
    memcpy(out,w,56);
}
#else
void usbss_trace_init(void) {}
void usbss_trace_poll(void) {}
void usbss_trace_stop(void) {}
void usbss_trace_mode(uint32_t mode) { (void)mode; }
void usbss_trace_status(uint8_t out[56]) { memset(out,0,56); }
#endif
