# 候选与分支矩阵

实际 Git 对象和可达关系已核对。选择 C 的依据为官方核验的同批 CP/AP、完整 `make check`、复建 raw 一致，以及下列修复确实在祖先中。D 同批独立验证，保留其 JPEG／PCM profile。

| 用途 | 本地引用或冻结身份 | 已核对证据 |
| --- | --- | --- |
| C 主开发 | `integration/g9-final-c`，`c906b391f251c1af295c81f01dab5ed2d1cf1824` | CP/AP 配对、41 依赖、完整主机测试、独立复建 |
| D-G3-av | `fix/g8i-d-trial-shared-settings`，固件 `8bfcc7de5092c5b494617cfbdcde6d4c9912e8f7`，归档 `9aa2141664d10bf34343fc666362cd7c277c3e54` | JPEG/PCM 及 BKVF、共享设置与录制保护、完整主机回归和复建 |
| CPU2／RPTUN／USBMODE 诊断 | `integration/g8-cpu2-usb-recovery` `56e87f6510f8b4a5302babb38401a099f03f6a65`；较早观察 `4cc4e74b7ba2276268127531d9d9185c93b386be` | 结合 `027a07a0006fedd50c39230503b64f253d5180b0` 的 20 轮联合故障夹具与恢复证据 |
| SDIO 诊断 | 保护版 C-G2；独立冻结 Team `e34ee013e2fdfc57cab9cce63da01aa631c2fce8`＋已记录源码差异/SDK overlay | 私有 manifest 记录 dirty 输入树，联动到 C 的 `ed4191b`、`8e064a9`；卡侧 DAT0 未核验 |
| BKVOICE 诊断 | C-G4；独立冻结 Team `e34ee013e2fdfc57cab9cce63da01aa631c2fce8`＋已记录源码差异 | 独立编译配对、首个 ENOMEM 主机夹具；C 已集成以 `ed4191b` 为基础的观测 |
| 主机工具 | H.264 `ae6ef787e1dfa2e19020cba58e94da0518f841a1`，D AV `58f2b093b46ed3743812220726f091c1b75a89c7` | 独立工具分支；无需混入两侧固件 |
| 历史签名 C | `e71d45eb0453a4757e3f00088b604c11145e7103` | 历史签名绑定该候选，当前 C/D 均拒绝其载荷 |

| 修复 | 实际对象 | C | D |
| --- | --- | --- | --- |
| CPU2 PM/SMP | `e9fd5106d11b5d63889f2a4f5461a71ace8dea2e` | 祖先 | 独立旧基线 |
| USBMODE／RPTUN | `56e87f6510f8b4a5302babb38401a099f03f6a65` | 祖先 | 独立旧基线 |
| SDIO 保护和 SDK bundle | `ed4191bc7d338e9f115943b0d0213e3536f941f1`、`8e064a99ac6bcc43ee5021bc8dc588c3761de079` | 祖先 | 独立旧基线 |
| KVDB 持久化 | `52b185720a3387aef1814efcecf8e9ef90f99328` | 祖先 | 保留旧数据库格式 |
| H.264 session/sequence | `e71d45eb0453a4757e3f00088b604c11145e7103` | 祖先 | JPEG／PCM profile |
| OTA health window | `9087c0d94190bc3a367cdf088336f2a7a7a79b78` | 祖先 | 独立旧基线 |
| reset／display／settings／media | `72661fbabad2fc9aa405d9beb250652c43dd6d28`、`dc8fa1989029f3e6a1cdac96cd5a865aab0519ad`、`9b475fdb2be47f5ec2503fced2b14980e76bc318`、`c906b391f251c1af295c81f01dab5ed2d1cf1824` | 四项为祖先或自身 | 适用行为独立移植到 `22a0c08e9f2fe26bbc2b19d6bd2e71a971bd9503` 和 `8bfcc7de5092c5b494617cfbdcde6d4c9912e8f7` |
| G8-J 历史集成 | `b822753f5857ec2e7ddb0a7854cd5d1c85b4545b` | 祖先 | 独立旧基线 |

D 的保护行为按 D 的测试证明，不以 C 祖先关系推定。受限诊断快照以源码增量及 manifest 为准，Team HEAD 本身不能标识完整源码。G9 文档提交建立在 C 之上，复现固件采用表中产品源码对象。

## 公开分支

C 使用 `handoff/g9-public-clean`，D 使用 `handoff/g9-d-public-clean`。每条分支独立。历史构建证据中的提交号指获批历史归档，构建公开快照时固定其根 SHA。
