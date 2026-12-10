# AIDK 演示主机干跑

本目录全部来自合成夹具。`first-boot` 和 `vision` 是串口脚本回放生成的回执。AVI 由团队源码中的 C 写入器接收合成 JPEG 生成，存放于课程演示工具的夹具目录。总回执仍带 `provenance=fixture`。

在 WSL 使用 `工程/演示工具/complete_demo.py` 加 `--fixture`，将 `--boot`、`--serial` 分别指向本目录的两份回执，并将 `--recordings` 指向演示工具的 `media-fixtures`。把 `--out-dir` 指向新的目录。完整验证得到 640×480、40 帧、81,418 字节，板端格式的 FNV-1a 为 `e8042125`。使用默认实板模式提交同一夹具时，工具拒绝生成现场回执。

[联合测试日志](host-check.log) · [汇总回执](result/demo-summary.json) · [现场运行说明](../../工程/演示工具/现场演示.md)