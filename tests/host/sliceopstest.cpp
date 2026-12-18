// SPDX-License-Identifier: GPL-3.0-or-later

// The one-source instructions of the slice that the kernel does in software, because no
// processor of the host runs them (FEAT_CSSC, of Armv8.7-A): ctz, cnt and abs
// (kernel/slice_ops.h). The encodings are the ones of the guest's own dyld, so that the
// words that stopped it are the words this test knows.
#include <cstdint>
#include <cstdio>

#include "../../kernel/slice_ops.h"

using namespace idroid::slice_ops;

namespace {

int g_fails;

void check(bool ok, const char* what) {
  printf("  %-60s %s\n", what, ok ? "ok" : "FAIL");
  if (!ok) ++g_fails;
}

struct Case {
  uint32_t in;
  uint32_t op;
  unsigned rn, rd;
  bool cssc;
};

// The words of the guest's dyld on the disk (the crash was at the first of them), and the
// rest of the two spaces, which a processor of the host runs as they are.
constexpr Case kCases[] = {
    {0x5ac01aaau, 6, 21, 10, true},    // ctz w10, w21 (the plist encoder of the dyld)
    {0x5ac01aa8u, 6, 21, 8, true},     // ctz w8, w21
    {0x5ac01c20u, 7, 1, 0, true},      // cnt w0, w1
    {0x5ac020a4u, 8, 5, 4, true},      // abs w4, w5
    {0xdac019d1u, 6, 14, 17, true},    // ctz x17, x14
    {0xdac01c20u, 7, 1, 0, true},      // cnt x0, x1
    {0xdac02048u, 8, 2, 8, true},      // abs x8, x2
    {0x5ac00929u, 2, 9, 9, false},     // rev w9, w9: of the base A64
    {0x5ac00428u, 1, 1, 8, false},     // rev16 w8, w1
    {0x5ac01020u, 4, 1, 0, false},     // clz w0, w1
    {0xdac00062u, 0, 3, 2, false},     // rbit x2, x3
    {0xdac00ca4u, 3, 5, 4, false},     // rev x4, x5
    {0xdac01063u, 4, 3, 3, false},     // clz x3, x3
    {0xdac10020u, 0, 1, 0, false},     // pacia x0, x1: the other half of the space
    {0xdac11e30u, 7, 17, 16, false},   // autdb x16, x17
    {0x5ac00000u, 0, 0, 0, false},     // rbit w0, w0
    {0x9ac21020u, 4, 1, 0, false},     // irg x0, x1, x2: the two-source space
    {0xd503201fu, 8, 0, 31, false},    // nop
};

void test_decode() {
  for (const auto& c : kCases) {
    char what[96];
    snprintf(what, sizeof what, "0x%08x: the word is one of the three, or not", c.in);
    check(is_cssc(c.in) == c.cssc, what);
    snprintf(what, sizeof what, "0x%08x: the opcode is in bits 15:10", c.in);
    check(opcode(c.in) == c.op, what);
    snprintf(what, sizeof what, "0x%08x: the source is in bits 9:5", c.in);
    check(source(c.in) == c.rn, what);
    snprintf(what, sizeof what, "0x%08x: the result is in bits 4:0", c.in);
    check(result(c.in) == c.rd, what);
  }
}

void test_ctz() {
  check(ctz32(0) == 32, "ctz of zero is 32");
  check(ctz32(1) == 0, "ctz of one is 0");
  check(ctz32(2) == 1, "ctz of two is 1");
  check(ctz32(3) == 0, "ctz of three is 0");
  check(ctz32(0x80000000u) == 31, "ctz of the highest bit is 31");
  check(ctz32(0xffffffffu) == 0, "ctz of all ones is 0");
  check(ctz64(0) == 64, "ctz of zero is 64");
  check(ctz64(1) == 0, "ctz of one is 0");
  check(ctz64(0x8000000000000000ull) == 63, "ctz of the highest bit is 63");
  check(ctz64(0xffffffffffffffffull) == 0, "ctz of all ones is 0");
  // What the guest's plist encoder does with it: the byte count of the number is the
  // number of its trailing zeros, and it is written with the type 0x10.
  const uint32_t bytes = ctz32(1);
  check((bytes | 0x10u) == 0x10u, "the plist encoder's first byte is 0x10");
}

void test_cnt() {
  check(cnt32(0) == 0, "cnt of zero is 0");
  check(cnt32(1) == 1, "cnt of one is 1");
  check(cnt32(3) == 2, "cnt of three is 2");
  check(cnt32(0xffffffffu) == 32, "cnt of all ones is 32");
  check(cnt32(0x80000000u) == 1, "cnt of the highest bit is 1");
  check(cnt64(0) == 0, "cnt of zero is 0");
  check(cnt64(0xffffffffffffffffull) == 64, "cnt of all ones is 64");
  check(cnt64(0x8000000000000000ull) == 1, "cnt of the highest bit is 1");
}

void test_abs() {
  check(abs32(0) == 0, "abs of zero is zero");
  check(abs32(1) == 1, "abs of one is one");
  check(abs32(0xffffffffu) == 1, "abs of minus one is one");
  check(abs32(0x80000000u) == 0x80000000u, "abs of the smallest number is itself");
  check(abs32(0x7fffffffu) == 0x7fffffffu, "abs of the largest number is itself");
  check(abs64(0) == 0, "abs of zero is zero");
  check(abs64(0xffffffffffffffffull) == 1, "abs of minus one is one");
  check(abs64(0x8000000000000000ull) == 0x8000000000000000ull,
        "abs of the smallest number is itself");
  check(abs64(0x7fffffffffffffffull) == 0x7fffffffffffffffull,
        "abs of the largest number is itself");
}

// The four kinds of the minimum and the maximum of FEAT_CSSC, with the words the
// compiler itself emits for them (the guest's dyld has 80 of them).
void test_minmax() {
  // umin x0,x1,x2 = 0x9ac26c20, umax x3,x4,x5 = 0x9ac56483, smin = 0x9ac868e6,
  // smax = 0x9acb6149: the opcode of each of them, as the kernel decodes it.
  check(opcode(0x9ac26c20u) == 27, "umin is the opcode 27 (the lesser, unsigned)");
  check(opcode(0x9ac56483u) == 25, "umax is the opcode 25 (the greater, unsigned)");
  check(opcode(0x9ac868e6u) == 26, "smin is the opcode 26 (the lesser, signed)");
  check(opcode(0x9acb6149u) == 24, "smax is the opcode 24 (the greater, signed)");
  // The immediate form has a layout of its own: the four kinds in bits 20:18 (the
  // same four in the same order) and the immediate in bits 17:10, eight bits wide. The
  // words below are the ones the compiler of the A20 Pro emits
  // (clang -march=armv8.7-a+cssc), so this test knows the encoding and not a guess.
  check(cssc_imm_kind(0x91c44083u) == 1, "umax x3,x4,#0x10 is the kind 1 (umax)");
  check(cssc_imm_kind(0x11c10108u) == 0, "smax w8,w8,#0x40 is the kind 0 (smax)");
  check(cssc_imm_kind(0x11c90108u) == 2, "smin w8,w8,#0x40 is the kind 2 (smin)");
  check(cssc_imm_kind(0x11cd0108u) == 3, "umin w8,w8,#0x40 is the kind 3 (umin)");
  check(cssc_imm8(0x91c44083u) == 0x10, "the immediate of umax x3,x4,#0x10 is 16");
  check(cssc_imm8(0x11c50108u) == 0x40, "the immediate of umax w8,w8,#0x40 is 64");
  check(cssc_imm8(0x11c3fd08u) == 0xff, "the immediate of smax w8,w8,#-1 is 255");
  check(cssc_imm8(0x11c20108u) == 0x80, "the immediate of smax w8,w8,#-0x80 is 128");
  check(cssc_imm8(0x11cc0d08u) == 0x03, "the immediate of umin w8,w8,#0x03 is 3");
  check(cssc_imm8(0x11c7fd08u) == 0xff, "the immediate of umax w8,w8,#0xff is 255");
  // The two signed kinds take the immediate as a signed number, the two unsigned kinds
  // as an unsigned one.
  check(cssc_imm_value(0x11c3fd08u) == 0xffffffffffffffffull, "smax #0xff is -1");
  check(cssc_imm_value(0x11c20108u) == 0xffffffffffffff80ull, "smax #0x80 is -128");
  check(cssc_imm_value(0x11c1fd08u) == 0x7f, "smax #0x7f is 127");
  check(cssc_imm_value(0x11c7fd08u) == 0xff, "umax #0xff is 255");
  check(cssc_imm_value(0x11cc0d08u) == 3, "umin #0x03 is 3");
  check(cssc_imm_value(0x91c44083u) == 0x10, "umax #0x10 is 16");

  const uint64_t minus1 = 0xffffffffffffffffull;
  check(cssc_minmax(24, minus1, 1, true) == 1, "smax of -1 and 1 is 1");
  check(cssc_minmax(25, minus1, 1, true) == minus1, "umax of -1 and 1 is -1");
  check(cssc_minmax(26, minus1, 1, true) == minus1, "smin of -1 and 1 is -1");
  check(cssc_minmax(27, minus1, 1, true) == 1, "umin of -1 and 1 is 1");
  check(cssc_minmax(24, 3, 3, true) == 3, "smax of two equal numbers is that number");
  check(cssc_minmax(27, 3, 3, true) == 3, "umin of two equal numbers is that number");
  // The 32-bit form compares the lower halves only, and its result is 32 bits wide.
  check(cssc_minmax(24, 0xffffffffull, 1, false) == 1, "smax w of -1 and 1 is 1");
  check(cssc_minmax(25, 0xffffffffull, 1, false) == 0xffffffffull, "umax w of -1 and 1 is -1");
  check(cssc_minmax(26, 0xffffffffull, 1, false) == 0xffffffffull, "smin w of -1 and 1 is -1");
  check(cssc_minmax(27, 0xffffffffull, 1, false) == 1, "umin w of -1 and 1 is 1");
  check(cssc_minmax(27, 0x1ffffffffull, 1, false) == 1, "umin w ignores the upper half");
  // The immediate form: the same four, with the immediate as the second operand.
  // The one that killed the guest is the first of them: umax w8,w8,#0x40 is 0x11c50108,
  // and a decoder that reads the immediate in bits 15:10 (six bits) turns it into #0 and
  // lets the guest build a table whose capacity is zero.
  check(cssc_minmax_imm(0x11c50108u, 0) == 0x40, "umax of 0 and #0x40 is 64");
  check(cssc_minmax_imm(0x11c50108u, 100) == 100, "umax of 100 and #0x40 is 100");
  check(cssc_minmax_imm(0x91c42908u, 3) == 10, "umax of 3 and #10 is 10");
  check(cssc_minmax_imm(0x91c42908u, 30) == 30, "umax of 30 and #10 is 30");
  check(cssc_minmax_imm(0x91cc2908u, 3) == 3, "umin of 3 and #10 is 3");
  check(cssc_minmax_imm(0x91c02908u, 0xffffffffffffffffull) == 10,
        "smax of -1 and #10 is 10");
  check(cssc_minmax_imm(0x91c02908u, 0) == 10, "smax of 0 and #10 is 10");
  check(cssc_minmax_imm(0x91c82908u, 0xffffffffffffffffull) == 0xffffffffffffffffull,
        "smin of -1 and #10 is -1");
  check(cssc_minmax_imm(0x11c10108u, 0) == 0x40, "smax of 0 and #0x40 is 64");
  check(cssc_minmax_imm(0x11c90108u, 100) == 0x40, "smin of 100 and #0x40 is 64");
  check(cssc_minmax_imm(0x11cd0108u, 100) == 0x40, "umin of 100 and #0x40 is 64");
  // The negative immediates: the 32-bit form compares the lower halves only, so its
  // result is 32 bits wide, and the 64-bit form keeps the sign.
  check(cssc_minmax_imm(0x11c3fd08u, 0) == 0, "smax of 0 and #-1 is 0");
  check(cssc_minmax_imm(0x11c3fd08u, 0xffffffffffffffffull) == 0xffffffffull,
        "smax of -1 and #-1 is -1 in the 32-bit form");
  check(cssc_minmax_imm(0x91cbfd08u, 0) == 0xffffffffffffffffull, "smin of 0 and #-1 is -1");
  check(cssc_minmax_imm(0x11c20108u, 0) == 0, "smax of 0 and #-0x80 is 0");
  check(cssc_minmax_imm(0x11c1fd08u, 200) == 200, "smax of 200 and #0x7f is 200");
  check(cssc_minmax_imm(0x11c7fd08u, 3) == 0xff, "umax of 3 and #0xff is 255");
  check(cssc_minmax_imm(0x11cc0d08u, 10) == 3, "umin of 10 and #0x03 is 3");
  // The smallest negative number has no positive counterpart: it is its own absolute value.
  check(cssc_minmax(25, 0x8000000000000000ull, 1, true) == 0x8000000000000000ull,
        "umax of the smallest number and 1 is the smallest number");
  check(cssc_minmax(24, 0x8000000000000000ull, 1, true) == 1, "smax of the smallest number and 1 is 1");
}

}  // namespace

int main() {
  test_decode();
  test_ctz();
  test_cnt();
  test_abs();
  test_minmax();
  printf("sliceopstest: %s\n", g_fails ? "FAILED" : "all ok");
  return g_fails ? 1 : 0;
}
