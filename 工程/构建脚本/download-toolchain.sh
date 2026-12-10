#!/usr/bin/env bash
set -euo pipefail

project="$HOME/bk7258-aidk-first-20261203"
mkdir -p "$project/downloads" "$project/logs"
exec > >(tee "$project/logs/download-toolchain-$(date +%Y%m%d-%H%M%S).log") 2>&1
cd "$project/downloads"
archive=gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2
expected=97dbb4f019ad1650b732faffcc881689cedc14e2b7ee863d390e0a41ef16c9a3
if [[ ! -e "$archive" ]]; then
  curl --silent --show-error --fail --location --retry 3 --connect-timeout 20 \
    --max-time 1200 "https://developer.arm.com/-/media/Files/downloads/gnu-rm/10.3-2021.10/$archive" \
    --output "$archive.part"
  printf '%s  %s\n' "$expected" "$archive.part" | sha256sum --check
  mv "$archive.part" "$archive"
fi
printf '%s  %s\n' "$expected" "$archive" | sha256sum --check
sha256sum "$archive"