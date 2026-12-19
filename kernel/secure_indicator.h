// SPDX-License-Identifier: GPL-3.0-or-later

// CoreAnimation's check of the name of a secure indicator layer ("Camera",
// "Microphone", "MicrophoneAccessibility", "FaceID"). Nothing of the guest's process
// here, so that tests/host/secureindicatortest.cpp runs the same code.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace idroid::secure_indicator {

// The three words of the place in QuartzCore's code where the name is checked, and the
// two that tell the place from any other: the call that reaches it, and the first word
// of the list of names that follows it.
//
//   bl   lookup            ; the platform's table: the type of the name, or -1
//   b    out               ; the three words below are this branch, ...
//   mov  w0, #-1           ; ... this one, ...
//   b    out               ; ... and this one
//   adrp x2, ...           ; the list: four names, each with its type
//
// "out" is the same place in both branches (the site + 0x7c) and the list is at the
// site + 0xc, so the words themselves say where they are: the site is found by its
// shape and not by its address, and the same holds of the words that replace them.
constexpr uint32_t kSite[3] = {0x1400001fu, 0x12800000u, 0x1400001du};

// What the site becomes: where the platform's table does not know the name, CA's own
// list of names is asked instead.
//
//   bl   lookup
//   cmn  w0, #1            ; the table did not know it (-1)?
//   b.ne out               ; it did: its answer is the type
//   b    list              ; it did not: CA's own list is asked
constexpr uint32_t kPatched[3] = {0x3100041fu, 0x540003c1u, 0x14000001u};

// Where a branch goes: the word at `at`. Zero when the word is no branch.
inline uint64_t branch_target(uint32_t w, uint64_t at) {
  if ((w & 0x7c000000u) == 0x14000000u) {  // b
    int64_t imm = w & 0x03ffffffu;
    if (imm & 0x02000000u) imm -= 0x04000000u;
    return at + static_cast<uint64_t>(imm) * 4;
  }
  if ((w & 0xff000010u) == 0x54000000u) {  // b.cond
    int64_t imm = (w >> 5) & 0x7ffffu;
    if (imm & 0x40000u) imm -= 0x80000u;
    return at + static_cast<uint64_t>(imm) * 4;
  }
  return 0;
}

// The condition of a conditional branch: 0 is "eq", 1 is "ne".
inline unsigned branch_condition(uint32_t w) { return w & 0xfu; }

// Whether the word is a call (bl) and whether it is an adrp.
inline bool is_call(uint32_t w) { return (w & 0xfc000000u) == 0x94000000u; }
inline bool is_adrp(uint32_t w) { return (w & 0x9f000000u) == 0x90000000u; }

// The site in a buffer of code, as its offset, or -1 where there is none. The word
// before it must be the call that reaches it and the word after the three must be the
// adrp that begins the list after them.
inline long find(const uint8_t* code, size_t bytes) {
  if (!code || bytes < 32) return -1;
  for (size_t off = 4; off + 16 <= bytes; off += 4) {
    uint32_t w[4];
    memcpy(w, code + off, sizeof w);
    if (w[0] != kSite[0] || w[1] != kSite[1] || w[2] != kSite[2]) continue;
    uint32_t before;
    memcpy(&before, code + off - 4, sizeof before);
    if (!is_call(before)) continue;
    if (!is_adrp(w[3])) continue;
    return static_cast<long>(off);
  }
  return -1;
}

// The Mach-O of an image: its header and its load commands, in the memory of the image.
// The code of an image is in the sections of the segments that may be run; the name of
// such a section is its own ("__text" and the like), not the segment's ("__TEXT").
inline uint32_t macho_ncmds(const uint8_t* header) {
  uint32_t v;
  memcpy(&v, header + 16, sizeof v);
  return v;
}
inline uint32_t macho_sizeofcmds(const uint8_t* header) {
  uint32_t v;
  memcpy(&v, header + 20, sizeof v);
  return v;
}
inline bool is_macho64(const uint8_t* header, size_t bytes) {
  if (!header || bytes < 32) return false;
  uint32_t magic;
  memcpy(&magic, header, sizeof magic);
  return magic == 0xFEEDFACFu;
}

// The sections of the segments of an image that may be run, with the address of their
// bytes and their size. The header is the image's, of `bytes` bytes (the header and the
// load commands are one piece of memory).
template <typename F>
inline void walk_code_sections(const uint8_t* header, size_t bytes, F&& on_section) {
  if (!is_macho64(header, bytes)) return;
  uint32_t ncmds = macho_ncmds(header);
  uint32_t sizeofcmds = macho_sizeofcmds(header);
  if (sizeofcmds > bytes - 32) sizeofcmds = static_cast<uint32_t>(bytes - 32);
  const uint8_t* cmds = header + 32;
  for (uint32_t at = 0, k = 0; k < ncmds && at + 8 <= sizeofcmds; ++k) {
    uint32_t cmd, len;
    memcpy(&cmd, cmds + at, sizeof cmd);
    memcpy(&len, cmds + at + 4, sizeof len);
    if (len < 8 || len > sizeofcmds - at) break;
    if (cmd == 0x19 && len >= 72) {  // LC_SEGMENT_64
      uint32_t initprot, nsects;
      memcpy(&initprot, cmds + at + 60, sizeof initprot);
      memcpy(&nsects, cmds + at + 64, sizeof nsects);
      if (initprot & 4) {  // VM_PROT_EXECUTE
        for (uint32_t s = 0; s < nsects && 72 + (s + 1) * 80ull <= len; ++s) {
          const uint8_t* sect = cmds + at + 72 + s * 80;
          uint64_t addr, size;
          memcpy(&addr, sect + 32, sizeof addr);
          memcpy(&size, sect + 40, sizeof size);
          char name[17] = {0};
          memcpy(name, sect, 16);
          on_section(addr, size, name);
        }
      }
    }
    at += len;
  }
}

}  // namespace idroid::secure_indicator
