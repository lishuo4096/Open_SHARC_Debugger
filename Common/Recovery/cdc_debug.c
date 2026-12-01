#include "recovery.h"
#include "dbg_uart.h"
void dbg_init(void) {}
void dbg_putc(char c) { cdc_write_bytes((const uint8_t *)&c,1); }
void dbg_puts(const char *s) { cdc_write(s); }
void dbg_hex32(uint32_t v) { static const char h[]="0123456789ABCDEF"; char b[9]; for(unsigned i=0;i<8;i++) b[i]=h[(v>>(28-4*i))&15]; b[8]=0; cdc_write(b); }
void dbg_dec(uint32_t v) { char b[11]; unsigned n=0; do { b[n++]=(char)('0'+v%10); v/=10; } while(v); while(n) dbg_putc(b[--n]); }
