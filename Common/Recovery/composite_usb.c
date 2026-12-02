/* Polling USBHS backend using WCH EVT register conventions. Endpoint payloads
 * live only in shared main SRAM. Flash/protocol work never runs in an ISR. */
#include "recovery.h"
#include "descriptors.h"
#include "ch32h417_conf.h"
#include "debug.h"
#include "usb_glue.h"
#include "ice2000_proto.h"
#ifndef ICE_IAP
#include "mode_cfg.h"
#include "usbi_proto.h"
#endif
#include <string.h>
#define DMA __attribute__((section(".usb_dma"),aligned(64)))
static DMA uint8_t ep0[64],hid_rx[64],hid_tx[64],cdc_rx[512],cdc_tx[512];
#ifndef ICE_IAP
static DMA uint8_t adi_rx2[512],adi_rx6[512],adi_tx[512];
static uint8_t adi_rx_stage[512];
static uint8_t adi_ep,adi_initialized,adi_busy;
#endif
static uint8_t configured,address_pending,address_value,hid_busy,cdc_busy;
static uint8_t ep0_toggle,ep0_zlp,ep0_out_kind,hid_idle,hid_protocol=1;
static uint8_t line_coding[7]={0x00,0xC2,0x01,0,0,0,8};
static uint8_t last_hid[64],ep0_out[64];
static uint16_t ep0_out_need,ep0_out_got,ep0_remaining;
static const uint8_t *ep0_ptr;
static uint8_t log_ring[2048];
static uint16_t log_read,log_write;
static uint8_t control_line;
static uint16_t bulk_mps=512;
static volatile uint8_t *txctrl(unsigned ep) { return &USBHSD->UEP1_TX_CTRL+4*(ep-1); }
static volatile uint8_t *rxctrl(unsigned ep) { return &USBHSD->UEP1_RX_CTRL+4*(ep-1); }
static volatile uint16_t *txlen(unsigned ep) { return &USBHSD->UEP1_TX_LEN+2*(ep-1); }
static int is_usbi_mode(void)
{
#ifndef ICE_IAP
    return app_active_mode()==APP_MODE_USBI;
#else
    return 0;
#endif
}
static void tx_arm(unsigned ep,uint16_t n)
{
    __asm volatile("fence rw,rw" ::: "memory");
    *txlen(ep)=n; *txctrl(ep)=(*txctrl(ep)&USBHS_UEP_T_TOG_MASK)|USBHS_UEP_T_RES_ACK;
}
static void rx_arm(unsigned ep) { *rxctrl(ep)=(*rxctrl(ep)&USBHS_UEP_R_TOG_MASK)|USBHS_UEP_R_RES_ACK; }
static void stall(void)
{
    ep0_remaining=ep0_out_need=ep0_out_got=0; ep0_out_kind=ep0_zlp=0;
    USBHSD->UEP0_TX_CTRL=USBHS_UEP_T_RES_STALL; USBHSD->UEP0_RX_CTRL=USBHS_UEP_R_RES_STALL;
}
static void ep0_send(void)
{
    uint16_t n=ep0_remaining>64?64:ep0_remaining;
    if(n) { memcpy(ep0,ep0_ptr,n); ep0_ptr+=n; ep0_remaining-=n; }
    __asm volatile("fence rw,rw" ::: "memory");
    USBHSD->UEP0_TX_LEN=n;
    USBHSD->UEP0_TX_CTRL=(ep0_toggle?USBHS_UEP_T_TOG_DATA1:0)|USBHS_UEP_T_RES_ACK;
    ep0_toggle^=1;
    if(!n) ep0_zlp=0;
}
static void status_in(void) { ep0_remaining=ep0_zlp=0; ep0_toggle=1; ep0_send(); }
static void endpoints(void)
{
    unsigned tx=(1u<<0),rx=(1u<<0);
    if(!is_usbi_mode()) {
        tx|=(1u<<3)|(1u<<4)|(1u<<7); rx|=(1u<<3)|(1u<<4);
#ifndef ICE_IAP
        tx|=(1u<<1)|(1u<<5); rx|=(1u<<2)|(1u<<6); adi_busy=0; adi_ep=1;
#endif
    }
    /* IAP handoff is not a peripheral reset. Stop endpoints and automatic
     * toggling before writing DATA0; otherwise the old toggle may survive. */
    USBHSD->UEP_TX_EN=0; USBHSD->UEP_RX_EN=0;
    USBHSD->UEP_TX_TOG_AUTO=0; USBHSD->UEP_RX_TOG_AUTO=0;
    USBHSD->UEP0_DMA=(uint32_t)ep0; USBHSD->UEP0_MAX_LEN=64;
    if(!is_usbi_mode()) {
        USBHSD->UEP3_RX_DMA=(uint32_t)hid_rx; USBHSD->UEP3_TX_DMA=(uint32_t)hid_tx; USBHSD->UEP3_MAX_LEN=64;
        USBHSD->UEP4_RX_DMA=(uint32_t)cdc_rx; USBHSD->UEP4_TX_DMA=(uint32_t)cdc_tx; USBHSD->UEP4_MAX_LEN=bulk_mps;
        USBHSD->UEP7_MAX_LEN=16;
#ifndef ICE_IAP
        USBHSD->UEP1_TX_DMA=(uint32_t)adi_tx; USBHSD->UEP2_RX_DMA=(uint32_t)adi_rx2;
        USBHSD->UEP5_TX_DMA=(uint32_t)adi_tx; USBHSD->UEP6_RX_DMA=(uint32_t)adi_rx6;
        USBHSD->UEP1_MAX_LEN=USBHSD->UEP2_MAX_LEN=USBHSD->UEP5_MAX_LEN=USBHSD->UEP6_MAX_LEN=bulk_mps;
#endif
    }
    for(unsigned i=1;i<=7;i++) { *txctrl(i)=USBHS_UEP_T_RES_NAK; *rxctrl(i)=USBHS_UEP_R_RES_NAK; *txlen(i)=0; }
    USBHSD->UEP0_TX_CTRL=USBHS_UEP_T_RES_NAK; USBHSD->UEP0_RX_CTRL=USBHS_UEP_R_RES_ACK;
    USBHSD->UEP_TX_TOG_AUTO=tx&~1u; USBHSD->UEP_RX_TOG_AUTO=rx&~1u;
    USBHSD->UEP_TX_EN=tx; USBHSD->UEP_RX_EN=rx;
    hid_busy=cdc_busy=0;
    if(configured && !is_usbi_mode()) {
        rx_arm(3); rx_arm(4);
#ifndef ICE_IAP
        rx_arm(2); rx_arm(6);
#endif
    }
}
static void hid_request(const uint8_t *p,uint16_t n)
{
    recovery_request(p,n,hid_tx); memcpy(last_hid,hid_tx,64); hid_busy=1; tx_arm(3,64);
}
static void setup(void)
{
    uint8_t type=ep0[0],request=ep0[1];
    uint16_t value=ep0[2]|(ep0[3]<<8),index=ep0[4]|(ep0[5]<<8),want=ep0[6]|(ep0[7]<<8),n=0;
    const uint8_t *p=NULL; static uint8_t small[8];
    ep0_toggle=1; ep0_zlp=0; ep0_out_kind=0; ep0_out_need=ep0_out_got=0; ep0_remaining=0; address_pending=0;
    USBHSD->UEP0_TX_CTRL=USBHS_UEP_T_RES_NAK;
    USBHSD->UEP0_RX_CTRL=USBHS_UEP_R_TOG_DATA1|USBHS_UEP_R_RES_ACK;
    if((type&0x60)==0) {
        switch(request) {
        case 6:
            if((value>>8)==2 || (value>>8)==7) {
                int high=(USBHSD->MIS_ST&USBHS_UDMS_HS_MOD)!=0;
                descriptor_speed((value>>8)==7?!high:high,value>>8);
            }
            p=descriptor_lookup(value>>8,value&255,index,&n);
            if(!p) { stall(); return; }
            break;
        case 5:
            if(type!=0 || value>127 || want || index) { stall(); return; }
            address_pending=1; address_value=value; break;
        case 9:
            if(type!=0 || value>1 || want || index) { stall(); return; }
            configured=value;
            bulk_mps=(USBHSD->MIS_ST&USBHS_UDMS_HS_MOD)?512:64;
#ifndef ICE_IAP
            if(!is_usbi_mode()) { usb_glue_reset(); ice_core_init(); }
#endif
            endpoints(); break;
        case 8: small[0]=configured; p=small; n=1; break;
        case 0: small[0]=small[1]=0; p=small; n=2; break;
        case 1: /* ENDPOINT_HALT clear resets DATA toggle to DATA0. */
            if(type!=2 || value!=0 || want || !(index&15) || (index&15)>7) { stall(); return; }
            if(index&0x80) *txctrl(index&15)=USBHS_UEP_T_RES_NAK;
            else { *rxctrl(index&15)=USBHS_UEP_R_RES_NAK; rx_arm(index&15); }
            break;
        case 10: small[0]=0; p=small; n=1; break;
        case 11: if(value) { stall(); return; } break;
        default: stall(); return;
        }
#ifndef ICE_IAP
    } else if((type&0x60)==0x40 && is_usbi_mode()) {
        uint16_t need_out=0;
        if(usbi_vendor_setup(type,request,value,index,want,&p,&n,&need_out)!=0) { stall(); return; }
        if(!(type&0x80) && need_out>0) {
            ep0_out_kind=3; ep0_out_need=need_out; ep0_out_got=0; return;
        }
#endif
    } else if(!is_usbi_mode() && (type&0x60)==0x20 && index==HID_IF) {
        switch(request) {
        case 1: if(type!=0xA1 || (value>>8)!=1 || (value&255)) { stall(); return; } p=last_hid; n=64; break;
        case 9:
            if(type!=0x21 || value!=0x0200 || want!=64 || hid_busy) { stall(); return; }
            ep0_out_kind=1; ep0_out_need=64; return;
        case 2: small[0]=hid_idle; p=small; n=1; break;
        case 10: hid_idle=value>>8; break;
        case 3: small[0]=hid_protocol; p=small; n=1; break;
        case 11: if(value>1) { stall(); return; } hid_protocol=value; break;
        default: stall(); return;
        }
    } else if(!is_usbi_mode() && (type&0x60)==0x20 && index==CDC_IF) {
        switch(request) {
        case 0x20: if(type!=0x21 || want!=7) { stall(); return; } ep0_out_kind=2; ep0_out_need=7; return;
        case 0x21: if(type!=0xA1) { stall(); return; } p=line_coding; n=7; break;
        case 0x22: control_line=value; break;
        case 0x23: break;
        default: stall(); return;
        }
    } else { stall(); return; }
    if(type&0x80) {
        if(n>want) n=want;
        ep0_zlp=(n<want && n%64==0); ep0_ptr=p; ep0_remaining=n; ep0_send();
    } else { if(want) { stall(); return; } status_in(); }
}
static void out0(void)
{
    uint8_t ctrl=USBHSD->UEP0_RX_CTRL; uint16_t n=USBHSD->UEP0_RX_LEN;
    USBHSD->UEP0_RX_CTRL=ctrl&~USBHS_UEP_R_DONE;
    if(ctrl&USBHS_UEP_R_SETUP_IS) { setup(); return; }
    if(ep0_out_need) {
        if(n>ep0_out_need-ep0_out_got || !(ctrl&USBHS_UEP_R_TOG_MATCH)) { stall(); return; }
        __asm volatile("fence rw,rw" ::: "memory");
#ifndef ICE_IAP
        if(ep0_out_kind==3) {
            if(n && usbi_ep0_out_chunk(ep0,n)!=0) { stall(); return; }
            ep0_out_got=(uint16_t)(ep0_out_got+n);
            if(ep0_out_got==ep0_out_need || n<64) {
                ep0_out_need=0; ep0_out_kind=0;
                if(usbi_ep0_out_finish()!=0) { stall(); return; }
                status_in();
            } else {
                USBHSD->UEP0_RX_CTRL=(ctrl^USBHS_UEP_R_TOG_DATA1)&USBHS_UEP_R_TOG_MASK;
            }
            USBHSD->UEP0_RX_CTRL=(USBHSD->UEP0_RX_CTRL&USBHS_UEP_R_TOG_MASK)|USBHS_UEP_R_RES_ACK;
            return;
        }
#endif
        memcpy(ep0_out+ep0_out_got,ep0,n); ep0_out_got+=n;
        if(ep0_out_got==ep0_out_need) {
            if(ep0_out_kind==1) hid_request(ep0_out,64);
            if(ep0_out_kind==2) memcpy(line_coding,ep0_out,7);
            ep0_out_need=0; status_in();
        } else USBHSD->UEP0_RX_CTRL=(ctrl^USBHS_UEP_R_TOG_DATA1)&USBHS_UEP_R_TOG_MASK;
    }
    USBHSD->UEP0_RX_CTRL=(USBHSD->UEP0_RX_CTRL&USBHS_UEP_R_TOG_MASK)|USBHS_UEP_R_RES_ACK;
}
void cdc_write_bytes(const uint8_t *p,size_t n)
{
    while(n--) { uint16_t next=(log_write+1)&2047; if(next==log_read) break; log_ring[log_write]=*p++; log_write=next; }
}
void cdc_write(const char *s) { cdc_write_bytes((const uint8_t *)s,strlen(s)); }
int composite_configured(void) { return configured; }
int composite_hid_busy(void) { return hid_busy; }
void composite_stop(void)
{
    USBHSD->INT_EN=0; USBHSD->CONTROL=0; configured=0;
    GPIO_PinRemapConfig(GPIO_Remap_SWJ_Disable,DISABLE);
}
void composite_init(void)
{
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_AFIO|RCC_HB2Periph_GPIOB,ENABLE);
    GPIO_PinRemapConfig(GPIO_Remap_SWJ_Disable,ENABLE);
    if((RCC->PLLCFGR&RCC_SYSPLL_SEL)!=RCC_SYSPLL_USBHS) {
        RCC_USBHS_PLLCmd(DISABLE); RCC_USBHSPLLCLKConfig(RCC_USBHSPLLSource_HSE);
        RCC_USBHSPLLReferConfig(RCC_USBHSPLLRefer_25M); RCC_USBHSPLLClockSourceDivConfig(RCC_USBHSPLL_IN_Div1);
        RCC_USBHS_PLLCmd(ENABLE); while(!(RCC->CTLR&RCC_USBHS_PLLRDY)) {}
    }
    RCC_UTMIcmd(ENABLE); RCC_HBPeriphClockCmd(RCC_HBPeriph_USBHS,ENABLE);
    NVIC_DisableIRQ(USBHS_IRQn);
    USBHSD->CONTROL=USBHS_UD_RST_LINK|USBHS_UD_PHY_SUSPENDM;
    USBHSD->DEV_AD=0; configured=0; endpoints();
    USBHSD->INT_FG=0xFF;
    USBHSD->INT_EN=USBHS_UDIE_BUS_RST|USBHS_UDIE_TRANSFER|USBHS_UDIE_LINK_RDY|USBHS_UDIE_SUSPEND;
    USBHSD->BASE_MODE=USBHS_UD_SPEED_HIGH;
    USBHSD->CONTROL=USBHS_UD_DEV_EN|USBHS_UD_DMA_EN|USBHS_UD_PHY_SUSPENDM;
}
void composite_poll(void)
{
    uint8_t flags=USBHSD->INT_FG;
    if(flags&USBHS_UDIF_BUS_RST) {
        configured=address_pending=0; ep0_remaining=ep0_out_need=ep0_out_got=0;
        ep0_out_kind=ep0_zlp=control_line=0; USBHSD->DEV_AD=0;
#ifndef ICE_IAP
        if(is_usbi_mode()) usbi_usb_reset();
#endif
        endpoints(); USBHSD->INT_FG=USBHS_UDIF_BUS_RST; return;
    }
    if(flags&USBHS_UDIF_TRANSFER) {
        uint8_t st=USBHSD->INT_ST,ep=st&USBHS_UDIS_EP_ID_MASK;
        if(st&USBHS_UDIS_EP_DIR) {
            if(ep==0) {
                USBHSD->UEP0_TX_CTRL&=~USBHS_UEP_T_DONE;
                if(ep0_remaining||ep0_zlp) ep0_send();
                else {
                    USBHSD->UEP0_TX_CTRL=USBHS_UEP_T_RES_NAK;
                    if(address_pending) { USBHSD->DEV_AD=address_value; address_pending=0; }
                    if(is_usbi_mode()) recovery_after_reply();
                }
            } else {
                *txctrl(ep)=*txctrl(ep)&USBHS_UEP_T_TOG_MASK;
                if(ep==3) { hid_busy=0; recovery_after_reply(); rx_arm(3); }
                if(ep==4) cdc_busy=0;
#ifndef ICE_IAP
                if(ep==1||ep==5) adi_busy=0;
#endif
            }
        } else if(ep==0) out0();
        else if(!is_usbi_mode()) {
            uint8_t good=*rxctrl(ep)&USBHS_UEP_R_TOG_MATCH;
            uint16_t n=ep==3?USBHSD->UEP3_RX_LEN:ep==4?USBHSD->UEP4_RX_LEN:ep==2?USBHSD->UEP2_RX_LEN:USBHSD->UEP6_RX_LEN;
            *rxctrl(ep)=*rxctrl(ep)&USBHS_UEP_R_TOG_MASK;
            if(good) {
                if(ep==3 && !hid_busy) hid_request(hid_rx,n);
                if(ep==4 && n<=512) { cdc_write_bytes(cdc_rx,n); rx_arm(4); }
#ifndef ICE_IAP
                if((ep==2||ep==6) && n<=512) {
                    if(!adi_initialized) { jtag_init(); adi_initialized=1; }
                    __asm volatile("fence rw,rw" ::: "memory");
                    memcpy(adi_rx_stage,ep==2?adi_rx2:adi_rx6,n);
                    __asm volatile("fence rw,rw" ::: "memory");
                    rx_arm(ep);
                    adi_ep=ep==2?1:5; usb_glue_ep6_out(adi_rx_stage,n);
                }
#endif
            } else rx_arm(ep);
        }
    }
    if(flags&USBHS_UDIF_LINK_RDY) USBHSD->INT_FG=USBHS_UDIF_LINK_RDY;
    if(flags&USBHS_UDIF_SUSPEND) USBHSD->INT_FG=USBHS_UDIF_SUSPEND;
    if(!configured || is_usbi_mode()) return;
    if(!cdc_busy && (control_line&1) && log_read!=log_write) {
        unsigned n=0; while(n<bulk_mps && log_read!=log_write) { cdc_tx[n++]=log_ring[log_read]; log_read=(log_read+1)&2047; }
        cdc_busy=1; tx_arm(4,n);
    }
#ifndef ICE_IAP
    if(!adi_busy) { unsigned n=usb_glue_ep5_fetch(adi_tx,bulk_mps); if(n) { adi_busy=1; tx_arm(adi_ep,n); } }
#endif
}
