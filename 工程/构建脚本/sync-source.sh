#!/usr/bin/env bash
set -euo pipefail

project="$HOME/bk7258-aidk-first-20261203"
work="$project/workspace"
logs="$project/logs"
scripts="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
repo_url="https://github.com/open-vela/contest2026_135_yongwangzhiqian.git"
name="contest2026_135_yongwangzhiqian"
expected="e34ee013e2fdfc57cab9cce63da01aa631c2fce8"
projects=(
  apps apps/audioutils/speexdsp/speexdsp
  apps/boot/mcuboot/mcuboot apps/crypto/mbedtls/mbedtls
  apps/graphics/lvgl/lvgl apps/math/gemmlowp/gemmlowp
  apps/math/kissfft/kissfft apps/math/ruy/ruy
  apps/mlearning/cmsis-nn/cmsis-nn
  apps/mlearning/tflite-micro/tflite-micro
  apps/netutils/cjson/cJSON apps/netutils/mqttc/MQTT-C
  apps/system/flatbuffers/flatbuffers build external
  external/ffmpeg/ffmpeg external/unqlite/unqlite
  "$name"
  frameworks frameworks/connectivity
  frameworks/connectivity/bluetooth frameworks/multimedia
  frameworks/multimedia/media frameworks/multimedia/media/pfw
  frameworks/system frameworks/system/topics
  frameworks/system/utils frameworks/system/vibrator
  nuttx nuttx/fs/fatfs/fatfs
  nuttx/fs/littlefs/littlefs nuttx/openamp/libmetal
  nuttx/openamp/open-amp packages packages/ai_agent
  prebuilts/build-tools/linux-x86_64 prebuilts/cmake/linux-x86_64
  prebuilts/tools vendor vendor/beken vendor/beken/bk_avdk_smp
)

mkdir -p "$project/bin" "$work" "$logs"
exec > >(tee "$logs/source-sync-$(date +%Y%m%d-%H%M%S).log") 2>&1
repo="$project/bin/repo"
if [[ ! -x "$repo" ]]; then
  curl --fail --location --retry 3 --connect-timeout 15 \
    "https://storage.googleapis.com/git-repo-downloads/repo" --output "$repo.part"
  chmod 755 "$repo.part"
  mv "$repo.part" "$repo"
fi

cd "$work"
printf 'Source workspace: %s\n' "$work"
date -Is
sha256sum "$repo"
"$repo" version
export GIT_TERMINAL_PROMPT=0
"$repo" init --no-clone-bundle --no-tags --manifest-depth=1 --depth=1 -u "$repo_url" -b "$expected" \
  --manifest-upstream-branch refs/heads/dev-ai-contest-2026 \
  -m "$name.xml" -g default,bk7258-sdk,platform-linux
actual="$(git -C .repo/manifests rev-parse HEAD)"
if [[ "$actual" != "$expected" ]]; then
  echo "Manifest revision $actual differs from expected $expected" >&2
  exit 1
fi
mkdir -p .repo/local_manifests
printf '<manifest><extend-project name="%s" path="%s" revision="%s"/></manifest>\n' \
  "$name" "$name" "$expected" > .repo/local_manifests/shaniu-source.xml
"$repo" manifest -o "$logs/declared-manifest.xml"
printf '%s\n' "${projects[@]}" > "$logs/selected-projects.txt"
if ! "$repo" sync --no-manifest-update --current-branch --no-tags \
    --no-clone-bundle --optimized-fetch --retry-fetches=3 -j6 "${projects[@]}"; then
  # A historic pin may be available on the declared server by object ID even
  # when it is missing from all advertised branches. Preserve each pin.
  python3 "$scripts/exact-source.py" "$project" fetch
  "$repo" sync --local-only -j6 "${projects[@]}"
fi
python3 "$scripts/exact-source.py" "$project" verify
printf 'completed source sync: %s\n' "$expected"
date -Is