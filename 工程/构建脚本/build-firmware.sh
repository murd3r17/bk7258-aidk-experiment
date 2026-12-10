#!/usr/bin/env bash
set -euo pipefail

project="$HOME/bk7258-aidk-first-20261203"
work="$project/workspace"
team="$work/contest2026_135_yongwangzhiqian"
logs="$project/logs"
run="$(date +%Y%m%d-%H%M%S)"
sdk_commit=d6a9d1672534392e2f428751ba7c3b01920a2471
nuttx_commit=892be7ba7dc468f11f32eade4c553cc76b0219c3
team_commit=e34ee013e2fdfc57cab9cce63da01aa631c2fce8
archive="$project/downloads/gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2"
scripts="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cli=(python3 tools/bk7258/bk7258.py)
trap 'code=$?; if ((code != 0)); then printf "build stopped (exit %s)\n" "$code"; fi' EXIT

mkdir -p "$logs"
exec > >(tee "$logs/firmware-$run.log") 2>&1
date -Is
cd "$team"
test "$(git rev-parse HEAD)" = "$team_commit"
test "$(git -C "$work/nuttx" rev-parse HEAD)" = "$nuttx_commit"
test "$(git -C "$work/vendor/beken/bk_avdk_smp" rev-parse HEAD)" = "$sdk_commit"
test -s "$logs/source-checkouts.tsv"
test -f "$archive"
if [[ -f "$project/downloads/sdk-python-requirements.txt" ]]; then
  cmp "$project/downloads/sdk-python-requirements.txt" tools/bk7258/sdk-python-requirements.txt
fi
bash "$scripts/prepare-python.sh"
# The pinned SDK uses shell redirection in its link flags. Its Ninja generator
# handles that syntax, while CMake's Unix Makefiles link script passes it as an argument.
export PATH="$project/python310/bin:$work/prebuilts/build-tools/linux-x86_64/bin:$PATH"
test "$(command -v ninja)" = "$work/prebuilts/build-tools/linux-x86_64/bin/ninja"
printf 'Manifest Ninja version: %s\n' "$(ninja --version)"
python3 "$work/apps/boot/mcuboot/mcuboot/scripts/imgtool.py" --help > /dev/null

echo 'Install and verify the exact Arm GNU toolchain.'
"${cli[@]}" toolchain install --archive "$archive"
"${cli[@]}" toolchain verify

echo 'Verify the pinned NuttX compatibility source contract.'
python3 - "$team" "$work/nuttx" <<'PY'
import sys
from pathlib import Path
team = Path(sys.argv[1])
sys.path.insert(0, str(team / "tools" / "bk7258"))
from _lib.kernel_compat import verify_sources
contract = verify_sources(team, Path(sys.argv[2]))
print("kernel_compat=verified", contract.commit)
PY

for profile in cp-aidk ap-aidk; do
  printf 'Rebuild Beken SDK profile %s.\n' "$profile"
  "${cli[@]}" sdk rebuild --profile "$profile" --source "$work/vendor/beken/bk_avdk_smp" --jobs 4 --replace
  "${cli[@]}" sdk verify --profile "$profile"
done

# Keep the long-lived development signing identity within the WSL user's data.
export XDG_DATA_HOME="$HOME/.local/share/bk7258-aidk-first-20261203"
mkdir -p -m 700 "$XDG_DATA_HOME"
chmod 700 "$XDG_DATA_HOME"
"${cli[@]}" identity init --development

build_log="$logs/mcuboot-build-$run.log"
"${cli[@]}" build --board aidk_ai_toy --boot mcuboot --development-identity \
  --rollback-floor 1 --jobs 4 | tee "$build_log"
build_manifest="$(sed -n 's/^build manifest=//p' "$build_log")"
test -n "$build_manifest"
test -f "$build_manifest"
printf '%s\n' "$build_manifest" > "$logs/build-manifest-path.txt"

# Produce an offline software package. Factory data for the physical unit is separate.
release="$work/out/shaniu-factory-software-$run"
"${cli[@]}" release full --build-manifest "$build_manifest" --development-identity \
  --version 0.7.0+1 --product shaniu --artifact-id "aidk-first-$run" \
  --factory-init --output-dir "$release"
package="$(find "$release/package" -name '*.bkpack' -type f -print -quit)"
test -n "$package"
"${cli[@]}" verify package --package "$package"
"${cli[@]}" verify trust --package "$package" --openssl /usr/bin/openssl
printf '%s\n' "$release" > "$logs/factory-software-path.txt"

printf 'Firmware manifest: %s\nSoftware package: %s\n' "$build_manifest" "$package"
date -Is