#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
import sys, subprocess, os, tempfile

TOOLS = '/workspace/work/sdk/ndk/29.0.14206865/toolchains/llvm/prebuilt/linux-x86_64/bin'

def disasm(binpath, base, addr, window=0x80, before=0x100):
    data = open(binpath, 'rb').read()
    off = addr - base
    if off < 0 or off >= len(data):
        print('address 0x%x is not in %s (size %d)' % (addr, binpath, len(data)))
        return
    start = max(0, off - before)
    chunk = data[start:off + window]
    tmp = tempfile.NamedTemporaryFile(suffix='.bin', delete=False)
    tmp.write(chunk)
    tmp.close()
    obj = tmp.name + '.o'
    subprocess.run([TOOLS + '/llvm-objcopy', '-I', 'binary', '-O', 'elf64-littleaarch64',
                    '-B', 'aarch64', '--rename-section', '.data=.text,code',
                    tmp.name, obj], check=True)
    vma = base + start
    out = subprocess.run([TOOLS + '/llvm-objdump', '-d', '--no-show-raw-insn',
                          '--adjust-vma=0x%x' % vma, obj],
                         capture_output=True, text=True).stdout
    lines = []
    for ln in out.splitlines():
        ln = ln.strip()
        if not ln or ':' not in ln:
            continue
        head = ln.split(':', 1)[0]
        try:
            a = int(head, 16)
        except ValueError:
            continue
        mark = '  <== FAULT' if a == addr else ''
        lines.append('%016x  %s%s' % (a, ln.split(':', 1)[1].strip(), mark))
    os.unlink(tmp.name)
    os.unlink(obj)
    return lines

if __name__ == '__main__':
    binpath = sys.argv[1]
    base = int(sys.argv[2], 16)
    addr = int(sys.argv[3], 16)
    before = int(sys.argv[4], 16) if len(sys.argv) > 4 else 0x100
    window = int(sys.argv[5], 16) if len(sys.argv) > 5 else 0x80
    out = disasm(binpath, base, addr, window, before)
    if out:
        print('\n'.join(out))
