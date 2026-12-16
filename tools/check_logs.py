#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""check_logs.py ZIP_OR_DIR

Says what a log package from the phone does and does not carry, before anyone reads it.
A package that is missing the parts the crash report was supposed to leave behind is
worth knowing about at once: the round trip costs the user two minutes of firmware
installing, so a package that cannot answer the question is spent for nothing.
"""
import os
import re
import sys
import zipfile

WANTED_TEXT = {
    "崩溃行": r"ikernel: guest .*pc 0x[0-9a-f]+ lr 0x[0-9a-f]+ sp 0x[0-9a-f]+ fault 0x[0-9a-f]+",
    "寄存器 x0-x30": r"\n\s+x0\s+[0-9a-f]{16}\s+x1\s+[0-9a-f]{16}",
    "pc 附近的指令": r"insns @0x[0-9a-f]+:",
    "全局槽": r"global @0x[0-9a-f]+:",
    "指针指向的内存": r"\[x\d+\s+0x[0-9a-f]+\]:",
    "出错的镜像": r"dyld-[A-Z_]+\.bin:",
    "缓存头": r"cache-header\.bin:",
}


def main():
    path = sys.argv[1]
    tmp = None
    if os.path.isfile(path) and path.endswith(".zip"):
        tmp = path + ".unpacked"
        with zipfile.ZipFile(path) as z:
            z.extractall(tmp)
        path = tmp

    print("== 包里有什么")
    for name in sorted(os.listdir(path)):
        p = os.path.join(path, name)
        if os.path.isfile(p):
            print(f"  {os.path.getsize(p):>10,} {name}")

    device = ""
    dp = os.path.join(path, "device.txt")
    if os.path.isfile(dp):
        device = open(dp, encoding="utf-8", errors="replace").read()
        m = re.search(r"- iDroid: (\S+)", device)
        print(f"\n== 版本: {m.group(1) if m else '?'}")

    print("\n== 崩溃转储里该有的东西")
    missing = 0
    text = ""
    for name in ("fwprep.log", "ikernel.log"):
        p = os.path.join(path, name)
        if os.path.isfile(p):
            text += open(p, encoding="utf-8", errors="replace").read()
    for label, pattern in WANTED_TEXT.items():
        ok = re.search(pattern, text) is not None
        print(f"  {label:16s} {'OK' if ok else '缺失'}")
        if not ok:
            missing += 1

    print("\n== 导出的镜像")
    for name in sorted(os.listdir(path)):
        if name.startswith("dyld-") or name == "cache-header.bin":
            print(f"  {os.path.getsize(os.path.join(path, name)):>10,} {name}")
    images = [n for n in os.listdir(path) if n.startswith("dyld-")]
    if not images:
        print("  （没有镜像文件：内核没有导出，或 app 没把它们打包）")
        missing += 1

    print()
    print("这份包能回答问题" if missing == 0 else f"这份包缺 {missing} 处，需要再要一次")
    return 0 if missing == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
