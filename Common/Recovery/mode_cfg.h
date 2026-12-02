#ifndef SHARC_MODE_CFG_H
#define SHARC_MODE_CFG_H

#include <stdint.h>

#define MODE_CFG_ADDR   0x08074000u
#define MODE_CFG_MAGIC  0x4D444346u  /* "FCDM" */
#define FW_VERSION_U32  0x00010100u  /* v1.1.0 */

enum {
    APP_MODE_ICE2000 = 0,
    APP_MODE_USBI    = 1,
};

uint8_t mode_cfg_read(uint8_t *vio_out);
int     mode_cfg_write(uint8_t mode, uint8_t vio_code);

uint8_t app_active_mode(void);
void    app_set_active_mode(uint8_t mode);

#endif /* SHARC_MODE_CFG_H */
