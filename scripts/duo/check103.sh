#!/usr/bin/env bash
# b103: what the package must carry, checked before it is sent.
# The change: the touch's hand is a Mac's collection again (as upstream does it), the
# display keeps what the guest says about itself (88 the display type, 89 the clamshell
# state), and the app gives the guest the Duo's screen that the host shows it on.
# The change: the GPU base is upstream v0.11.0 -- its runtime library, its compile helper and
# the guest Metal bundle come from its release, and the host is rebuilt against its headers
# (reims-vgpu at 35ae0d81 with upstream v0.11's patch series). The kernel and the host source
# are ours (b101): the line protocol did not change (all 357 wire structures keep their size),
# the kext features the kernel offers are the same, and the present's wait field is optional.
set -uo pipefail
W=${WORK:-/workspace/work}
R=${REPO:-$(cd "$(dirname "$0")/../.." && pwd)}
APK=${1:-$W/idroid/build/apk/IDuo-v0.8-b103.apk}
OFF=${OFFICIAL:-$W/gputest/clean.apk}
BT=$W/sdk/build-tools/37.0.0
OBJDUMP=$W/sdk/ndk/29.0.14206865/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-objdump
fail=0
ok()   { printf '  ok   %s\n' "$1"; }
bad()  { printf '  FAIL %s\n' "$1"; fail=1; }

echo "== the version"
v=$($BT/aapt2 dump badging "$APK" 2>/dev/null | head -1)
echo "  $v"
echo "$v" | grep -q "versionCode='252'" && ok 'version code 252' || bad 'version code'
echo "$v" | grep -q "versionName='0.9-73-gDUO'" && ok 'version name' || bad 'version name'

echo "== the signature (the same key as b72-b101)"
export PATH=$W/toolchain/zulu17.54.21-ca-jdk17.0.13-linux_x64/bin:$PATH
$BT/apksigner verify --print-certs "$APK" 2>&1 | grep -i 'SHA-256 digest' | head -1
$BT/apksigner verify "$APK" >/dev/null 2>&1 && ok 'the signature verifies' || bad 'the signature'

echo "== the GPU base is the official v0.11.0, the host is ours"
rm -rf /tmp/b103 && mkdir -p /tmp/b103
unzip -q -o "$APK" 'lib/arm64-v8a/libgpuhost.so' 'lib/arm64-v8a/libreims_vgpu.so' 'lib/arm64-v8a/libreims_vgpu_compile.so' 'lib/arm64-v8a/libikernel.so' 'lib/arm64-v8a/libfwprep.so' 'classes.dex' 'assets/gpu/*' -d /tmp/b103
rm -rf /tmp/off11 && mkdir -p /tmp/off11
unzip -q -o "$OFF" 'lib/arm64-v8a/libgpuhost.so' 'lib/arm64-v8a/libreims_vgpu.so' 'lib/arm64-v8a/libreims_vgpu_compile.so' 'assets/gpu/*' -d /tmp/off11
a=$(md5sum /tmp/b103/lib/arm64-v8a/libgpuhost.so | cut -d' ' -f1)
b=$(md5sum /tmp/off11/lib/arm64-v8a/libgpuhost.so | cut -d' ' -f1)
[ "$a" != "$b" ] && ok 'the host is not the official one' || bad 'the host is the official one'
c=$(md5sum /tmp/b103/lib/arm64-v8a/libreims_vgpu.so | cut -d' ' -f1)
d=$(md5sum /tmp/off11/lib/arm64-v8a/libreims_vgpu.so | cut -d' ' -f1)
[ "$c" = "$d" ] && ok 'the runtime library is the official v0.11.0 one' || bad 'the library differs'
e=$(md5sum /tmp/b103/assets/gpu/reims-graphics.bundle/reims-graphics | cut -d' ' -f1)
f=$(md5sum /tmp/off11/assets/gpu/reims-graphics.bundle/reims-graphics | cut -d' ' -f1)
[ "$e" = "$f" ] && ok 'the guest bundle is the official v0.11.0 one' || bad 'the bundle differs'
g=$(md5sum /tmp/b103/lib/arm64-v8a/libreims_vgpu_compile.so | cut -d' ' -f1)
h=$(md5sum /tmp/off11/lib/arm64-v8a/libreims_vgpu_compile.so | cut -d' ' -f1)
[ "$g" = "$h" ] && ok 'the compile helper is the official v0.11.0 one' || bad 'the compile helper differs'
old=$(md5sum $W/gputest/v09x/lib/arm64-v8a/libreims_vgpu.so 2>/dev/null | cut -d' ' -f1)
[ "$c" != "$old" ] && ok 'the library is not the v0.9 one any more' || bad 'the library is still the v0.9 one'

echo "== the headers the host was built against are the new ones"
grep -q 'RgfxPresentSurfaceWait' "$R/build/gpu/dist/include/reims_graphics_wire.h" \
  && ok 'the new wire header (it has the wait of a present)' || bad 'the wire header is the old one'
grep -q '#define RVG_WINDOW_RATIO_STEP_MAX 256' "$R/build/gpu/dist/include/reims_vgpu.h" \
  && ok 'the new library header' || bad 'the library header is the old one'

echo "== the host still asks for the plain buffer (our fix for the Mali)"
$OBJDUMP -d /tmp/b103/lib/arm64-v8a/libgpuhost.so > /tmp/b103.dis
n103=$(grep -cE 'mov[[:space:]]+w[0-9]+, #0x103' /tmp/b103.dis || true)
n303=$(grep -cE 'mov[[:space:]]+w[0-9]+, #0x303' /tmp/b103.dis || true)
[ "$n103" -gt 0 ] && ok "the host has the usage 0x103 ($n103 place(s))" || bad 'the host lacks 0x103'
[ "$n303" -eq 0 ] && ok 'the old usage 0x303 is gone' || bad "the old usage 0x303 is still there ($n303)"

echo "== b98-b101: the host watches the rings and the buffers that do not complete"
for s in "a wait for completions held %lld ms (%s): the count was %llu, now %llu" "a queue's ring took a record (%s): the count is %llu" "the device raised %llu vector(s), %llu of them not the control's" "the command buffer %llu has waited %llu ms and has not completed"; do
  n=$(strings /tmp/b103/lib/arm64-v8a/libgpuhost.so | grep -cF -e "$s" || true)
  if [ "$n" -gt 0 ]; then ok "the host has: $s"; else bad "the host lacks: $s"; fi
done
for s in "the runtime's log: %s" "the pace of %s: %llu completions (the last %llu ms ago), %llu publishes (the last %llu ms ago)" "the completion ring's records lapped the read: %llu bytes are gone; the read goes on"; do
  n=$(strings /tmp/b103/lib/arm64-v8a/libgpuhost.so | grep -cF -e "$s" || true)
  if [ "$n" -gt 0 ]; then ok "the host has: $s"; else bad "the host lacks: $s"; fi
done
grep -q 'constexpr int kRingPollMs = 4;' "$R/gpu/host/gpu-host.cpp" \
  && ok 'the rings are looked at again every 4 ms' || bad 'the poll is not there'
grep -q 'constexpr int kWaitLimitMs = 1000;' "$R/gpu/host/gpu-host.cpp" \
  && ok 'a wait for completions answers within a second' || bad 'the limit is not there'

echo "== b101: the kernel counts the touch queue and marks the hand a collection"
for s in "hid: the queue of the service %d: %llu reports, %llu notices, %llu lost; the guest has read %u of %u bytes" "ikernel: the display: the method %u is answered with zeros" "frames: swap %u waits for %llu to reach %llu: %s"; do
  n=$(strings /tmp/b103/lib/arm64-v8a/libikernel.so | grep -cF -e "$s" || true)
  if [ "$n" -gt 0 ]; then ok "the kernel has: $s"; else bad "the kernel lacks: $s"; fi
done
grep -q 'constexpr uint64_t kRetireDelayMs = 16;' "$R/kernel/iokit.cpp" \
  && ok 'the frame is retired 16 ms after it was shown' || bad 'the retire delay is not there'

echo "== b103: the hand is a Mac's collection again, and the display keeps what the guest says"
for s in "hid: the guest opened the service %d (%s): usage page %u, usage %u" \
         "hid: the touches go to the service %d (%s), which the guest opened" \
         "ikernel: the display: the guest says its display type is %u" \
         "ikernel: the display: the guest says its clamshell state is %u"; do
  n=$(strings /tmp/b103/lib/arm64-v8a/libikernel.so | grep -cF -e "$s" || true)
  if [ "$n" -gt 0 ]; then ok "the kernel has: $s"; else bad "the kernel lacks: $s"; fi
done
grep -q 'kOptDisplayIntegrated | (mac ? kOptCollection : 0)' "$R/kernel/iokit.cpp" \
  && ok 'the hand is a collection for a Mac only, as upstream does it' || bad 'the collection bit is for every guest still'
grep -q 'selector == 88' "$R/kernel/iokit.cpp" \
  && ok 'the display type the guest says is kept' || bad 'the display type is not kept'
grep -q 'selector == 89' "$R/kernel/iokit.cpp" \
  && ok 'the clamshell state the guest says is kept' || bad 'the clamshell state is not kept'

echo "== b103: the app gives the guest the Duo's screen that the host shows"
for s in "DUO_INNER" "DUO_OUTER" "duoPanelSpec" "duoPanelChanged" "restartGuest"; do
  n=$(unzip -p "$APK" classes.dex 2>/dev/null | strings | grep -cF -e "$s" || true)
  if [ "$n" -gt 0 ]; then ok "the app has: $s"; else bad "the app lacks: $s"; fi
done
grep -q 'DUO_OUTER = {1398, 2034, 460}' "$R/app/src/dev/idroid/panel/Device.java" \
  && ok 'the outer screen of the Duo is 1398 x 2034 at 460' || bad 'the outer screen is not there'

echo "== our own pieces are ours"
unzip -l "$APK" | grep -qE 'lib/arm64-v8a/libikernel.so' && ok 'the kernel' || bad 'the kernel'
unzip -l "$APK" | grep -qE 'lib/arm64-v8a/libfwprep.so' && ok 'fwprep' || bad 'fwprep'
unzip -l "$APK" | grep -qE 'lib/arm64-v8a/libidroidpanel.so' && ok 'the panel' || bad 'the panel'

echo "== the modes the kernel publishes and the ones the macOS path publishes are the same"
python3 "$R/tools/check_modes.py" >/dev/null && ok 'the modes are the same shape' || bad 'the modes differ'

echo "== the PanVK the official release carries is in the package"
unzip -l "$APK" | grep -qE 'lib/arm64-v8a/libvulkan_panfrost.so' && ok 'PanVK' || bad 'PanVK'

[ $fail -eq 0 ] && echo '== all ok' || echo '== something failed'
exit $fail