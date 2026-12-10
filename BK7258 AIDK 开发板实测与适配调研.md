# BK7258 AIDK 开发板实测与适配调研

更新于 2026 年 11 月 20 日。板端检测在 11 月 12 日进行，11 月 20 日复查了串口、固件版本及任务列表。

## 1. 当前板卡与固件

串口回读确认主控为 **博通集成 BK7258**。双 USB-C 的枚举行为与手头的 **AIDK AI 玩具开发板**资料吻合。原理图修订号为 V1.0，顶层位号图丝印为 `AI玩具开发板 V1.0 250212`，实物 PCB 丝印和板级版本仍待比对。当前固件的启动日志显示 Beken Genie。 [原理图第 1–3 页](./AIDK_AI玩具开发板_原理图.pdf) · [顶层位号图](./AIDK_AI玩具开发板_顶层位号图.pdf)

| 项目 | 实测结果 |
| --- | --- |
| 主控 | `bk7258`，芯片 ID `72360101` |
| 固件 | Beken Genie，启动日志含 `bk_genie_core_init success` |
| 固件构建时间 | 2026-07-06 16:59:28，来自 `AT+VERSION`。SDK 发布号、源码提交和构建时区待确认 |
| 调试串口 | `USB-SERIAL CH340 (COM7)`，115200 bit/s，8N1，无流控 |
| 运行状态 | CPU0 和 CPU1 均返回任务列表。CPU2 的运行状态待测 |

## 2. 已完成的测试

### USB 枚举和存储检测

11 月 12 日 16:29:22，Windows 首次记录 `USB1` 接入。板端自报 **`Beken-USB MSC DEMO`**，硬件 ID 为 `VID_0000&PID_0000`，使用 Windows 的 `usbstor.inf`，设备状态为 `Started`，PnP 问题代码为 0。该连接当时只枚举出存储设备，Ports 列表为空。

| 检测对象 | Windows 回读 |
| --- | --- |
| USB 磁盘 | 126,877,696 字节，约 121 MiB，USB/MBR，磁盘健康状态 `Healthy` |
| `F:` 卷 | 125,833,216 字节，约 120 MiB，FAT，可挂载，健康状态 `Warning`，操作状态 `Full Repair Needed` |

磁盘和卷由 Windows 分别报告状态。卷告警的原因待查，本次仅查询枚举信息和卷属性。厂商套件规格列出 128 MB SD NAND，底层位号图将 SD NAND 标在 U7。原理图方框图标作 `1GB`，详细电路页只标作 `SD NAND`。本板物料型号和标称容量以实物或供应资料为准，上表记录的是 Windows 实际可见容量。 [原理图第 1、4 页](./AIDK_AI玩具开发板_原理图.pdf) · [底层位号图](./AIDK_AI玩具开发板_底层位号图.pdf) · [厂商套件规格](https://docs.riselink.ai/arminodoc/bk_ai_smp/bk7258/en/v3.1.1/projects/volc_rtc/index.html) · [Windows 卷状态说明](https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/msft-volume)

### UART0 串口和启动日志

把 USB 线在板端换到 S1 旁边、丝印为 **`USB TO UART`** 的 `USB2` 后，Windows 在 11 月 12 日 16:45 左右识别到 **`USB-SERIAL CH340 (COM7)`**。USB 硬件 ID 为 `VID_1A86&PID_7523`，厂商为 `wch.cn`，驱动为 `oem136.inf`，状态为 `Started`。普通沙箱下初次打开端口返回拒绝访问，经授权使用主机串口权限后连通。 [原理图第 3 页](./AIDK_AI玩具开发板_原理图.pdf) · [厂商 UART0 调试说明](https://docs.riselink.ai/arminodoc/bk_idk/bk7258/zh_CN/v_ai_2.0.1/developer-guide/debug_trace/index.html)

| 操作 | 结果 |
| --- | --- |
| `help`、`cpu1 help` | 主控和 CPU1 均能返回命令说明。主控帮助将 `reset` 标为普通软件复位 |
| `tasklist` | 主控返回任务列表，可见 `shell_handle`、`IDLE`、`Tmr Svc`、`ipc thread`、`battery_monitor`、`gsensor_sc7a20`、音频和网络相关任务 |
| `cpu1 tasklist` | CPU1 返回任务列表，可见 `cli`、`IDLE`、`mb_ipc`、`usbd_msc`、`media_ui_task`、`aud_tras_drv` |
| 被动监听和手动短按 K1 | 监听窗口内只有少量输出，未捕获可识别的开机版本段。该记录不足以评价 K1 的实际复位表现 |
| `reset` 后持续监听 | 11 月 12 日 16:57:30 软件复位后捕获启动日志，可见 `driver_init end`、`bk_genie_core_init success`、`bk_genie_boarding_init` |
| `osinfo`、`cpu1 osinfo` | 返回任务栈、调用栈等运行信息，未读到独立的固件版本字段 |
| `version`、`cpu1 version` | 这份固件返回 `cmd NOT found: version.` |
| `AT+VERSION` | 成功读到构建时间、芯片 ID 和 SoC 名称。11 月 20 日 21:12（北京时间）复查值一致，两核的任务列表也再次返回 |

```text
AT+VERSION
EVT:version:Jul  6 2026 16:59:28
EVT:chip id:72360101
EVT:soc: bk7258
CMDRSP:OK
```

复查时可以在 Windows 用 `pnputil.exe /enum-devices /connected /class Ports` 获取当次盘点的 COM 号。连接串口使用 115200 bit/s、8 数据位、无校验、1 停止位、无流控，命令以 CRLF 结束。`AT+VERSION` 和两条 `tasklist` 可作为读取基线的命令。

目前实测范围是 USB 存储枚举和卷属性、UART0 命令收发、软件复位后的启动输出、固件身份与 CPU0/CPU1 任务列表。块设备读写完整性、CPU2、跨核消息收发正确性和各外设功能都是待测项。

## 3. 硬件资料

| 部件或接口 | 资料中的设计 |
| --- | --- |
| 主控 | BK7258 QFN88，9 × 9 mm，Armv8-M STAR-MC1，手册给出的最高频率为 480 MHz，支持 2.4 GHz Wi-Fi 6 和 BLE 5.4 |
| 芯片存储 | BK7258 手册 V2.1 的 QFN88 选项列出 8 MB 封装内 Flash、8 MB 或 16 MB PSRAM。板上实际配置待核实 |
| `USB1` | Type-C 的 D+/D− 直连 BK7258，带 USB 供电和充电通路。当前 Genie 固件通过该口提供 USB MSC |
| `USB2` | Type-C 经 CH340E（U12）接 UART0。用于调试日志、CLI 和 UART 烧录 |
| 烧录与扩展 | 底层有 UART0 的 `VBAT/TX0/RX0/GND` 焊点。顶层 CN1 提供 UART1 扩展，标为 `VDDOUT/TX1/RX1/VSS`。K1 接主控复位电路 |
| 显示和摄像 | 双 160 × 160 LCD 设计（厂商参考屏为 GC9D01），原理图也有单屏连接器 CN5。H1 为 24 针 DVP 接口，参考摄像头为 GC2145 |
| 音频 | 麦克风输入和扬声器功放电路，板上有麦克风与喇叭连接位置 |
| 运动和交互 | SC7A20H 三轴加速度计走 I²C，MFRC522 NFC 电路默认走 UART1，另有按键 S1–S3、LED 和振动马达接口 |
| 存储和电源 | SD NAND U7 走 SDIO。双 Type-C 共享 VBUS 供电通路，CN2 为锂电池连接器 |

表中的屏、摄像头、音频、NFC 和传感器来自原理图或厂商套件规格。当前任务列表可见固件模块，具体器件装配和功能需结合实物及专项测试。 [AIDK 原理图](./AIDK_AI玩具开发板_原理图.pdf) · [顶层位号图](./AIDK_AI玩具开发板_顶层位号图.pdf) · [底层位号图](./AIDK_AI玩具开发板_底层位号图.pdf) · [BK7258 Datasheet V2.1](./BK7258%C2%A0Datasheet.pdf) · [SC7A20H 厂商说明](https://www.silan.com.cn/index.php/product/details/2564.html)

## 4. 操作系统适配调研

- **厂商环境。** BK7258 有三个物理核。博通 Armino SMP SDK 的参考划分是 CPU0 作 CP，承担 Wi-Fi/BLE 等功能，CPU1 和 CPU2 组成 AP SMP，承担应用和多媒体。此划分来自 SDK 文档，本板 Genie 固件目前取得了 CPU0 和 CPU1 的回执，尚无 CPU2 的运行证据。厂商提供 Beken Genie 应用源码与 BKFIL 串口烧录资料。 [AP/CP 架构](https://docs.riselink.ai/arminodoc/bk_avdk_smp/smp_doc/bk7258/en/v3.1.1/developer-guide/architecture/index.html) · [博通 AI 方案源码](https://github.com/bekencorp/bk_solution_ai) · [BKFIL 文档](https://docs.riselink.ai/arminodoc/bk_idk/bk7258/en/v_ai_2.0.1/developer-guide/config_tools/bk_tool_bkfil.html)
- **openVela/NuttX 参考。** 公开项目 `open-vela/contest2026_135_yongwangzhiqian` 的 `dev-ai-contest-2026` 分支有 AIDK AI Toy 的 `aidk_ai_toy` 板型，使用 `cp-aidk` 与 `ap-aidk` SDK 配置，对应 `app` 和 `openvela_ap` 系统配置。项目按 SoC 和物理板分层，分别维护 `chips/bk7258/` 和 `boards/bk7258/`，并有同板型的上板记录。构建时需固定提交及依赖，核对 PCB、Flash 布局和引导镜像。 [公开适配项目](https://github.com/open-vela/contest2026_135_yongwangzhiqian/tree/dev-ai-contest-2026) · [板型与验证记录](https://github.com/open-vela/contest2026_135_yongwangzhiqian/blob/dev-ai-contest-2026/boards/bk7258/CONFIGS.md) · [NuttX 板级支持文档](https://nuttx.apache.org/docs/latest/components/boards.html)

### 候选路线

1. **补齐原机资料。** 核对 PCB 丝印，保留本板 Beken Genie 的 UART 基线。确认原机恢复镜像、Flash 分区与引导方式，以及校准和设备身份的保存方案。公开项目将整片恢复镜像与对应设备绑定。
2. **在 WSL2 复现编译。** 确认课程允许的复用范围后，固定参考项目的提交、NuttX 依赖、Beken SDK 和工具链版本，编译同板型 CP/AP 配置，记录 ELF、镜像 SHA-256 和构建日志。
3. **验证最小启动。** 恢复路径确认后再上板。从串口启动输出和命令回执开始，验证目标配置的实际 shell、任务列表、定时唤醒和 GPIO，再重启复测。
4. **设计自己的验证用例。** 可选“按键事件 → 消息队列 → 工作线程 → LED 与串口回执”，对照发送、接收序号和计数，观察接收线程的阻塞与唤醒。课程讲义到手后再确认目标 OS、驱动范围和验收要求。

当前进度是硬件识别、串口和现有固件的验证，以及公开资料调研。BK7258 上的 openVela 本地构建、烧录、启动和适配用例都处于计划阶段。先前 RR/FIFO 与五线程测试的目标板为 T113-S3。
