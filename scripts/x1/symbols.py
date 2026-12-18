#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""symbols.py — 把访客地址说成名字。

磁盘上那个 dyld（/usr/lib/dyld）带**完整的符号表**（4686 个符号），所以日志里的任何一个
地址都能定名：崩溃点、它调用的东西、寄存器里那几个指针、数据段里的全局变量。

用法：
  scripts/x1/symbols.py <dyld-disk-file.bin> 0x10400e8cc 0x10404aaa4 0x1040c8100
  scripts/x1/symbols.py <file> --at 0x1040c8100 --section   连所属的段/节一起说
"""
import argparse
import struct
import sys


class Syms:
    def __init__(self, path):
        self.data = open(path, "rb").read()
        self.syms = []
        self.segments = []
        self.sections = []
        self._parse()

    def _parse(self):
        d = self.data
        magic, cputype, cpusub, filetype, ncmds, sizeofcmds = struct.unpack_from("<6I", d, 0)
        base = 0
        if magic in (0xCAFEBABE, 0xCAFEBABF):
            wide = magic == 0xCAFEBABF
            n = struct.unpack_from(">I", d, 4)[0]
            best = None
            for i in range(n):
                off = 8 + i * (32 if wide else 20)
                ct, cs, o, sz, al = struct.unpack_from(">5I", d, off)
                if ct != 0x0100000C:
                    continue
                arm64e = (cs & 0x00FFFFFF) == 2
                if best is None or (arm64e and not best[1]):
                    best = (o, arm64e)
                if arm64e:
                    break
            if best:
                base = best[0]
                d = d[base:]
        at = 32
        symtab = None
        for _ in range(ncmds):
            cmd, size = struct.unpack_from("<II", d, at)
            if size < 8 or at + size > len(d):
                break
            if cmd == 0x2:
                symtab = struct.unpack_from("<IIII", d, at + 8)
            if cmd == 0x19 and size >= 72:
                name = d[at + 8:at + 24].split(bytes([0]))[0].decode("ascii", "replace")
                vmaddr, vmsize, fileoff, filesize = struct.unpack_from("<QQQQ", d, at + 24)
                self.segments.append((name, vmaddr, vmsize, fileoff, filesize))
                nsects = struct.unpack_from("<I", d, at + 64)[0]
                for i in range(nsects):
                    o = at + 72 + i * 80
                    if o + 80 > at + size:
                        break
                    sect = d[o:o + 16].split(bytes([0]))[0].decode("ascii", "replace")
                    seg = d[o + 16:o + 32].split(bytes([0]))[0].decode("ascii", "replace")
                    addr, ssize = struct.unpack_from("<QQ", d, o + 32)
                    self.sections.append((sect, seg, addr, ssize))
            at += size
        if not symtab:
            return
        symo, nsyms, stroff, strsize = symtab
        strs = self.data[stroff:stroff + strsize]
        for i in range(nsyms):
            n_strx, n_type, n_sect, n_desc, n_value = struct.unpack_from("<IBBHQ", self.data, symo + i * 16)
            if not n_value:
                continue
            end = strs.index(bytes([0]), n_strx)
            name = strs[n_strx:end].decode("ascii", "replace")
            if name:
                self.syms.append((n_value, name))
        self.syms.sort()

    def owner(self, addr):
        best = None
        for v, n in self.syms:
            if v <= addr:
                best = (v, n)
            else:
                break
        return best

    def where(self, addr):
        for name, vmaddr, vmsize, fileoff, filesize in self.segments:
            if vmaddr <= addr < vmaddr + vmsize:
                for sect, seg, saddr, ssize in self.sections:
                    if saddr <= addr < saddr + ssize:
                        return "%s %s,%s" % (name, sect, seg)
                return name
        return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("addrs", nargs="*", type=lambda x: int(x, 0))
    ap.add_argument("--at", type=lambda x: int(x, 0), default=None)
    ap.add_argument("--section", action="store_true")
    ap.add_argument("--slide", type=lambda x: int(x, 0), default=0,
                    help="the slide the image was mapped at (the addresses are slid)")
    ap.add_argument("--cache", type=lambda x: int(x, 0), default=None,
                    help="the addresses are in the shared cache's dyld: the copy of the same "
                         "build that is on the disk is at this slide, so its symbols can be used "
                         "(the cache's dyld is at 0x18047d000)")
    args = ap.parse_args()
    s = Syms(args.file)
    if not s.syms:
        print("the file has no symbol table")
        return 1
    addrs = list(args.addrs)
    if args.at is not None:
        addrs.append(args.at)
    for a in addrs:
        a = a - (args.cache or 0)
        a = a - args.slide
        o = s.owner(a)
        if o:
            print("0x%x  %s  (+0x%x)" % (a, o[1], a - o[0]))
        else:
            print("0x%x  (no symbol)" % a)
        if args.section:
            w = s.where(a)
            if w:
                print("        in %s" % w)
    return 0


if __name__ == "__main__":
    sys.exit(main())
