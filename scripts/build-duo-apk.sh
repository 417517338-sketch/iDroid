#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# build-duo-apk.sh [OFFICIAL_APK] [OUT_APK]
#
# Builds the package for the iPhone Duo: the kernel, the app and the firmware's
# preparation, with the official release's assets and GPU libraries (taken from the
# official APK) merged in, then signed and checked.
#
# The kernel is compiled here: scripts/build-apk.sh only copies what is already in
# build/android, so a change to the kernel that is not compiled in leaves the package
# with the old kernel in it, and that shows up only on the phone.
#
# Needs: the Android SDK (build-tools, platform-37), the NDK at $ANDROID_NDK, Go 1.26+,
# python3 and a JDK (for keytool and apksigner).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

SDK=${ANDROID_HOME:-$HOME/dev/env/android-sdk}
NDK=${ANDROID_NDK:-$SDK/ndk/29.0.14206865}
BT=$(ls -d "$SDK"/build-tools/* | sort -V | tail -1)
OFFICIAL=${1:-}
OUT=${2:-build/apk/IDuo-v0.8.apk}
KS=${KEYSTORE:-$ROOT/build/debug.keystore}

command -v go >/dev/null || { echo "build-duo-apk.sh: needs Go 1.26+" >&2; exit 1; }

say() { printf '\n== %s\n' "$1"; }

say "the kernel"
CC=$NDK/toolchains/llvm/prebuilt/$(ls "$NDK/toolchains/llvm/prebuilt" | head -1)/bin/aarch64-linux-android29-clang++
mkdir -p build/android
"$CC" -std=c++20 -O2 -w -fno-exceptions -fno-rtti -fno-stack-protector -U_FORTIFY_SOURCE \
  -D_FORTIFY_SOURCE=0 -I kernel -static -o build/android/ikernel kernel/*.cpp kernel/entry.S

say "the firmware's preparation (fwprep)"
scripts/build-fwprep.sh android

say "the app"
scripts/build-apk.sh

if [ -n "$OFFICIAL" ]; then
  say "the official release's assets and GPU libraries"
  bash "$ROOT/tools/merge-duo-apk.sh" build/apk/idroid.apk "$OFFICIAL" "$OUT"
else
  say "no official APK given: the GPU's libraries and the guest's daemons are missing"
  OUT=build/apk/idroid.apk
fi

say "aligned and signed"
"$BT/zipalign" -f 4 "$OUT" "$OUT.aligned"
if [ ! -f "$KS" ]; then
  command -v keytool >/dev/null || { echo "build-duo-apk.sh: needs a JDK to make a key" >&2; exit 1; }
  keytool -genkeypair -keystore "$KS" -storepass android -keypass android -alias debug \
    -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=iDroid debug" >/dev/null 2>&1
fi
"$BT/apksigner" sign --ks "$KS" --ks-pass pass:android --key-pass pass:android \
  --out "$OUT.signed" "$OUT.aligned"
mv "$OUT.signed" "$OUT"

say "the package is checked against what it is supposed to carry"
bash "$ROOT/tools/selftest_apk.sh" "$OUT"
md5sum "$OUT"
echo "build-duo-apk.sh: $OUT"
