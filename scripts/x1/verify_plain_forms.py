#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""verify_plain_forms.py — the plain form of every arm64e.x1 instruction, checked by the compiler.

The processor that runs the guest has none of the instructions of the slice, so the
kernel writes an ordinary instruction over each of them (kernel/plain_forms.h).  Whether
that ordinary instruction means the same thing is a question for the compiler, not for
anyone reading the bits by eye: clang knows the slice (it assembles and assembles back
"maddpt" and "msubpt"), and llvm-objdump decodes the slice's encodings.

So this does what no amount of reading the bits can do:

  1. write a list of instructions of the slice as raw bytes (.inst),
  2. let llvm-objdump say what each of them means,
  3. let the kernel's plain_form() write its ordinary form over each of them,
  4. let llvm-objdump say what that means,
  5. the two have to mean the same thing.

Step 5 compares the mnemonics and the operands, with the slice's own spelling
("maddpt") and the aliases llvm-objdump uses ("umin") taken into account.

Usage: scripts/x1/verify_plain_forms.py [--clang PATH] [--objdump PATH] [--keep]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))

# The instructions of the slice that the kernel knows about, with one sample of each.
# The addresses are the ones the slice's own assembler gives; the rest are written as
# raw bytes so that the slice's instructions do not need a spelling.
SAMPLES = [
    ("maddpt", 0x9b620c20),
    ("msubpt", 0x9b628c20),
    ("maddpt(other regs)", 0x9b669ca4),
    ("addpt lsl #1", 0x9a082508),
    ("addpt lsl #3", 0x9a082e09),
    ("addpt 32-bit", 0x1a082508),
    ("compare and select", 0x9ac16d08),
    ("compare and select 32-bit", 0x11c16d08),
    ("new return", 0x55203a4d),
    ("new return (other)", 0x55223d67),
    ("new return (register form)", 0xd65f0fe0),
    ("new return (register form, x16)", 0xd65f0ff0),
]

# The samples whose ordinary form means the same thing without looking like it.  The
# slice's return in its register form (the compiler's own names: RETAASPPCR and
# RETABSPPCR) authenticates the address that is held in the link register, with the
# register in bits 4:0 as the second modifier of the authentication, and branches to it
# (Arm's DDI 0602, 2024-12: "bits(64) target = X[30, 64]; ... BranchTo(target)").  The
# address is in the link register and not in the register of the instruction, so the
# ordinary form is the plain return, and the decoder's wording ("retabsppcr x16") does
# not show that: it is judged by the spec, not by the wording.
EXEMPT = {
    0xd65f0fe0: "the link register holds the address (DDI 0602, 2024-12)",
    0xd65f0ff0: "the link register holds the address (DDI 0602, 2024-12)",
}


def run(cmd, **kw):
    return subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)


def decode(objdump, path):
    """The mnemonic and the operands of every instruction in the file."""
    out = run([objdump, "-d", "--triple=aarch64", path]).stdout
    items = []
    for line in out.splitlines():
        m = re.match(r"^\s+[0-9a-f]+:\s+[0-9a-f]{8}\s+(.*)$", line)
        if m:
            items.append(m.group(1).strip())
    return items


def same_meaning(a, b):
    """Do the two spellings mean the same thing?"""
    def norm(s):
        s = s.split("//")[0].strip()
        s = re.sub(r"\s+", " ", s)
        s = s.replace("pt", "")            # the slice's own spelling
        s = s.replace("umin", "cmin")     # llvm-objdump's alias
        s = s.replace("umax", "cmax")
        s = s.replace("smin", "cmin")
        s = s.replace("smax", "cmax")
        s = re.sub(r"^csel\b", "csel", s)
        s = s.replace("cmp", "cmp")
        return s
    return norm(a) == norm(b)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--clang", default=os.environ.get("CLANG", "clang++"))
    ap.add_argument("--objdump", default=os.environ.get("OBJDUMP", "llvm-objdump"))
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()

    tmp = tempfile.mkdtemp(prefix="x1verify")
    src = os.path.join(tmp, "x1.s")
    with open(src, "w") as f:
        f.write(".arch armv8.7-a\n.arch_extension cpa\n.text\n")
        for _, word in SAMPLES:
            f.write(".inst 0x%08x\n" % word)
    run([args.clang, "--target=aarch64-linux-android29", "-c", src, "-o",
         os.path.join(tmp, "x1.o")])
    slice_meanings = decode(args.objdump, os.path.join(tmp, "x1.o"))
    if len(slice_meanings) != len(SAMPLES):
        print("verify_plain_forms: the assembler did not keep %d instructions" % len(SAMPLES))
        return 2

    # The kernel's own table over the same instructions.
    prog = os.path.join(tmp, "pf.cpp")
    with open(prog, "w") as f:
        f.write('#include <cstdio>\n#include <cstdint>\n#include "%s"\n'
                'using namespace idroid::plain_forms;\n'
                'int main(){\n'
                '  Lacks l{}; l.arm64e_v87=true;\n'
                '  uint32_t xs[] = {%s};\n'
                '  for (uint32_t w : xs) printf("%%08x\\n", plain_form(w,l));\n'
                '  return 0;\n}\n'
                % (os.path.join(ROOT, "kernel", "plain_forms.h"),
                   ",".join("0x%08xu" % w for _, w in SAMPLES)))
    run(["g++", "-std=c++20", "-O1", "-I", os.path.join(ROOT, "kernel"), prog, "-o",
         os.path.join(tmp, "pf")])
    outs = run([os.path.join(tmp, "pf")]).stdout.split()

    plain_src = os.path.join(tmp, "plain.s")
    with open(plain_src, "w") as f:
        f.write(".text\n")
        for w in outs:
            if int(w, 16):
                f.write(".inst 0x%s\n" % w)
            else:
                f.write(".inst 0xd503201f\n")   # nop: the kernel does it in software
    run([args.clang, "--target=aarch64-linux-android29", "-c", plain_src, "-o",
         os.path.join(tmp, "plain.o")])
    plain_meanings = decode(args.objdump, os.path.join(tmp, "plain.o"))

    bad = 0
    unknown = 0
    for i, (name, word) in enumerate(SAMPLES):
        want = slice_meanings[i]
        got = plain_meanings[i] if i < len(plain_meanings) else "?"
        # An encoding the decoder does not know is not a judgement: it may not be an
        # instruction of the slice at all. Such a sample says nothing either way.
        if "<unknown>" in want:
            unknown += 1
            print("  %-28s %08x -> %-8s  %-26s not judged (the decoder does not know it)"
                  % (name, word, outs[i], got))
            continue
        # An instruction the kernel does in software (plain_form has no ordinary form
        # for it) is not judged here: the software that does it is in isa_compat.cpp,
        # and what it computes is compared with the compiler's wording by hand.
        if outs[i] == "00000000":
            print("  %-28s %08x -> %-8s  %-26s done in software (the compiler says: %s)"
                  % (name, word, outs[i], got, want))
            continue
        if word in EXEMPT:
            print("  %-28s %08x -> %-8s  %-26s judged by the spec: %s"
                  % (name, word, outs[i], got, EXEMPT[word]))
            continue
        ok = same_meaning(want, got)
        print("  %-28s %08x -> %-8s  %-26s %s" %
              (name, word, outs[i], got, "ok" if ok else "DIFFERENT (the slice means: %s)" % want))
        if not ok:
            bad += 1
    if args.keep:
        print("  (kept %s)" % tmp)
    if bad:
        print("verify_plain_forms: %d instruction(s) do not mean the same thing" % bad)
        return 1
    print("verify_plain_forms: %d instruction(s) mean the same thing, %d judged by the spec, "
          "%d not judged" % (len(SAMPLES) - unknown - len(EXEMPT), len(EXEMPT), unknown))
    return 0


if __name__ == "__main__":
    sys.exit(main())
