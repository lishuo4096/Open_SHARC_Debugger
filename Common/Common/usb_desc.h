/* ==========================================================================
 * usb_desc.h —— ICE-2000 替身的 USB 描述符（HS / FS 共用）
 *
 * 端点包长由 board_cfg.h 的 ICE_USB_HS_ENABLE / ICE_USB_FS_ENABLE 决定：
 *   USBHS（480 Mbps，CH32H417WEU6：PB8=DP / PB9=DM）→ 512
 *   USBFS（12 Mbps）                               → 64
 * 注：WEU6(QFN68) 封装没有 USBFS 引出，本板只走 USBHS。
 * ========================================================================== */
#ifndef USB_DESC_H
#define USB_DESC_H

#include <stdint.h>
#include "board_cfg.h"

/* 端点包长必须与描述符里的 wMaxPacketSize 完全一致：
 *   FS(12M) 批量端点上限 64；HS(480M) 用 512。
 * 两个后端同时开时只能取 64（HS 退化为 64 字节/包，功能不受影响）。*/
#ifndef USB_EP_MPS
#  if ICE_USB_HS_ENABLE && !ICE_USB_FS_ENABLE
#    define USB_EP_MPS 512
#  else
#    define USB_EP_MPS 64
#  endif
#endif

extern const uint8_t usb_dev_desc[18];      /* 设备描述符             */
extern const uint8_t usb_qual_desc[10];     /* 设备限定符（HS 时主机会问）*/
extern const uint8_t usb_cfg_desc[46];      /* 配置 + 接口 + 四个端点（两套端点对）*/
extern const uint8_t usb_langid_desc[4];    /* 字符串 0：LANGID       */

#endif /* USB_DESC_H */
