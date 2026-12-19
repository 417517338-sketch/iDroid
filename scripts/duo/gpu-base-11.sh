#!/usr/bin/env bash
# The GPU base of b102: upstream v0.11.0.
#
#   - the runtime library, its compile helper and the guest Metal bundle come from the official
#     v0.11.0 release (they need the iOS SDK and the GPU sources, which this tree does not carry);
#   - the headers the host is built against come from reims-vgpu at the commit gpu/sources.lock
#     names, with this tree's patch series on top (the one under gpu/patches/reims-vgpu);
#   - the host (gpu/host) and the kernel are ours.
#
# What this script does: it makes the reims-vgpu working copy the headers come from, and it
# fetches the official release and checks that it is a whole file (a mirror that does not honour
# a range request can splice two halves of it together, and the result is a zip whose
# resources.arsc does not check out).
#
# Usage: gpu-base-11.sh [WORKDIR]
#   WORKDIR defaults to $IDROID_GPU_SRC (gpu/env.sh), then to work/src.
set -euo pipefail
REPO=$(cd "$(dirname "$0")/../.." && pwd)
WORK=${1:-${IDROID_GPU_SRC:-$REPO/work/src}}

PIN=$(awk '$1 == "reims-vgpu" { print $3 }' "$REPO/gpu/sources.lock")
[ -n "$PIN" ] || { echo "gpu-base-11.sh: gpu/sources.lock names no reims-vgpu" >&2; exit 1; }
URL=https://github.com/steelbrain/reims-vgpu
RVG=$WORK/reims-vgpu

echo "== the reims-vgpu working copy ($PIN)"
if [ ! -d "$RVG/.git" ]; then
  mkdir -p "$WORK"
  git clone --quiet "$URL" "$RVG"
fi
git -C "$RVG" checkout --quiet "$PIN"

echo "== the mechanical first step of the port, then the patch series"
if [ ! -x "$REPO/gpu/patches/reims-vgpu/prepare.sh" ]; then
  echo "gpu-base-11.sh: gpu/patches/reims-vgpu/prepare.sh is not there" >&2; exit 1;
fi
( cd "$RVG" && bash "$REPO/gpu/patches/reims-vgpu/prepare.sh" >/dev/null \
  && git add -A && git -c user.name=iDroid -c user.email=idroid@localhost commit -q -m "the mechanical first step of the port" )
export GIT_COMMITTER_NAME=iDroid GIT_COMMITTER_EMAIL=idroid@localhost
export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
( cd "$RVG" && while IFS= read -r p; do
    [ -z "$p" ] && continue; case "$p" in \#*) continue;; esac
    git am --quiet "$REPO/gpu/patches/reims-vgpu/$p" || { echo "gpu-base-11.sh: the patch $p did not apply" >&2; exit 1; }
  done < "$REPO/gpu/patches/reims-vgpu/series" )
git -C "$RVG" log --oneline -1

echo "== the official v0.11.0 release"
APK=${OFFICIAL:-$WORK/iDroid-v0.11.0.apk}
if [ ! -f "$APK" ]; then
  echo "gpu-base-11.sh: the official release is not at $APK" >&2
  echo "  https://github.com/tiann/iDroid/releases/download/v0.11.0/iDroid-v0.11.0.apk (37,173,448 bytes)" >&2
  exit 1
fi
unzip -t "$APK" >/dev/null 2>&1 || { echo "gpu-base-11.sh: $APK is not a whole zip" >&2; exit 1; }
ls -l "$APK"

echo "== the headers are at $RVG"
echo "   crates/reims-vgpu-c/include/reims_vgpu.h"
echo "   crates/reims-vgpu-graphics/include/"
echo "   guest/kext/src/*.hpp"