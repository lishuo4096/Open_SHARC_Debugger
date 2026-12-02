#include "mode_cfg.h"
#include "recovery.h"
#include "ch32h417_conf.h"
#include <string.h>

typedef struct {
    uint32_t magic;
    uint32_t mode;
    uint32_t vio_code;
    uint32_t crc;
} mode_cfg_record_t;

static uint8_t s_active_mode = APP_MODE_ICE2000;

uint8_t app_active_mode(void)
{
    return s_active_mode;
}

void app_set_active_mode(uint8_t mode)
{
    s_active_mode = (mode == APP_MODE_USBI) ? APP_MODE_USBI : APP_MODE_ICE2000;
}

uint8_t mode_cfg_read(uint8_t *vio_out)
{
    const mode_cfg_record_t *r = (const mode_cfg_record_t *)MODE_CFG_ADDR;
    uint8_t mode = APP_MODE_ICE2000;
    uint8_t vio  = 3u;

    if (r->magic == MODE_CFG_MAGIC &&
        r->mode <= APP_MODE_USBI &&
        r->crc == recovery_crc32(r, 12u)) {
        mode = (uint8_t)r->mode;
        if (r->vio_code >= 1u && r->vio_code <= 3u) {
            vio = (uint8_t)r->vio_code;
        }
    }
    if (vio_out) {
        *vio_out = vio;
    }
    return mode;
}

#ifndef ICE_IAP
int mode_cfg_write(uint8_t mode, uint8_t vio_code)
{
    mode_cfg_record_t rec;
    uint8_t cur_vio = 3u;
    uint8_t cur_mode = mode_cfg_read(&cur_vio);

    if (mode > APP_MODE_USBI) {
        return -1;
    }
    if (vio_code < 1u || vio_code > 3u) {
        vio_code = cur_vio;
    }

    /* Skip flash erase/program when the stored record is already valid & identical. */
    const mode_cfg_record_t *existing = (const mode_cfg_record_t *)MODE_CFG_ADDR;
    if (existing->magic == MODE_CFG_MAGIC &&
        existing->crc == recovery_crc32(existing, 12u) &&
        cur_mode == mode && cur_vio == vio_code) {
        return 0;
    }

    rec.magic    = MODE_CFG_MAGIC;
    rec.mode     = mode;
    rec.vio_code = vio_code;
    rec.crc      = recovery_crc32(&rec, 12u);

    FLASH_Unlock();
    if (FLASH_ErasePage(MODE_CFG_ADDR) != FLASH_COMPLETE) {
        FLASH_Lock();
        return -2;
    }
    const uint32_t *words = (const uint32_t *)&rec;
    for (uint32_t i = 0; i < 4u; i++) {
        uint32_t addr = MODE_CFG_ADDR + i * 4u;
        if (FLASH_ProgramWord(addr, words[i]) != FLASH_COMPLETE ||
            *(volatile uint32_t *)(uintptr_t)addr != words[i]) {
            FLASH_Lock();
            return -3;
        }
    }
    FLASH_Lock();

    return (mode_cfg_read(NULL) == mode) ? 0 : -4;
}
#endif
