<p align="center">
  <a href="README.md">简体中文</a> | <strong>English</strong>
</p>

# Open SHARC Debugger (V1.1.0)

An open-source **dual-mode debugger (Analog Devices ICE-2000 + ADI USBi)** built on the **WCH CH32H417WEU6** dual-core RISC-V microcontroller (V5F @ 400 MHz + V3F @ 100 MHz). A single compact board supports both **SHARC+ / SHARC DSP debugging & flashing (CCES 3.1.0)** and **SigmaDSP tuning & programming (SigmaStudio 4.7)**, paired with a zero-dependency native Windows mode-switcher and firmware updater (`Open_SHARC_Tool.exe`).

![Open SHARC Debugger Hardware](docs/assets/open_sharc_debugger_v1.jpg)

---

## ✨ V1.1.0 Key Features

- **Dual-Mode Architecture: ADI ICE-2000 + ADI USBi (Seamless Switching, Zero IAP Changes)**:
  - **ICE-2000 Mode (`064B:0283`)**: USB 2.0 High-Speed (480 Mbps), plug-and-play with Analog Devices **CCES 3.1.0** (ICE Test / IDE / `CCES_runner` / `cldp`) and OpenOCD (`ice1000` driver) with no driver modifications required;
  - **ADI USBi Mode (`0456:7031`)**: Standard single vendor-specific interface (`0xFF`, 0 endpoints) directly compatible with SigmaStudio's `CyUSB.sys` driver; reuses the 14-pin header's `SPI3` (3.125 MHz, Mode 0, MSB-first) with full EP0 `0xB2–0xB6` register R/W and arbitrary-length streaming writes (12.5 KB+ EEPROM images);
  - Persistent mode and `VIO18` settings are stored in a dedicated CRC32-protected Flash page (`0x08074000`), untouched by IAP firmware updates so your selected mode survives upgrades.
- **Native X86/x64 Host Utility `Open_SHARC_Tool.exe` (MinGW64, 120 KB, Zero Dependencies)**:
  - Pure C11 static Windows executable — no Python or third-party DLLs required; natively communicates via `hid.dll` (IAP), `winusb.dll` (ICE-2000), and `CyUSB.sys` (ADI USBi) with automatic USB hot-plug detection;
  - Supports 2–4 s mode switching and drag-and-drop `.bin` firmware flashing from **any state (IAP, ICE-2000, or ADI USBi)**, plus full CLI flags for automation.
- **Up to 25 MHz Hardware SPI JTAG Engine + Full-Link Pipeline**:
  - Constant-TMS scan segments are shifted continuously by CH32H417 hardware `SPI3` (100 MHz HB1 `/4 = 25.0 MHz`) using a **2-byte in-flight full-duplex pipeline** to eliminate inter-byte dead time;
  - USBHS Bulk OUT reception runs **double-buffered in parallel** with SPI3 shifting, feeding 512 B USB packets in full batches;
  - Mixed-TMS TAP transition segments switch cleanly to cycle-timed 5 MHz GPIO bit-banging via pre-cached register masks.
- **Field-Upgradable USB IAP + One-Step First-Install Merged Firmware**: Built-in 64 KB independent V3F Bootloader with CRC32 manifest verification and hardware recovery keys (`BOOT_N` / `SOFT_RESET_N`); new boards can be provisioned in one step with `sharc_first_install_v1.1.0.hex / .bin`.
- **Dynamic JTAG / USBi I/O Voltage Control (1.8 V / 2.5 V / 3.3 V)**: Automatically maps CCES `JTAG I/O Voltage` settings to the CH32H417 internal `VIO18` LDO (with 10 mA active discharge pulse on step-down and automatic `VIO18_IO_HSLV` switching; oscilloscope-verified open-circuit `1.8 / 2.5 / 3.3 V`).
- **Onboard WS2812 Pure-DMA Dual-Mode Status LED (`PA5 / TIM8_CH1N + DMA1`)**: Default release builds drive WS2812 via `TIM8_UP + DMA1_Channel1` with zero CPU blocking (`< 0.5 µs` queue fill), visually distinguishing ICE-2000 (cyan-blue / emerald) and ADI USBi (violet-indigo / magenta / amber-red burn pulse); automatically falls back to zero-DMA polling when `--enable-uhsif` is enabled.
- **Official WCH MounRiver Studio 2 Dual-Core Project Layout**: Root provides `Open_SHARC_Debugger.wvsln` and `multiKernel.json`, with real per-core entry points in `V3F/User/main.c`, `V5F/User/main.c`, and `IAP/User/main.c`.

---

## 🖥️ Host Utility (`Open_SHARC_Tool.exe`)

<p align="center">
  <img src="docs/assets/open_sharc_tool_v1.1.png" alt="Open SHARC Debugger Tool v1.1.0 GUI" width="680" />
</p>

Download the standalone **`Open_SHARC_Tool.exe`** from GitHub Releases (double-click for the dark-slate HiDPI GUI, or pass CLI flags):
```powershell
# Query current device status (auto-detects ICE-2000 / ADI USBi / IAP)
.\Open_SHARC_Tool.exe --info

# Switch operating mode from any state (no IAP update needed)
.\Open_SHARC_Tool.exe --mode usbi
.\Open_SHARC_Tool.exe --mode ice2000

# Enter IAP bootloader or flash APP firmware from any state
.\Open_SHARC_Tool.exe --iap
.\Open_SHARC_Tool.exe --flash firmware\v1.1.0\sharc_app_v1.1.0.bin
```
> Build from source (requires MinGW64): `powershell -ExecutionPolicy Bypass -File host\build_host.ps1`

---

## 📊 Hardware Benchmarks (ADSP-21565 + Winbond W25Q128)

Measured on a real **ADSP-21565 + W25Q128** target board under CrossCore Embedded Studio 3.1.0:

| Benchmark | 390.6 kHz Baseline | 6.25 MHz | 12.5 MHz (CCES 9 MHz) | **25.0 MHz (CCES 23 MHz)** |
| :--- | :---: | :---: | :---: | :---: |
| **CCES ICE Test 5/5** | Pass | Pass | Pass | **Pass (2.68 s)** |
| **ICE Test Scan Throughput** | `18.00 KB/s` | `171.77 KB/s` | `255.80 – 308.72 KB/s` | **Up to `499.89 KB/s` (~27.8×)** |
| **Measured TCK / Timing Margin** | `390.6 kHz` | `6.25 MHz` | `12.50 MHz` (`t_SU ≈ 30 ns`) | **`25.00 MHz`** (`t_CO ≈ 10 ns` / `t_SU ≈ 10 ns`) |
| **`CCES_runner` (Load + `printf` + BP)** | ~35–40 s | `24.12 s` | `24 – 31 s` | **`7.16 – 7.42 s`** (hits `main` BP) |
| **`cldp compare` (4 KB Flash)** | `25.6 s` | `11.4 s` | `10.4 – 11.5 s` | **`6.88 – 7.13 s`** (`. done`, 0 errors) |
| **`cldp prog v` (4 KB Erase+Prog+Verify)** | ~26 s | — | `11.6 s` | **`7.43 s`** (first-pass verified) |
| **`cldp compare` (256 KB Flash)** | — | — | — | **`12.28 s`** (262,144 B, 0 errors, ~52 KB/s net) |

<p align="center">
  <img src="docs/assets/ice_test_23mhz_499kbps.png" alt="CCES ICE Test 23 MHz 499.89 KBytes/s" width="520" />
</p>

> **TCK Frequency Recommendation**: Use CCES **23 MHz (actual `25.0 MHz`)** by default with short cables (up to **`499.89 KBytes/s`** in ICE Test). For long ribbons or weakly driven target boards, switch to **9 MHz (actual `12.5 MHz`, `t_SU ≈ 30 ns` margin)**.
>
> **Note on 50 MHz Operation**: Bench testing confirms that the CH32H417 hardware `SPI3` and 400 MHz V5F core can run reliably at **50 MHz** with zero SPI underruns/overruns. However, at 50 MHz (10 ns half-period), the target **SHARC DSP (ADSP-21565) TDO output timing (`t_CO ≈ 10–12 ns`) falls behind first**, causing occasional bit-slip glitches at the sampling edge. Therefore, the firmware caps the maximum frequency cleanly at **25.0 MHz** for rock-solid zero-error stability.

---

## 🔌 Hardware Architecture & Shared Dual-Mode Pinout (CH32H417WEU6 Devkit)

The 14-pin header (`U5`) was hardware-designed to share signals cleanly between ICE-2000 JTAG and ADI USBi SPI on the adjustable `VIO18` power domain:

| Group | 14P Header | CH32H417 Pin | ICE-2000 Mode | ADI USBi Mode | Peripheral / Notes |
| :--- | :---: | :---: | :--- | :--- | :--- |
| **High-Speed Bus (`VIO18`)** | Pin 7 | `PC10` | `JTAG_TCLK` | `USBI_SCLK` | `SPI3_SCK` (AF6): up to 25 MHz (JTAG) / 3.125 MHz (USBi) |
| | Pin 1 | `PC11` | `JTAG_TDO` | `USBI_MISO` | `SPI3_MISO` (AF6), floating input |
| | Pin 3 | `PC12` | `JTAG_TDI` | `USBI_MOSI` | `SPI3_MOSI` (AF6) |
| | Pin 9 | `PD11` | `JTAG_TMS` | `USBI_CS` | Push-pull GPIO (active-low software CS in USBi, idle HIGH) |
| | Pin 5 | `PD12` | `JTAG_TRST` | `USBI_RST` | Push-pull GPIO (active-low, idle HIGH, never auto-asserted in USBi) |
| | Pin 13 | `PD10` | `JTAG_EMU` | — | Floating input |
| **USB 2.0 HS** | — | `PB8 / PB9` | `DP / DM` | `DP / DM` | USBHS 480 Mbps (shared with SWD; switched to USB after boot) |
| **Status LED (`3.3V`)** | — | `PA5` | `WS2812_DIN` | `WS2812_DIN` | `TIM8_CH1N` (AF3) + `DMA1_Channel1`, 800 kHz PWM |
| **Recovery Keys (`VIO18`)** | — | `PF14` | `BOOT_N` | `BOOT_N` | Hold during power-up to force USB IAP rescue mode |
| | — | `PF2` | `SOFT_RESET_N` | `SOFT_RESET_N` | V3F `EXTI2` falling-edge software reset |

---

## 💡 WS2812 Status LED Indicators

| State | Visual Effect | Meaning |
| :--- | :--- | :--- |
| **Power-On (first 1.2 s)** | Smooth rainbow sweep | RGB self-check & firmware boot |
| **Waiting for USB** | Warm amber breathing (~2.5 s) | USB not yet configured by host |
| **ICE-2000 Idle** | Aurora cyan ↔ deep blue breathing (~3.2 s) | Ready as ADI ICE-2000 debugger |
| **ICE-2000 Active** | Emerald-cyan 8 Hz pulsing (pure DMA) | Active JTAG scan, debug, or Flash programming |
| **ADI USBi Idle** | Royal violet ↔ indigo breathing (~3.2 s) | Ready as ADI USBi (`0456:7031`) for SigmaStudio |
| **ADI USBi Active** | Magenta-white 8 Hz pulsing | Active SPI3 register R/W or SigmaDSP download |
| **ADI USBi EEPROM Burn** | Amber-red 6 Hz rapid pulsing | SigmaStudio EEPROM programming detected |
| **Scan / SPI Error** | Red double-flash (1.5 s) | JTAG scan or SPI transfer error detected |

---

## 🛠️ Firmware Build & Flashing

> **I/O Voltage Reminder**: The 14-pin signals connect directly to the CH32H417 `VIO18` domain without external level isolation. Always match the selected I/O voltage (`1.8 / 2.5 / 3.3 V`) to your target DSP board to prevent back-feeding through ESD clamp diodes.

### Prebuilt Firmware (V1.1.0)
Available in [`firmware/v1.1.0/`](firmware/v1.1.0/) and GitHub Releases:
- **First-Time Provisioning (Recommended for blank boards)**: `sharc_first_install_v1.1.0.hex` (`261,536 B`) or `sharc_first_install_v1.1.0.bin` (`483,360 B`, base `0x08000000`) — merged `IAP + APP + Manifest` ready for one-shot SWD flashing via WCH-Link / OpenOCD;
- **Everyday USB Upgrade**: `sharc_app_v1.1.0.bin` (`84,520 B`, CRC32 `68032fe3`) — flash directly over USB using `Open_SHARC_Tool.exe` (no IAP update required);
- **Standalone Bootloader (Reference)**: `sharc_iap_devkit.hex`.

### Build from Source (MounRiver Studio 2 / GCC12)
Open `Open_SHARC_Debugger.wvsln` directly in **MounRiver Studio 2**, or build & package via CLI (outputs to `build/devkit/`):
```powershell
# Build V1.1.0 APP (default devkit, USB3/UHSIF off, WS2812 pure DMA on)
python tools\build_recovery.py --only app

# Build Bootloader + APP + First-Install merged image and export to firmware/v1.1.0/
python tools\build_recovery.py --only all --release v1.1.0

# Optional: enable built-in USB 3.0 + 100 MS/s UHSIF transparent logic-analyzer capture
python tools\build_recovery.py --only app --enable-uhsif
```

### CLI USB IAP Flashing (Fallback; `Open_SHARC_Tool.exe` Recommended)
```powershell
python tools\sharc_usb.py loader
python tools\sharc_usb.py wait-iap --seconds 15
python tools\sharc_usb.py flash firmware\v1.1.0\sharc_app_v1.1.0.bin
python tools\sharc_usb.py run
python tools\sharc_usb.py wait-app --seconds 15
```
> **Hardware Rescue**: If APP becomes unresponsive, hold `BOOT_N (PF14)` while powering on (or hold `BOOT_N` and press `SOFT_RESET_N (PF2)`) to unconditionally enter USB IAP mode.

---

## 📁 Repository Structure

Follows the official WCH CH32H417 dual-core MounRiver Studio 2 project layout:

```text
Open_SHARC_Debugger/
├─ Open_SHARC_Debugger.wvsln          # MounRiver Studio 2 dual-core solution
├─ multiKernel.json                   # CH32H417 dual-core descriptor (V3F Master / V5F Slave)
├─ V3F/                               # V3F (100 MHz) APP project (User/main.c, Link_app_v3f.ld, .wvproj)
├─ V5F/                               # V5F (400 MHz) APP project (User/main.c, Link_app_v5f.ld, .wvproj)
├─ IAP/                               # Independent 64 KB V3F USB IAP Bootloader (User/main.c, Link_iap.ld)
├─ Common/
│  ├─ Common/                         # board_cfg.h, jtag_spi.c, ice2000_proto.c, usbi_proto.c, usb_glue.c
│  ├─ Recovery/                       # mode_cfg.c, composite USB stack, IAP, ws2812_led.c (DMA), optional UHSIF
│  ├─ Core/ Debug/ Peripheral/ Startup/  # Official WCH CH32H417 core, SPL drivers & startup assembly
│  └─ Vendor/                         # Optional precompiled UHSIF ISR object
├─ host/                              # Native MinGW64 X86 host tool source (sharc_tool.c, build_host.ps1)
├─ firmware/v1.1.0/                   # Prebuilt V1.1.0 firmware (First-Install + APP + IAP + checksums)
├─ tools/                             # build_recovery.py, sharc_usb.py, jtag_probe.py, CCES automation helpers
├─ tests/                             # Host-side protocol & IAP unit tests
└─ docs/assets/                       # Hardware photo, host GUI preview & CCES ICE Test screenshot
```

---

## 🙏 Acknowledgements

- Special thanks to **Q2H2** on OSHWHub for the open-source CH32H417 Logic Analyzer project ([https://oshwhub.com/q2h2/project_bszkxrnf](https://oshwhub.com/q2h2/project_bszkxrnf)), which provided valuable reference and inspiration for the CH32H417 minimum system design and onboard UHSIF / USB 3.0 capture exploration.
- Thanks to **WCH (Nanjing Qinheng Microelectronics)** for the CH32H417 dual-core RISC-V microcontroller and peripheral library support.

---

## 🔧 Open-Source Hardware

https://oshwhub.com/lishuo123/project_kgjkfaun

---

## ⚠️ Disclaimer

This project is an **entirely independent implementation** of ICE-2000 / USBi protocol-compatible firmware and hardware on the CH32H417 platform, created from publicly available technical documentation and USB protocol analysis for the purpose of exploring interoperability between embedded debuggers and development environments.

- This repository **does not contain** any proprietary source code, original firmware, or copyrighted binaries from Analog Devices, Inc. (ADI).
- This is an independent community open-source project with **no official affiliation** with Analog Devices, Inc.
- All trademarks (including `ICE-2000`, `USBi`, `SHARC`, `SigmaStudio`, `CrossCore Embedded Studio`, etc.) belong to their respective owners. This project is provided strictly for personal study, research, and non-commercial use.
