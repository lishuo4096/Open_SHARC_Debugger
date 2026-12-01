/* ==========================================================================
 * usb_desc.c —— 描述符常量
 *
 * 设备描述符逐字段对照 Ice2000.bin @0x44D2 的 18 字节模板：
 *   12 01 00 02 00 00 00 40  4b 06  00 00  00 01  00 00 00 01
 * 其中 idVendor/idProduct 在真机上是运行期由固件函数 0xD340 写入的
 * （R0 = 0x0283; R0.H = 0x064B; W[P5+2] = R0; W[P5] = R0.H;  ⇒ VID 在 +0、PID 在 +2）。
 *
 * ⚠ 主机侧按 VID **和** PID 成对精确匹配 ——
 *   _ice_research/openocd/src/jtag/drivers/libusb_helper.c:53-60 逐索引比较
 *   `idVendor == vids[i] && idProduct == pids[i]`（不是"只比 VID"）；
 *   ice1000.c:977-978 对 ICE-2000 给的是 vids={0x064b,0} / pids={0x0283,0}。
 *   ⇒ PID 必须是 0x0283；若为 0x0000 会直接报 "ICE-2000 emulator not found"，
 *     Windows 侧 adiusb.inf 也无任何通配匹配（无 PID_0000、无 PID_*）。
 * ⚠ 三个字符串索引全填 0：主机不会发 GET_DESCRIPTOR(string)，枚举路径最短。
 * ========================================================================== */
#include "usb_desc.h"
#include "ice2000_proto.h"

const uint8_t usb_langid_desc[4] = { 0x04, 0x03, 0x09, 0x04 };   /* 0x0409 = en-US */

const uint8_t usb_dev_desc[18] = {
    0x12,                                   /* bLength                  */
    0x01,                                   /* bDescriptorType = DEVICE */
    0x00, 0x02,                             /* bcdUSB = 2.00            */
    0x00,                                   /* bDeviceClass             */
    0x00,                                   /* bDeviceSubClass          */
    0x00,                                   /* bDeviceProtocol          */
    0x40,                                   /* bMaxPacketSize0 = 64     */
    (uint8_t)(ICE_VID), (uint8_t)(ICE_VID >> 8),
    (uint8_t)(ICE2000_PID), (uint8_t)(ICE2000_PID >> 8),
    0x00, 0x01,                             /* bcdDevice = 1.00         */
    0x00, 0x00, 0x00,                       /* 三个字符串索引均为 0      */
    0x01                                    /* bNumConfigurations = 1   */
};

/* 设备限定符：逐字节照抄真机固件模板 @0x44BC = 0a 06 00 02 ff 00 00 40 01 00。
 * 注意 bDeviceClass 是 0xFF（设备描述符里的 0x00 是"由接口描述符决定类别"，
 * 限定符里照抄真机值即可，主机不据此判定）。 */
const uint8_t usb_qual_desc[10] = {
    0x0A, 0x06, 0x00, 0x02, 0xFF, 0x00, 0x00, 0x40, 0x01, 0x00
};

/* 配置描述符：1 接口 / 4 个批量端点 / 总线供电 100 mA。
 * 接口类 = 0xFF 厂商自定义：主机侧用 libusb 直接 claim interface 0，不校验类。
 *
 * ★ 两套端点并存 —— ADI 私有栈与 openocd 用的不是同一对端点，替身两个都提供：
 *   0x81 IN / 0x02 OUT  ← ADI  emu_adi_ice.dll  CIcepacHW::SendCmd
 *      实证（反汇编 + usbprobe3.py）：0x10003710 里 libusb_bulk_transfer(handle, 0x02, …)、
 *      0x10003660 里 libusb_bulk_transfer(handle, 0x81, …)，usbmux 分支是
 *      usbmux_write(mux, buf, len, ep = 2, 10000)。ADI 只认这一对。
 *   0x85 IN / 0x06 OUT  ← openocd ice1000.c 的 ICE_1000_READ/WRITE_ENDPOINT
 *   两条 OUT 收到的字节送进同一个 usb_glue 状态机；一份应答同时装到两个 IN 端点，
 *   谁被取走谁清自己的 busy 标志（见 usb_dev_hs.c 的 ep_in_svc / ep_in_done）。 */
const uint8_t usb_cfg_desc[46] = {
    0x09, 0x02, 0x2E, 0x00, 0x01, 0x01, 0x00, 0x80, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x04, 0xFF, 0x00, 0x00, 0x00,
    0x07, 0x05, 0x81, 0x02,
        (uint8_t)(USB_EP_MPS & 0xFF), (uint8_t)((USB_EP_MPS >> 8) & 0xFF), 0x00,
    0x07, 0x05, 0x02, 0x02,
        (uint8_t)(USB_EP_MPS & 0xFF), (uint8_t)((USB_EP_MPS >> 8) & 0xFF), 0x00,
    0x07, 0x05, 0x85, 0x02,
        (uint8_t)(USB_EP_MPS & 0xFF), (uint8_t)((USB_EP_MPS >> 8) & 0xFF), 0x00,
    0x07, 0x05, 0x06, 0x02,
        (uint8_t)(USB_EP_MPS & 0xFF), (uint8_t)((USB_EP_MPS >> 8) & 0xFF), 0x00,
};
