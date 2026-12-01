# Open SHARC Debugger (V1.0)

基于 **WCH CH32H417WEU6**（双核 RISC-V：V5F 400 MHz + V3F 100 MHz）开源实现的 **Analog Devices ICE-2000 兼容仿真调试器**，面向 SHARC+ / SHARC DSP，实机验证覆盖 **CCES 3.1.0 ICE Test、在线加载运行、硬件断点、JTAG 半主机 `printf` 与外部 SPI Flash 烧录校验（`cldp`）**。

![Open SHARC Debugger Hardware](docs/assets/open_sharc_debugger_v1.jpg)

---

## ✨ V1.0 核心特性

- **原生兼容 ADI ICE-2000 生态**：USB 2.0 High-Speed（480 Mbps，`VID:PID = 064B:0283`），免改驱动直接对接 Analog Devices **CCES 3.1.0**（ICE Test / IDE / `CCES_runner` / `cldp`）与 OpenOCD `ice1000` 驱动。
- **最高 25 MHz 硬件 SPI JTAG 引擎 + 全链路流水线**：
  - 恒定 TMS 段由 CH32H417 硬件 `SPI3`（100 MHz HB1 `/4 = 25.0 MHz`）以 **2 字节在飞全双工流水线**连续搬移，消除字节间死区；
  - USBHS Bulk OUT 与 SPI3 移位 **双缓冲并行**，单次 512 B USB 包整批喂给 JTAG；
  - 混合 TMS 换态拍通过预缓存寄存器掩码快速切换至 GPIO，以 5 MHz 周期精准位敲输出。
- **免拆机 USB IAP 现场升级**：内置 64 KB 独立 V3F Bootloader + CRC32 清单校验 + 双按键硬件恢复（`BOOT_N` / `SOFT_RESET_N`），日常升级 APP 无需外接 WCH-Link。
- **动态 JTAG 电平联动（1.8 V / 2.5 V / 3.3 V）**：自动联动 CCES `JTAG I/O Voltage` 档位到 CH32H417 片内 `VIO18` LDO（支持降压 10 mA 主动泄放与 `VIO18_IO_HSLV` 自动切换，空载实测精准输出 `1.8 / 2.5 / 3.3 V`）。
- **板载 WS2812 状态灯效（`PA5 / TIM8_CH1N + DMA1`）**：V1.0 默认（关闭 USB3/UHSIF 时）自动启用 `TIM8_UP + DMA1_Channel1` 纯硬件 DMA 推送（CPU 仅填 26 项占空比队列，`< 0.5 µs` 零阻塞），支持上电彩虹、待机极光呼吸与通信期动态闪烁；开启 `--enable-uhsif` 时自动切回零 DMA 轮询模式。
- **保留可插拔式 100 MS/s UHSIF 透明逻辑分析仪源码**：V1.0 正式发布版默认关闭 USB 3.0 与 UHSIF 采样（设备枚举干净，仅呈现单个 ICE-2000 设备），开发/抓波时可通过 `--enable-uhsif` 一键重新编译启用。

---

## 📊 真机实测数据（ADSP-21565 + Winbond W25Q128）

以下数据均在真实 **ADSP-21565 + W25Q128** 目标板、CCES 3.1.0 环境下实测取得：

| 测试项 | 390.6 kHz 基线 | 6.25 MHz | 12.5 MHz（CCES 9 MHz 档） | **25.0 MHz（V1.0，CCES 23 MHz 档）** |
| :--- | :---: | :---: | :---: | :---: |
| **CCES ICE Test 5/5** | 通过 | 通过 | 通过 | **通过（2.69 s）** |
| **ICE Test 扫描吞吐** | `18.00 KB/s` | `171.77 KB/s` | `255.80 ~ 285.80 KB/s` | **最高 `499.89 KB/s`（~27.8×）** |
| **100 MS/s 实测 TCK / 余量** | `390.6 kHz` | `6.25 MHz` | `12.50 MHz`（`t_SU ≈ 30 ns`） | **`25.00 MHz`**（`t_CO ≈ 10 ns` / `t_SU ≈ 10 ns`） |
| **`CCES_runner`（加载+`printf`+断点）** | ~35–40 s | `24.12 s` | `24 ~ 31 s` | **`7.16 s`**（命中 `$PC = 0x1c2350`） |
| **`cldp compare`（4 KB Flash）** | `25.6 s` | `11.4 s` | `10.4 ~ 11.5 s` | **`6.88 s`**（`. done`，0 误码） |
| **`cldp prog v`（4 KB 擦+写+校）** | ~26 s | — | `11.6 s` | **`7.43 s`**（擦写校验一次通过） |
| **`cldp compare`（256 KB Flash）** | — | — | — | **`12.28 s`**（262,144 B 0 误码，净速率 ≈52 KB/s） |

<p align="center">
  <img src="docs/assets/ice_test_23mhz_499kbps.png" alt="CCES ICE Test 23 MHz 499.89 KBytes/s" width="520" />
</p>

> **频率选档建议**：短排线直接默认使用 CCES **23 MHz 档（实际 `25.0 MHz`）**，手动实测扫链速率可达 **`499.89 KBytes/s`**；若使用较长 JTAG 排线或弱驱动目标板，在 CCES 中切到 **9 MHz 档（实际 `12.5 MHz`，`t_SU ≈ 30 ns` 余量）** 即可。

---

## 🔌 硬件架构与引脚定义（CH32H417WEU6 Devkit）

| 功能分组 | 信号 | CH32H417 引脚 | 外设 / 说明 |
| :--- | :--- | :--- | :--- |
| **JTAG（VIO18 域）** | `TCK` | `PC10` | `SPI3_SCK`（AF6），最高 25.0 MHz |
| | `TDO` | `PC11` | `SPI3_MISO`（AF6），浮空输入 |
| | `TDI` | `PC12` | `SPI3_MOSI`（AF6） |
| | `TMS` | `PD11` | GPIO 推挽 |
| | `TRST_N` | `PD12` | GPIO 推挽（低有效） |
| | `EMU_N` | `PD10` | GPIO 浮空输入 |
| **USB 2.0 HS** | `DP / DM` | `PB8 / PB9` | USBHS 480 Mbps（复用 SWD，上电进入 APP 后切给 USB） |
| **状态灯（VDDIO 3.3V）** | `WS2812_DIN` | `PA5` | `TIM8_CH1N`（AF3），自校准 800 kHz 硬件 PWM |
| **恢复按键（VIO18 域）** | `BOOT_N` | `PF14` | 按住上电强制驻留 USB IAP 升级模式 |
| | `SOFT_RESET_N` | `PF2` | V3F `EXTI2` 下降沿触发系统软复位 |

---

## 💡 WS2812 状态指示灯说明

| 状态 | 视觉效果 | 说明 |
| :--- | :--- | :--- |
| **上电启动（前 1.2 s）** | 柔和彩虹色环扫过 | 自检 RGB 通道与固件启动 |
| **等待 USB 枚举** | 暖琥珀色慢呼吸（~2.5 s） | USB 尚未被主机配置 |
| **USB 就绪待机** | 极光青↔深海蓝双色渐变呼吸（~3.2 s） | 已识别为 ADI ICE-2000，等待调试连接 |
| **JTAG / Flash 通信活跃** | 翠绿青白 8 Hz 动态脉动闪烁（DMA 零阻塞） | 正在进行高速扫描、调试或烧录，空闲 250 ms 后平滑恢复呼吸 |
| **扫描 / SPI 异常** | 红色双闪（持续 1.5 s） | 检测到 JTAG 扫描或 SPI 传输异常 |

---

## 🛠️ 固件构建与烧录

> **电压选档提醒**：本板 JTAG 引脚直连 CH32H417 `VIO18` 域（无外置电平隔离芯片），使用前请确保 CCES 中选择的 `JTAG I/O Voltage`（`1.8 / 2.5 / 3.3 V`）与目标 DSP 板实际 I/O 电平一致，避免目标板上拉经 ESD 二极管向 `VIO18` 倒灌。

### 预编译固件（V1.0）
可直接从 [`firmware/v1.0/`](firmware/v1.0/) 或本仓库 GitHub Releases 获取：
- `sharc_iap_devkit.hex`：首次使用 WCH-Link 通过 SWD 烧录到 `0x08000000`（仅首次需要）；
- `sharc_app_v1.0.bin`（80,928 B，CRC32 `34859f6d`）：日常通过 USB IAP 烧录的 V1.0 APP 固件包。

### 从源码编译（MounRiver GCC12）
```powershell
# 编译 V1.0 正式版（默认关闭 USB3/UHSIF，仅 APP）
python tools\build_recovery.py --board devkit --only app

# 编译完整 Bootloader + APP
python tools\build_recovery.py --board devkit --only all

# 如需开启内置 USB 3.0 + 100 MS/s UHSIF 透明采样调试功能
python tools\build_recovery.py --board devkit --only app --enable-uhsif
```

### USB IAP 一键更新 APP
安装主机侧 Python 依赖（`pip install -r tools/requirements-usb.txt`）后执行：
```powershell
python tools\sharc_usb.py loader
python tools\sharc_usb.py wait-iap --seconds 15
python tools\sharc_usb.py flash firmware\v1.0\sharc_app_v1.0.bin
python tools\sharc_usb.py run
python tools\sharc_usb.py wait-app --seconds 15
```
> 若 APP 异常无法响应 USB 命令，按住 `BOOT_N (PF14)` 重新上电（或按住 `BOOT_N` 再按 `SOFT_RESET_N (PF2)`）即可无条件进入 IAP 救砖模式。

---

## 📁 目录结构

```text
Open_SHARC_Debugger/
├─ Common/
│  ├─ Common/        # board_cfg.h、jtag_spi.c（25MHz 流水线）、ice2000_proto.c、usb_glue.c
│  ├─ Recovery/      # 双核启动、USB IAP、composite_usb.c、ws2812_led.c、可选 UHSIF/USBSS
│  └─ Peripheral/    # CH32H417 标准外设驱动与启动文件
├─ IAP/ V3F/ V5F/    # 分核链接脚本与入口配置
├─ tools/            # build_recovery.py、sharc_usb.py、jtag_probe.py、CCES 自动化测试工具
├─ firmware/v1.0/    # V1.0 实机验收预编译固件（IAP + APP）与校验和
├─ tests/            # 主机侧协议与 IAP 回归测试
└─ docs/assets/      # 硬件实拍图与 CCES ICE Test 实测截图
```

---

## 🙏 致谢 / Acknowledgements

- 特别感谢立创开源硬件平台 **Q2H2** 开源的 CH32H417 逻辑分析仪项目（[https://oshwhub.com/q2h2/project_bszkxrnf](https://oshwhub.com/q2h2/project_bszkxrnf)），本项目在硬件最小系统设计与板载 UHSIF / USB 3.0 调试采样方案探索过程中受到了该项目的宝贵参考与启发。
- 感谢沁恒微电子（WCH）提供的 CH32H417 双核 RISC-V 芯片与底层外设支持。

---

## ⚠️ 免责声明

本项目为开源学习与研究性质的独立硬件/固件实现，与 Analog Devices, Inc. 无任何官方关联；`SHARC`、`CrossCore Embedded Studio (CCES)`、`ICE-2000` 均为 Analog Devices, Inc. 的注册商标。请仅在合法合规的开发与个人研究场景下使用。
