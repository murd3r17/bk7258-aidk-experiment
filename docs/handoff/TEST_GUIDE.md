# 测试入口

在已核对固定依赖的 WSL Team 目录运行。主机建议装 GCC、Python、GNU Make、pkg-config、CMocka；媒体工具需要实际可运行的 FFmpeg/FFprobe。使用项目固定 Mbed TLS。全部主机配置通过仍需在板上核对真实外设时序。

```bash
make -C tests/host/bk7258 check
make -C tests/host/bk7258 run-core run-ap-supervisor run-pm-smp-delivery
make -C tests/host/bk7258 run-usbmode-lease run-usbmode-rpc run-trial-media
make -C tests/host/bk7258 run-enomem-heap run-provision-trial-reset run-preferences
```

上述为 C 验证入口。D 先用其独立 `make check` 及 `test_bk7258_record_av.py --workspace … --manifest … --manifest-sha256 … --output …`。D 的 trace 使用 `test_bk7258_frame_trace.py`，参照其 `--decoder`／`--serial-extractor` 帮助。C 的 H.264 主机取证在 `工程/媒体工具` 执行 `python3 -B -m unittest -v test_g8h_board_evidence test_h264_lan_receipt test_check_h264_dump`。D 的媒体工具运行 `python3 -B -m unittest discover -s 工程/媒体工具 -v`。

```bash
for mode in 0 1; do
  python3 -B tests/host/bk7258/test_sdio_dma_protected.py \
    --team-source "$PWD" --sdk "$OPENVELA_WORKSPACE/vendor/beken/bk_avdk_smp" \
    --sdk-overlay chips/bk7258/bk_idk/sdio-tx-irq-recovery.patch --sdk-spe "$mode"
done
```

公开 Git 根快照没有原候选的历史 Git 对象；依赖旧 Git 对象或私有设备证据的测试应单列，或在获批工作区运行。默认固定源码的旧测试和 `--team-source` 候选测试要分别解释，SDIO 夹具的 Secure/Non-secure 属模型。C 持久化试验入口为 `test_g8e_kvdb_snapshot.py --workspace … --archive …`，只接受固定历史数据库作为只读输入，并在临时目录模拟中断。无获准归档时跳过这项并记录原因。 [实板问题与验收判据](KNOWN_ISSUES.md)
