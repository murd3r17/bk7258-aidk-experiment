# 项目概览

课程项目将 openvela 移植到 Beken BK7258 AIDK，覆盖 CP/AP 三核运行、摄像头与麦克风、SD NAND、USB CDC/MSC、局域网视频和经验证的 A/B 启动机制。项目使用 GC2145 摄像头、板载 SD NAND 和独立 NOR 启动介质，DVP/SDIO 等 SoC 驱动位于 chip 层，板级接线和 profile 位于 board 层。

历史实板运行过 `0.7.0+5`，验证了 GC2145 的 640×480 MJPEG、16 kHz PCM、同会话录制、MSC 导出及签名更新。C 增加 H.264 RAM/LAN、资源观测和系统可靠性修复，D 独立保留 MJPEG＋PCM 与 BKVF 帧记录。当前 C/D 证据为同批目标构建、主机测试及离线工件核验。硬件编码、恢复、实际写入错误和新候选回退仍须现场验收。 [硬件状态](HARDWARE_STATUS.md) · [未解决问题](KNOWN_ISSUES.md)
