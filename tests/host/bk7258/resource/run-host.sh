#!/usr/bin/env bash
set -euo pipefail
test_dir=$(cd "$(dirname "$0")" && pwd)
team=$(cd "$test_dir/../../../.." && pwd)
app="$team/app/bk7258"
chip="$team/chips/bk7258"
out=$1
shift
mkdir -p "$out"
cc -std=c11 -Wall -Wextra -Werror -O1 -g -fno-omit-frame-pointer \
   -U_FORTIFY_SOURCE -fno-builtin-malloc -fno-builtin-free -no-pie -fsanitize=address,undefined \
   -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=malloc,--wrap=free,--wrap=syslog \
   -pthread -DDEBUGASSERT=assert -DCONFIG_BK7258_VISION_H264_RAM=1 \
   -DCONFIG_BK7258_VISION_H264_LAN=1 -DCONFIG_BK7258_VISION_MEMINFO=1 \
   -I"$test_dir/shim" -I"$app" -I"$chip/include" \
   "$test_dir/test_h264_lifecycle.c" "$app/bk7258_vision_h264_server.c" \
   "$app/bk7258_vision_h264_lan.c" "$app/bk7258_vision_core.c" \
   "$chip/ap/bk7258_resource.c" -o "$out/test_h264_lifecycle"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  "$out/test_h264_lifecycle" "$@"
if [ "$#" -ne 0 ]; then
  exit 0
fi
cc -std=c11 -Wall -Wextra -Werror -g -no-pie -fsanitize=address,undefined \
   -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread \
   -DDEBUGASSERT=assert -DCONFIG_BK7258_VISION_MEMINFO=1 \
   -DCONFIG_STACK_COLORATION=1 -DCONFIG_TASK_NAME_SIZE=24 \
   -I"$test_dir/shim" -I"$app" -I"$chip/include" \
   "$test_dir/test_meminfo.c" "$app/bk7258_vision_meminfo_ap.c" \
   "$app/bk7258_vision_meminfo_cp.c" \
   "$app/bk7258_vision_core.c" "$chip/ap/bk7258_resource.c" -o "$out/test_meminfo"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 "$out/test_meminfo"
