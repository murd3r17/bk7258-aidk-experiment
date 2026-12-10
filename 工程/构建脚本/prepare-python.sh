#!/usr/bin/env bash
set -euo pipefail

project="$HOME/bk7258-aidk-first-20261203"
logs="$project/logs"
mkdir -p "$project/downloads" "$logs"

if [[ "${1:-}" == --prepare-python ]]; then
  exec > >(tee "$logs/prepare-python-$(date +%Y%m%d-%H%M%S).log") 2>&1
  revision=e34ee013e2fdfc57cab9cce63da01aa631c2fce8
  url="https://raw.githubusercontent.com/open-vela/contest2026_135_yongwangzhiqian/$revision/tools/bk7258/sdk-python-requirements.txt"
  requirements="$project/downloads/sdk-python-requirements.txt"
  curl --silent --show-error --fail --location --retry 3 --connect-timeout 15 \
    --max-time 180 "$url" -o "$requirements.part"
  mv "$requirements.part" "$requirements"
else
  requirements="$project/workspace/contest2026_135_yongwangzhiqian/tools/bk7258/sdk-python-requirements.txt"
  test -f "$requirements"
fi

if [[ ! -x "$project/python310/bin/python3" ]]; then
  "$HOME/.local/bin/python3.10" -m venv "$project/python310"
fi
"$project/python310/bin/python3" --version
"$project/python310/bin/python3" -m pip --isolated install --disable-pip-version-check \
  --index-url https://pypi.org/simple --retries 4 --timeout 30 -r "$requirements"
"$project/python310/bin/python3" -m pip check
sha256sum "$requirements"