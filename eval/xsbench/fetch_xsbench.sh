#!/usr/bin/env bash
# Phase 3.2: fetch XSBench at a pinned commit into eval/xsbench/work/xsbench
# (gitignored; the application is not vendored). Its openmp-threading
# directory is the expert OpenMP version P05 is compared against.
#
#   eval/xsbench/fetch_xsbench.sh [dest]
set -euo pipefail
cd "$(dirname "$0")"
DEST=${1:-work/xsbench}
URL=https://github.com/ANL-CESAR/XSBench
COMMIT=ba08e5221af6106252b866e50ea123c69d31a4e2
if [[ ! -d "$DEST/.git" ]]; then
  mkdir -p "$(dirname "$DEST")"
  git clone -q "$URL" "$DEST"
fi
git -C "$DEST" checkout -q "$COMMIT"
[[ "$(git -C "$DEST" rev-parse HEAD)" == "$COMMIT" ]] || { echo "wrong commit" >&2; exit 1; }
echo "$DEST at $COMMIT"
