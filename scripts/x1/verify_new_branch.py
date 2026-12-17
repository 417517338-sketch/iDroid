#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""verify_new_branch.py — the plain form of the arm64e-v8.7 branch, checked by the compiler.

The A20 Pro's binaries have an instruction of arm64e-v8.7 that no processor runs yet,
in two encodings (0x5520 and 0xf3a0).  It is a branch with a PC-relative target, and
ikernel writes an ordinary B over it (kernel/plain_forms.h) so that the guest can run
it on a processor that has never heard of it.

Whether that plain form means the same thing is a question for the compiler, not for
anyone reading the bits by eye:

  1. take an instruction of the slice out of the dyld on the disk,
  2. let llvm-objdump say where it goes,
  3. let the kernel's plain_form() write its ordinary form over it,
  4. let llvm-objdump say where THAT goes,
  5. the two places have to be the same.

Usage: scripts/x1/verify_new_branch.py [--dyld PATH] [--clang PATH] [--objdump PATH]
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))

ARM64E_V87_BRANCHES = (0x55200000, 0xf3a00000)


def load_dyld(path):
    """The dyld on the disk, if it is here; otherwise nothing to check against."""
    if not path or not os.path.exists(path):
        return None
    with open(path, "rb") as f:
        return f.read()


def plain_form(w):
    """The kernel's plain form (kernel/plain_forms.h), for these instructions."""
    if (w & 0xFFF00000) in ARM64E_V87_BRANCHES:
        back = (w >> 5) & 0x7FF
        return 0x14000000 | ((0 - back) & 0x03FFFFFF)
    return 0


def decode(words, objdump, objcopy, tmpdir):
    """What llvm-objdump says about each word: the place it goes to."""
    blob = b"".join(struct.pack("<I", w) for w in words)
    raw = os.path.join(tmpdir, "code.bin")
    elf = os.path.join(tmpdir, "code.elf")
    with open(raw, "wb") as f:
        f.write(blob)
    subprocess.run([objcopy, "-I", "binary", "-O", "elf64-littleaarch64",
                    "--rename-section", ".data=.text,alloc,load,readonly,code",
                    raw, elf], check=True)
    out = subprocess.run([objdump, "-d", "--triple=aarch64", elf],
                         capture_output=True, text=True).stdout
    places = []
    for line in out.splitlines():
        parts = line.split(":", 1)
        if len(parts) != 2:
            continue
        head = parts[0].strip()
        if not head or not all(c in "0123456789abcdef" for c in head):
            continue
        body = parts[1].strip()
        places.append(body)
    return places


def target_of(text):
    """The place an instruction goes to, as llvm-objdump prints it."""
    if "<" not in text:
        return None
    head = text.split("<", 1)[0]
    head = head.strip().rstrip(",")
    if not head.startswith("0x"):
        return None
    return int(head, 16)


def place_of(text):
    """The place an instruction goes to, as the number llvm-objdump prints."""
    if "<" not in text:
        return None
    head = text.split("<", 1)[0].strip()
    if not head:
        return None
    token = head.split()[-1].rstrip(",")
    if not token.startswith("0x"):
        return None
    try:
        return int(token, 16)
    except ValueError:
        return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dyld", default=os.environ.get("DYLD_FILE", ""),
                    help="the dyld on the disk (dyld-disk-file.bin)")
    ap.add_argument("--objdump", default=os.environ.get(
        "OBJDUMP",
        "/workspace/toolchain/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-objdump"))
    ap.add_argument("--objcopy", default=os.environ.get(
        "OBJCOPY",
        "/workspace/toolchain/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-objcopy"))
    ap.add_argument("--limit", type=int, default=64)
    args = ap.parse_args()

    data = load_dyld(args.dyld)
    if data is None:
        print("no dyld to check against (give --dyld)")
        return 1

    # every instruction of the two families in the dyld
    found = []
    for off in range(0, min(len(data), 0xB4000) - 3, 4):
        w = struct.unpack_from("<I", data, off)[0]
        if (w & 0xFFF00000) in ARM64E_V87_BRANCHES:
            found.append((off, w))
    print("the dyld has %d instructions of the two families" % len(found))
    if not found:
        return 1

    # the plain forms of a few of them, next to the originals
    sample = found[:args.limit]
    with tempfile.TemporaryDirectory() as tmp:
        originals = decode([w for _, w in sample], args.objdump, args.objcopy, tmp)
        plains = decode([plain_form(w) for _, w in sample], args.objdump, args.objcopy, tmp)
    same = 0
    for (off, w), orig, plain in zip(sample, originals, plains):
        t1 = place_of(orig)
        t2 = place_of(plain)
        ok = t1 is not None and t1 == t2
        if ok:
            same += 1
        else:
            print("  @%#x %08x -> %s ; the plain form %08x -> %s" %
                  (off, w, orig, plain_form(w), plain))
    print("%d of %d go to the same place" % (same, len(sample)))
    return 0 if same == len(sample) else 1


if __name__ == "__main__":
    sys.exit(main())
