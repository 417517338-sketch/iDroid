#!/usr/bin/env bash
# b104: what the package must carry, checked before it is sent.
# The change: the host's wait for the GPU's completions answers at its limit on every path
# (a hundred milliseconds, not two seconds); the app gives the GPU's host the Duo's screen
# the guest is given, so the window and the published geometry are the same; the image
# table the dyld works with is written out once and not once per process; the guest's own
# doings are said in full, and the guest's state is said every period.
set -uo pipefail
W=${WORK:-/workspace/work}
R=${REPO:-$(cd "$(dirname "$0")/../.." && pwd)}
APK=${1:-$W/idroid/build/apk/IDuo-v0.8-b104.apk}
OFF=${OFFICIAL:-$W/gputest/clean.apk}
BT=$W/sdk/build-tools/37.0.0
OBJDUMP=$W/sdk/ndk/29.0.14206865/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-objdump
fail=0
ok()   { printf '  ok   %s\n' "$1"; }
bad()  { printf '  FAIL %s\n' "$1"; fail=1; }

echo "== the version"
v=$($BT/aapt2 dump badging "$APK" 2>/dev/null | head -1)
echo "  $v"
echo "$v" | grep -q "versionCode='253'" && ok 'version code 253' || bad 'version code'
echo "$v" | grep -q "versionName='0.9-74-gDUO'" && ok 'version name' || bad 'version name'

echo "== the signature (the same key as b72-b103)"
export PATH=$W/toolchain/zulu17.54.21-ca-jdk17.0.13-linux_x64/bin:$PATH
$BT/apksigner verify --print-certs "$APK" 2>&1 | grep -i 'SHA-256 digest' | head -1
$BT/apksigner verify "$APK" >/dev/null 2>&1 && ok 'the signature verifies' || bad 'the signature'

echo "== the GPU base is the official v0.11.0, the host is ours"
rm -rf /tmp/b104 && mkdir -p /tmp/b104
unzip -q -o "$APK" 'lib/arm64-v8a/libgpuhost.so' 'lib/arm64-v8a/libreims_vgpu.so' 'lib/arm64-v8a/libreims_vgpu_compile.so' 'lib/arm64-v8a/libikernel.so' 'lib/arm64-v8a/libfwprep.so' 'classes.dex' 'assets/gpu/*' -d /tmp/b104
rm -rf /tmp/off11 && mkdir -p /tmp/off11
unzip -q -o "$OFF" 'lib/arm64-v8a/libgpuhost.so' 'lib/arm64-v8a/libreims_vgpu.so' 'lib/arm64-v8a/libreims_vgpu_compile.so' 'assets/gpu/*' -d /tmp/off11
a=$(md5sum /tmp/b104/lib/arm64-v8a/libgpuhost.so | cut -d' ' -f1)
b=$(md5sum /tmp/off11/lib/arm64-v8a/libgpuhost.so | cut -d' ' -f1)
[ "$a" != "$b" ] && ok 'the host is not the official one' || bad 'the host is the official one'
c=$(md5sum /tmp/b104/lib/arm64-v8a/libreims_vgpu.so | cut -d' ' -f1)
d=$(md5sum /tmp/off11/lib/arm64-v8a/libreims_vgpu.so | cut -d' ' -f1)
[ "$c" = "$d" ] && ok 'the runtime library is the official v0.11.0 one' || bad 'the library differs'
e=$(md5sum /tmp/b104/assets/gpu/reims-graphics.bundle/reims-graphics | cut -d' ' -f1)
f=$(md5sum /tmp/off11/assets/gpu/reims-graphics.bundle/reims-graphics | cut -d' ' -f1)
[ "$e" = "$f" ] && ok 'the guest bundle is the official v0.11.0 one' || bad 'the bundle differs'
g=$(md5sum /tmp/b104/lib/arm64-v8a/libreims_vgpu_compile.so | cut -d' ' -f1)
h=$(md5sum /tmp/off11/lib/arm64-v8a/libreims_vgpu_compile.so | cut -d' ' -f1)
[ "$g" = "$h" ] && ok 'the compile helper is the official v0.11.0 one' || bad 'the compile helper differs'

echo "== b104: the wait for completions answers at its limit on every path"
grep -q 'constexpr int kWaitLimitMs = 100;' "$R/gpu/host/gpu-host.cpp" \
  && ok 'a wait for completions answers within a hundred milliseconds' || bad 'the limit is not there'
grep -q 'constexpr int kRingPollMs = 4;' "$R/gpu/host/gpu-host.cpp" \
  && ok 'the rings are looked at again every 4 ms' || bad 'the poll is not there'
grep -q 'const auto until = next_check < limit ? next_check : limit;' "$R/gpu/host/gpu-host.cpp" \
  && ok 'the path without a peer waits no longer than the limit' || bad 'the path without a peer has no limit'
grep -q 'if (std::chrono::steady_clock::now() >= limit) break;' "$R/gpu/host/gpu-host.cpp" \
  && ok 'the wait ends at the limit' || bad 'the wait does not end at the limit'
for s in "the peer watcher does not run: every wait for completions answers at its limit" \
         "a wait for completions held %lld ms (%s): the count was %llu, now %llu"; do
  n=$(strings /tmp/b104/lib/arm64-v8a/libgpuhost.so | grep -cF -e "$s" || true)
  if [ "$n" -gt 0 ]; then ok "the host has: $s"; else bad "the host lacks: $s"; fi
done

echo "== b104: the kernel says the guest's own doings, and its state"
for s in "ikernel: the guest has %d processes, %llu traps, and the host's memory is at %d%%" \
         "ikernel: terminate_with_payload: pid %d ends pid %d: %s" \
         "ikernel: open %s (the %u)" \
         "ikernel: the image table in the cache, the first words:" \
         "ikernel: the sampler took %llu samples of the guest"; do
  n=$(strings /tmp/b104/lib/arm64-v8a/libikernel.so | grep -cF -e "$s" || true)
  if [ "$n" -gt 0 ]; then ok "the kernel has: $s"; else bad "the kernel lacks: $s"; fi
done
grep -q 'proc::claim_image_table_written()' "$R/kernel/loader.cpp" \
  && ok 'the image table is written out once' || bad 'the image table is written out every time'
grep -q 'std::atomic<uint32_t> image_table_written;' "$R/kernel/proc.cpp" \
  && ok 'the flag is in the shared arena' || bad 'the flag is not shared'

echo "== b104: the window the host draws into is the geometry the kernel publishes"
grep -q 'device == Device.DUO && duoPanel != null' "$R/app/src/dev/idroid/panel/Gpu.java" \
  && ok 'the screen of the Duo that the guest is given is the window' || bad 'the window is not the guest screen'
grep -q 'Gpu.start(c, home, display, camera, duoPanel)' "$R/app/src/dev/idroid/panel/Kernel.java" \
  && ok 'the app passes that screen to the host' || bad 'the screen is not passed'
grep -q 'DUO_OUTER = {1398, 2034, 460}' "$R/app/src/dev/idroid/panel/Device.java" \
  && ok 'the outer screen of the Duo is 1398 x 2034 at 460' || bad 'the outer screen is not there'

echo "== b98-b103: what the earlier rounds said is still there"
for s in "hid: the queue of the service %d: %llu reports, %llu notices, %llu lost; the guest has read %u of %u bytes" \
         "ikernel: the display: the method %u is answered with zeros" \
         "frames: swap %u waits for %llu to reach %llu: %s" \
         "ikernel: the display: the guest says its display type is %u" \
         "ikernel: the display: the guest says its clamshell state is %u"; do
  n=$(strings /tmp/b104/lib/arm64-v8a/libikernel.so | grep -cF -e "$s" || true)
  if [ "$n" -gt 0 ]; then ok "the kernel has: $s"; else bad "the kernel lacks: $s"; fi
done
grep -q 'kOptDisplayIntegrated | (mac ? kOptCollection : 0)' "$R/kernel/iokit.cpp" \
  && ok 'the hand is a collection for a Mac only, as upstream does it' || bad 'the collection bit is for every guest still'

echo "== the host still asks for the plain buffer (our fix for the Mali)"
$OBJDUMP -d /tmp/b104/lib/arm64-v8a/libgpuhost.so > /tmp/b104.dis
n103=$(grep -cE 'mov[[:space:]]+w[0-9]+, #0x103' /tmp/b104.dis || true)
n303=$(grep -cE 'mov[[:space:]]+w[0-9]+, #0x303' /tmp/b104.dis || true)
[ "$n103" -gt 0 ] && ok "the host has the usage 0x103 ($n103 place(s))" || bad 'the host lacks 0x103'
[ "$n303" -eq 0 ] && ok 'the old usage 0x303 is gone' || bad "the old usage 0x303 is still there ($n303)"

echo "== our own pieces are ours"
unzip -l "$APK" | grep -qE 'lib/arm64-v8a/libikernel.so' && ok 'the kernel' || bad 'the kernel'
unzip -l "$APK" | grep -qE 'lib/arm64-v8a/libfwprep.so' && ok 'fwprep' || bad 'fwprep'
unzip -l "$APK" | grep -qE 'lib/arm64-v8a/libidroidpanel.so' && ok 'the panel' || bad 'the panel'
unzip -l "$APK" | grep -qE 'lib/arm64-v8a/libvulkan_panfrost.so' && ok 'PanVK' || bad 'PanVK'

echo "== the modes the kernel publishes and the ones the macOS path publishes are the same"
python3 "$R/tools/check_modes.py" >/dev/null && ok 'the modes are the same shape' || bad 'the modes differ'

[ $fail -eq 0 ] && echo '== all ok' || echo '== something failed'
exit $fail
