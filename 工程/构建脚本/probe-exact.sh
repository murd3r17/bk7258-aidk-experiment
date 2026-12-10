#!/usr/bin/env bash
set -u
target="$1"
url="$2"
revision="$3"
project="$HOME/bk7258-aidk-first-20261203"
probe="$project/transport-probes/$target.git"
mkdir -p "$project/transport-probes" "$project/logs"
exec > >(tee "$project/logs/transport-$target.log") 2>&1
printf 'origin=%s\nexpected=%s\n' "$url" "$revision"
git init --bare --quiet "$probe" && \
  timeout 180 env GIT_TERMINAL_PROMPT=0 git -C "$probe" fetch --no-tags --depth=1 "$url" "$revision" && \
  test "$(git -C "$probe" rev-parse FETCH_HEAD)" = "$revision" && \
  git -C "$probe" update-ref refs/heads/exact-source "$revision" && \
  git -C "$probe" show --no-patch --format='verified=%H%ntree=%T%nsubject=%s' "$revision"