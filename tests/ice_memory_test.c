#include "ice2000_proto.h"
#include "usb_glue.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void dbg_init(void) {} void dbg_putc(char c) {(void)c;} void dbg_puts(const char *s) {(void)s;}
void dbg_hex32(uint32_t v) {(void)v;} void dbg_dec(uint32_t v) {(void)v;}
void jtag_init(void) {} void jtag_set_speed_div(uint32_t v) {(void)v;}
void jtag_set_delay(uint32_t v) {(void)v;} void jtag_set_voltage(uint32_t v) {(void)v;}
void jtag_set_trst(int v) {(void)v;} int jtag_get_trst(void) {return 0;}
void jtag_hard_reset_kit(void) {} void jtag_hard_reset_ctrlr(void) {}
void jtag_hard_reset_kit_ms(uint32_t v) {(void)v;}
int jtag_shift_pairs(const uint8_t *a,const uint8_t *b,uint8_t *c,size_t n) {(void)a;(void)b;if(c)memset(c,0,n);return 0;}
static uint8_t packet[38896],reglist[9724];
static void wr32(uint8_t *p,uint32_t v) { memcpy(p,&v,4); }
static uint32_t rd32(uint8_t *p) {uint32_t v;memcpy(&v,p,4);return v;}
static void feed(const uint8_t *p,size_t n,int fragment)
{
    unsigned step=0;
    while(n) { size_t take=fragment?(step++%71)+1:512;if(take>n)take=n;usb_glue_ep6_out(p,take);p+=take;n-=take; }
}
static void send(const uint8_t *p,size_t n,int fragment)
{
    uint8_t block[12]={4};wr32(block+8,n);feed(block,12,fragment);feed(p,n,fragment);
}
static void take(uint8_t *out,size_t n)
{
    size_t got=0;
    while(got<n) {size_t k=n-got;if(k>67)k=67;k=usb_glue_ep5_fetch(out+got,k);assert(k);got+=k;}
    assert(ice_fifo_pending()==0);
}
static void single(uint8_t reg,uint32_t v)
{
    uint8_t p[8]={1,0,9,reg},ack[4];wr32(p+4,v);send(p,8,1);take(ack,4);assert(rd32(ack)==v);
}
static void multi(unsigned n,const uint8_t *regs,const uint32_t *values,int fragment)
{
    memset(packet,0x20,n*8);packet[0]=n;packet[1]=n>>8;packet[2]=7;
    for(unsigned i=0;i<n;i++) {packet[3+8*i]=regs[i];wr32(packet+4+8*i,values[i]);}
    uint8_t ack[4];send(packet,n*8,fragment);take(ack,4);assert(rd32(ack)==0);
}
static void read_regs(unsigned n,const uint8_t *regs,uint8_t *out,int fragment)
{
    packet[0]=n;packet[1]=n>>8;packet[2]=6;memcpy(packet+3,regs,n);send(packet,n+3,fragment);take(out,n*4);
}
int main(void)
{
    ice_core_init();usb_glue_reset();
    uint8_t fw[]={0,0,1,0},out[12];send(fw,4,1);assert(!ice_fifo_pending());
    uint32_t rx[]={HOST_REQUEST_RX_DATA,0,2};feed((uint8_t *)rx,sizeof(rx),1);
    take(out,2);assert(out[0]==2 && out[1]==1);
    uint8_t r[]={0x18,0x20,0x20};uint32_t v[]={0x100,0x03020100,0xA95C7812};
    multi(3,r,v,1);single(0x18,0x100);uint8_t rr[]={0x20,0x20};read_regs(2,rr,out,1);
    assert(rd32(out)==v[1] && rd32(out+4)==v[2]);
    uint8_t sr[]={0x55,0x18,0x20};uint32_t sv[]={0xF1E2D3C4,0x100,0x11223344};multi(3,sr,sv,1);
    single(0x18,0x100);uint8_t mr[]={0x55,0x20,0x55};read_regs(3,mr,out,1);
    assert(rd32(out)==sv[0] && rd32(out+4)==sv[2] && rd32(out+8)==sv[0]);
    const unsigned bytes=0x55550,words=bytes/4;
    uint8_t *expected=malloc(bytes),*actual=malloc(bytes);assert(expected&&actual);
    uint32_t state=0xC137A5E9;
    for(unsigned i=0;i<words;i++) {state^=state<<13;state^=state>>17;state^=state<<5;wr32(expected+4*i,state);}
    uint8_t regs[4862];uint32_t values[4862];
    for(unsigned first=0;first<words+2;) {
        unsigned n=words+2-first;if(n>4862)n=4862;
        for(unsigned i=0;i<n;i++) {unsigned k=first+i;regs[i]=(k==0 || k==words+1)?0x18:0x20;values[i]=regs[i]==0x18?0:rd32(expected+4*(k-1));}
        multi(n,regs,values,first%2);first+=n;
    }
    single(0x18,0);memset(reglist,0x20,sizeof(reglist));
    for(unsigned first=0;first<words;) {unsigned n=words-first;if(n>9724)n=9724;read_regs(n,reglist,actual+4*first,1);first+=n;}
    assert(memcmp(expected,actual,bytes)==0);
    uint8_t br[]={0x18,0x20,0x20};uint32_t bv[]={bytes-4,0xCAFEBABE,0xDEADBEEF};multi(3,br,bv,1);
    single(0x18,bytes-4);read_regs(2,rr,out,1);assert(rd32(out)==0xCAFEBABE && rd32(out+4)==0);
    single(0x18,0);read_regs(1,rr,out,1);assert(rd32(out)==rd32(expected));
    free(expected);free(actual);
    puts("PASS: 3-byte header offset, small register writes, fragmented headers, mixed register reads, full 349520-byte nonperiodic SOM, 4862/9724 chunk boundaries, no wrap at memory limit");
    return 0;
}
