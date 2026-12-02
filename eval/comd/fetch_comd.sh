#!/usr/bin/env bash
# Phase 3.2: fetch CoMD at a pinned commit into eval/comd/work/comd
# (gitignored; the application is not vendored). Its src-openmp directory is
# the expert OpenMP version P05 is compared against.
#
#   eval/comd/fetch_comd.sh [dest]
set -euo pipefail
cd "$(dirname "$0")"
DEST=${1:-work/comd}
URL=https://github.com/ECP-copa/CoMD
COMMIT=3d48396b77ca8caa3124bc2391f9139c3ffb556c
if [[ ! -d "$DEST/.git" ]]; then
  mkdir -p "$(dirname "$DEST")"
  git clone -q "$URL" "$DEST"
fi
git -C "$DEST" checkout -q "$COMMIT"
[[ "$(git -C "$DEST" rev-parse HEAD)" == "$COMMIT" ]] || { echo "wrong commit" >&2; exit 1; }
echo "$DEST at $COMMIT"
