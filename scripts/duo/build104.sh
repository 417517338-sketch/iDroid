#!/usr/bin/env bash
# b104: the guest's wait for the GPU's completions is not held for seconds, the window the
# GPU's host draws into is the geometry the kernel publishes, and the kernel says what the
# guest is doing while it does it.
# The change: the host's wait for completions answered at its limit (a hundred
# milliseconds) on every path, not only on the one where the peer raises the ring's
# vector; the app gives the GPU's host the Duo's screen the guest is given, so the window
# and the published geometry are one and the same; the image table the dyld works with is
# written out once and not once per process; the guest's own doings (the cache's search,
# the processes it ends) are said in full and the guest's state is said every period.
# The GPU base is upstream v0.11.0, as in b102 and b103: the runtime library, the compile
# helper and the guest Metal bundle come from its release, and the host is rebuilt against
# its headers. The kernel and the host source are ours.
#
# Needs the runtime working copy and the official release: scripts/duo/gpu-base-11.sh.
set -euo pipefail
W=${WORK:-/workspace/work}
R=${REPO:-$(cd "$(dirname "$0")/../.." && pwd)}
export ANDROID_HOME=${ANDROID_HOME:-$W/sdk}
export ANDROID_NDK=${ANDROID_NDK:-$W/sdk/ndk/29.0.14206865}
export PATH="$ANDROID_HOME/build-tools/37.0.0:$W/toolchain/go/bin:$W/toolchain/zulu17.54.21-ca-jdk17.0.13-linux_x64/bin:$PATH"
export GOPROXY=https://goproxy.cn,direct GOPATH=$W/gopath GOCACHE=$W/gocache GOFLAGS=-mod=mod
export KEYSTORE=${KEYSTORE:-$W/restore/debug.keystore}
export IDROID_GPU_SRC=${IDROID_GPU_SRC:-$W/gputest/src11}
export VERSION_NAME=${VERSION_NAME:-0.9-74-gDUO} VERSION_CODE=${VERSION_CODE:-253}

OFFICIAL=${OFFICIAL:-$W/gputest/clean.apk}
[ -f "$OFFICIAL" ] || { echo "no official APK at $OFFICIAL" >&2; exit 1; }
unzip -t "$OFFICIAL" >/dev/null 2>&1 || { echo "the official APK at $OFFICIAL is not a whole zip" >&2; exit 1; }

echo "== the official v0.11.0 release's GPU library and its compile helper"
rm -rf "$W/gputest/v11x" && mkdir -p "$W/gputest/v11x"
unzip -q -o "$OFFICIAL" 'lib/arm64-v8a/libreims_vgpu.so' 'lib/arm64-v8a/libreims_vgpu_compile.so' 'assets/gpu/*' \
  -d "$W/gputest/v11x"
mkdir -p "$R/build/gpu/dist/lib" "$R/build/gpu/dist/bin"
cp "$W/gputest/v11x/lib/arm64-v8a/libreims_vgpu.so" "$R/build/gpu/dist/lib/"
cp "$W/gputest/v11x/lib/arm64-v8a/libreims_vgpu_compile.so" "$R/build/gpu/dist/bin/reims-vgpu-compile"
ls -l "$R/build/gpu/dist/lib" "$R/build/gpu/dist/bin"

echo "== the headers (reims-vgpu, pinned, with this tree's patch series)"
RVG=$IDROID_GPU_SRC/reims-vgpu
[ -d "$RVG" ] || { echo "no reims-vgpu working copy at $RVG" >&2; exit 1; }
rm -rf "$R/build/gpu/dist/include" && mkdir -p "$R/build/gpu/dist/include/kext"
cp "$RVG/crates/reims-vgpu-c/include/reims_vgpu.h" "$R/build/gpu/dist/include/"
cp "$RVG/crates/reims-vgpu-graphics/include/"*.h "$R/build/gpu/dist/include/"
cp "$RVG/guest/kext/src/"*.hpp "$R/build/gpu/dist/include/kext/"

echo "== the GPU's host (ours, against the new headers)"
cd "$R" && bash scripts/build-gpu.sh host
ls -l build/gpu/host/bin/gpu-host

echo "== the package"
cd "$R" && bash scripts/build-duo-apk.sh "$OFFICIAL" build/apk/IDuo-v0.8-b104.apk

echo "== what is in it"
unzip -l build/apk/IDuo-v0.8-b104.apk | grep -E 'libgpuhost|libreims_vgpu|libikernel|libidroidpanel|assets/gpu|libvulkan'
md5sum build/apk/IDuo-v0.8-b104.apk
