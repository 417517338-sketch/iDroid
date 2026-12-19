#!/usr/bin/env bash
# merge-duo-apk.sh CORE_APK OFFICIAL_APK [OUT_APK]
#
# Puts the official release's assets (the guest daemons, the audio driver, the GPU's
# Metal bundle) and its GPU libraries into the APK built from this tree, and signs it
# again. Those parts need the iOS SDK and the GPU sources, which this tree does not
# carry; the official release has them built.
#
# Needs the Android SDK's build-tools (zipalign, apksigner) and a JDK (keytool), or
# apksigner's own key store.
set -euo pipefail
CORE=${1:?the APK built from this tree}
OFFICIAL=${2:?the APK of the official release}
OUT=${3:-$(basename "$CORE" .apk)-full.apk}
BT=${ANDROID_HOME:-$HOME/dev/env/android-sdk}/build-tools
BT=$(ls -d "$BT"/* | sort -V | tail -1)
KS=${KEYSTORE:-$(dirname "$CORE")/debug.keystore}
[ -f "$CORE" ] || { echo "merge-duo-apk.sh: $CORE not found" >&2; exit 1; }
[ -f "$OFFICIAL" ] || { echo "merge-duo-apk.sh: $OFFICIAL not found" >&2; exit 1; }

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/core" "$WORK/official"

echo "== the official release's assets and GPU libraries"
python3 - "$OFFICIAL" "$WORK/official" << 'EOF'
import os, sys, zipfile
z = zipfile.ZipFile(sys.argv[1])
out = sys.argv[2]
# What this tree builds itself: the kernel, the firmware's preparation and the panel's
# two pieces. The rest (the GPU's host, its library, the Vulkan driver and its hooks)
# comes from the official release.
ours = ("libikernel.so", "libfwprep.so", "libidroidpanel.so", "libidroidrelay.so", "libgpuhost.so")
n = 0
for name in z.namelist():
    if name.endswith("/"):
        continue
    if name.startswith("assets/"):
        z.extract(name, out)
        n += 1
    elif name.startswith("lib/arm64-v8a/") and name.split("/")[-1] not in ours:
        z.extract(name, out)
        n += 1
print("took", n, "entries")
EOF

echo "== into the built APK"
# The packer keeps each entry's own compression and leaves resources.arsc stored:
# a targetSdk 30+ APK whose resources.arsc is compressed is refused with -124.
python3 "$(dirname "$0")/merge-pkg.py" "$CORE" "$OFFICIAL" "$WORK/merged.apk"

echo "== aligned and signed"
"$BT/zipalign" -f 4 "$WORK/merged.apk" "$WORK/aligned.apk"
if [ ! -f "$KS" ]; then
  command -v keytool >/dev/null || { echo "merge-duo-apk.sh: needs keytool (a JDK) to make a key" >&2; exit 1; }
  keytool -genkeypair -keystore "$KS" -storepass android -keypass android -alias debug \
    -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=iDroid debug" >/dev/null 2>&1
fi
"$BT/apksigner" sign --ks "$KS" --ks-pass pass:android --key-pass pass:android \
  --out "$OUT" "$WORK/aligned.apk"
"$BT/apksigner" verify --print-certs "$OUT" | head -3
ls -l "$OUT"
echo "merge-duo-apk.sh: $OUT"
