// SPDX-License-Identifier: GPL-3.0-or-later

// The instructions of the slice that no processor of the host runs, done in software: the
// one-source instructions of Armv8.7-A's FEAT_CSSC (ctz, cnt and abs). Nothing of the
// guest's process here, so that tests/host/sliceopstest.cpp runs the same code.
#pragma once
#include <cstdint>

namespace idroid::slice_ops {

// The one-source space of the slice: 32-bit at 0x5ac0 and 64-bit at 0xdac0. The opcode is
// in bits 15:10, the source in bits 9:5 and the result in bits 4:0; the bits 20:16 are
// zero in it and the bit 16 is the one that tells the two halves of the 64-bit space
// apart: zero is the one-source family, one is the pointer authentication that shares
// the space. The rest of that space (rbit, rev16, rev32, rev, clz, cls) is of the base
// A64 and a processor runs it as it is, but the three of Armv8.7-A's FEAT_CSSC (ctz, cnt
// and abs, op 6, 7 and 8) no processor of the host runs yet.
//
// The compiler's own disassembler says what they are, and the guest's own code says what
// they mean: ctz counts the trailing zero bits of its source, cnt the bits that are set,
// and abs takes the absolute value. The plist encoder of the dyld uses the first of them
// to write the size of an integer (the byte count of the number is the number of its
// trailing zeros), and its byte stream is big-endian, so the rev of the 64-bit space (op 3)
// reverses the eight bytes of the whole register and not of the two halves.
constexpr uint32_t kSpace32 = 0x5ac00000u;
constexpr uint32_t kSpace64 = 0xdac00000u;

inline uint32_t space(uint32_t w) { return w & 0xffe1fc00u; }
inline uint32_t opcode(uint32_t w) { return (w >> 10) & 0x3fu; }
inline unsigned source(uint32_t w) { return (w >> 5) & 31u; }
inline unsigned result(uint32_t w) { return w & 31u; }

// Whether w is one of the three, and in which of the two spaces.
inline bool is_cssc(uint32_t w) {
  const uint32_t op = opcode(w);
  if (op < 6 || op > 8) return false;
  const uint32_t s = space(w);
  return s == kSpace32 + (op << 10) || s == kSpace64 + (op << 10);
}

// ctz: how many zero bits the source ends with (all of them, if it is zero).
inline uint32_t ctz32(uint32_t x) {
  if (!x) return 32;
  uint32_t n = 0;
  while (!(x & 1u)) {
    x >>= 1;
    ++n;
  }
  return n;
}
inline uint64_t ctz64(uint64_t x) {
  if (!x) return 64;
  uint64_t n = 0;
  while (!(x & 1u)) {
    x >>= 1;
    ++n;
  }
  return n;
}

// cnt: how many bits of the source are set.
inline uint32_t cnt32(uint32_t x) {
  uint32_t n = 0;
  while (x) {
    n += x & 1u;
    x >>= 1;
  }
  return n;
}
inline uint64_t cnt64(uint64_t x) {
  uint64_t n = 0;
  while (x) {
    n += x & 1u;
    x >>= 1;
  }
  return n;
}

// abs: the absolute value (the smallest negative number has none, and stays as it is).
inline uint32_t abs32(uint32_t x) { return (x & 0x80000000u) ? 0u - x : x; }
inline uint64_t abs64(uint64_t x) {
  return (x & 0x8000000000000000ull) ? 0ull - x : x;
}

// The compare and select of the slice: the four kinds of the minimum and the maximum of
// FEAT_CSSC. The opcode is 24 (the greater one, signed), 25 (the greater one, unsigned),
// 26 (the lesser one, signed) and 27 (the lesser one, unsigned). The compiler's own
// assembler says so: umin x0,x1,x2 is 0x9ac26c20, umax x3,x4,x5 is 0x9ac56483,
// smin x4,x5,x6 is 0x9ac868e6 and smax is 0x9acb6149. The immediate form (0x11c0 and
// 0x91c0) says which of the four it is in bits 20:18, the same four in the same order.
//
// These instructions produce the value and nothing else: they do not write the flags
// (Armv8.7-A, FEAT_CSSC: "the CSSC instructions do not mutate flags"). The compiler
// emits them exactly where the flags of an earlier compare must survive, so the kernel
// must not touch the flags either.
inline bool cssc_signed(unsigned op) { return (op & 1) == 0; }        // 24 and 26
inline bool cssc_takes_greater(unsigned op) { return (op & 2) == 0; }  // 24 and 25

// The value of the instruction: the greater or the lesser of the two, signed or unsigned.
// The 32-bit form compares the lower halves only, and its result is 32 bits wide.
inline uint64_t cssc_minmax(unsigned op, uint64_t a, uint64_t b, bool is64) {
  if (!is64) {
    a = static_cast<uint32_t>(a);
    b = static_cast<uint32_t>(b);
  }
  bool a_less;
  if (is64) {
    a_less = cssc_signed(op) ? static_cast<int64_t>(a) < static_cast<int64_t>(b) : a < b;
  } else {
    const uint32_t x = static_cast<uint32_t>(a), y = static_cast<uint32_t>(b);
    a_less = cssc_signed(op) ? static_cast<int32_t>(x) < static_cast<int32_t>(y) : x < y;
  }
  if (cssc_takes_greater(op)) return a_less ? b : a;
  return a_less ? a : b;
}

// The same, with the second operand an immediate in bits 15:10.
inline uint64_t cssc_minmax_imm(unsigned op, uint64_t value, uint64_t imm, bool is64) {
  return cssc_minmax(op, value, imm, is64);
}

}  // namespace idroid::slice_ops
