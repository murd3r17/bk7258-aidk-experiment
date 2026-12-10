# Genie 原厂 NOR 分区核对

两份整片读回各为 8 MiB，本次逐字节重验一致，SHA-256 均与[原双读校验清单](Genie双读校验.json)一致。离线确认原厂引导区保存了普通 Genie 布局的五条分区记录。应用层尾部分区的范围由公开板型表对照，具体引导版本仍未定。

## 原厂引导区中的分区记录

物理偏移 0x00B5B0 处有五条连续 Beken EP10/FAL 记录，每条 64 字节，按每 32 字节加 2 字节 CRC 存放。用官方 CRC16 例程复算，10 个块均通过。表中的偏移和长度直接来自记录字段，均为整片 NOR 物理地址。区间含首地址、不含末地址。[Beken 分区记录生成器](https://github.com/bekencorp/bk_idk_ai/blob/f490877f7f5062f2245413fe817377dea1afb769/tools/build_tools/part_table_tools/gen_bk7256partitions.py#L403-L441) · [FAL 字段定义](https://github.com/bekencorp/bk_idk_ai/blob/f490877f7f5062f2245413fe817377dea1afb769/components/flashdb/port/fal/inc/fal_def.h#L93-L96) · [FAL 记录结构](https://github.com/bekencorp/bk_idk_ai/blob/f490877f7f5062f2245413fe817377dea1afb769/components/flashdb/port/fal/inc/fal_def.h#L126-L140) · [Beken CRC 打包代码](https://github.com/bekencorp/bk_idk_ai/blob/f490877f7f5062f2245413fe817377dea1afb769/tools/env_tools/rtt_ota/ota-rbl/ota_packager_python.py#L448-L459)

| 原厂记录名 | NOR 物理区间 | 大小 | 读回状态 |
| --- | --- | ---: | --- |
| bootloader | [0x000000, 0x011000) | 68 KiB | 含已编程字节 |
| app | [0x011000, 0x2DB000) | 2856 KiB | 含已编程字节 |
| app1 | [0x2DB000, 0x451000) | 1496 KiB | 含已编程字节 |
| app2 | [0x451000, 0x4C8000) | 476 KiB | 含已编程字节 |
| download | [0x4C8000, 0x7E7000) | 3196 KiB | 全 FF |

五行与 Beken AIDK v2.0.1.10 普通 Genie 板型表相符。公开的 Genie A/B 采用不同的应用区布局，Unisound 的 app2 为 1156 KiB，SMP Genie 采用 CP/AP 布局，均与本板记录有差异。相同 AIDK 版本的 ai_dashboard、aliyun_mmi、lingxin、sensenova、volc_rtc 也共用普通 Genie 的分区表，单凭表无法区分这些应用配置或其他同布局的厂商定制版。本板应用身份来自[既有 Genie 启动回执](Genie软复位与存储信息_20261203_161507.txt)。[普通 Genie 表](https://github.com/bekencorp/bk_aidk/blob/b72e1cb86831d8957fe40abb819aca526e7a01d2/projects/beken_genie/config/bk7258/partitions.csv) · [Genie A/B 表](https://github.com/bekencorp/bk_aidk/blob/b72e1cb86831d8957fe40abb819aca526e7a01d2/projects/beken_genie_ab/config/bk7258/partitions.csv) · [Unisound 表](https://github.com/bekencorp/bk_aidk/blob/b72e1cb86831d8957fe40abb819aca526e7a01d2/projects/beken_genie_unisound/config/bk7258/partitions.csv) · [SMP Genie 表](https://github.com/bekencorp/bk_solution_ai/blob/0aeec6b57ad0fea8defdfaacb2005865f78916a0/projects/beken_genie/partitions/bk7258/auto_partitions.csv)

## 尾部分区与目标布局

五条引导记录到 download 为止。下列名称来自公开普通 Genie 表，实读核验只检查每个范围是否全 FF。公开布局与已固定的 openVela 目标对照如下。[普通 Genie 表](https://github.com/bekencorp/bk_aidk/blob/b72e1cb86831d8957fe40abb819aca526e7a01d2/projects/beken_genie/config/bk7258/partitions.csv) · [目标分区表 e34ee013](https://github.com/open-vela/contest2026_135_yongwangzhiqian/blob/e34ee013e2fdfc57cab9cce63da01aa631c2fce8/boards/bk7258/common/partitions/bk7258/bk7258_ab_fixed_block_full_release.csv)

| 普通 Genie 表 | NOR 物理区间 | 实读状态 |
| --- | --- | --- |
| usr_config | [0x7E7000, 0x7F7000) | 全 FF |
| 未分配 | [0x7F7000, 0x7FA000) | 全 FF |
| easyflash | [0x7FA000, 0x7FE000) | 前 8 KiB 的两扇区含已编程字节，后 8 KiB 全 FF |
| sys_rf | [0x7FE000, 0x7FF000) | 含已编程字节 |
| sys_net | [0x7FF000, 0x800000) | 含已编程字节 |

- 目标 usr_config [0x693000, 0x6A1000) 位于原厂 download 内。目标 persistent_data [0x6E8000, 0x7E8000) 横跨原厂 download 末端和公开布局 usr_config 的首个 4 KiB 扇区。
- 目标 factory_state [0x7F8000, 0x7FA000) 位于公开布局的空档。目标 easyflash 与 easyflash_ap 分别占公开原厂 easyflash 的前后 8 KiB。后半段全 FF 仅能确认备份时的内容状态。
- 目标和公开普通 Genie 的 sys_rf、sys_net 地址相同，备份在这两段均有已编程字节。尾部有效载荷的字段和含义超出这次核对范围。

## 引导版本

按公开 CRC 布局取出数据字节，在本机与 Beken 已公开的 AIDK、SMP 普通及 A/B 引导样本做逐字节比较，四个样本均未完整匹配。AIDK 普通样本长 43,776 字节，恰好对应本板实际分区表的逻辑起点 0xAB00，表之前仍有 20,519 字节与该样本不同。按公开 RBL 包头版本字段格式检查，引导区内没有通过包头 CRC 的候选。应用的构建时间无法标定引导版本，目标引导兼容性仍待验证。[AIDK 普通引导样本](https://github.com/bekencorp/bk_idk_ai/blob/f490877f7f5062f2245413fe817377dea1afb769/components/bk_libs/bk7258/bootloader/normal_bootloader/bootloader.bin) · [SMP 普通引导样本](https://github.com/bekencorp/bk_avdk_smp/blob/a4a71ea1482d4c42d0e1bfc4f983b30f529b7be4/cp/components/bk_libs/bk7258/bootloader/normal_bootloader/bootloader.bin) · [公开 RBL 包头格式](https://github.com/bekencorp/bk_idk_ai/blob/f490877f7f5062f2245413fe817377dea1afb769/tools/env_tools/rtt_ota/ota-rbl/ota_packager_python.py#L91-L143)
