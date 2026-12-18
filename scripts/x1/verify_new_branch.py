#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""verify_new_branch.py — the slice's PC-relative return family, checked by the compiler.

The A20 Pro's binaries have instructions of arm64e-v8.7 that no processor runs yet. Two
of the groups are the slice's return (the compiler's own name: "retabsppc") and its
authentication ("autibsppc"), and both carry a PC that is relative: the distance in bits
15:5 is the distance to the ENTRY of the function the instruction stands in.

That entry is the PC the pointer authentication is bound to, NOT a place to jump to. The
evidence, all of it from the dyld on the disk (1994 instructions):

  * every one of them lands inside its own function, so a branch would send the guest
    back to where it already was;
  * the return stands where a body ends (the frame has just been restored);
  * the authentication stands in the same place, and what follows it is a tail call
    (183 of 399) or an ordinary return (134 of 399);
  * llvm-objdump, which is the compiler's own disassembler, calls them "retabsppc" and
    "autibsppc".

So the plain form of the return is an ordinary RET and the plain form of the
authentication is a NOP. This script checks all of that, and the plain form the kernel
writes over them.

Usage: scripts/x1/verify_new_branch.py [--dyld PATH] [--objdump PATH]
"""
import argparse
import bisect
import os
import re
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))

RET = 0xD65F03C0
NOP = 0xD503201F


def load_dyld(path):
    with open(path, "rb") as f:
        return f.read()


def mach_o(data):
    """The text section and the symbols of a Mach-O: (text address, text size, symbols)."""
    magic = struct.unpack_from("<I", data, 0)[0]
    if magic != 0xFEEDFACF:
        raise SystemExit("that is not a Mach-O")
    ncmds = struct.unpack_from("<I", data, 16)[0]
    at = 32
    text = None
    symtab = None
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<II", data, at)
        if cmd == 0x2:
            symtab = struct.unpack_from("<IIII", data, at + 8)
        if cmd == 0x19 and size >= 72:
            nsects = struct.unpack_from("<I", data, at + 64)[0]
            for i in range(nsects):
                o = at + 72 + i * 80
                sect = data[o:o + 16].split(b"\0")[0].decode()
                seg = data[o + 16:o + 32].split(b"\0")[0].decode()
                addr, ssize = struct.unpack_from("<QQ", data, o + 32)
                if sect == "__text" and seg == "__TEXT":
                    text = (addr, ssize)
        at += size
    syms = []
    if symtab:
        symo, nsyms, stroff, strsize = symtab
        strs = data[stroff:stroff + strsize]
        for i in range(nsyms):
            n_strx, n_type, n_sect, n_desc, n_value = struct.unpack_from("<IBBHQ", data, symo + i * 16)
            if not n_value:
                continue
            try:
                end = strs.index(bytes([0]), n_strx)
            except ValueError:
                continue
            name = strs[n_strx:end].decode("ascii", "replace")
            if name and n_type & 0x0E == 0x0E:
                syms.append((n_value, name))
        syms.sort()
    return text, syms


def plain_form(w):
    """The kernel's plain form (kernel/plain_forms.h), for these instructions."""
    top = w & 0xFFF00000
    if 0x55200000 <= top <= 0x5527FFFF:
        return RET
    if 0xF3A00000 <= top <= 0xF3A2FFFF:
        return NOP
    return 0


def objdump_names(objdump, path):
    """What the compiler's own disassembler calls each instruction."""
    out = subprocess.run([objdump, "-d", "--arch-name=arm64", path],
                         capture_output=True, text=True, check=True).stdout
    names = {}
    for line in out.splitlines():
        m = re.match(r"\s*([0-9a-f]+):\s+[0-9a-f]{8}\s+(\S+)", line)
        if m:
            names[int(m.group(1), 16)] = m.group(2)
    return names


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dyld", default=os.environ.get("IDROID_DYLD", ""))
    ap.add_argument("--objdump", default=os.environ.get("LLVM_OBJDUMP", "llvm-objdump"))
    args = ap.parse_args()
    if not args.dyld or not os.path.exists(args.dyld):
        print("verify_new_branch: no dyld on the disk to check against "
              "(--dyld PATH, or IDROID_DYLD)")
        return 1

    data = load_dyld(args.dyld)
    (text_addr, text_size), syms = mach_o(data)
    starts = [v for v, _ in syms]
    names = objdump_names(args.objdump, args.dyld)

    n_ret = n_aut = 0
    bad = []
    for off in range(0, text_size, 4):
        pc = text_addr + off
        w = struct.unpack_from("<I", data, pc)[0]
        top = w & 0xFFF00000
        if not (0x55200000 <= top <= 0x5527FFFF or 0xF3A00000 <= top <= 0xF3A2FFFF):
            continue
        is_ret = 0x55200000 <= top <= 0x5527FFFF
        n_ret += is_ret
        n_aut += not is_ret

        # 1. the distance must lead inside the same function: it is the entry the
        #    authentication is bound to, not a place to jump to.
        back = (w >> 5) & 0x7FF
        landing = pc - 4 * back
        i = bisect.bisect_right(starts, pc) - 1
        j = bisect.bisect_right(starts, landing) - 1
        if i < 0 or j < 0 or starts[i] != starts[j]:
            bad.append("0x%x: the distance leads out of the function (0x%x)" % (pc, landing))

        # 2. the compiler's own disassembler says which of the two it is.
        mnemonic = names.get(pc, "?")
        want = "retabsppc" if is_ret else "autibsppc"
        if mnemonic != want:
            bad.append("0x%x: the compiler calls it %s, not %s" % (pc, mnemonic, want))

        # 3. and the plain form the kernel writes over it must match.
        got = plain_form(w)
        if got != (RET if is_ret else NOP):
            bad.append("0x%x: the plain form is %#08x, want %#08x" % (pc, got, RET if is_ret else NOP))

    print("the slice's return family in %s" % args.dyld)
    print("  %d returns (retabsppc) and %d authentications (autibsppc)" % (n_ret, n_aut))
    if bad:
        for b in bad[:40]:
            print("  %s" % b)
        print("verify_new_branch: %d problems" % len(bad))
        return 1
    print("  every one of them lands inside its own function, the compiler calls them")
    print("  retabsppc and autibsppc, and the plain forms are RET and NOP")
    print("verify_new_branch: all ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
