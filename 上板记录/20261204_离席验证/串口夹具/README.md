# 首次上板串口验收离线演练

在 Windows PowerShell 5.1.26100.9818 和 PowerShell 7.6.9 分别通过 26 个合成串口场景。夹具调用正式验收的字节接收、命令调度和判定逻辑，模拟时间推进、串口分块和命令响应。串口打开、CH340 真机枚举、USB2 线路和 openVela 实板启动待现场验证。

- [Windows PowerShell 5.1 日志](WindowsPowerShell51-fixtures.log) 和 [PowerShell 7 日志](PowerShell7-fixtures.log) 列出场景和实际判定。
- [逐项夹具结果](fixture-results.json) 记录每次模拟命令、每条判据、命令帧原始字节偏移及相对时间。这里的 `pass` 是合成成功场景的验收结果。
- [成功场景原始字节](fixture-success.serial.raw) 和 [成功场景时间线](fixture-success.events.jsonl) 用于对齐原始输入和事件偏移，保留了分块提示符和 ANSI 清行码。

成功场景确认 CPU2 为 `local=1 physical=2`、`ready=1 online=00000003`，两次心跳相隔 3500 ms，主/次心跳均增加，版本 `0.7.0+1`、计数 `1`、OTA 槽位 `A`，`/data` 为 LittleFS。异常场景覆盖 Genie、静默、误识别提示符、错误板型、CPU2 失效、心跳卡住、USB 或 OTA 的 RPMsg 超时、USB 的 MSC 与 none、版本计数不符、代际变化、旧请求和应答残缺。USB 查询返回 MSC 或 none 时，往返判定通过，CDC 模式判定失败。

从 [串口脚本](../../../工程/串口脚本) 目录用以下命令重跑，结果写入指定输出目录。

```powershell
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File .\Test-FirstBootAccept.ps1 -OutputDirectory .\fixture-run
```

