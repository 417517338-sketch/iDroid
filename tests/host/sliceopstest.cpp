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

}  // namespace

int main() {
  test_decode();
  test_ctz();
  test_cnt();
  test_abs();
  printf("sliceopstest: %s\n", g_fails ? "FAILED" : "all ok");
  return g_fails ? 1 : 0;
}
