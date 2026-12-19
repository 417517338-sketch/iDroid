#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
import re, sys, subprocess, tempfile, os

TOOLS = '/workspace/work/sdk/ndk/29.0.14206865/toolchains/llvm/prebuilt/linux-x86_64/bin'

def words_to_bytes(ws):
    return b''.join(int(w, 16).to_bytes(4, 'little') for w in ws)

def disasm_bytes(data, vma):
    tmp = tempfile.NamedTemporaryFile(suffix='.bin', delete=False)
    tmp.write(data); tmp.close()
    obj = tmp.name + '.o'
    subprocess.run([TOOLS + '/llvm-objcopy', '-I', 'binary', '-O', 'elf64-littleaarch64',
                    '-B', 'aarch64', '--rename-section', '.data=.text,code',
                    tmp.name, obj], check=True)
    out = subprocess.run([TOOLS + '/llvm-objdump', '-d', '--no-show-raw-insn', obj],
                         capture_output=True, text=True).stdout
    os.unlink(tmp.name); os.unlink(obj)
    res = []
    for ln in out.splitlines():
        m = re.match(r'\s*([0-9a-f]+):\s+(.*)$', ln)
        if not m:
            continue
        a = int(m.group(1), 16) + vma
        res.append('%016x  %s' % (a, m.group(2).strip()))
    return res

def parse(logpath):
    text = open(logpath, 'r', errors='replace').read().splitlines()
    blocks = []
    i = 0
    while i < len(text):
        ln = text[i]
        m = re.search(r'insns @0x([0-9a-f]+):(.*)$', ln)
        if m:
            addr = int(m.group(1), 16)
            ws = m.group(2).split()
            blocks.append(('at', addr, words_to_bytes(ws)))
            i += 1
            continue
        m = re.search(r'insns before @0x([0-9a-f]+):\s*$', ln)
        if m:
            addr = int(m.group(1), 16)
            ws = []
            j = i + 1
            while j < len(text):
                s = text[j].strip()
                if not s or not re.fullmatch(r'([0-9a-f]{8}\s*)+', s):
                    break
                ws += s.split()
                j += 1
            blocks.append(('before', addr, words_to_bytes(ws)))
            i = j
            continue
        m = re.search(r'the code at (0x[0-9a-f]+):(.*)$', ln)
        if m:
            addr = int(m.group(1), 16)
            ws = m.group(2).split()
            j = i + 1
            while j < len(text) and re.fullmatch(r'\s*([0-9a-f]{8}\s*)+', text[j]):
                ws += text[j].split()
                j += 1
            blocks.append(('code', addr, words_to_bytes(ws)))
            i = j
            continue
        i += 1
    return blocks

if __name__ == '__main__':
    log = sys.argv[1]
    want = int(sys.argv[2], 16) if len(sys.argv) > 2 else None
    for kind, addr, data in parse(log):
        if want is not None and not (addr <= want < addr + len(data)):
            continue
        print('=== %s @0x%x (%d bytes) ===' % (kind, addr, len(data)))
        for l in disasm_bytes(data, addr):
            mark = ''
            if want is not None:
                a = int(l.split()[0], 16)
                if a == want:
                    mark = '   <== FAULT'
            print(l + mark)
