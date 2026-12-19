#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
import struct, sys

def load(path, base):
    d = open(path, 'rb').read()
    return d, base

def word(d, base, addr):
    off = addr - base
    if off < 0 or off + 4 > len(d):
        return None
    return struct.unpack_from('<I', d, off)[0]

def adrp_target(pc, insn):
    immlo = (insn >> 29) & 3
    immhi = (insn >> 5) & 0x7ffff
    imm = (immhi << 2) | immlo
    if imm & (1 << 20):
        imm -= (1 << 21)
    return (pc & ~0xfff) + (imm << 12)

def cstring(d, base, addr, limit=200):
    off = addr - base
    if off < 0 or off >= len(d):
        return None
    end = d.find(b'\x00', off, off + limit)
    if end < 0:
        return None
    s = d[off:end]
    if not s:
        return None
    try:
        t = s.decode('utf-8')
    except UnicodeDecodeError:
        return None
    if all(32 <= c < 127 or c in (9, 10, 13) for c in s):
        return t
    return None

def scan(d, base, start, length):
    out = []
    a = start + base
    end = start + base + length
    while a + 8 <= end:
        w1 = word(d, base, a)
        w2 = word(d, base, a + 4)
        if w1 is None or w2 is None:
            break
        # ADRP (imm) : 1xx1 0000 ... ; ADD Xd, Xn, #imm12
        if (w1 & 0x9f000000) == 0x90000000 and (w2 & 0xffc00000) == 0x91000000:
            tgt = adrp_target(a, w1)
            imm = (w2 >> 10) & 0xfff
            sh = (w2 >> 22) & 1
            a2 = tgt + (imm << (12 if sh else 0))
            s = cstring(d, base, a2)
            if s:
                out.append((a, a2, s))
        a += 4
    return out

if __name__ == '__main__':
    path, base = sys.argv[1], int(sys.argv[2], 16)
    start, length = int(sys.argv[3], 16), int(sys.argv[4], 16)
    d, b = load(path, base)
    for at, straddr, s in scan(d, b, start, length):
        print('%#x -> %#x : %r' % (at, straddr, s))
