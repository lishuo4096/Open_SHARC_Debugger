/* ==========================================================================
 * Open_SHARC_Tool — Native Windows X86/x64 Dual-Mode Updater & Mode Switcher
 *
 * Built with MinGW64 (C11, zero external DLL / Python runtime dependency).
 * Supports all three device states seamlessly via native Windows drivers:
 *   1. IAP Bootloader (1209:D417) -> hid.dll + setupapi.dll
 *   2. ICE-2000 APP   (064B:0283) -> winusb.dll (GUID {126ebb93-...}) + HID fallback
 *   3. ADI USBi APP   (0456:7031) -> CyUSB.sys DeviceIoControl (GUID {AE18AA60-...})
 *
 * Works both as a DPI-aware dark-slate native GUI (double-click) and as a
 * full CLI tool (--info / --mode ice2000|usbi / --iap / --run / --flash <bin>).
 * ========================================================================== */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <winusb.h>
#include <commdlg.h>
#include <commctrl.h>
#include <shellapi.h>
#include <dbt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <wchar.h>

/* ---------------- Protocol & USB Constants ---------------- */
#define VID_IAP          0x1209u
#define PID_IAP          0xD417u
#define VID_ICE2000      0x064Bu
#define PID_ICE2000      0x0283u
#define VID_USBI         0x0456u
#define PID_USBI         0x7031u
#define SHARC_BCD_DEV    0x0201u

#define APP_BASE         0x00010000u
#define APP_V5_BASE      0x00020000u
#define APP_LIMIT        0x00040000u
#define APP_MIN_SIZE     (APP_V5_BASE - APP_BASE + 4u)
#define APP_MAX_SIZE     (APP_LIMIT - APP_BASE)

enum {
    OP_INFO   = 1,
    OP_BEGIN  = 2,
    OP_WRITE  = 3,
    OP_COMMIT = 4,
    OP_RUN    = 5,
    OP_LOADER = 6,
    OP_HOLD   = 7,
    OP_ECHO   = 8,
    OP_MODE   = 16,
};

enum {
    ST_OK          = 0,
    ST_BAD_REQUEST = 1,
    ST_RANGE       = 2,
    ST_STATE       = 3,
    ST_FLASH       = 4,
    ST_CRC         = 5,
    ST_NO_APP      = 6,
    ST_LOADER_ONLY = 7,
};

enum {
    APP_MODE_ICE2000 = 0,
    APP_MODE_USBI    = 1,
};

/* USBI EP0 vendor requests */
#define USBI_REQ_WRITE_ACK  0xB5u
#define USBI_REQ_READ_ACK   0xB6u
#define SHARC_USBI_INFO     0xD0u
#define SHARC_USBI_SET_MODE 0xD1u
#define SHARC_USBI_IAP      0xD2u
#define SHARC_USBI_CTRL     0xD3u

/* CyUSB.sys IOCTL_ADAPT_SEND_EP0_CONTROL_TRANSFER = CTL_CODE(0x22, 0x08, 0, 0) */
#define IOCTL_ADAPT_SEND_EP0_CONTROL_TRANSFER 0x00220020UL

#pragma pack(push, 1)
typedef struct {
    uint8_t  bmRequest;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
    uint32_t ulTimeOut;
} CY_SETUP_PACKET;

typedef struct {
    CY_SETUP_PACKET SetupPacket;
    uint8_t  Reserved;
    uint8_t  ucEndpointAddress;
    uint32_t NtStatus;
    uint32_t UsbdStatus;
    uint32_t IsoPacketOffset;
    uint32_t IsoPacketLength;
    uint32_t BufferOffset;
    uint32_t BufferLength;
} CY_SINGLE_TRANSFER;
#pragma pack(pop)

/* Static compile-time check: CyUSB SINGLE_TRANSFER must be exactly 38 bytes */
typedef char cy_single_transfer_size_check[(sizeof(CY_SINGLE_TRANSFER) == 38) ? 1 : -1];

/* Device Interface GUIDs */
static const GUID GUID_ICE2000_WINUSB = {
    0x126ebb93, 0x7690, 0x4eb5, {0x99, 0xdf, 0xd8, 0x5e, 0xaf, 0x3f, 0x47, 0xf9}
};
static const GUID GUID_CYUSB_USBI = {
    0xae18aa60, 0x7f6a, 0x11d4, {0x97, 0xdd, 0x00, 0x01, 0x02, 0x29, 0xb9, 0x59}
};

/* ---------------- Device Abstraction ---------------- */
typedef enum {
    TR_NONE = 0,
    TR_HID,
    TR_WINUSB,
    TR_CYUSB,
} TransportKind;

typedef enum {
    DEV_NONE = 0,
    DEV_IAP,
    DEV_ICE2000,
    DEV_USBI,
} DevMode;

typedef struct {
    TransportKind         tr;
    HANDLE                hFile;
    WINUSB_INTERFACE_HANDLE hWinUsb;
    WINUSB_INTERFACE_HANDLE hIf1;
    uint8_t               seq;
} DevHandle;

typedef struct {
    DevMode   state;
    TransportKind tr;
    int       valid_app;
    uint8_t   proto_ver;
    uint8_t   saved_mode;
    uint8_t   vio_code;
    uint32_t  fw_version;
    uint32_t  app_base;
    uint32_t  capacity;
    uint32_t  tx_count;
} DevInfo;

typedef struct {
    uint8_t  *data;
    uint32_t  size;
    uint32_t  crc;
} FirmImage;

/* ---------------- Global UI State ---------------- */
static HWND g_hwnd;
static int  g_gui;
static int  g_dpi = 96;
static int  g_w = 880, g_h = 660;
static int  g_busy = 0;
static int  g_progress = 0;
static int  g_hover_id = 0;
static DevInfo g_info;
static wchar_t g_fw_path[MAX_PATH * 2];
static wchar_t g_fw_meta[160] = L"支持拖拽 .bin 固件文件到窗口，或点击右侧按钮浏览";
static wchar_t g_status_msg[128] = L"准备就绪";

static HFONT g_f_title, g_f_sub, g_f_sec, g_f_body, g_f_val, g_f_btn, g_f_mono;
static HBRUSH g_br_bg, g_br_card, g_br_edit, g_br_log;

/* Dark Slate Pro Palette */
static const COLORREF COL_BG        = RGB(15, 20, 29);
static const COLORREF COL_CARD      = RGB(23, 31, 44);
static const COLORREF COL_CARD_EDGE = RGB(42, 54, 74);
static const COLORREF COL_LOG_BG    = RGB(11, 15, 23);
static const COLORREF COL_INK       = RGB(236, 242, 250);
static const COLORREF COL_MUTED     = RGB(136, 153, 176);
static const COLORREF COL_CYAN      = RGB(0, 198, 240);
static const COLORREF COL_CYAN_HOV  = RGB(30, 214, 255);
static const COLORREF COL_VIOLET    = RGB(156, 92, 255);
static const COLORREF COL_VIOLET_HOV= RGB(178, 124, 255);
static const COLORREF COL_AMBER     = RGB(245, 166, 35);
static const COLORREF COL_GREEN     = RGB(34, 197, 94);
static const COLORREF COL_SLATE_BTN = RGB(36, 47, 66);
static const COLORREF COL_SLATE_HOV = RGB(49, 64, 88);

/* Control IDs */
enum {
    ID_BTN_ICE2000 = 101,
    ID_BTN_USBI    = 102,
    ID_BTN_IAP     = 103,
    ID_BTN_REFRESH = 104,
    ID_BTN_BROWSE  = 105,
    ID_BTN_FLASH   = 106,
    ID_BTN_CLEAR   = 107,
    ID_EDIT_PATH   = 201,
    ID_EDIT_LOG    = 202,
};

enum {
    WM_SHARC_LOG      = WM_APP + 1,
    WM_SHARC_PROGRESS = WM_APP + 2,
    WM_SHARC_INFO     = WM_APP + 3,
    WM_SHARC_DONE     = WM_APP + 4,
};

/* ---------------- Helpers ---------------- */
static uint32_t crc32_calc(const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ ((0u - (c & 1u)) & 0xEDB88320u);
    }
    return ~c;
}

static uint32_t get32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static void put32(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, 4);
}

static int sc(int v) { return MulDiv(v, g_dpi, 96); }

static void to_wide(const char *s, wchar_t *out, int cap)
{
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, out, cap))
        MultiByteToWideChar(CP_ACP, 0, s, -1, out, cap);
}

static void logline(const char *fmt, ...)
{
    char buf[1024];
    SYSTEMTIME st;
    GetLocalTime(&st);
    int prefix = snprintf(buf, sizeof(buf), "[%02u:%02u:%02u] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf + prefix, sizeof(buf) - (size_t)prefix, fmt, ap);
    va_end(ap);

    if (!g_gui) {
        puts(buf);
        fflush(stdout);
        return;
    }
    char *copy = _strdup(buf);
    if (!copy || !PostMessageA(g_hwnd, WM_SHARC_LOG, 0, (LPARAM)copy))
        free(copy);
}

static const char *mode_name(DevMode m)
{
    switch (m) {
    case DEV_IAP:     return "IAP Bootloader";
    case DEV_ICE2000: return "ICE-2000";
    case DEV_USBI:    return "ADI USBi";
    default:          return "未连接";
    }
}

static const char *transport_name(TransportKind tr)
{
    switch (tr) {
    case TR_HID:    return "HIDAPI (hid.dll)";
    case TR_WINUSB: return "WinUSB (winusb.dll)";
    case TR_CYUSB:  return "CyUSB (CyUSB.sys)";
    default:        return "--";
    }
}

/* ---------------- Low-Level USB Transports ---------------- */
static void dev_close(DevHandle *d)
{
    if (!d) return;
    if (d->hIf1) { WinUsb_Free(d->hIf1); d->hIf1 = NULL; }
    if (d->hWinUsb) { WinUsb_Free(d->hWinUsb); d->hWinUsb = NULL; }
    if (d->hFile && d->hFile != INVALID_HANDLE_VALUE) {
        CloseHandle(d->hFile);
        d->hFile = INVALID_HANDLE_VALUE;
    }
    d->tr = TR_NONE;
}

static int hid_xfer(HANDLE h, int write, void *buf, DWORD len)
{
    OVERLAPPED ov = {0};
    DWORD got = 0;
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return 0;
    BOOL ok = write ? WriteFile(h, buf, len, &got, &ov) : ReadFile(h, buf, len, &got, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(ov.hEvent, 3000) != WAIT_OBJECT_0) {
            CancelIoEx(h, &ov);
            GetOverlappedResult(h, &ov, &got, TRUE);
            CloseHandle(ov.hEvent);
            return 0;
        }
        ok = GetOverlappedResult(h, &ov, &got, FALSE);
    }
    CloseHandle(ov.hEvent);
    return ok && got == len;
}

static int cyusb_ep0(HANDLE h, uint8_t bmReq, uint8_t bReq,
                     uint16_t wVal, uint16_t wIdx, void *data, uint16_t len, uint32_t *out_len)
{
    uint32_t total = (uint32_t)sizeof(CY_SINGLE_TRANSFER) + (uint32_t)len;
    uint8_t *buf = (uint8_t *)calloc(1, total);
    if (!buf) return 0;

    CY_SINGLE_TRANSFER *st = (CY_SINGLE_TRANSFER *)buf;
    st->SetupPacket.bmRequest = bmReq;
    st->SetupPacket.bRequest  = bReq;
    st->SetupPacket.wValue    = wVal;
    st->SetupPacket.wIndex    = wIdx;
    st->SetupPacket.wLength   = len;
    st->SetupPacket.ulTimeOut = 5; /* CyUSB.sys timeout is in seconds */
    st->ucEndpointAddress     = 0x00;
    st->BufferOffset          = (uint32_t)sizeof(CY_SINGLE_TRANSFER);
    st->BufferLength          = len;

    if ((bmReq & 0x80u) == 0 && len > 0 && data) {
        memcpy(buf + sizeof(CY_SINGLE_TRANSFER), data, len);
    }

    DWORD returned = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_ADAPT_SEND_EP0_CONTROL_TRANSFER,
                              buf, total, buf, total, &returned, NULL);
    if (ok && (bmReq & 0x80u) && len > 0 && data) {
        uint32_t got = st->BufferLength;
        if (got > len) got = len;
        if (returned >= sizeof(CY_SINGLE_TRANSFER) + got) {
            memcpy(data, buf + sizeof(CY_SINGLE_TRANSFER), got);
            if (out_len) *out_len = got;
        } else {
            ok = FALSE;
        }
    } else if (ok && out_len) {
        *out_len = st->BufferLength;
    }

    free(buf);
    return ok ? 1 : 0;
}

static int sharc_hid_cmd(DevHandle *d, uint8_t op, uint32_t offset,
                         const uint8_t *payload, uint16_t len, uint8_t resp[64])
{
    if (len > 54) return -1;
    uint8_t pkt[64] = {0};
    uint8_t seq = ++d->seq;
    pkt[0] = 'S'; pkt[1] = 'H'; pkt[2] = op; pkt[3] = seq;
    put32(pkt + 4, offset);
    pkt[8] = (uint8_t)(len & 0xFFu);
    pkt[9] = (uint8_t)(len >> 8);
    if (len && payload) memcpy(pkt + 10, payload, len);

    if (d->tr == TR_HID) {
        uint8_t tx[65] = {0}, rx[65] = {0};
        memcpy(tx + 1, pkt, 64);
        if (!hid_xfer(d->hFile, 1, tx, 65) || !hid_xfer(d->hFile, 0, rx, 65)) return -1;
        memcpy(resp, rx + 1, 64);
    } else if (d->tr == TR_WINUSB) {
        ULONG written = 0, got = 0;
        if (!WinUsb_WritePipe(d->hIf1, 0x03, pkt, 64, &written, NULL) || written != 64) return -1;
        if (!WinUsb_ReadPipe(d->hIf1, 0x83, resp, 64, &got, NULL) || got != 64) return -1;
    } else {
        return -1;
    }

    if (resp[0] != 'S' || resp[1] != 'H' || resp[2] != (uint8_t)(op | 0x80u) || resp[3] != seq)
        return -1;
    return (int)get32(resp + 4);
}

/* Open device in HID mode (IAP 1209:D417, or composite HID 064B:0283) */
static int open_hid(DevHandle *out)
{
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO set = SetupDiGetClassDevsA(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return 0;

    int found = 0;
    for (DWORD i = 0; !found; ++i) {
        SP_DEVICE_INTERFACE_DATA ifd = {.cbSize = sizeof(ifd)};
        if (!SetupDiEnumDeviceInterfaces(set, NULL, &guid, i, &ifd)) break;
        DWORD sz = 0;
        SetupDiGetDeviceInterfaceDetailA(set, &ifd, NULL, 0, &sz, NULL);
        PSP_DEVICE_INTERFACE_DETAIL_DATA_A det = (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(sz);
        if (!det) break;
        det->cbSize = sizeof(*det);
        if (SetupDiGetDeviceInterfaceDetailA(set, &ifd, det, sz, NULL, NULL)) {
            HANDLE h = CreateFileA(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                   FILE_FLAG_OVERLAPPED, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                HIDD_ATTRIBUTES a = {.Size = sizeof(a)};
                PHIDP_PREPARSED_DATA prep = NULL;
                HIDP_CAPS caps;
                if (HidD_GetAttributes(h, &a) &&
                    ((a.VendorID == VID_IAP && a.ProductID == PID_IAP) ||
                     (a.VendorID == VID_ICE2000 && a.ProductID == PID_ICE2000)) &&
                    HidD_GetPreparsedData(h, &prep)) {
                    if (HidP_GetCaps(prep, &caps) == HIDP_STATUS_SUCCESS &&
                        caps.UsagePage == 0xFF00 &&
                        caps.InputReportByteLength == 65 &&
                        caps.OutputReportByteLength == 65) {
                        out->tr = TR_HID;
                        out->hFile = h;
                        found = 1;
                        h = INVALID_HANDLE_VALUE;
                    }
                    HidD_FreePreparsedData(prep);
                }
                if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            }
        }
        free(det);
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

/* Open ICE-2000 APP via native WinUSB parent (VID 064B / PID 0283 / bcdDevice 0201) */
static int open_winusb_ice(DevHandle *out)
{
    HDEVINFO set = SetupDiGetClassDevsA(&GUID_ICE2000_WINUSB, NULL, NULL,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return 0;

    int found = 0;
    for (DWORD i = 0; !found; ++i) {
        SP_DEVICE_INTERFACE_DATA ifd = {.cbSize = sizeof(ifd)};
        if (!SetupDiEnumDeviceInterfaces(set, NULL, &GUID_ICE2000_WINUSB, i, &ifd)) break;
        DWORD sz = 0;
        SetupDiGetDeviceInterfaceDetailA(set, &ifd, NULL, 0, &sz, NULL);
        PSP_DEVICE_INTERFACE_DETAIL_DATA_A det = (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(sz);
        if (!det) break;
        det->cbSize = sizeof(*det);
        if (SetupDiGetDeviceInterfaceDetailA(set, &ifd, det, sz, NULL, NULL)) {
            HANDLE h = CreateFileA(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                   FILE_FLAG_OVERLAPPED, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                WINUSB_INTERFACE_HANDLE wu = NULL, if1 = NULL;
                if (WinUsb_Initialize(h, &wu)) {
                    uint8_t desc[18] = {0};
                    ULONG got = 0;
                    if (WinUsb_GetDescriptor(wu, 1, 0, 0, desc, 18, &got) && got == 18) {
                        uint16_t vid = (uint16_t)(desc[8] | (desc[9] << 8));
                        uint16_t pid = (uint16_t)(desc[10] | (desc[11] << 8));
                        uint16_t bcd = (uint16_t)(desc[12] | (desc[13] << 8));
                        if (vid == VID_ICE2000 && pid == PID_ICE2000 && bcd == SHARC_BCD_DEV) {
                            if (WinUsb_GetAssociatedInterface(wu, 0, &if1)) {
                                USB_INTERFACE_DESCRIPTOR idesc = {0};
                                if (WinUsb_QueryInterfaceSettings(if1, 0, &idesc) &&
                                    idesc.bInterfaceNumber == 1 && idesc.bInterfaceClass == 3) {
                                    ULONG tmo = 3000;
                                    WinUsb_SetPipePolicy(if1, 0x03, PIPE_TRANSFER_TIMEOUT, sizeof(tmo), &tmo);
                                    WinUsb_SetPipePolicy(if1, 0x83, PIPE_TRANSFER_TIMEOUT, sizeof(tmo), &tmo);
                                    out->tr = TR_WINUSB;
                                    out->hFile = h;
                                    out->hWinUsb = wu;
                                    out->hIf1 = if1;
                                    found = 1;
                                    h = INVALID_HANDLE_VALUE;
                                    wu = NULL;
                                    if1 = NULL;
                                }
                            }
                        }
                    }
                    if (if1) WinUsb_Free(if1);
                    if (wu) WinUsb_Free(wu);
                }
                if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            }
        }
        free(det);
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

/* Open USBI APP via native CyUSB.sys (VID 0456 / PID 7031, verified via 0xD0 "SH" magic) */
static int open_cyusb_usbi(DevHandle *out)
{
    HDEVINFO set = SetupDiGetClassDevsA(&GUID_CYUSB_USBI, NULL, NULL,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return 0;

    int found = 0;
    for (DWORD i = 0; !found; ++i) {
        SP_DEVICE_INTERFACE_DATA ifd = {.cbSize = sizeof(ifd)};
        if (!SetupDiEnumDeviceInterfaces(set, NULL, &GUID_CYUSB_USBI, i, &ifd)) break;
        DWORD sz = 0;
        SetupDiGetDeviceInterfaceDetailA(set, &ifd, NULL, 0, &sz, NULL);
        PSP_DEVICE_INTERFACE_DETAIL_DATA_A det = (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(sz);
        if (!det) break;
        det->cbSize = sizeof(*det);
        if (SetupDiGetDeviceInterfaceDetailA(set, &ifd, det, sz, NULL, NULL)) {
            HANDLE h = CreateFileA(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                   0, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                uint8_t info_pkt[64] = {0};
                uint32_t got = 0;
                if (cyusb_ep0(h, 0xC0, SHARC_USBI_INFO, 0, 0, info_pkt, 64, &got) &&
                    got == 64 && info_pkt[0] == 'S' && info_pkt[1] == 'H') {
                    out->tr = TR_CYUSB;
                    out->hFile = h;
                    found = 1;
                    h = INVALID_HANDLE_VALUE;
                }
                if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            }
        }
        free(det);
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

static int dev_open_any(DevHandle *d)
{
    memset(d, 0, sizeof(*d));
    d->hFile = INVALID_HANDLE_VALUE;
    if (open_hid(d)) return 1;
    if (open_winusb_ice(d)) return 1;
    if (open_cyusb_usbi(d)) return 1;
    return 0;
}

static void parse_info_packet(const uint8_t r[64], TransportKind tr, DevInfo *info)
{
    memset(info, 0, sizeof(*info));
    info->tr        = tr;
    info->proto_ver = r[9];
    info->valid_app = r[10] ? 1 : 0;
    info->app_base  = get32(r + 12);
    info->capacity  = get32(r + 16);
    if (r[8] == 1) {
        info->state = DEV_IAP;
    } else {
        info->state      = (r[11] == APP_MODE_USBI) ? DEV_USBI : DEV_ICE2000;
        info->fw_version = get32(r + 28);
        info->saved_mode = r[32];
        info->vio_code   = r[33] ? r[33] : 3;
        info->tx_count   = get32(r + 36);
    }
}

static int dev_query_info(DevHandle *d, DevInfo *info)
{
    uint8_t r[64] = {0};
    if (d->tr == TR_CYUSB) {
        uint32_t got = 0;
        if (!cyusb_ep0(d->hFile, 0xC0, SHARC_USBI_INFO, 0, 0, r, 64, &got) ||
            got != 64 || r[0] != 'S' || r[1] != 'H')
            return 0;
        parse_info_packet(r, d->tr, info);
        return 1;
    }
    if (sharc_hid_cmd(d, OP_INFO, 0, NULL, 0, r) != ST_OK) return 0;
    parse_info_packet(r, d->tr, info);
    return 1;
}

static void ui_push_info(const DevInfo *info)
{
    if (!g_gui || !g_hwnd) return;
    DevInfo *p = (DevInfo *)malloc(sizeof(*p));
    if (!p) return;
    *p = *info;
    if (!PostMessageW(g_hwnd, WM_SHARC_INFO, 0, (LPARAM)p)) free(p);
}

static int wait_for_state(DevMode want, int any_app, DevHandle *out, DevInfo *info, DWORD timeout_ms)
{
    DWORD start = GetTickCount();
    int nudged_iap = 0;
    while (GetTickCount() - start < timeout_ms) {
        DevHandle d;
        DevInfo cur;
        if (dev_open_any(&d)) {
            if (dev_query_info(&d, &cur)) {
                int match = any_app ? (cur.state == DEV_ICE2000 || cur.state == DEV_USBI)
                                    : (cur.state == want);
                if (match) {
                    *out = d;
                    *info = cur;
                    ui_push_info(&cur);
                    return 1;
                }
                /* If we're waiting for APP (ICE-2000 / USBI) and catch IAP during its
                 * 8-second startup window, send OP_RUN immediately to skip the wait! */
                if ((any_app || want == DEV_ICE2000 || want == DEV_USBI) &&
                    cur.state == DEV_IAP && cur.valid_app && !nudged_iap) {
                    uint8_t r[64];
                    if (sharc_hid_cmd(&d, OP_RUN, 0, NULL, 0, r) == ST_OK) {
                        nudged_iap = 1;
                    }
                }
            }
            dev_close(&d);
        }
        Sleep(180);
    }
    return 0;
}

/* ---------------- High-Level Device Operations ---------------- */
static int op_enter_iap(DevHandle *d, DevInfo *info)
{
    if (info->state == DEV_IAP) {
        uint8_t r[64];
        (void)sharc_hid_cmd(d, OP_HOLD, 0, NULL, 0, r);
        logline("设备已在 IAP 模式，已发送 HOLD 保持驻留。");
        return 1;
    }

    logline("正在从 %s 模式切入 IAP 升级模式...", mode_name(info->state));
    if (d->tr == TR_CYUSB) {
        if (!cyusb_ep0(d->hFile, 0x40, SHARC_USBI_IAP, 0, 0, NULL, 0, NULL)) {
            logline("错误：向 USBI 发送进入 IAP 请求失败 (err=%lu)。", GetLastError());
            return 0;
        }
    } else {
        uint8_t r[64];
        if (sharc_hid_cmd(d, OP_LOADER, 0, NULL, 0, r) != ST_OK) {
            logline("错误：OP_LOADER 请求被拒绝。");
            return 0;
        }
    }
    dev_close(d);
    Sleep(500);
    if (!wait_for_state(DEV_IAP, 0, d, info, 15000)) {
        logline("错误：等待 IAP (1209:D417) 超时。");
        return 0;
    }
    uint8_t r[64];
    (void)sharc_hid_cmd(d, OP_HOLD, 0, NULL, 0, r);
    logline("已进入 IAP 模式 (HID 1209:D417)。");
    return 1;
}

static int op_run_app(DevHandle *d, DevInfo *info)
{
    if (info->state != DEV_IAP) return 1;
    if (!info->valid_app) {
        logline("错误：Flash 中尚无有效 APP，请先烧录固件。");
        return 0;
    }
    uint8_t r[64];
    if (sharc_hid_cmd(d, OP_RUN, 0, NULL, 0, r) != ST_OK) {
        logline("错误：IAP 拒绝跳转到 APP（检查 BOOT_N 按键是否按下）。");
        return 0;
    }
    dev_close(d);
    Sleep(500);
    if (!wait_for_state(DEV_NONE, 1, d, info, 15000)) {
        logline("错误：等待 APP 重枚举超时。");
        return 0;
    }
    logline("已启动 APP：%s (%s)。", mode_name(info->state), transport_name(info->tr));
    return 1;
}

static int op_switch_mode(uint8_t target_mode)
{
    DevHandle d;
    DevInfo info;
    if (!dev_open_any(&d) || !dev_query_info(&d, &info)) {
        dev_close(&d);
        logline("未检测到 Open SHARC Debugger 设备（IAP / ICE-2000 / USBI）。");
        return 0;
    }
    ui_push_info(&info);

    /* If currently in IAP (which we intentionally do NOT modify), boot APP first */
    if (info.state == DEV_IAP) {
        logline("当前处于 IAP 模式，先引导进入 APP 再切换目标模式...");
        if (!op_run_app(&d, &info)) {
            dev_close(&d);
            return 0;
        }
    }

    DevMode want_state = (target_mode == APP_MODE_USBI) ? DEV_USBI : DEV_ICE2000;
    if (info.state == want_state && info.saved_mode == target_mode) {
        logline("设备当前已经处于 %s 模式。", mode_name(want_state));
        dev_close(&d);
        return 1;
    }

    logline("正在写入持久模式配置并切换至 %s...", mode_name(want_state));
    if (d.tr == TR_CYUSB) {
        if (!cyusb_ep0(d.hFile, 0x40, SHARC_USBI_SET_MODE, target_mode, 0, NULL, 0, NULL)) {
            logline("错误：USBI 切模控制传输失败 (err=%lu)。", GetLastError());
            dev_close(&d);
            return 0;
        }
    } else {
        uint8_t pl[2] = {target_mode, 0};
        uint8_t r[64];
        int st = sharc_hid_cmd(&d, OP_MODE, 1, pl, 2, r);
        if (st != ST_OK) {
            logline("错误：OP_MODE 返回状态 %d（请确认 APP 固件 >= v1.1.0）。", st);
            dev_close(&d);
            return 0;
        }
    }

    dev_close(&d);
    Sleep(700);
    if (!wait_for_state(want_state, 0, &d, &info, 15000)) {
        logline("错误：等待设备重枚举为 %s 超时（若首次切换 USBI，请确认已安装 SigmaStudio CyUSB 驱动）。",
                mode_name(want_state));
        return 0;
    }
    logline("模式切换成功！当前状态：%s（%s），固件 v%u.%u.%u。",
            mode_name(info.state), transport_name(info.tr),
            (unsigned)((info.fw_version >> 16) & 0xFFu),
            (unsigned)((info.fw_version >> 8) & 0xFFu),
            (unsigned)(info.fw_version & 0xFFu));
    dev_close(&d);
    return 1;
}

static int load_firmware_bin(const wchar_t *wpath, FirmImage *im)
{
    memset(im, 0, sizeof(*im));
    FILE *f = _wfopen(wpath, L"rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    if (sz < (long)APP_MIN_SIZE || sz > (long)APP_MAX_SIZE || (sz & 3L)) {
        fclose(f);
        return 0;
    }
    im->data = (uint8_t *)malloc((size_t)sz);
    if (!im->data) { fclose(f); return 0; }
    if (fread(im->data, 1, (size_t)sz, f) != (size_t)sz) {
        free(im->data); im->data = NULL; fclose(f); return 0;
    }
    fclose(f);
    im->size = (uint32_t)sz;
    im->crc  = crc32_calc(im->data, im->size);
    return 1;
}

static int op_flash_file(const wchar_t *wpath)
{
    FirmImage im;
    if (!load_firmware_bin(wpath, &im)) {
        logline("固件校验失败：请选择有效的 sharc_app_*.bin（64KB~192KB，4字节对齐）。");
        return 0;
    }
    logline("固件包就绪：%lu 字节，CRC32 = %08lX。", (unsigned long)im.size, (unsigned long)im.crc);

    DevHandle d;
    DevInfo info;
    if (!dev_open_any(&d) || !dev_query_info(&d, &info)) {
        dev_close(&d);
        free(im.data);
        logline("未检测到 Open SHARC Debugger 设备。");
        return 0;
    }
    ui_push_info(&info);

    if (!op_enter_iap(&d, &info)) {
        dev_close(&d);
        free(im.data);
        return 0;
    }

    uint8_t r[64], crc_buf[4];
    put32(crc_buf, im.crc);
    logline("正在擦除 APP Flash 分区...");
    if (g_gui) PostMessageW(g_hwnd, WM_SHARC_PROGRESS, 2, 0);
    int st = sharc_hid_cmd(&d, OP_BEGIN, im.size, crc_buf, 4, r);
    if (st != ST_OK) {
        logline("错误：OP_BEGIN 擦除失败 (status=%d)。", st);
        dev_close(&d); free(im.data); return 0;
    }

    DWORD t0 = GetTickCount();
    int last_pct = -1;
    for (uint32_t off = 0; off < im.size;) {
        uint16_t n = (uint16_t)((im.size - off > 52u) ? 52u : (im.size - off));
        st = sharc_hid_cmd(&d, OP_WRITE, off, im.data + off, n, r);
        if (st != ST_OK || get32(r + 8) != off + n) {
            logline("错误：OP_WRITE 在偏移 0x%lX 失败 (status=%d)。", (unsigned long)off, st);
            dev_close(&d); free(im.data); return 0;
        }
        off += n;
        int pct = (int)((uint64_t)off * 95u / im.size) + 2;
        if (pct != last_pct) {
            last_pct = pct;
            if (g_gui) PostMessageW(g_hwnd, WM_SHARC_PROGRESS, (WPARAM)pct, 0);
        }
    }

    logline("正在校验片内 CRC32 并提交清单...");
    st = sharc_hid_cmd(&d, OP_COMMIT, 0, NULL, 0, r);
    if (st != ST_OK) {
        logline("错误：OP_COMMIT 校验失败 (status=%d)。", st);
        dev_close(&d); free(im.data); return 0;
    }
    if (g_gui) PostMessageW(g_hwnd, WM_SHARC_PROGRESS, 98, 0);
    logline("烧录与片内回读校验通过！耗时 %lu ms，正在启动新固件...", (unsigned long)(GetTickCount() - t0));

    int ok = op_run_app(&d, &info);
    if (ok && g_gui) PostMessageW(g_hwnd, WM_SHARC_PROGRESS, 100, 0);
    dev_close(&d);
    free(im.data);
    return ok;
}

static int op_refresh_info(int verbose)
{
    DevHandle d;
    DevInfo info;
    memset(&info, 0, sizeof(info));
    if (!dev_open_any(&d) || !dev_query_info(&d, &info)) {
        dev_close(&d);
        ui_push_info(&info);
        if (verbose) logline("未检测到 Open SHARC Debugger 设备。");
        return 0;
    }
    ui_push_info(&info);
    if (verbose) {
        if (info.state == DEV_IAP) {
            logline("已连接：IAP Bootloader | 通道：%s | APP有效：%s | 协议：v%u",
                    transport_name(info.tr), info.valid_app ? "是" : "否", (unsigned)info.proto_ver);
        } else {
            const char *vio_str = info.vio_code == 1 ? "1.8V" : info.vio_code == 2 ? "2.5V" : "3.3V";
            logline("已连接：%s | 通道：%s | APP有效：%s | 固件：v%u.%u.%u | 预设模式：%s | VIO：%s",
                    mode_name(info.state), transport_name(info.tr),
                    info.valid_app ? "是" : "否",
                    (unsigned)((info.fw_version >> 16) & 0xFFu),
                    (unsigned)((info.fw_version >> 8) & 0xFFu),
                    (unsigned)(info.fw_version & 0xFFu),
                    info.saved_mode == APP_MODE_USBI ? "USBI" : "ICE-2000",
                    vio_str);
        }
    }
    dev_close(&d);
    return 1;
}

static int op_usbi_ping(void)
{
    DevHandle d;
    memset(&d, 0, sizeof(d));
    d.hFile = INVALID_HANDLE_VALUE;
    if (!open_cyusb_usbi(&d)) {
        logline("未检测到处于 USBI (0456:7031) 模式的设备。");
        return 0;
    }
    uint8_t ack_w = 0, ack_r = 0;
    uint32_t gw = 0, gr = 0;
    int ok1 = cyusb_ep0(d.hFile, 0xC0, USBI_REQ_WRITE_ACK, 0, 0, &ack_w, 1, &gw);
    int ok2 = cyusb_ep0(d.hFile, 0xC0, USBI_REQ_READ_ACK,  0, 0, &ack_r, 1, &gr);
    dev_close(&d);
    logline("USBI EP0 协议自检：0xB5(WriteACK)=0x%02X (%s), 0xB6(ReadACK)=0x%02X (%s)",
            ack_w, ok1 ? "OK" : "FAIL", ack_r, ok2 ? "OK" : "FAIL");
    return (ok1 && ok2 && ack_w == 1 && ack_r == 1);
}

/* ---------------- Worker Thread for GUI ---------------- */
typedef struct {
    int action;
    wchar_t path[MAX_PATH * 2];
} UiJob;

static DWORD WINAPI ui_worker(LPVOID arg)
{
    UiJob *j = (UiJob *)arg;
    int ok = 0;
    switch (j->action) {
    case ID_BTN_REFRESH: ok = op_refresh_info(1); break;
    case ID_BTN_ICE2000: ok = op_switch_mode(APP_MODE_ICE2000); break;
    case ID_BTN_USBI:    ok = op_switch_mode(APP_MODE_USBI); break;
    case ID_BTN_IAP: {
        DevHandle d; DevInfo info;
        if (dev_open_any(&d) && dev_query_info(&d, &info)) {
            ok = op_enter_iap(&d, &info);
            dev_close(&d);
        } else {
            dev_close(&d);
            logline("未检测到设备，无法进入 IAP。");
        }
        break;
    }
    case ID_BTN_FLASH: ok = op_flash_file(j->path); break;
    }
    free(j);
    PostMessageW(g_hwnd, WM_SHARC_DONE, (WPARAM)ok, 0);
    return 0;
}

static void start_ui_job(int id)
{
    if (g_busy) return;
    UiJob *j = (UiJob *)calloc(1, sizeof(*j));
    if (!j) return;
    j->action = id;
    if (id == ID_BTN_FLASH) {
        GetWindowTextW(GetDlgItem(g_hwnd, ID_EDIT_PATH), j->path, MAX_PATH * 2);
        if (!j->path[0]) {
            free(j);
            logline("请先选择一个 sharc_app_*.bin 固件文件。");
            return;
        }
        g_progress = 0;
    }
    g_busy = 1;
    wcscpy(g_status_msg,
           id == ID_BTN_FLASH   ? L"正在烧录固件..." :
           id == ID_BTN_ICE2000 ? L"正在切换至 ICE-2000 模式..." :
           id == ID_BTN_USBI    ? L"正在切换至 USBI 模式..." :
           id == ID_BTN_IAP     ? L"正在进入 IAP 升级模式..." : L"正在检测设备...");
    for (int cid = ID_BTN_ICE2000; cid <= ID_BTN_FLASH; ++cid)
        EnableWindow(GetDlgItem(g_hwnd, cid), FALSE);
    InvalidateRect(g_hwnd, NULL, FALSE);
    HANDLE th = CreateThread(NULL, 0, ui_worker, j, 0, NULL);
    if (th) CloseHandle(th);
}

/* ---------------- Custom Dark-Slate Drawing ---------------- */
static void draw_round_rect(HDC dc, RECT r, COLORREF fill, COLORREF edge, int rad)
{
    HBRUSH b = CreateSolidBrush(fill);
    HPEN   p = CreatePen(PS_SOLID, 1, edge);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, sc(rad), sc(rad));
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(p);
}

static void draw_text_w(HDC dc, const wchar_t *txt, RECT r, HFONT f, COLORREF c, UINT flags)
{
    HGDIOBJ of = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    DrawTextW(dc, txt, -1, &r, flags | DT_SINGLELINE | DT_VCENTER);
    SelectObject(dc, of);
}

static void update_fw_preview(const wchar_t *path)
{
    wcsncpy(g_fw_path, path, MAX_PATH * 2 - 1);
    g_fw_path[MAX_PATH * 2 - 1] = 0;
    SetWindowTextW(GetDlgItem(g_hwnd, ID_EDIT_PATH), g_fw_path);
    FirmImage im;
    if (load_firmware_bin(g_fw_path, &im)) {
        swprintf(g_fw_meta, 160, L"有效固件：%lu 字节 · CRC32 = %08lX · 准备就绪",
                 (unsigned long)im.size, (unsigned long)im.crc);
        free(im.data);
    } else {
        wcscpy(g_fw_meta, L"警告：文件大小或对齐不符合 APP 固件规范（64KB~192KB，4字节对齐）");
    }
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static void try_preload_default_fw(void)
{
    wchar_t exe[MAX_PATH * 2] = {0};
    GetModuleFileNameW(NULL, exe, MAX_PATH * 2);
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (!slash) return;
    *slash = 0;

    /* Check ..\..\firmware\v1.1.0\sharc_app_v1.1.0.bin or .\sharc_app_v1.1.0.bin */
    const wchar_t *candidates[] = {
        L"\\..\\..\\firmware\\v1.1.0\\sharc_app_v1.1.0.bin",
        L"\\..\\firmware\\v1.1.0\\sharc_app_v1.1.0.bin",
        L"\\sharc_app_v1.1.0.bin",
    };
    for (int i = 0; i < 3; ++i) {
        wchar_t cand[MAX_PATH * 2];
        swprintf(cand, MAX_PATH * 2, L"%ls%ls", exe, candidates[i]);
        wchar_t full[MAX_PATH * 2];
        if (GetFullPathNameW(cand, MAX_PATH * 2, full, NULL) &&
            GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES) {
            update_fw_preview(full);
            return;
        }
    }
}

static void browse_fw(HWND hwnd)
{
    wchar_t buf[MAX_PATH * 2] = {0};
    OPENFILENAMEW ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = hwnd;
    ofn.lpstrFilter = L"SHARC APP 固件 (*.bin)\0*.bin\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile   = buf;
    ofn.nMaxFile    = MAX_PATH * 2;
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) {
        update_fw_preview(buf);
    }
}

static LRESULT CALLBACK btn_subproc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR sub, DWORD_PTR data)
{
    (void)sub; (void)data;
    if (msg == WM_MOUSEMOVE) {
        int id = GetDlgCtrlID(h);
        if (g_hover_id != id) { g_hover_id = id; InvalidateRect(h, NULL, FALSE); }
        TRACKMOUSEEVENT t = {sizeof(t), TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
    } else if (msg == WM_MOUSELEAVE) {
        g_hover_id = 0;
        InvalidateRect(h, NULL, FALSE);
    }
    return DefSubclassProc(h, msg, wp, lp);
}

static void layout_controls(HWND hwnd)
{
    int w = g_w, h = g_h;
    int pad = 24;
    int inner_w = w - pad * 2;

    /* Card 2: Mode buttons (y = 216) */
    int bw = (inner_w - 36 - 36) / 4;
    MoveWindow(GetDlgItem(hwnd, ID_BTN_ICE2000), sc(pad + 18),                  sc(218), sc(bw), sc(42), TRUE);
    MoveWindow(GetDlgItem(hwnd, ID_BTN_USBI),    sc(pad + 18 + (bw + 12)),      sc(218), sc(bw), sc(42), TRUE);
    MoveWindow(GetDlgItem(hwnd, ID_BTN_IAP),     sc(pad + 18 + (bw + 12) * 2),  sc(218), sc(bw), sc(42), TRUE);
    MoveWindow(GetDlgItem(hwnd, ID_BTN_REFRESH), sc(pad + 18 + (bw + 12) * 3),  sc(218), sc(bw), sc(42), TRUE);

    /* Card 3: Firmware path + Browse + Flash (y = 326..420) */
    MoveWindow(GetDlgItem(hwnd, ID_EDIT_PATH),   sc(pad + 18),      sc(332), sc(inner_w - 36 - 126), sc(28), TRUE);
    MoveWindow(GetDlgItem(hwnd, ID_BTN_BROWSE),  sc(w - pad - 134), sc(328), sc(116), sc(36), TRUE);
    MoveWindow(GetDlgItem(hwnd, ID_BTN_FLASH),   sc(w - pad - 208), sc(384), sc(190), sc(40), TRUE);

    /* Card 4: Log console (y = 486..h-24) */
    MoveWindow(GetDlgItem(hwnd, ID_BTN_CLEAR),   sc(w - pad - 96),  sc(456), sc(78),  sc(26), TRUE);
    MoveWindow(GetDlgItem(hwnd, ID_EDIT_LOG),    sc(pad + 18),      sc(490), sc(inner_w - 36), sc(h - 526), TRUE);
    InvalidateRect(hwnd, NULL, TRUE);
}

static void draw_owner_button(const DRAWITEMSTRUCT *dis)
{
    int id = (int)dis->CtlID;
    int disabled = (dis->itemState & ODS_DISABLED) != 0;
    int pressed  = (dis->itemState & ODS_SELECTED) != 0;
    int hover    = (g_hover_id == id) && !disabled;

    COLORREF fill = COL_SLATE_BTN, edge = COL_CARD_EDGE, txt = COL_INK;
    if (id == ID_BTN_ICE2000) {
        int active = (g_info.state == DEV_ICE2000);
        fill = active ? RGB(10, 74, 96) : (hover ? COL_SLATE_HOV : COL_SLATE_BTN);
        edge = active ? COL_CYAN : (hover ? COL_CYAN : COL_CARD_EDGE);
        txt  = active ? COL_CYAN_HOV : COL_INK;
    } else if (id == ID_BTN_USBI) {
        int active = (g_info.state == DEV_USBI);
        fill = active ? RGB(64, 34, 108) : (hover ? COL_SLATE_HOV : COL_SLATE_BTN);
        edge = active ? COL_VIOLET : (hover ? COL_VIOLET : COL_CARD_EDGE);
        txt  = active ? COL_VIOLET_HOV : COL_INK;
    } else if (id == ID_BTN_IAP) {
        int active = (g_info.state == DEV_IAP);
        fill = active ? RGB(88, 58, 16) : (hover ? COL_SLATE_HOV : COL_SLATE_BTN);
        edge = active ? COL_AMBER : (hover ? COL_AMBER : COL_CARD_EDGE);
        txt  = active ? COL_AMBER : COL_INK;
    } else if (id == ID_BTN_FLASH) {
        fill = disabled ? RGB(40, 52, 68) : (pressed ? RGB(0, 148, 190) : (hover ? COL_CYAN_HOV : COL_CYAN));
        edge = fill;
        txt  = disabled ? COL_MUTED : RGB(10, 18, 28);
    } else {
        fill = hover ? COL_SLATE_HOV : COL_SLATE_BTN;
    }
    if (disabled && id != ID_BTN_FLASH) {
        fill = RGB(28, 36, 50);
        txt  = RGB(90, 104, 126);
    }

    HDC dc = dis->hDC;
    HBRUSH bg = CreateSolidBrush(COL_CARD);
    FillRect(dc, &dis->rcItem, bg);
    DeleteObject(bg);

    RECT r = dis->rcItem;
    InflateRect(&r, -1, -1);
    draw_round_rect(dc, r, fill, edge, 8);

    wchar_t label[64] = {0};
    GetWindowTextW(dis->hwndItem, label, 64);
    draw_text_w(dc, label, r, g_f_btn, txt, DT_CENTER);
}

static void paint_window(HWND hwnd, HDC dc)
{
    RECT cr;
    GetClientRect(hwnd, &cr);
    FillRect(dc, &cr, g_br_bg);

    int pad = 24;
    int inner_w = g_w - pad * 2;

    /* Header */
    RECT r_title = {sc(pad), sc(16), sc(560), sc(44)};
    RECT r_sub   = {sc(pad), sc(44), sc(600), sc(64)};
    draw_text_w(dc, L"Open SHARC Debugger Tool", r_title, g_f_title, COL_INK, DT_LEFT);
    draw_text_w(dc, L"CH32H417 双模仿真器管理与固件升级工具  ·  ICE-2000 / ADI USBi / USB IAP", r_sub, g_f_sub, COL_MUTED, DT_LEFT);

    /* Live Connection Badge (Top Right) */
    COLORREF badge_col = COL_MUTED;
    COLORREF badge_bg  = RGB(30, 39, 54);
    const wchar_t *badge_txt = L"○ 未检测到设备";
    if (g_info.state == DEV_ICE2000) {
        badge_col = COL_CYAN;   badge_bg = RGB(12, 54, 72); badge_txt = L"● ICE-2000 已连接";
    } else if (g_info.state == DEV_USBI) {
        badge_col = COL_VIOLET; badge_bg = RGB(52, 28, 86); badge_txt = L"● ADI USBi 已连接";
    } else if (g_info.state == DEV_IAP) {
        badge_col = COL_AMBER;  badge_bg = RGB(68, 46, 16); badge_txt = L"● IAP 升级模式";
    }
    RECT r_badge = {sc(g_w - pad - 188), sc(22), sc(g_w - pad), sc(54)};
    draw_round_rect(dc, r_badge, badge_bg, badge_col, 16);
    draw_text_w(dc, badge_txt, r_badge, g_f_btn, badge_col, DT_CENTER);

    /* Card 1: Device Telemetry (y=78..164) */
    RECT c1 = {sc(pad), sc(78), sc(g_w - pad), sc(164)};
    draw_round_rect(dc, c1, COL_CARD, COL_CARD_EDGE, 12);

    int col_w = (inner_w - 36) / 4;
    const wchar_t *klabels[4] = {L"当前工作模式", L"USB 驱动通道", L"固件版本", L"APP 状态 / VIO"};
    wchar_t vals[4][64];
    swprintf(vals[0], 64, L"%ls",
             g_info.state == DEV_ICE2000 ? L"ICE-2000" :
             g_info.state == DEV_USBI    ? L"ADI USBi" :
             g_info.state == DEV_IAP     ? L"IAP Bootloader" : L"未连接");
    swprintf(vals[1], 64, L"%ls",
             g_info.tr == TR_WINUSB ? L"WinUSB" :
             g_info.tr == TR_CYUSB  ? L"CyUSB.sys" :
             g_info.tr == TR_HID    ? L"HIDAPI" : L"--");
    if (g_info.state == DEV_IAP) {
        wcscpy(vals[2], L"IAP v1");
    } else if (g_info.fw_version) {
        swprintf(vals[2], 64, L"v%u.%u.%u",
                 (unsigned)((g_info.fw_version >> 16) & 0xFFu),
                 (unsigned)((g_info.fw_version >> 8) & 0xFFu),
                 (unsigned)(g_info.fw_version & 0xFFu));
    } else if (g_info.state != DEV_NONE) {
        wcscpy(vals[2], L"v1.0.x");
    } else {
        wcscpy(vals[2], L"--");
    }
    if (g_info.state == DEV_NONE) {
        wcscpy(vals[3], L"--");
    } else if (g_info.state == DEV_IAP) {
        swprintf(vals[3], 64, L"%ls", g_info.valid_app ? L"APP 有效" : L"等待烧录");
    } else {
        const wchar_t *vs = g_info.vio_code == 1 ? L"1.8V" : g_info.vio_code == 2 ? L"2.5V" : L"3.3V";
        swprintf(vals[3], 64, L"%ls · %ls", g_info.valid_app ? L"APP 有效" : L"无 APP", vs);
    }

    for (int i = 0; i < 4; ++i) {
        int x = pad + 18 + i * col_w;
        RECT rk = {sc(x), sc(92), sc(x + col_w - 8), sc(112)};
        RECT rv = {sc(x), sc(116), sc(x + col_w - 8), sc(146)};
        draw_text_w(dc, klabels[i], rk, g_f_sub, COL_MUTED, DT_LEFT);
        COLORREF vc = (i == 0 && g_info.state != DEV_NONE) ? badge_col : COL_INK;
        draw_text_w(dc, vals[i], rv, g_f_val, vc, DT_LEFT);
    }

    /* Card 2: Mode Switcher (y=178..276) */
    RECT c2 = {sc(pad), sc(178), sc(g_w - pad), sc(276)};
    draw_round_rect(dc, c2, COL_CARD, COL_CARD_EDGE, 12);
    RECT r_c2t = {sc(pad + 18), sc(188), sc(g_w - pad - 18), sc(210)};
    draw_text_w(dc, L"工作模式切换（无需更新 IAP，自动在 ICE-2000 / USBi / IAP 间无感切换）", r_c2t, g_f_sec, COL_INK, DT_LEFT);

    /* Card 3: Firmware Updater (y=290..440) */
    RECT c3 = {sc(pad), sc(290), sc(g_w - pad), sc(440)};
    draw_round_rect(dc, c3, COL_CARD, COL_CARD_EDGE, 12);
    RECT r_c3t = {sc(pad + 18), sc(300), sc(500), sc(322)};
    draw_text_w(dc, L"APP 固件一键升级（支持从 ICE-2000 / USBi / IAP 任意状态直接烧录）", r_c3t, g_f_sec, COL_INK, DT_LEFT);

    RECT r_meta = {sc(pad + 18), sc(364), sc(g_w - pad - 220), sc(384)};
    draw_text_w(dc, g_fw_meta, r_meta, g_f_sub, COL_MUTED, DT_LEFT);

    /* Custom Progress Bar (y=394..414, left of Flash button) */
    int pb_w = inner_w - 36 - 208;
    RECT r_pb_bg = {sc(pad + 18), sc(394), sc(pad + 18 + pb_w), sc(412)};
    draw_round_rect(dc, r_pb_bg, COL_LOG_BG, COL_CARD_EDGE, 8);
    if (g_progress > 0) {
        int fw = (pb_w * g_progress) / 100;
        if (fw < 10) fw = 10;
        RECT r_pb_fg = {sc(pad + 18), sc(394), sc(pad + 18 + fw), sc(412)};
        draw_round_rect(dc, r_pb_fg, g_progress >= 100 ? COL_GREEN : COL_CYAN,
                        g_progress >= 100 ? COL_GREEN : COL_CYAN, 8);
    }
    wchar_t stline[160];
    swprintf(stline, 160, L"%ls  (%d%%)", g_status_msg, g_progress);
    RECT r_st = {sc(pad + 18), sc(416), sc(pad + 18 + pb_w), sc(434)};
    draw_text_w(dc, stline, r_st, g_f_sub, COL_MUTED, DT_LEFT);

    /* Card 4: Log Console (y=452..h-22) */
    RECT c4 = {sc(pad), sc(452), sc(g_w - pad), sc(g_h - 22)};
    draw_round_rect(dc, c4, COL_CARD, COL_CARD_EDGE, 12);
    RECT r_c4t = {sc(pad + 18), sc(460), sc(300), sc(482)};
    draw_text_w(dc, L"运行日志", r_c4t, g_f_sec, COL_INK, DT_LEFT);
}

static void create_fonts(void)
{
    g_f_title = CreateFontW(-sc(21), 0, 0, 0, FW_BOLD,     0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_f_sub   = CreateFontW(-sc(12), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
    g_f_sec   = CreateFontW(-sc(13), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
    g_f_body  = CreateFontW(-sc(13), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
    g_f_val   = CreateFontW(-sc(17), 0, 0, 0, FW_BOLD,     0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_f_btn   = CreateFontW(-sc(13), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
    g_f_mono  = CreateFontW(-sc(12), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
}

static HWND mk_ctrl(HWND parent, const wchar_t *cls, const wchar_t *txt, int id, DWORD style, HFONT font)
{
    HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style,
                             0, 0, 1, 1, parent, (HMENU)(INT_PTR)id, NULL, NULL);
    SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
    if (id >= ID_BTN_ICE2000 && id <= ID_BTN_CLEAR)
        SetWindowSubclass(c, btn_subproc, 1, 0);
    return c;
}

static int query_dpi(HWND hwnd)
{
    typedef UINT (WINAPI *GetDpiForWindow_t)(HWND);
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32 && hwnd) {
        GetDpiForWindow_t fn = (GetDpiForWindow_t)(void *)GetProcAddress(u32, "GetDpiForWindow");
        if (fn) {
            UINT d = fn(hwnd);
            if (d >= 96 && d <= 480) return (int)d;
        }
    }
    HDC dc = GetDC(hwnd);
    int d = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(hwnd, dc);
    return (d >= 96 && d <= 480) ? d : 96;
}

static void enable_dpi_awareness(void)
{
    typedef BOOL (WINAPI *SetCtx_t)(HANDLE);
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        SetCtx_t fn = (SetCtx_t)(void *)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
        if (fn && fn((HANDLE)(INT_PTR)-4)) return; /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */
    }
    SetProcessDPIAware();
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        g_hwnd = hwnd;
        g_dpi = query_dpi(hwnd);
        create_fonts();
        g_br_bg   = CreateSolidBrush(COL_BG);
        g_br_card = CreateSolidBrush(COL_CARD);
        g_br_edit = CreateSolidBrush(COL_LOG_BG);
        g_br_log  = CreateSolidBrush(COL_LOG_BG);

        mk_ctrl(hwnd, L"BUTTON", L"切换 ICE-2000",   ID_BTN_ICE2000, BS_OWNERDRAW, g_f_btn);
        mk_ctrl(hwnd, L"BUTTON", L"切换 ADI USBi",   ID_BTN_USBI,    BS_OWNERDRAW, g_f_btn);
        mk_ctrl(hwnd, L"BUTTON", L"进入 IAP 模式",   ID_BTN_IAP,     BS_OWNERDRAW, g_f_btn);
        mk_ctrl(hwnd, L"BUTTON", L"刷新设备",         ID_BTN_REFRESH, BS_OWNERDRAW, g_f_btn);
        mk_ctrl(hwnd, L"EDIT",   L"",                 ID_EDIT_PATH,   ES_AUTOHSCROLL | WS_BORDER, g_f_body);
        mk_ctrl(hwnd, L"BUTTON", L"浏览固件...",      ID_BTN_BROWSE,  BS_OWNERDRAW, g_f_btn);
        mk_ctrl(hwnd, L"BUTTON", L"一键下载更新固件", ID_BTN_FLASH,   BS_OWNERDRAW, g_f_btn);
        mk_ctrl(hwnd, L"BUTTON", L"清空日志",         ID_BTN_CLEAR,   BS_OWNERDRAW, g_f_sub);
        mk_ctrl(hwnd, L"EDIT",   L"",                 ID_EDIT_LOG,
                ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL | WS_BORDER, g_f_mono);

        DragAcceptFiles(hwnd, TRUE);
        layout_controls(hwnd);
        try_preload_default_fw();
        start_ui_job(ID_BTN_REFRESH);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)lp;
        mmi->ptMinTrackSize.x = sc(840);
        mmi->ptMinTrackSize.y = sc(620);
        return 0;
    }
    case WM_SIZE:
        g_w = MulDiv(LOWORD(lp), 96, g_dpi);
        g_h = MulDiv(HIWORD(lp), 96, g_dpi);
        layout_controls(hwnd);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        paint_window(hwnd, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DRAWITEM:
        draw_owner_button((const DRAWITEMSTRUCT *)lp);
        return TRUE;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        HWND ctrl = (HWND)lp;
        int id = GetDlgCtrlID(ctrl);
        SetTextColor(dc, id == ID_EDIT_LOG ? RGB(196, 214, 236) : COL_INK);
        SetBkColor(dc, COL_LOG_BG);
        return (INT_PTR)g_br_log;
    }
    case WM_DROPFILES: {
        wchar_t path[MAX_PATH * 2] = {0};
        if (DragQueryFileW((HDROP)wp, 0, path, MAX_PATH * 2))
            update_fw_preview(path);
        DragFinish((HDROP)wp);
        return 0;
    }
    case WM_DEVICECHANGE:
        if (wp == DBT_DEVNODES_CHANGED && !g_busy) {
            SetTimer(hwnd, 1, 450, NULL);
        }
        return TRUE;
    case WM_TIMER:
        if (wp == 1) {
            KillTimer(hwnd, 1);
            if (!g_busy) start_ui_job(ID_BTN_REFRESH);
        }
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == ID_BTN_BROWSE) browse_fw(hwnd);
        else if (id == ID_BTN_CLEAR) SetWindowTextW(GetDlgItem(hwnd, ID_EDIT_LOG), L"");
        else if (id == ID_BTN_ICE2000 || id == ID_BTN_USBI ||
                 id == ID_BTN_IAP || id == ID_BTN_REFRESH || id == ID_BTN_FLASH)
            start_ui_job(id);
        return 0;
    }
    case WM_SHARC_LOG: {
        char *s = (char *)lp;
        if (s) {
            wchar_t wbuf[1200];
            to_wide(s, wbuf, 1190);
            wcscat(wbuf, L"\r\n");
            HWND hlog = GetDlgItem(hwnd, ID_EDIT_LOG);
            int len = GetWindowTextLengthW(hlog);
            SendMessageW(hlog, EM_SETSEL, len, len);
            SendMessageW(hlog, EM_REPLACESEL, FALSE, (LPARAM)wbuf);
            free(s);
        }
        return 0;
    }
    case WM_SHARC_PROGRESS:
        g_progress = (int)wp;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_SHARC_INFO: {
        DevInfo *p = (DevInfo *)lp;
        if (p) {
            g_info = *p;
            free(p);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_SHARC_DONE:
        g_busy = 0;
        wcscpy(g_status_msg, wp ? L"操作完成" : L"操作未完成，请查看日志");
        for (int cid = ID_BTN_ICE2000; cid <= ID_BTN_FLASH; ++cid)
            EnableWindow(GetDlgItem(hwnd, cid), TRUE);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---------------- Entry Point (Dual GUI + CLI) ---------------- */
static void attach_cli_console(void)
{
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD ft = (hOut && hOut != INVALID_HANDLE_VALUE) ? GetFileType(hOut) : FILE_TYPE_UNKNOWN;
    if (ft == FILE_TYPE_UNKNOWN) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            freopen("CONOUT$", "w", stdout);
            freopen("CONOUT$", "w", stderr);
        }
    }
    SetConsoleOutputCP(CP_UTF8);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        g_gui = 0;
        attach_cli_console();
        if (!strcmp(argv[1], "--info")) {
            return op_refresh_info(1) ? 0 : 1;
        } else if (!strcmp(argv[1], "--mode") && argc >= 3) {
            if (!strcmp(argv[2], "ice2000")) return op_switch_mode(APP_MODE_ICE2000) ? 0 : 1;
            if (!strcmp(argv[2], "usbi"))    return op_switch_mode(APP_MODE_USBI) ? 0 : 1;
        } else if (!strcmp(argv[1], "--iap")) {
            DevHandle d; DevInfo info;
            int ok = dev_open_any(&d) && dev_query_info(&d, &info) && op_enter_iap(&d, &info);
            dev_close(&d);
            return ok ? 0 : 1;
        } else if (!strcmp(argv[1], "--run")) {
            DevHandle d; DevInfo info;
            int ok = dev_open_any(&d) && dev_query_info(&d, &info) && op_run_app(&d, &info);
            dev_close(&d);
            return ok ? 0 : 1;
        } else if (!strcmp(argv[1], "--flash") && argc >= 3) {
            wchar_t wp[MAX_PATH * 2];
            to_wide(argv[2], wp, MAX_PATH * 2);
            return op_flash_file(wp) ? 0 : 1;
        } else if (!strcmp(argv[1], "--usbi-ping")) {
            return op_usbi_ping() ? 0 : 1;
        }
        puts("Usage: Open_SHARC_Tool.exe [--info | --mode ice2000|usbi | --iap | --run | --flash <sharc_app.bin> | --usbi-ping]");
        return 2;
    }

    g_gui = 1;
    enable_dpi_awareness();
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    WNDCLASSW wc = {0};
    wc.lpfnWndProc   = wnd_proc;
    wc.hInstance     = GetModuleHandleW(NULL);
    wc.hCursor       = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(COL_BG);
    wc.lpszClassName = L"OpenSHARCToolWnd";
    RegisterClassW(&wc);

    int dpi = query_dpi(NULL);
    RECT rc = {0, 0, MulDiv(g_w, dpi, 96), MulDiv(g_h, dpi, 96)};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Open SHARC Debugger Tool v1.1.0",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        NULL, NULL, wc.hInstance, NULL);
    /* Ensure client rect matches exact monitor DPI even on multi-monitor setups */
    {
        int real_dpi = query_dpi(hwnd);
        if (real_dpi != dpi) {
            RECT r2 = {0, 0, MulDiv(g_w, real_dpi, 96), MulDiv(g_h, real_dpi, 96)};
            AdjustWindowRect(&r2, WS_OVERLAPPEDWINDOW, FALSE);
            SetWindowPos(hwnd, NULL, 0, 0, r2.right - r2.left, r2.bottom - r2.top, SWP_NOMOVE | SWP_NOZORDER);
        }
    }
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
