#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""disk_dyld.py — what the dyld on the disk has in it, and what the guest found there.

The crash report writes the dyld on the disk out twice: the file it was mapped from
(dyld-disk-file.bin) and the bytes of it as they were in memory when the guest faulted
(dyld-disk-<segment>.bin).  This puts the two side by side: where an address in the
guest's memory stands in the file, what the file has there, what the guest had there,
and what the instructions there say.

Usage:
  scripts/x1/disk_dyld.py file <dyld-disk-file.bin>                  the file's layout
  scripts/x1/disk_dyld.py at   <file> --at 0xADDR [--mem DIR]          one address
  scripts/x1/disk_dyld.py dis  <file> --at 0xADDR [--count N]          the code there
"""
import argparse
import os
import struct
import subprocess
import sys

OBJDUMP = os.environ.get(
    "OBJDUMP",
    "/workspace/toolchain/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-objdump")
OBJCOPY = os.environ.get(
    "OBJCOPY",
    "/workspace/toolchain/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-objcopy")

MH_MAGIC_64 = 0xFEEDFACF
LC_SEGMENT_64 = 0x19
CPU_TYPE_ARM64 = 0x0100000C


def cstr(b):
    return b.split(bytes([0]))[0].decode("ascii", "replace")


class MachO:
    """The arm64e slice of a Mach-O file, and where its segments stand."""

    def __init__(self, data):
        self.data = data
        self.base = 0
        self.segments = []
        self.sections = []
        self._parse()

    def _parse(self):
        d = self.data
        magic = struct.unpack_from(">I", d, 0)[0]
        if magic in (0xCAFEBABE, 0xCAFEBABF):
            wide = magic == 0xCAFEBABF
            n = struct.unpack_from(">I", d, 4)[0]
            best = None
            for i in range(n):
                off = 8 + i * (32 if wide else 20)
                cputype, cpusub, offset, size, align = struct.unpack_from(">5I", d, off)
                if cputype != CPU_TYPE_ARM64:
                    continue
                arm64e = (cpusub & 0x00FFFFFF) == 2
                if best is None or (arm64e and not best[1]):
                    best = (offset, arm64e, size)
                if arm64e:
                    break
            if best is None:
                raise SystemExit("no arm64 slice in the file")
            self.base = best[0]
            d = d[self.base:]
        head = struct.unpack_from("<I", d, 0)[0]
        if head != MH_MAGIC_64:
            raise SystemExit("the slice is not a 64-bit Mach-O")
        ncmds = struct.unpack_from("<I", d, 16)[0]
        at = 32
        for _ in range(ncmds):
            if at + 8 > len(d):
                break
            cmd, size = struct.unpack_from("<II", d, at)
            if size < 8 or at + size > len(d):
                break
            if cmd == LC_SEGMENT_64 and size >= 72:
                name = cstr(d[at + 8:at + 24])
                vmaddr, vmsize, fileoff, filesize = struct.unpack_from("<QQQQ", d, at + 24)
                maxprot, initprot, nsects, flags = struct.unpack_from("<IIII", d, at + 56)
                self.segments.append(dict(name=name, vmaddr=vmaddr, vmsize=vmsize,
                                           fileoff=fileoff, filesize=filesize,
                                           initprot=initprot, maxprot=maxprot))
                for i in range(nsects):
                    o = at + 72 + i * 80
                    if o + 80 > at + size:
                        break
                    sect = cstr(d[o:o + 16])
                    seg = cstr(d[o + 16:o + 32])
                    addr, ssize, soff = struct.unpack_from("<QQQ", d, o + 32)
                    sflags = struct.unpack_from("<I", d, o + 64)[0]
                    self.sections.append(dict(sect=sect, seg=seg, addr=addr, size=ssize,
                                               offset=soff, flags=sflags))
            at += size

    def segment_of(self, addr):
        for s in self.segments:
            if s["vmaddr"] <= addr < s["vmaddr"] + s["vmsize"]:
                return s
        return None

    def file_bytes(self, addr, n):
        s = self.segment_of(addr)
        if not s:
            return None
        off = s["fileoff"] + (addr - s["vmaddr"])
        if off >= len(self.data):
            return None
        return self.data[off:off + min(n, len(self.data) - off)]

    def section_of(self, addr):
        for s in self.sections:
            if s["addr"] <= addr < s["addr"] + s["size"]:
                return s
        return None


def load(path):
    with open(path, "rb") as f:
        return MachO(f.read())


def memory_bytes(mem_dir, macho, addr, n):
    """The bytes the guest had at an address: the segment dumps of the crash report."""
    s = macho.segment_of(addr)
    if not s or not mem_dir:
        return None
    path = os.path.join(mem_dir, "dyld-disk-%s.bin" % s["name"].lstrip("_"))
    if not os.path.exists(path):
        return None
    with open(path, "rb") as f:
        blob = f.read()
    off = addr - s["vmaddr"]
    if off + n > len(blob):
        return None
    return blob[off:off + n]


def disassemble(blob, at, count):
    tmp = "/tmp/_disk_dyld_code.bin"
    with open(tmp, "wb") as f:
        f.write(blob)
    subprocess.run([OBJCOPY, "-I", "binary", "-O", "elf64-littleaarch64",
                    "--rename-section", ".data=.text,alloc,load,readonly,code",
                    tmp, "/tmp/_disk_dyld_code.elf"], check=True)
    out = subprocess.run([OBJDUMP, "-d", "--triple=aarch64", "/tmp/_disk_dyld_code.elf"],
                         capture_output=True, text=True).stdout
    shown = 0
    for line in out.splitlines():
        parts = line.split(":", 1)
        if len(parts) != 2:
            continue
        head = parts[0].strip()
        if not head or not all(c in "0123456789abcdef" for c in head):
            continue
        off = int(head, 16)
        if shown >= count:
            break
        print("0x%x  %s" % (at + off, parts[1].strip()))
        shown += 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["file", "at", "dis"])
    ap.add_argument("path")
    ap.add_argument("--at", type=lambda x: int(x, 0), default=None)
    ap.add_argument("--count", type=int, default=32)
    ap.add_argument("--mem", default=None, help="the directory with the segment dumps")
    args = ap.parse_args()

    macho = load(args.path)
    if args.mode == "file":
        print("the file: %d bytes, the slice at %d" % (len(macho.data), macho.base))
        for s in macho.segments:
            print("  segment %-16s vm %016x+%08x file %08x+%08x prot %d/%d" %
                  (s["name"], s["vmaddr"], s["vmsize"], s["fileoff"], s["filesize"],
                  s["initprot"], s["maxprot"]))
        for s in macho.sections:
            print("    section %-20s %-16s at %016x+%08x file %08x flags %08x" %
                  (s["sect"], s["seg"], s["addr"], s["size"], s["offset"], s["flags"]))
        return 0

    if args.at is None:
        ap.error("--at is needed")
    addr = args.at
    s = macho.segment_of(addr)
    sec = macho.section_of(addr)
    where = "nothing"
    if s and sec:
        where = s["name"] + " " + sec["sect"] + "," + sec["seg"]
    elif s:
        where = s["name"]
    print("the address %016x is in %s" % (addr, where))
    fb = macho.file_bytes(addr, 64)
    mb = memory_bytes(args.mem, macho, addr, 64)
    if fb:
        print("  the file has: %s" % fb.hex(" "))
    if mb:
        print("  the guest had: %s" % mb.hex(" "))
    if fb and mb and fb != mb:
        print("  they differ")
    if args.mode == "dis":
        code = mb or fb
        if code:
            disassemble(code[:args.count * 4], addr, args.count)
    return 0


if __name__ == "__main__":
    sys.exit(main())
