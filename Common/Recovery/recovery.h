#ifndef SHARC_RECOVERY_H
#define SHARC_RECOVERY_H
#include <stdint.h>
#include <stddef.h>
#define APP_BASE 0x00010000u
#define APP_V5_BASE 0x00020000u
#define APP_LIMIT 0x00040000u
#define MANIFEST_ADDR 0x08076000u
#define RECOVERY_COOKIE 0x49504152u
enum { OP_INFO=1, OP_BEGIN=2, OP_WRITE=3, OP_COMMIT=4, OP_RUN=5, OP_LOADER=6, OP_HOLD=7, OP_ECHO=8, OP_MODE=16 };
enum { ST_OK=0, ST_BAD_REQUEST=1, ST_RANGE=2, ST_STATE=3, ST_FLASH=4, ST_CRC=5, ST_NO_APP=6, ST_LOADER_ONLY=7 };
typedef struct { uint32_t magic,version,length,crc,v3,v5,header_crc,valid; } app_manifest_t;
uint32_t recovery_crc32(const void *data,size_t n);
int recovery_app_valid(void);
void recovery_init(void);
void recovery_request(const uint8_t *in,uint16_t n,uint8_t out[64]);
void recovery_after_reply(void);
void recovery_schedule_reboot(int to_iap);
void recovery_poll(void);
void recovery_jump(void);
void composite_init(void);
void composite_poll(void);
void composite_stop(void);
int composite_configured(void);
int composite_hid_busy(void);
void cdc_write(const char *s);
void cdc_write_bytes(const uint8_t *p,size_t n);
#endif
