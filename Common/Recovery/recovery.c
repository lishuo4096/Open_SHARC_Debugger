#include "recovery.h"
#include "ch32h417_conf.h"
#include "debug.h"
#include <string.h>
#ifndef RECOVERY_HOST_TEST
#include "boot_controls.h"
#else
extern int boot_controls_loader_forced(void);
extern void boot_controls_handoff(void);
#endif
#ifndef ICE_IAP
#include "board_cfg.h"
#include "ice2000_proto.h"
#include "mode_cfg.h"
#if ICE_ENABLE_USBSS_UHSIF
#include "usbss_trace.h"
#include "uhsif_capture.h"
#endif
#endif
#define MANIFEST_MAGIC 0x50414853u
#define VALID_MAGIC 0x314B4F56u
#define FLASH_PHYS 0x08000000u
/* Reserved outside the USB DMA section, never initialized by startup. */
#define COOKIE ((volatile uint32_t *)0x2017FFC0u)
static uint32_t image_len,received,boot_ticks;
#ifdef ICE_IAP
static uint32_t image_crc;
#endif
static uint8_t updating,held,action,reply_done;
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v,p,4); return v; }
static void put32(uint8_t *p,uint32_t v) { memcpy(p,&v,4); }
uint32_t recovery_crc32(const void *data,size_t n)
{
    const uint8_t *p=data; uint32_t c=0xFFFFFFFFu;
    while(n--) { c^=*p++; for(unsigned k=0;k<8;k++) c=(c>>1)^((0u-(c&1u))&0xEDB88320u); }
    return ~c;
}
int recovery_app_valid(void)
{
    const app_manifest_t *m=(const app_manifest_t *)MANIFEST_ADDR;
    if(m->magic!=MANIFEST_MAGIC || m->version!=1 || m->valid!=VALID_MAGIC ||
       m->length<APP_V5_BASE-APP_BASE+4 || m->length>APP_LIMIT-APP_BASE ||
       (m->length&3u) || m->v3!=APP_BASE || m->v5!=APP_V5_BASE ||
       m->header_crc!=recovery_crc32(m,24)) return 0;
    return recovery_crc32((const void *)(FLASH_PHYS+APP_BASE),m->length)==m->crc;
}
void recovery_init(void)
{
    updating=held=action=reply_done=0; boot_ticks=0;
#ifdef ICE_IAP
    if(COOKIE[0]==RECOVERY_COOKIE && COOKIE[1]==~RECOVERY_COOKIE) held=1;
    COOKIE[0]=COOKIE[1]=0;
    if(boot_controls_loader_forced()) held=1;
#endif
}
#ifdef ICE_IAP
static uint32_t erase_region(uint32_t addr,uint32_t n)
{
    uint32_t page=(*(volatile uint32_t *)FLASH_CFGR0_BASE & (1u<<28))?8192u:4096u;
    FLASH_Unlock();
    for(uint32_t end=addr+n;addr<end;addr+=page) {
        if(FLASH_ErasePage(addr)!=FLASH_COMPLETE) { FLASH_Lock(); return ST_FLASH; }
    }
    FLASH_Lock(); return ST_OK;
}
static uint32_t program(uint32_t addr,const uint8_t *p,uint32_t n)
{
    FLASH_Unlock();
    for(uint32_t i=0;i<n;i+=4) {
        uint32_t v=get32(p+i);
        if(FLASH_ProgramWord(addr+i,v)!=FLASH_COMPLETE || *(volatile uint32_t *)(uintptr_t)(addr+i)!=v) {
            FLASH_Lock(); return ST_FLASH;
        }
    }
    FLASH_Lock(); return ST_OK;
}
#endif
void recovery_request(const uint8_t *in,uint16_t n,uint8_t out[64])
{
    uint32_t status=ST_OK,offset=0; uint16_t len=0;
    memset(out,0,64); out[0]='S'; out[1]='H'; out[2]=n>2?(in[2]|0x80):0x80; out[3]=n>3?in[3]:0;
    if(n!=64 || in[0]!='S' || in[1]!='H') { put32(out+4,ST_BAD_REQUEST); return; }
    offset=get32(in+4); len=(uint16_t)(in[8]|(in[9]<<8));
#ifndef ICE_IAP
    (void)offset;
#endif
    switch(in[2]) {
    case OP_INFO:
#ifdef ICE_IAP
        out[8]=1;
#else
        out[8]=2;
        out[11]=app_active_mode();
        put32(out+28,FW_VERSION_U32);
        {
            uint8_t svio=3u;
            out[32]=mode_cfg_read(&svio);
            out[33]=svio;
        }
#endif
        out[9]=1; out[10]=recovery_app_valid();
        put32(out+12,APP_BASE); put32(out+16,APP_LIMIT-APP_BASE);
        put32(out+20,received); put32(out+24,image_len); break;
    case OP_HOLD: held=1; break;
#ifndef ICE_IAP
    case OP_MODE: {
        uint8_t svio=3u;
        uint8_t smode=mode_cfg_read(&svio);
        if(offset==0) {
            out[8]=app_active_mode();
            out[9]=smode;
            out[10]=svio;
            put32(out+12,FW_VERSION_U32);
        } else if(offset==1) {
            uint8_t want_mode=len>=1?in[10]:0;
            uint8_t want_vio=len>=2?in[11]:0;
            if(want_mode>APP_MODE_USBI) { status=ST_RANGE; break; }
            if(mode_cfg_write(want_mode,want_vio)!=0) { status=ST_FLASH; break; }
            out[8]=want_mode;
            action=1; reply_done=0; held=1;
        } else {
            status=ST_BAD_REQUEST;
        }
        break;
    }
    case 9: ice_trace_read(offset,out+8); break;
#ifdef ICE_SCOPE_TOGGLE
    case 15: {
        extern void jtag_scope_status(uint8_t out[56]);
        jtag_scope_status(out+8); break;
    }
#endif
    case 10:
#ifdef ICE_SCOPE_TOGGLE
        if(offset!=0 && offset!=5) { status=ST_STATE; break; }
#endif
        if(len>54) status=ST_RANGE;
        else status=jtag_diagnostic(offset,in+10,len,out+8);
        break;
    case 11: jtag_pin_trace_read(offset,out+8); break;
    case 13:
#if defined(ICE_SCOPE_TOGGLE) || !ICE_ENABLE_USBSS_UHSIF
        status=ST_STATE;
#else
        status=uhsif_capture_command(offset,in+10,len,out+8);
#endif
        break;
    case 14:
#if !ICE_ENABLE_USBSS_UHSIF
        status=ST_STATE;
#else
        if(offset>1 || len) status=ST_RANGE;
        else usbss_trace_mode(offset);
#endif
        break;
    case 12:
#if !ICE_ENABLE_USBSS_UHSIF
        status=ST_STATE;
#else
        if(offset) { status=ST_BAD_REQUEST; break; }
        usbss_trace_status(out+8);
#endif
        break;
#endif
    case OP_ECHO: if(len>54) status=ST_RANGE; else memcpy(out+8,in+10,len); break;
    case OP_LOADER:
        held=1;
#ifndef ICE_IAP
        action=2; reply_done=0;
#endif
        break;
    case OP_RUN:
        if(boot_controls_loader_forced()) { status=ST_STATE; break; }
        if(!recovery_app_valid()) status=ST_NO_APP;
        else { action=1; reply_done=0; held=1; }
        break;
#ifdef ICE_IAP
    case OP_BEGIN:
        held=1; updating=0;
        if(offset<APP_V5_BASE-APP_BASE+4 || offset>APP_LIMIT-APP_BASE || (offset&3u) || len!=4) { status=ST_RANGE; break; }
        image_len=offset; image_crc=get32(in+10); received=0;
        status=erase_region(MANIFEST_ADDR,8192);
        if(status==ST_OK) status=erase_region(FLASH_PHYS+APP_BASE,image_len);
        if(status==ST_OK) updating=1;
        break;
    case OP_WRITE:
        if(!updating) { status=ST_STATE; break; }
        if(offset!=received || !len || len>52 || (len&3u) || offset>image_len || len>image_len-offset) { status=ST_RANGE; break; }
        status=program(FLASH_PHYS+APP_BASE+offset,in+10,len);
        if(status==ST_OK) received+=len; else updating=0;
        put32(out+8,received); break;
    case OP_COMMIT: {
        app_manifest_t m;
        if(!updating || received!=image_len) { status=ST_STATE; break; }
        if(recovery_crc32((const void *)(FLASH_PHYS+APP_BASE),image_len)!=image_crc) { updating=0; status=ST_CRC; break; }
        m.magic=MANIFEST_MAGIC; m.version=1; m.length=image_len; m.crc=image_crc;
        m.v3=APP_BASE; m.v5=APP_V5_BASE; m.header_crc=recovery_crc32(&m,24); m.valid=VALID_MAGIC;
        status=program(MANIFEST_ADDR,(const uint8_t *)&m,28);
        if(status==ST_OK) status=program(MANIFEST_ADDR+28,(const uint8_t *)&m.valid,4);
        updating=0; if(status==ST_OK && !recovery_app_valid()) status=ST_CRC; break;
    }
#else
    case OP_BEGIN: case OP_WRITE: case OP_COMMIT: status=ST_LOADER_ONLY; break;
#endif
    default: status=ST_BAD_REQUEST; break;
    }
    put32(out+4,status);
}
void recovery_after_reply(void) { if(action) reply_done=1; }
void recovery_schedule_reboot(int to_iap)
{
    held=1;
    action=to_iap?2:1;
    reply_done=0;
}
void recovery_poll(void)
{
#ifdef ICE_IAP
    if(boot_controls_loader_forced()) { held=1; if(action==1) action=0; }
#endif
    if(action && reply_done && !composite_hid_busy()) {
        uint8_t a=action; action=0;
        if(a==2) {
            COOKIE[0]=RECOVERY_COOKIE; COOKIE[1]=~RECOVERY_COOKIE;
#ifndef RECOVERY_HOST_TEST
            __asm volatile("fence rw,rw" ::: "memory");
#endif
#if !defined(ICE_IAP) && ICE_ENABLE_USBSS_UHSIF
            usbss_trace_stop();
#endif
            composite_stop(); Delay_Ms(50); NVIC_SystemReset();
        } else {
#ifdef ICE_IAP
            recovery_jump();
#else
            COOKIE[0]=COOKIE[1]=0; composite_stop(); Delay_Ms(50); NVIC_SystemReset();
#endif
        }
    }
#ifdef ICE_IAP
    if(!held && ++boot_ticks>=8000u) { held=1; if(recovery_app_valid()) recovery_jump(); }
#endif
}
void recovery_jump(void)
{
    if(boot_controls_loader_forced()) return;
    boot_controls_handoff();
    composite_stop(); Delay_Ms(50); SysTick0->CTLR=0; SysTick1->CTLR=0;
    /* WCH IAP software-exception handoff; relocated startup sets GP/SP/mtvec. */
    NVIC_EnableIRQ(Software_IRQn); NVIC_SetPendingIRQ(Software_IRQn);
    while(1) {}
}
