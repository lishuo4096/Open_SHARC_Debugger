#include <windows.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "recovery.h"
#include "ch32h417_conf.h"
Tick tick0,tick1;
static unsigned erases,writes;
static int fail_write;
static int forced_boot;
int boot_controls_loader_forced(void) { return forced_boot; }
void boot_controls_handoff(void) {}
void FLASH_Unlock(void) {}
void FLASH_Lock(void) {}
FLASH_Status FLASH_ErasePage(uint32_t a)
{
    assert((a>=0x08010000 && a<0x08040000)||(a>=MANIFEST_ADDR && a<MANIFEST_ADDR+8192));
    memset((void *)(uintptr_t)(a&~4095u),255,4096); erases++; return FLASH_COMPLETE;
}
FLASH_Status FLASH_ProgramWord(uint32_t a,uint32_t v)
{
    assert((a>=0x08010000 && a<0x08040000)||(a>=MANIFEST_ADDR && a<MANIFEST_ADDR+32));
    if(fail_write) return FLASH_ERROR_PG;
    uint32_t *p=(uint32_t *)(uintptr_t)a; assert((*p&v)==v); *p=v; writes++; return FLASH_COMPLETE;
}
void NVIC_SystemReset(void) { assert(0); }
void NVIC_EnableIRQ(int n) { (void)n; }
void NVIC_SetPendingIRQ(int n) { (void)n; assert(0); }
void Delay_Ms(unsigned n) { (void)n; }
void composite_stop(void) {}
int composite_hid_busy(void) { return 0; }
static uint8_t req[64],reply[64];
static unsigned cmd(unsigned op,uint32_t off,const void *data,unsigned len)
{
    memset(req,0,64); req[0]='S'; req[1]='H'; req[2]=op; req[3]=17;
    memcpy(req+4,&off,4); req[8]=len; if(data && len<=54) memcpy(req+10,data,len);
    recovery_request(req,64,reply); assert(reply[2]==(op|128) && reply[3]==17);
    uint32_t status; memcpy(&status,reply+4,4); return status;
}
int main(void)
{
    assert(VirtualAlloc((void *)0x08000000,0x80000,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE)==(void *)0x08000000);
    assert(VirtualAlloc((void *)0x20170000,0x10000,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE)==(void *)0x20170000);
    memset((void *)0x08000000,255,0x80000); *(uint32_t *)FLASH_CFGR0_BASE=0;
    assert(recovery_crc32("123456789",9)==0xCBF43926); recovery_init(); assert(!recovery_app_valid());
    uint8_t image[0x10004]; for(unsigned i=0;i<sizeof(image);i++) image[i]=(uint8_t)(i*17+(i>>8));
    uint32_t crc=recovery_crc32(image,sizeof(image));
    assert(cmd(OP_RUN,0,0,0)==ST_NO_APP);
    assert(cmd(OP_BEGIN,0x30004,&crc,4)==ST_RANGE && erases==0);
    assert(cmd(OP_BEGIN,sizeof(image),&crc,4)==ST_OK && !recovery_app_valid());
    assert(cmd(OP_WRITE,4,image,52)==ST_RANGE && writes==0);
    assert(cmd(OP_WRITE,0,image,51)==ST_RANGE && writes==0);
    assert(cmd(OP_COMMIT,0,0,0)==ST_STATE);
    for(unsigned i=0;i<sizeof(image);i+=52) {
        unsigned n=sizeof(image)-i; if(n>52) n=52;
        assert(cmd(OP_WRITE,i,image+i,n)==ST_OK);
    }
    assert(!recovery_app_valid()); assert(cmd(OP_COMMIT,0,0,0)==ST_OK); assert(recovery_app_valid());
    forced_boot=1; recovery_init();
    assert(cmd(OP_RUN,0,0,0)==ST_STATE);
    for(unsigned i=0;i<9000;i++) recovery_poll(); /* Must not reach the jump stubs. */
    recovery_jump(); /* Final handoff guard must also refuse BOOT. */
    assert(recovery_app_valid()); forced_boot=0; recovery_init();
    *(uint32_t *)(MANIFEST_ADDR+28)^=1; assert(!recovery_app_valid());
    *(uint32_t *)(MANIFEST_ADDR+28)^=1; *(uint8_t *)0x08010010^=1; assert(!recovery_app_valid());
    assert(cmd(OP_BEGIN,sizeof(image),&crc,4)==ST_OK); fail_write=1;
    assert(cmd(OP_WRITE,0,image,52)==ST_FLASH); assert(cmd(OP_WRITE,0,image,52)==ST_STATE); fail_write=0;
    assert(!recovery_app_valid());
    crc^=1; assert(cmd(OP_BEGIN,sizeof(image),&crc,4)==ST_OK);
    for(unsigned i=0;i<sizeof(image);i+=52) { unsigned n=sizeof(image)-i; if(n>52)n=52; assert(cmd(OP_WRITE,i,image+i,n)==ST_OK); }
    assert(cmd(OP_COMMIT,0,0,0)==ST_CRC && !recovery_app_valid());
    recovery_request(req,2,reply); assert(reply[4]==ST_BAD_REQUEST);
    puts("PASS: CRC, flash bounds, sequential writes, incomplete image, valid marker, corrupt image, flash error, bad CRC, malformed HID");
    return 0;
}
