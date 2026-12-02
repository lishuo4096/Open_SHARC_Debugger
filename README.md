<p align="center">
  <strong>简体中文</strong> | <a href="README_EN.md">English</a>
</p>

# Open SHARC Debugger (V1.1.0)

基于 **WCH CH32H417WEU6**（双核 RISC-V：V5F 400 MHz + V3F 100 MHz）开源实现的 **双模仿真调试器（Analog Devices ICE-2000 + ADI USBi）**，一块板子同时覆盖 **SHARC+ / SHARC DSP（CCES 3.1.0）** 与 **SigmaDSP（SigmaStudio 4.7）** 调试与烧录，配套纯 C 零依赖 Windows 原生双模切换与固件升级上位机 `Open_SHARC_Tool.exe`。

![Open SHARC Debugger Hardware](docs/assets/open_sharc_debugger_v1.jpg)

---

## ✨ V1.1.0 核心特性

- **一机双模：ADI ICE-2000 + ADI USBi（免改 IAP 无感切换）**：
  - **ICE-2000 模式（`064B:0283`）**：USB 2.0 High-Speed（480 Mbps），免改驱动直接对接 Analog Devices **CCES 3.1.0**（ICE Test / IDE / `CCES_runner` / `cldp`）与 OpenOCD `ice1000` 驱动；
  - **ADI USBi 模式（`0456:7031`）**：标准单接口 `0xFF` 零端点，直接命中 SigmaStudio `CyUSB.sys` 驱动，复用 14P 排针 `SPI3`（3.125 MHz Mode 0 MSB-first）完整实现 `0xB2~0xB6` 控制端点读写与任意长块（12.5 KB+ EEPROM）流式直写；
  - 模式与 `VIO18` 配置持久化存放在 Flash `0x08074000`（IAP 升级 APP 时不擦除该页，刷完固件自动保留上次模式）。
- **原生 X86/x64 上位机工具 `Open_SHARC_Tool.exe`（MinGW64 编译，120 KB 零依赖）**：
  - 无需 Python 或第三方 DLL，内置 `hid.dll`（IAP）/ `winusb.dll`（ICE-2000）/ `CyUSB.sys`（USBi）三通道自动识别与热插拔检测；
  - 在 **IAP / ICE-2000 / ADI USBi 任意状态** 下均可一键切换模式（2~4 秒快切）或拖拽 `.bin` 一键升级 APP 固件，同时支持命令行参数自动化调用。
- **最高 25 MHz 硬件 SPI JTAG 引擎 + 全链路流水线**：
  - 恒定 TMS 段由 CH32H417 硬件 `SPI3`（100 MHz HB1 `/4 = 25.0 MHz`）以 **2 字节在飞全双工流水线**连续搬移，消除字节间死区；
  - USBHS Bulk OUT 与 SPI3 移位 **双缓冲并行**，单次 512 B USB 包整批喂给 JTAG；
  - 混合 TMS 换态拍通过预缓存寄存器掩码快速切换至 GPIO，以 5 MHz 周期精准位敲输出。
- **免拆机 USB IAP 现场升级 + First-Install 一步装机合并包**：内置 64 KB 独立 V3F Bootloader + CRC32 清单校验 + 双按键硬件恢复（`BOOT_N` / `SOFT_RESET_N`）；新板首次装机可直接烧录合并版 `sharc_first_install_v1.1.0.hex / .bin`。
- **动态 JTAG / USBi 电平联动（1.8 V / 2.5 V / 3.3 V）**：自动联动 CCES `JTAG I/O Voltage` 档位到 CH32H417 片内 `VIO18` LDO（支持降压 10 mA 主动泄放与 `VIO18_IO_HSLV` 自动切换，空载实测精准输出 `1.8 / 2.5 / 3.3 V`）。
- **板载 WS2812 纯硬件 DMA 双模状态灯效（`PA5 / TIM8_CH1N + DMA1`）**：默认发布版采用 `TIM8_UP + DMA1_Channel1` 纯硬件 DMA 推送（CPU 仅填写 26 项占空比队列，`< 0.5 µs` 零阻塞），按颜色直观区分 ICE-2000（青蓝/翠绿）与 ADI USBi（紫靛/品红/烧录橙红）模式；开启 `--enable-uhsif` 时自动切回零 DMA 轮询模式。
- **标准 MounRiver Studio 2 双核工程结构**：根目录提供 `Open_SHARC_Debugger.wvsln` 与 `multiKernel.json`，`V3F/User/main.c`、`V5F/User/main.c`、`IAP/User/main.c` 与官方 CH32H417 双核例程结构保持一致。

---

## 🖥️ 上位机工具（`Open_SHARC_Tool.exe`）

<p align="center">
  <img src="docs/assets/open_sharc_tool_v1.1.png" alt="Open SHARC Debugger Tool v1.1.0 GUI" width="680" />
</p>

可直接从 GitHub Releases 下载独立单文件 **`Open_SHARC_Tool.exe`**（双击启动图形界面，也可在命令行带参数使用）：
```powershell
# 查看当前设备状态（自动识别 ICE-2000 / ADI USBi / IAP）
.\Open_SHARC_Tool.exe --info

# 任意状态下切换工作模式（无需更新 IAP）
.\Open_SHARC_Tool.exe --mode usbi
.\Open_SHARC_Tool.exe --mode ice2000

# 任意状态下进入 IAP 升级模式 / 一键烧录 APP 固件
.\Open_SHARC_Tool.exe --iap
.\Open_SHARC_Tool.exe --flash firmware\v1.1.0\sharc_app_v1.1.0.bin
```
> 自行从源码编译上位机（需本机 MinGW64）：`powershell -ExecutionPolicy Bypass -File host\build_host.ps1`

---

## 📊 真机实测数据（ADSP-21565 + Winbond W25Q128）

以下数据均在真实 **ADSP-21565 + W25Q128** 目标板、CCES 3.1.0 环境下实测取得：

| 测试项 | 390.6 kHz 基线 | 6.25 MHz | 12.5 MHz（CCES 9 MHz 档） | **25.0 MHz（CCES 23 MHz 档）** |
| :--- | :---: | :---: | :---: | :---: |
| **CCES ICE Test 5/5** | 通过 | 通过 | 通过 | **通过（2.68 s）** |
| **ICE Test 扫描吞吐** | `18.00 KB/s` | `171.77 KB/s` | `255.80 ~ 308.72 KB/s` | **最高 `499.89 KB/s`（~27.8×）** |
| **100 MS/s 实测 TCK / 余量** | `390.6 kHz` | `6.25 MHz` | `12.50 MHz`（`t_SU ≈ 30 ns`） | **`25.00 MHz`**（`t_CO ≈ 10 ns` / `t_SU ≈ 10 ns`） |
| **`CCES_runner`（加载+`printf`+断点）** | ~35–40 s | `24.12 s` | `24 ~ 31 s` | **`7.16 ~ 7.42 s`**（命中 `main` 断点） |
| **`cldp compare`（4 KB Flash）** | `25.6 s` | `11.4 s` | `10.4 ~ 11.5 s` | **`6.88 ~ 7.13 s`**（`. done`，0 误码） |
| **`cldp prog v`（4 KB 擦+写+校）** | ~26 s | — | `11.6 s` | **`7.43 s`**（擦写校验一次通过） |
| **`cldp compare`（256 KB Flash）** | — | — | — | **`12.28 s`**（262,144 B 0 误码，净速率 ≈52 KB/s） |

<p align="center">
  <img src="docs/assets/ice_test_23mhz_499kbps.png" alt="CCES ICE Test 23 MHz 499.89 KBytes/s" width="520" />
</p>

> **频率选档建议**：短排线直接默认使用 CCES **23 MHz 档（实际 `25.0 MHz`）**，手动实测扫链速率可达 **`499.89 KBytes/s`**；若使用较长 JTAG 排线或弱驱动目标板，在 CCES 中切到 **9 MHz 档（实际 `12.5 MHz`，`t_SU ≈ 30 ns` 余量）** 即可。
>
> **关于 50 MHz 档位的实测结论**：CH32H417 的硬件 `SPI3` 与 400 MHz V5F 大核完全有能力稳定跑在 **50 MHz**（实测零 SPI 溢出），但到 50 MHz（半周期仅 10 ns）时目标 **SHARC DSP（ADSP-21565）的 TDO 输出时序（`t_CO ≈ 10~12 ns`）会先跟不上**，导致采样边沿出现偶发错拍。因此最高档位稳妥锁定在 **25.0 MHz**，确保高速与零误码兼得。

---

## 🔌 硬件架构与双模复用引脚定义（CH32H417WEU6 Devkit）

14P 排针（`U5`）在硬件设计阶段即已统一规划为 ICE-2000 JTAG 与 ADI USBi SPI 复用，全部位于 `VIO18` 可调电平域：

| 功能分组 | 14P 排针脚 | CH32H417 引脚 | ICE-2000 模式 | ADI USBi 模式 | 外设 / 说明 |
| :--- | :---: | :---: | :--- | :--- | :--- |
| **高速总线（VIO18 域）** | Pin 7 | `PC10` | `JTAG_TCLK` | `USBI_SCLK` | `SPI3_SCK`（AF6）：JTAG 最高 25 MHz / USBi 3.125 MHz |
| | Pin 1 | `PC11` | `JTAG_TDO` | `USBI_MISO` | `SPI3_MISO`（AF6），浮空输入 |
| | Pin 3 | `PC12` | `JTAG_TDI` | `USBI_MOSI` | `SPI3_MOSI`（AF6） |
| | Pin 9 | `PD11` | `JTAG_TMS` | `USBI_CS` | GPIO 推挽（USBi 低有效软件片选，空闲高） |
| | Pin 5 | `PD12` | `JTAG_TRST` | `USBI_RST` | GPIO 推挽（低有效，空闲高，USBi 不主动拉低） |
| | Pin 13 | `PD10` | `JTAG_EMU` | — | GPIO 浮空输入 |
| **USB 2.0 HS** | — | `PB8 / PB9` | `DP / DM` | `DP / DM` | USBHS 480 Mbps（复用 SWD，进入 APP 后切给 USB） |
| **状态灯（VDDIO 3.3V）** | — | `PA5` | `WS2812_DIN` | `WS2812_DIN` | `TIM8_CH1N`（AF3）+ `DMA1_Channel1`，800 kHz PWM |
| **恢复按键（VIO18 域）** | — | `PF14` | `BOOT_N` | `BOOT_N` | 按住上电强制驻留 USB IAP 升级模式 |
| | — | `PF2` | `SOFT_RESET_N` | `SOFT_RESET_N` | V3F `EXTI2` 下降沿触发系统软复位 |

---

## 💡 WS2812 状态指示灯说明

| 状态 | 视觉效果 | 说明 |
| :--- | :--- | :--- |
| **上电启动（前 1.2 s）** | 柔和彩虹色环扫过 | 自检 RGB 通道与固件启动 |
| **等待 USB 枚举** | 暖琥珀色慢呼吸（~2.5 s） | USB 尚未被主机配置 |
| **ICE-2000 就绪待机** | 极光青↔深海蓝双色渐变呼吸（~3.2 s） | 已识别为 ADI ICE-2000，等待调试连接 |
| **ICE-2000 通信活跃** | 翠绿青白 8 Hz 动态脉动闪烁（纯 DMA 零阻塞） | 正在进行高速 JTAG 扫描、调试或 Flash 烧录 |
| **ADI USBi 就绪待机** | 皇家紫↔靛蓝双色渐变呼吸（~3.2 s） | 已识别为 ADI USBi（`0456:7031`），等待 SigmaStudio 连接 |
| **ADI USBi 通信活跃** | 品红青白 8 Hz 动态脉动闪烁 | 正在通过 SPI3 读写 SigmaDSP 寄存器或下载程序 |
| **ADI USBi 烧录 EEPROM** | 橙红色 6 Hz 快速脉动 | 识别到 SigmaStudio 大块烧录活动 |
| **扫描 / SPI 异常** | 红色双闪（持续 1.5 s） | 检测到 JTAG 扫描或 SPI 传输异常 |

---

## 🛠️ 固件构建与烧录

> **电压选档提醒**：本板 14P 引脚直连 CH32H417 `VIO18` 域（无外置电平隔离芯片），使用前请确保 I/O 电平（`1.8 / 2.5 / 3.3 V`）与目标 DSP 板实际电平一致，避免目标板上拉经 ESD 二极管向 `VIO18` 倒灌。

### 预编译固件（V1.1.0）
可直接从 [`firmware/v1.1.0/`](firmware/v1.1.0/) 或本仓库 GitHub Releases 获取：
- **新板首次一步装机（推荐）**：`sharc_first_install_v1.1.0.hex`（`261,536 B`）或 `sharc_first_install_v1.1.0.bin`（`483,360 B`，基址 `0x08000000`）— 一次包含 `IAP + APP + Manifest`，用 WCH-Link / OpenOCD 烧录一次即直接可用；
- **已有板子日常升级**：`sharc_app_v1.1.0.bin`（`84,520 B`，CRC32 `68032fe3`）— 直接用 `Open_SHARC_Tool.exe` 一键 USB 升级（无需更新 IAP）；
- **独立 Bootloader（备查）**：`sharc_iap_devkit.hex`。

### 从源码编译（MounRiver Studio 2 / GCC12）
支持直接使用 **MounRiver Studio 2** 打开根目录的 `Open_SHARC_Debugger.wvsln` 查看与编译双核工程，也可通过命令行脚本一键打包 IAP、双核 APP 与 First-Install 合并镜像（默认输出到 `build/devkit/`）：
```powershell
# 编译 V1.1.0 正式版 APP（默认 devkit、关闭 USB3/UHSIF、启用 WS2812 纯 DMA）
python tools\build_recovery.py --only app

# 编译完整 Bootloader + APP + First-Install 合并固件，并导出到 firmware/v1.1.0/
python tools\build_recovery.py --only all --release v1.1.0

# 如需开启内置 USB 3.0 + 100 MS/s UHSIF 透明采样调试功能
python tools\build_recovery.py --only app --enable-uhsif
```

### USB IAP 命令行更新（备用，推荐使用 `Open_SHARC_Tool.exe`）
```powershell
python tools\sharc_usb.py loader
python tools\sharc_usb.py wait-iap --seconds 15
python tools\sharc_usb.py flash firmware\v1.1.0\sharc_app_v1.1.0.bin
python tools\sharc_usb.py run
python tools\sharc_usb.py wait-app --seconds 15
```
> 若 APP 异常无法响应 USB 命令，按住 `BOOT_N (PF14)` 重新上电（或按住 `BOOT_N` 再按 `SOFT_RESET_N (PF2)`）即可无条件进入 IAP 救砖模式。

---

## 📁 目录结构

工程保持与 WCH 官方 CH32H417 双核例程一致的目录规范：

```text
Open_SHARC_Debugger/
├─ Open_SHARC_Debugger.wvsln          # MounRiver Studio 2 双核解决方案入口
├─ multiKernel.json                   # CH32H417 双核（V3F Master / V5F Slave）描述文件
├─ V3F/                               # V3F (100 MHz) APP 工程（User/main.c、Ld/Link_app_v3f.ld、.wvproj）
├─ V5F/                               # V5F (400 MHz) APP 工程（User/main.c、Ld/Link_app_v5f.ld、.wvproj）
├─ IAP/                               # 独立 64 KB V3F USB IAP Bootloader（User/main.c、Ld/Link_iap.ld）
├─ Common/
│  ├─ Common/                         # board_cfg.h、jtag_spi.c、ice2000_proto.c、usbi_proto.c、usb_glue.c
│  ├─ Recovery/                       # mode_cfg.c、USB 复合设备、IAP 协议、ws2812_led.c（纯 DMA）、可选 UHSIF
│  ├─ Core/ Debug/ Peripheral/ Startup/  # CH32H417 官方内核、外设驱动与双核启动文件
│  └─ Vendor/                         # 可选 UHSIF 中断预编译对象
├─ host/                              # MinGW64 原生 X86 上位机源码（sharc_tool.c、build_host.ps1）
├─ firmware/v1.1.0/                   # V1.1.0 预编译固件（First-Install 合并包 + APP + IAP + checksums）
├─ tools/                             # build_recovery.py、sharc_usb.py、jtag_probe.py、CCES 自动化测试工具
├─ tests/                             # 主机侧协议与 IAP 回归测试
└─ docs/assets/                       # 硬件实拍图、上位机界面与 CCES ICE Test 实测截图
```

---

## 🙏 致谢 / Acknowledgements

- 特别感谢立创开源硬件平台 **Q2H2** 开源的 CH32H417 逻辑分析仪项目（[https://oshwhub.com/q2h2/project_bszkxrnf](https://oshwhub.com/q2h2/project_bszkxrnf)），本项目在硬件最小系统设计与板载 UHSIF / USB 3.0 调试采样方案探索过程中受到了该项目的宝贵参考与启发。
- 感谢沁恒微电子（WCH）提供的 CH32H417 双核 RISC-V 芯片与底层外设支持。

---

## 硬件开源地址

https://oshwhub.com/lishuo123/project_kgjkfaun

---

## ⚠️ 免责声明

本项目基于公开技术文档及 USB 通信协议分析，在 CH32H417 平台上**完全独立编写**了兼容 ICE-2000 通信协议的固件与硬件设计，旨在探索嵌入式调试器与开发环境的互操作性。

- 本仓库**不包含**任何 Analog Devices (ADI) 公司的专有代码、原始固件或受版权保护的二进制文件。
- 本项目为社区个人开源项目，与 Analog Devices 公司无任何官方关联。
- 所有商标（如 ICE-2000、SHARC、CrossCore Embedded Studio 等）均归其各自所有者所有。本项目仅供个人学习、研究与非商业用途使用。
