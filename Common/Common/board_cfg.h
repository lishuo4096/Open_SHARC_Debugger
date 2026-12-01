/* ==========================================================================
 * board_cfg.h —— Open_SHARC_Debugger（ICE2000 替身固件）唯一配置点
 *
 * 目标芯片：CH32H417WEU6（QFN68）
 *   V3F 核 100 MHz / V5F 核 400 MHz（HSE 25M × 16，见 system_ch32h417.c）
 *   USBHS 480 Mbps   DP = PB8(pin67) / DM = PB9(pin68)（与 SWCLK/SWDIO 同脚）
 *
 * 分工（本工程的实际选择）：
 *   V3F —— 上电核：配时钟、配跨核中断归属、唤醒 V5F，然后常驻空转
 *   V5F —— 干活核：USBHS 设备 + JTAG 引擎 + ICE2000 协议全部在这里
 *   选 V5F 扛 USB 的理由：它跑 400 MHz，和原调试器那颗 600 MHz BF525 同量级；
 *   原 ICE2000 的瓶颈是比特搬移而不是引脚，所以算力大的一侧应该吃掉
 *   USB 中断 + JTAG 移位 + 协议解析这一整条链路。
 *
 * 下列为旧分析仪默认分配；ICE_DEVKIT_KEYS=1 的新版使用文件末尾 SPI3 分配。
 * JTAG 四线（WEU6 上真实存在的复用，见 CH32H417DS0.PDF 引脚表）：
 *   TCK = SPI1_SCK  PA5  (AF5) pin20   ← 硬件 SPI 产生时钟
 *   TDI = SPI1_MOSI PD7  (AF5) pin59   ← 硬件 SPI 输出数据
 *   TDO = SPI1_MISO PF3  (AF5) pin60   ← 硬件 SPI 采样数据
 *   TMS = GPIO 输出 PF4         pin61   ← SPI 一帧 8 位只能带一条数据线，
 *                                         TMS 只能按"同值连续段"静态驱动；
 *                                         段内出现混合值时自动切回软件位敲。
 *   TRST= PF5 pin62（低有效）、SRST = PB12 pin30（低有效）
 *   VOLT0 = PC6 / VOLT1 = PC7（1.8 / 2.5 / 3.3 V 目标电压选择）
 *
 * ⚠ 三条硬约束
 *   1) PB8/PB9 是 USBHS 与 SWD 共用脚：一旦使能 USBHS，SWD 就没了。
 *      调试期请用串口（USART8 TX = PA15），或者临时把日志关掉减时序压力。
 *   2) USBHS 的 DMA 只能访问主 SRAM(0x2010_0000~0x2017_FFFF)，
 *      碰不到 V5F 私有的 ITCM(0x200A_0000)/DTCM(0x200C_0000)。
 *      所以所有 USB 缓冲必须放在 .usb_dma 段（两块 ld 都已切好），
 *      绝不能让它们落进 DTCM —— 那种错误表现为"枚举成功、一传数据就卡死"。
 *   3) 当前 Recovery USB 后端按 WCH EVT 约定填写主 SRAM 绝对地址，已实机验证。
 * ========================================================================== */
#ifndef BOARD_CFG_H
#define BOARD_CFG_H

/* ---------------------------------------------------------------- 固件标识 */
#define ICE_BOARD_NAME        "CH32H417WEU6"
#define ICE_FW_VARIANT        "V0.1"

/* This logic-analyzer board has no verified voltage-control front end. */
#define ICE_VOLTAGE_GPIO_ENABLE 0

/* ------------------------------------------------------------ USB 后端开关 */
/* CH32H417WEU6 没有 USBFS/OTG_FS（数据手册能力表 WEU 列为 "-"），
 * 只有 USBHS 与 USBSS。本固件只用 USBHS。 */
#define ICE_USB_FS_ENABLE     0
#define ICE_USB_HS_ENABLE     1

#if (ICE_USB_HS_ENABLE == 0)
#error "CH32H417WEU6 上没有 USBFS，必须开 USBHS"
#endif

/* -------------------------------------------------------------- 调试串口 */
/* 1 = 打开状态机日志。V3F 用 USART1(PD13 AF14)，V5F 用 USART8(PA15 AF11)。
 * 注意：两个核的 printf 走不同外设，互不干扰（debug.c 已按 WEU6 引脚改过）。 */
#define ICE_DEBUG_UART        1

/* V5F 侧日志波特率（USB 抓包时可以把日志关掉换取时序余量） */
#define ICE_DEBUG_BAUD        115200u

/* ---------------------------------------------------------------- 板载晶振 */
#define ICE_HSE_HZ            25000000u

/* ------------------------------------------------------------ JTAG 引脚表 */
#define JTAG_SPI              SPI1
#define JTAG_SPI_CLOCK_ENABLE() RCC_HB2PeriphClockCmd(RCC_HB2Periph_SPI1, ENABLE)
#define JTAG_SRST_ENABLE      1
#define JTAG_NATIVE_VIO       0
#define JTAG_GPIO_CLK         (RCC_HB2Periph_GPIOA | RCC_HB2Periph_GPIOD | \
                               RCC_HB2Periph_GPIOF | RCC_HB2Periph_GPIOB | \
                               RCC_HB2Periph_GPIOC | RCC_HB2Periph_AFIO)

#define JTAG_TCK_PORT         GPIOA          /* SPI1_SCK  AF5 */
#define JTAG_TCK_PIN          GPIO_Pin_5
#define JTAG_TCK_SRC          GPIO_PinSource5
#define JTAG_TCK_AF           GPIO_AF5

#define JTAG_TDI_PORT         GPIOD          /* SPI1_MOSI AF5 */
#define JTAG_TDI_PIN          GPIO_Pin_7
#define JTAG_TDI_SRC          GPIO_PinSource7
#define JTAG_TDI_AF           GPIO_AF5

#define JTAG_TDO_PORT         GPIOF          /* SPI1_MISO AF5 */
#define JTAG_TDO_PIN          GPIO_Pin_3
#define JTAG_TDO_SRC          GPIO_PinSource3
#define JTAG_TDO_AF           GPIO_AF5

#define JTAG_TMS_PORT         GPIOF          /* 纯 GPIO 输出 */
#define JTAG_TMS_PIN          GPIO_Pin_4

#define JTAG_TRST_PORT        GPIOF
#define JTAG_TRST_PIN         GPIO_Pin_5
#define JTAG_SRST_PORT        GPIOB
#define JTAG_SRST_PIN         GPIO_Pin_12

#define JTAG_VOLT0_PORT       GPIOC
#define JTAG_VOLT0_PIN        GPIO_Pin_6
#define JTAG_VOLT1_PORT       GPIOC
#define JTAG_VOLT1_PIN        GPIO_Pin_7

/* ------------------------------------------------------------------ TCK 上限 */
/* SPI1 挂在 HB2 上，时钟 = HCLK = 100 MHz。
 * 主机写 freq 寄存器要更快的时基时，这里硬性封顶，避免超出 SHARC JTAG 的
 * 实际可达速度（原 ICE2000 的 TCK 也在 10 MHz 量级）。 */
#define ICE_TCK_CAP_MODE      SPI_BaudRatePrescaler_Mode3   /* /16 at the bus clock */

#if defined(ICE_DEVKIT_KEYS) && ICE_DEVKIT_KEYS
/* November 2026 WEU6 board; PF14/PF2 remain BOOT_N/SOFT_RESET_N.
 * PC10/11/12 = SPI3 AF6. PD11/12/10 = TMS/TRST/EMU.
 * The 14-pin ADI header has no processor system-reset signal. */
#undef JTAG_SPI
#define JTAG_SPI SPI3
#undef JTAG_SPI_CLOCK_ENABLE
#define JTAG_SPI_CLOCK_ENABLE() RCC_HB1PeriphClockCmd(RCC_HB1Periph_SPI3, ENABLE)
#undef JTAG_SRST_ENABLE
#define JTAG_SRST_ENABLE 0
#undef JTAG_NATIVE_VIO
#define JTAG_NATIVE_VIO 1
#undef JTAG_TCK_PORT
#undef JTAG_TCK_PIN
#undef JTAG_TCK_SRC
#undef JTAG_TCK_AF
#define JTAG_TCK_PORT GPIOC
#define JTAG_TCK_PIN GPIO_Pin_10
#define JTAG_TCK_SRC GPIO_PinSource10
#define JTAG_TCK_AF GPIO_AF6
#undef JTAG_TDI_PORT
#undef JTAG_TDI_PIN
#undef JTAG_TDI_SRC
#undef JTAG_TDI_AF
#define JTAG_TDI_PORT GPIOC
#define JTAG_TDI_PIN GPIO_Pin_12
#define JTAG_TDI_SRC GPIO_PinSource12
#define JTAG_TDI_AF GPIO_AF6
#undef JTAG_TDO_PORT
#undef JTAG_TDO_PIN
#undef JTAG_TDO_SRC
#undef JTAG_TDO_AF
#define JTAG_TDO_PORT GPIOC
#define JTAG_TDO_PIN GPIO_Pin_11
#define JTAG_TDO_SRC GPIO_PinSource11
#define JTAG_TDO_AF GPIO_AF6
#undef JTAG_TMS_PORT
#undef JTAG_TMS_PIN
#define JTAG_TMS_PORT GPIOD
#define JTAG_TMS_PIN GPIO_Pin_11
#undef JTAG_TRST_PORT
#undef JTAG_TRST_PIN
#define JTAG_TRST_PORT GPIOD
#define JTAG_TRST_PIN GPIO_Pin_12
#define JTAG_EMU_PORT GPIOD
#define JTAG_EMU_PIN GPIO_Pin_10
#undef ICE_TCK_CAP_MODE
#define ICE_TCK_CAP_MODE SPI_BaudRatePrescaler_Mode1 /* /4 = 25.0 MHz @ 100MHz HB1 */
#endif

/* V1.0 release default: disable USB 3.0 trace & UHSIF logic analyzer sampling
 * (minimal device surface, zero extra USB3 enumeration). Define to 1 via
 * build_recovery.py --enable-uhsif to re-enable transparent 100 MS/s capture. */
#ifndef ICE_ENABLE_USBSS_UHSIF
#define ICE_ENABLE_USBSS_UHSIF 0
#endif

#endif /* BOARD_CFG_H */
