#include "ice2000_proto.h"
#include "usb_glue.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

void dbg_init(void) {} void dbg_putc(char c) {(void)c;} void dbg_puts(const char *s) {(void)s;}
void dbg_hex32(uint32_t v) {(void)v;} void dbg_dec(uint32_t v) {(void)v;}
void jtag_init(void) {} void jtag_set_speed_div(uint32_t v) {(void)v;}
static unsigned voltage_writes,last_voltage;
void jtag_set_delay(uint32_t v) {(void)v;}
void jtag_set_voltage(uint32_t v) {voltage_writes++;last_voltage=v;}
void jtag_set_trst(int v) {(void)v;} int jtag_get_trst(void) {return 0;}
void jtag_hard_reset_kit(void) {} void jtag_hard_reset_ctrlr(void) {}
void jtag_hard_reset_kit_ms(uint32_t v) {(void)v;}
static size_t shifted,captured;
static int engine_error;
static uint8_t seen_tms[16],seen_tdi[16];
int jtag_shift_pairs(const uint8_t *a,const uint8_t *b,uint8_t *c,size_t n)
{
    for(size_t i=0;i<n;i++) {
        if(shifted<sizeof(seen_tms)) {seen_tms[shifted]=a[i];seen_tdi[shifted]=b[i];}
        shifted++;
        if(c) {c[i]=(uint8_t)(a[i]^b[i]);captured++;}
    }
    return engine_error;
}
static void reset(void)
{
    ice_core_init();usb_glue_reset();shifted=captured=0;engine_error=0;
    voltage_writes=last_voltage=0;
}
static void send(const uint8_t *p,size_t n)
{
    uint32_t block[3]={HOST_REQUEST_TX_DATA,0,(uint32_t)n};
    const uint8_t *b=(const uint8_t *)block;
    for(size_t i=0;i<sizeof(block);i++) usb_glue_ep6_out(b+i,1);
    for(size_t i=0;i<n;i++) usb_glue_ep6_out(p+i,1);
}
static void result(size_t n,int ok,const uint8_t *tdo,size_t header)
{
    uint8_t out[64];assert(n<=sizeof(out));assert(ice_fifo_pending()==n);
    size_t got=0;
    while(got<n) {size_t k=usb_glue_ep5_fetch(out+got,3);assert(k);got+=k;}
    assert(out[0]==(ok?2:0));assert(ice_fifo_pending()==0);
    if(tdo) assert(memcmp(out+header,tdo,n-header)==0);
}
int main(void)
{
    /* Closing CCES sets TRST without requesting its value. A later FW read
     * must return 0x0102, never a stale TRST word queued on the USB endpoint. */
    reset();uint8_t trst[]={0,0,0x1f,0};send(trst,sizeof(trst));assert(!ice_fifo_pending());
    uint8_t version[]={0,0,1,0};send(version,sizeof(version));assert(!ice_fifo_pending());
    uint32_t rx[]={HOST_REQUEST_RX_DATA,0,2};usb_glue_ep6_out((uint8_t *)rx,sizeof(rx));
    uint8_t version_out[2];assert(usb_glue_ep5_fetch(version_out,2)==2);
    assert(version_out[0]==2 && version_out[1]==1);
    /* Regulator enable does not select 1.8V; voltage code comes from REG_FREQ. */
    reset();uint8_t power[]={0,0,0x24,0,1};send(power,sizeof(power));
    assert(g_ice.io_power_enabled==1 && !voltage_writes && !ice_fifo_pending());
    uint8_t freq[]={1,0,9,0x40,0x2d,0,2,0},ack[4];send(freq,sizeof(freq));
    assert(usb_glue_ep5_fetch(ack,sizeof(ack))==4 && !memcmp(ack,freq+4,4));
    assert(g_ice.io_power_enabled==1 && voltage_writes==1 && last_voltage==2);
    power[4]=0;send(power,sizeof(power));assert(!g_ice.io_power_enabled && voltage_writes==1);

    /* Exact CCES reset vector: eight-byte header plus four TMS/TDI pairs. */
    uint8_t legacy[]={1,1,0x0a,0,2,0,1,0,0xff,0,0xff,0,0xff,0,0,0};
    reset();send(legacy,sizeof(legacy));result(8,1,NULL,8);
    assert(shifted==4 && captured==0);
    assert(seen_tms[0]==0xff && seen_tms[3]==0 && seen_tdi[0]==0);
    legacy[3]=1;reset();send(legacy,sizeof(legacy));
    uint8_t expected[]={0xff,0xff,0xff,0};result(12,1,expected,8);assert(captured==4);

    /* Selective scan without capture still returns its twelve-byte header. */
    uint8_t selective[]={1,1,0x21,0,2,0,1,0,0,0,0,0,0x80,0x01,0x40,0x02,0x20,0x04,0x10,0x08};
    reset();send(selective,sizeof(selective));result(12,1,NULL,12);assert(shifted==4 && !captured);
    selective[3]=1;selective[8]=2;reset();send(selective,sizeof(selective));
    uint8_t tail[]={0x24,0x18};result(14,1,tail,12);assert(shifted==4);

    /* Multiple command packets form one scan. No result before lastpkt. */
    uint8_t first[]={1,0,0x0a,1,1,0,1,0,0xaa,0x12,0xbb,0x34};
    uint8_t last[]={0,1,0x0a,1,1,0,1,0,0xcc,0x56,0xdd,0x78};
    reset();send(first,sizeof(first));assert(!ice_fifo_pending());send(last,sizeof(last));
    uint8_t multi[]={0xb8,0x8f,0x9a,0xa5};result(12,1,multi,8);assert(shifted==4);

    /* Truncated payload and a backend error must not claim success. */
    reset();send(legacy,sizeof(legacy)-1);result(8,0,NULL,8);
    reset();engine_error=1;send(legacy,sizeof(legacy));result(8,0,NULL,8);
    puts("PASS: voltage enable/level separation, CCES legacy reset, selective scan, capture/no-capture headers, fragmented input, multi-packet scan, malformed packet and backend failure");
    return 0;
}
