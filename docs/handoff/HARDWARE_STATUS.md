# 硬件状态

**设备当前健康状态 UNKNOWN，实板恢复与部署 BLOCKED。** 以下是历史回执。当前无新的现场状态证明恢复。

| 字段 | 最近可用证据 |
| --- | --- |
| 活动配对 | A 槽 `0.7.0+5`／Counter 5／confirmed，B 槽历史 `0.7.0+4`／Counter 4 |
| AP / CPU2 | AP 主核心跳在观察区间增长；CPU2 heartbeat 停滞 |
| Supervisor / 传输 | `SECONDARY_TIMEOUT`；RPTUN `FAULTED`，error 110 |
| USB | MSC→CDC 的 SET 和后续状态请求超时；Windows 已安全弹出 SD NAND |
| AP 侧存储 | MSC blockdriver 引用、AP 存储租约及 pending I/O 未核实 |
| 备份 | 可核对同设备 NOR 和 SD NAND 双读的私有索引。仅管理本地归档 |
| 发布 | 当前 C/D 分别需要精确配对的合法 apps-only 启动输入 |

执行前只收集获准的 CP `apctl status` 和 `bkota status` 完整回执，比较同代 AP、CPU2、RPTUN、Supervisor、槽位及 trial。设备静默仍未知时停在保全现场阶段。AP 恢复、复位和部署分别授权。 [问题与验收判据](KNOWN_ISSUES.md)
