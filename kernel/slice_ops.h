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

}  // namespace idroid::slice_ops
