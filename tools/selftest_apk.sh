#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# selftest_apk.sh APK [build-tools 目录]
#
# Checks that the package really carries what the build was supposed to put in it.
# A change that is compiled but not in the package (a name spelled differently, a
# library left out) is invisible until it is on the phone, and by then it has cost a
# round trip; this says so here instead.
set -e
APK=${1:?用法: selftest_apk.sh <apk> [build-tools 目录]}
BT=${2:-${ANDROID_HOME:-$HOME/dev/env/android-sdk}/build-tools}
BT=$(ls -d "$BT"/* 2>/dev/null | sort -V | tail -1)
[ -f "$APK" ] || { echo "找不到 $APK" >&2; exit 1; }
fail=0
say() { printf '%-56s %s\n' "$1" "$2"; }

python3 - "$APK" << 'EOF'
import sys, zipfile
z = zipfile.ZipFile(sys.argv[1])
names = z.namelist()
fail = 0

def check(label, ok, detail=""):
    global fail
    print(f"{label:56s} {'OK' if ok else 'FAIL ' + detail}")
    if not ok:
        fail += 1

for n in ("resources.arsc", "AndroidManifest.xml"):
    i = z.getinfo(n)
    check(f"{n} 必须是未压缩存储（否则安装报 -124）", i.compress_type == 0, f"method={i.compress_type}")

dex = z.read("classes.dex")
check("classes.dex 含 Duo 机型", b"iPhone19,4" in dex)

fw = z.read("lib/arm64-v8a/libfwprep.so")
check("libfwprep.so 含 Duo 固件表", all(x in fw for x in (b"iPhone19,4", b"141-28898-100.dmg.aea", b"DeviceTree.v68ap.im4p")))
check("libfwprep.so 带 APFS 补丁", b"with iDroid's patch" in fw)
check("libfwprep.so 保留内核的完整输出（fwprep 侧）", b"the kernel's words" in fw)

ik = z.read("lib/arm64-v8a/libikernel.so")
check("libikernel.so 崩溃时导出镜像段", b"dyld-%s.bin" in ik)
check("libikernel.so 崩溃时导出缓存头", b"cache-header.bin" in ik)
check("libikernel.so 崩溃时导出镜像数组", b"cache-images.bin" in ik)
check("libikernel.so 崩溃时导出缓存路径表", b"cache-paths.bin" in ik)
check("libikernel.so 崩溃时打印全局槽", b"global @%#llx" in ik)
check("libikernel.so 记下 guest 打开缓存的尝试", b"open %s: failed" in ik)
check("libikernel.so 记下共享区映射请求", b"shared_region_map_and_slide_2_np: a0=" in ik)
check("libikernel.so 记下共享区查询", b"shared_region_check_np(%#llx" in ik)
check("libikernel.so 记下 dyld 登记镜像表", b"set_dyld_images(" in ik)
check("libikernel.so 盯着 dyld 的路径", b"dyld's path" in ik)
check("libikernel.so 崩溃时导出磁盘 dyld 的文件", b"dyld-disk-file.bin" in ik)
check("libikernel.so 崩溃时导出磁盘 dyld 的段", b"dyld-disk-%s.bin" in ik)
check("libikernel.so 记下崩溃前那次调用", b"the call before the fault" in ik)
check("libikernel.so 记下磁盘 dyld 的位置", b"the dyld on the disk" in ik)
check("libikernel.so 把访客的话落进文件", b"dyld-guest-out.bin" in ik)
check("libikernel.so 看访客的时钟页", b"the guest's continuous time page" in ik)
check("libikernel.so 映射访客的连续时间页", b"the guest's continuous time page at" in ik)
check("libikernel.so 看门狗会说访客安静了", b"the guest has been quiet" in ik)
check("libikernel.so 认得上一轮留在文件里的 brk", b"a break left in the guest's file" in ik)
check("libikernel.so 给访客的快路径打点", b"the guest's fast call" in ik)
check("libikernel.so 看共享缓存的尾调用有没有被改坏", b"returns are followed by a branch" in ik)
check("libikernel.so 说得出旧 fwprep 准备的缓存", b"THE CACHE WAS PREPARED BY AN OLD fwprep" in ik)
check("libikernel.so 采样访客在哪里", b"the sampler took" in ik)
check("libikernel.so 记下分配器的状态", b"the dyld's pool" in ik)

check("app 按前缀收集镜像段", b"dyld-" in dex)
check("app 收集缓存头", b"cache-header.bin" in dex)
check("app 收集镜像数组", b"cache-images.bin" in dex)
check("app 收集缓存路径表", b"cache-paths.bin" in dex)

libs = sorted(n for n in names if n.startswith("lib/"))
print(f"{'原生库':56s} {len(libs)} 个: " + ", ".join(n.split("/")[-1] for n in libs))
missing = [n for n in ("lib/arm64-v8a/libikernel.so", "lib/arm64-v8a/libfwprep.so",
                     "lib/arm64-v8a/libidroidpanel.so", "lib/arm64-v8a/libidroidrelay.so") if n not in names]
check("我们自己的四个库都在包里", not missing, ", ".join(missing))
sys.exit(fail)
EOF

if [ -x "$BT/zipalign" ]; then
  "$BT/zipalign" -c 4 "$APK" && say "zipalign -c 4" "OK" || { say "zipalign 对齐" "FAIL"; fail=1; }
fi
if [ -x "$BT/apksigner" ] && { command -v java >/dev/null || [ -n "${JAVA_HOME:-}" ]; }; then
  "$BT/apksigner" verify "$APK" >/dev/null 2>&1 && say "apksigner verify" "OK" || { say "apksigner 签名校验" "FAIL"; fail=1; }
fi
[ $fail -eq 0 ] && echo "自检通过" || echo "自检未过"
exit $fail
