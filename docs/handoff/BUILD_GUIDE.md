# 可重复构建

使用 WSL2 Ubuntu 22.04、Arm GNU `10.3-2021.10`，并在 Linux 文件系统建立两个独立的 OpenVela workspace。工具链归档 SHA256 `97dbb4f019ad1650b732faffcc881689cedc14e2b7ee863d390e0a41ef16c9a3`。固件 Team commit 用[分支矩阵](BRANCH_MATRIX.md)，manifest 团队基线为 `e34ee013e2fdfc57cab9cce63da01aa631c2fce8`。必须先获得已审核并允许访问的 C/D 源码和冻结依赖。

先配置独立 Linux OpenVela workspace。以下基于固定 Team manifest，完成 repo 同步后切换到公开根快照：

```bash
repo init -u https://github.com/open-vela/contest2026_135_yongwangzhiqian.git \
  -b dev-ai-contest-2026 -m contest2026_135_yongwangzhiqian.xml \
  -g default,bk7258-sdk,platform-linux
git -C .repo/manifests checkout --detach e34ee013e2fdfc57cab9cce63da01aa631c2fce8
mkdir -p .repo/local_manifests
cat > .repo/local_manifests/00-team-fixed.xml <<'EOF'
<manifest><extend-project name="contest2026_135_yongwangzhiqian"
 path="contest2026_135_yongwangzhiqian"
 revision="e34ee013e2fdfc57cab9cce63da01aa631c2fce8"/></manifest>
EOF
repo sync -c -j4
git -C contest2026_135_yongwangzhiqian fetch \
  https://github.com/murd3r17/bk7258-aidk-experiment.git \
  "refs/heads/$PUBLIC_HANDOFF_BRANCH"
git -C contest2026_135_yongwangzhiqian checkout --detach FETCH_HEAD
```

将 PUBLIC_HANDOFF_BRANCH 设为分支矩阵的 C 或 D 公开分支，将 APPROVED_FIRMWARE_COMMIT 设为验过的公开根提交。如再次执行 repo sync，重新核验 Team checkout。依本页 41 项 revision 核对同步结果，使用 manifest 的 linkfile 映射，无子模块。

独立检出固定 NuttX 后，先对 `tools/bk7258/g6-inputs/nuttx-mmcsd.patch` 执行 `git apply --check`，再应用一次。Beken SDK v3.1.1.9 bundle 和 Arm GNU 使用固定输入。公开快照采用公开合成提示音，原始镜像与历史归档哈希可能不同。

```bash
set -euo pipefail
cd "$OPENVELA_WORKSPACE/contest2026_135_yongwangzhiqian"
test "$(git rev-parse HEAD)" = "$APPROVED_FIRMWARE_COMMIT"
python3 -m venv "$OPENVELA_WORKSPACE/out/g9-python"
. "$OPENVELA_WORKSPACE/out/g9-python/bin/activate"
python3 -m pip install -r tools/bk7258/sdk-python-requirements.txt
python3 tools/bk7258/bk7258.py toolchain verify
python3 tools/bk7258/bk7258.py sdk verify --profile cp-aidk
python3 tools/bk7258/bk7258.py sdk verify --profile ap-aidk
```

缺少工具链时由同一工具执行 `toolchain install`；它校验固定归档。SDK bundle 缺失时，先核对源码 revision，再按实际 profile 执行官方 `sdk rebuild --profile cp-aidk --source "$OPENVELA_WORKSPACE/vendor/beken/bk_avdk_smp" --jobs 4`，AP 对应 profile 为 `ap-aidk`。C 要核对 SDK overlay 及 AP bundle tree hash。D 核对其独立 bundle。

| 候选 | CP profile | AP profile |
| --- | --- | --- |
| C | `app_h264_lan_validation` | `openvela_ap_h264_lan_validation` |
| D | `app_mjpeg_av` | `openvela_ap_mjpeg_trace_av` |

官方 `build` 接收一组 CP/AP profile，统一生成配对清单。这里展示实际使用的配对命令。将 `CP_PROFILE`、`AP_PROFILE` 和 `APPROVED_FIRMWARE_COMMIT` 按上表及[矩阵](BRANCH_MATRIX.md)设置；两个 key 参数只接收审核过的公钥。

```bash
python3 tools/bk7258/bk7258.py build \
  --cp-config "boards/bk7258/aidk_ai_toy/configs/$CP_PROFILE" \
  --ap-config "boards/bk7258/aidk_ai_toy/configs/$AP_PROFILE" \
  --partition boards/bk7258/common/partitions/bk7258/bk7258_ab_fixed_block_full_release.csv \
  --workspace "$OPENVELA_WORKSPACE" --boot mcuboot --rollback-floor 1 \
  --bl1-public-key "$BL1_PUBLIC_PEM" --mcuboot-public-key "$MCUBOOT_PUBLIC_PEM" \
  --openssl /usr/bin/openssl --jobs 8
python3 tools/bk7258/bk7258.py verify build-manifest --manifest "$ACTUAL_BUILD_MANIFEST"
make -C tests/host/bk7258 check
```

使用程序实际输出的 `releases/mcuboot/build-manifest.json`。把该 manifest、两侧 `.config`、ELF、MAP、raw 和完整日志放在受控归档。历史冻结的两份候选分别在独立工作区复建一致，AP 完整调试 ELF/MAP 含目录和 DWARF 差异。参考向量表 CP `0x02010200`、AP `0x02130200`。 [产物清单](ARTIFACT_MANIFEST.md) · [测试指南](TEST_GUIDE.md)

## 核验的 41 项

下表来自冻结 WSL 依赖核验，Team 行显示 manifest 基线；C/D 编译使用各自实际 candidate commit。

| 工作区路径 | 固定 revision |
| --- | --- |
| `apps` | `d529ec814bc11a4e76954a8dfb903c55e1eca4f3` |
| `apps/audioutils/speexdsp/speexdsp` | `1b28a0f61bc31162979e1f26f3981fc3637095c8` |
| `apps/boot/mcuboot/mcuboot` | `fefc398cc13ebbc527e297fe9df78cd98a359d75` |
| `apps/crypto/mbedtls/mbedtls` | `fc76e9843a54c87876235b16764114da5622355e` |
| `apps/graphics/lvgl/lvgl` | `ce56694571a134ce3caa2e90cca11763e54c1fc1` |
| `apps/math/gemmlowp/gemmlowp` | `68a4224f8f72dc7645cdbbc53b3924f626231fe1` |
| `apps/math/kissfft/kissfft` | `c57530ea907772e7c38ac2fa0bfa15036b59cfaf` |
| `apps/math/ruy/ruy` | `cf455c059506d2f64103d7cbb640b99e816b23c7` |
| `apps/mlearning/cmsis-nn/cmsis-nn` | `0ff1a1820171b8a666285bb1ad5f51641a74524a` |
| `apps/mlearning/tflite-micro/tflite-micro` | `94f7cee178aeceb492a074b4e092db2706d7c9c2` |
| `apps/netutils/cjson/cJSON` | `172877b32e24c9e4d02125a97dfddaea9ca1794c` |
| `apps/netutils/mqttc/MQTT-C` | `7da6dd37e5bb10b13d53ee9c3b6d39cb440dc9ee` |
| `apps/system/flatbuffers/flatbuffers` | `806f2d4c3221217ad1047161abea8e99133e13c0` |
| `build` | `8493db46d183834ab107fa64792b1c0a4ef0d05b` |
| `external` | `f2c1425ef199e1dc7393a6b1d9ce14e52a430068` |
| `external/ffmpeg/ffmpeg` | `4b4723f2f66ccfdbadbd5d4c52dd5c41d6116418` |
| `external/unqlite/unqlite` | `25731ab0e2a4aa119df1329f799cd571a794720c` |
| `contest2026_135_yongwangzhiqian` | `e34ee013e2fdfc57cab9cce63da01aa631c2fce8` |
| `frameworks` | `1e690984f2349243afc222f352e2ca4818413a3d` |
| `frameworks/connectivity` | `d1dcebef61b7950fae44452a8e1d4ed6cab8aed8` |
| `frameworks/connectivity/bluetooth` | `530f04f5c08cfdb0b5110b9bcb8be7ebf818a272` |
| `frameworks/multimedia` | `614c0ebe5a9ef2f2e935f21a07eda59d4c733e66` |
| `frameworks/multimedia/media` | `eee164209463601512683acef433fee687d3844a` |
| `frameworks/multimedia/media/pfw` | `15e47d942247c3977c698c1202a2e6fa9ebfd1b0` |
| `frameworks/system` | `598c4fc21d27dac9501379fc7bb0bd4936048121` |
| `frameworks/system/topics` | `9d3dae8012923154baf55dd97239660aa7b06dcd` |
| `frameworks/system/utils` | `5e582301ffa1401d1e48d49cea46edeba97b822e` |
| `frameworks/system/vibrator` | `72c9ed0c7588e4e219764d7b0c2942493e8186b0` |
| `nuttx` | `892be7ba7dc468f11f32eade4c553cc76b0219c3` |
| `nuttx/fs/fatfs/fatfs` | `42e4991f853d32e39082c784e4d0057824066afc` |
| `nuttx/fs/littlefs/littlefs` | `b97ad1f437c3fa3128ca2d70b8317c1207c90ac9` |
| `nuttx/openamp/libmetal` | `fbd291502a1b4113febd0b6bc87e919247fc7b4d` |
| `nuttx/openamp/open-amp` | `8608b94c947e525dadd781ce6f169ed49b0f2a2b` |
| `packages` | `b2d8f323be31c58699a2cec9f2eea858fe0501bd` |
| `packages/ai_agent` | `76c65bc6231a7eeb49c32f8938a3d005a4221776` |
| `prebuilts/build-tools/linux-x86_64` | `b356f5ea938d9c198fed0480986fb2b6a492b93d` |
| `prebuilts/cmake/linux-x86_64` | `3de30b9720ba86256f48d46c38cea13b5042548e` |
| `prebuilts/tools` | `b7901dd5b473c20948d261f76146675f77ac16cb` |
| `vendor` | `432dfd23a01d9f9ac772bd2c12668400fedaac6b` |
| `vendor/beken` | `11d74e18170aecef8c3ec0152bdf57e826f2f83d` |
| `vendor/beken/bk_avdk_smp` | `d6a9d1672534392e2f428751ba7c3b01920a2471` |
