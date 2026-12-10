# BK7258 本地 PCM 串口验收

使用 AIDK 音频验证固件启动后的完整串口日志。AP 通过已有 Media 路径执行两轮本地采集。每轮使用 16000 Hz、单声道、16 位有符号 PCM。首次启动时单独保留一个日志文件，从 `BKCAPTURE source=development-startup no-cloud` 到 `BKCAPTURE validation result=0` 的各行需完整。工具可读原始串口文件、UTF-8 文本和带 BOM 的 UTF-16 文本，也支持 CRLF、LF 或 CR 行尾。

```powershell
Set-Location -LiteralPath 'D:/吴佳锴/资料/2026秋季学期/嵌入式操作系统/大实验/工程/媒体工具'
$python = 'C:/Users/murd3r17/AppData/Local/Programs/Python/Python312/python.exe'
& $python .\check_pcm_log.py 'D:/work/aidk-audio-boot.serial.raw'
& $python .\check_pcm_log.py --require-target 'D:/work/aidk-audio-boot.serial.raw'
& $python -B -m unittest -v test_check_pcm_log
```

控制台输出 JSON。退出码 `0` 表示本次命令的证据条件通过，`1` 表示回执不完整、不一致或未满足所选样本目标，`2` 表示路径、读取或参数错误。新版验收使用 `--require-target`，要求两轮均有汇总行并各报告和累加得到恰好 3200 个样本。默认模式还可读取旧版的两轮十次读取，按各行实际字节数折算样本数，此时目标字段为 `null`。新版读取次数可变。`valid` 表示日志中的执行、计数与生命周期回执相符，`accepted` 表示同时满足本次命令的目标选项。

工具检查同一启动回执中的两轮打开、从零开始的连续软件采样索引、逐条读取结果、总字节数、采集结束、abort、close、cleanup 和最终状态。看到另一轮启动标记、重复回执或未终止的记录行时判为失败。采样索引来自应用环形缓冲区。真实 ADC/DMA 丢样率、声学质量和音视频同步仍需使用对应的实板测量。脚本只读日志，复核时保留原始采集文件。
