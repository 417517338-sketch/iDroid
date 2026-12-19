#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""把官方 release 的资产与原生库并入本仓库编出的 APK。

targetSdk 30+ 的 APK 要求 resources.arsc 未压缩存储且 4 字节对齐（否则安装报 -124），
所以这里逐条目保留各自的压缩方式，只把 resources.arsc 与 AndroidManifest.xml 固定为
STORED，再交给 zipalign 对齐、apksigner 签名。
"""
import sys, zipfile

core_path, official_path, out_path = sys.argv[1], sys.argv[2], sys.argv[3]
ours_libs = {"libikernel.so", "libfwprep.so", "libidroidpanel.so", "libidroidrelay.so", "libgpuhost.so"}
ours_files = {"classes.dex", "resources.arsc", "AndroidManifest.xml"}
must_store = {"resources.arsc", "AndroidManifest.xml"}

core = zipfile.ZipFile(core_path)
official = zipfile.ZipFile(official_path)

plan = []
for i in official.infolist():
    n = i.filename
    if n.startswith("META-INF/") or n in ours_files or n.startswith("lib/") or n.startswith("res/"):
        continue
    plan.append((official, i))
for i in core.infolist():
    n = i.filename
    if n.startswith("META-INF/") or n.startswith("assets/") or n.startswith("lib/"):
        continue
    if n in ours_files or n.startswith("res/"):
        plan.append((core, i))
for i in core.infolist():
    if i.filename.startswith("lib/") and i.filename.split("/")[-1] in ours_libs:
        plan.append((core, i))
for i in official.infolist():
    n = i.filename
    if n.startswith("lib/") and n.split("/")[-1] not in ours_libs:
        plan.append((official, i))

out = zipfile.ZipFile(out_path, "w")
seen = set()
for src, i in plan:
    if i.filename in seen:
        raise SystemExit("duplicate entry: " + i.filename)
    seen.add(i.filename)
    zi = zipfile.ZipInfo(i.filename, date_time=i.date_time)
    zi.compress_type = zipfile.ZIP_STORED if i.filename in must_store else i.compress_type
    zi.external_attr = i.external_attr
    zi.create_system = i.create_system
    out.writestr(zi, src.read(i.filename), compress_type=zi.compress_type)
out.close()
print("packed", len(plan), "entries")
