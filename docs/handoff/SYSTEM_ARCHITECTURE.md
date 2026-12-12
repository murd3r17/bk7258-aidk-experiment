# 系统架构

| 物理核心 | 软件实例 | 主要职责 |
| --- | --- | --- |
| CPU0 | 独立 openvela CP | NSH、启动与试运行状态、板间控制、RPMsg 客户端 |
| CPU1 | AP SMP 主核，AP logical CPU0 | AP NuttX 初始化、USB、存储、Vision 和应用服务 |
| CPU2 | AP SMP 次核，AP logical CPU1 | 与 CPU1 共用同一 AP 实例和调度器，执行 SMP 工作与心跳 |

```mermaid
flowchart LR
  CP["CPU0 · openvela CP"] <-->|"RPTUN virtqueue / RPMsg"| AP
  subgraph AP["同一个 openvela AP SMP 实例"]
    P["CPU1 · AP logical CPU0"] <-->|"SMP 调度、IPI"| S["CPU2 · AP logical CPU1"]
    P --> I["Vision／USBMODE／MMCSD／应用"]
  end
```

现有 MCUboot A/B 启动以 BL1、BL2 选择 CP/AP 配对，CP 启动 AP，AP 主核完成次核启动。启动代际关联 RPTUN 通道和请求回执。CPU2 的待处理调度通知应在协调 standby 后重新交付；传输进入 FAULTED 时，USBMODE 客户端拒绝将迟到回复当成新请求成功。CP 还向 AP 提供已确认配对状态，以限制试运行期间的共享写入。

AP 使用 `/dev/mmcsd0` 访问 SD NAND。USB MSC 与 AP 文件服务通过租约互斥。CP LittleFS 可由 AP 经 RPMsgFS 访问；C 的 KVDB 快照和 SD NAND 旧库的用途见[分支矩阵](BRANCH_MATRIX.md)。这些边界与外围设备映射见 `chips/bk7258`、`boards/bk7258` 和 `app/bk7258`。 [维护中的平台文档](../platforms/bk7258/README.md)
