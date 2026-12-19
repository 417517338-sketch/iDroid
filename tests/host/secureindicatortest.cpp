// SPDX-License-Identifier: GPL-3.0-or-later

// The place in CoreAnimation's code where the name of a secure indicator layer is
// checked, what the kernel makes of it, and how it finds it in a cache's image
// (kernel/secure_indicator.h). The words are the ones of the guest's own cache (the
// QuartzCore of the x1 cache of the Duo), so that the words this test knows are the
// words the kernel looks for. The walk of the image is the kernel's own: an image of
// the shape of the real one is made here, and the site must be found in it.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../../kernel/secure_indicator.h"

using namespace idroid::secure_indicator;

namespace {

int g_fails;

void check(bool ok, const char* what) {
  printf("  %-60s %s\n", what, ok ? "ok" : "FAIL");
  if (!ok) ++g_fails;
}

// The words around the place, as they are in the cache: the call that reaches it, the
// three of it, and the adrp that begins the list of the names after them.
constexpr uint32_t kBefore = 0x94f5be62u;  // bl (the table's lookup)
constexpr uint32_t kAfter = 0xf02ef382u;   // adrp x2, ... (the list)

// The code with the place in it, at `at` words from its start.
std::vector<uint32_t> code_with(size_t at) {
  std::vector<uint32_t> code(at + 8, 0xd503201fu);  // nop
  code[at - 1] = kBefore;
  code[at] = kSite[0];
  code[at + 1] = kSite[1];
  code[at + 2] = kSite[2];
  code[at + 3] = kAfter;
  return code;
}

// A Mach-O image with one segment and one section, as the kernel sees it in a cache:
// the header and the load commands in one piece of memory, the code of the section
// elsewhere, at the image's base.
struct Image {
  std::vector<uint8_t> header;
  std::vector<uint32_t> code;
  uint64_t base = 0;
};

Image make_image(const char* segname, const char* sectname, uint32_t initprot,
                 const std::vector<uint32_t>& code, uint64_t base) {
  const uint32_t cmdsize = 72 + 80;
  Image img;
  img.base = base;
  img.code = code;
  img.header.assign(32 + cmdsize, 0);
  const uint32_t magic = 0xFEEDFACFu, cputype = 0x0100000Cu, filetype = 6, ncmds = 1;
  const uint32_t sizeofcmds = cmdsize;
  memcpy(img.header.data() + 0, &magic, 4);
  memcpy(img.header.data() + 4, &cputype, 4);
  memcpy(img.header.data() + 12, &filetype, 4);
  memcpy(img.header.data() + 16, &ncmds, 4);
  memcpy(img.header.data() + 20, &sizeofcmds, 4);
  uint8_t* cmd = img.header.data() + 32;
  const uint32_t cmdv = 0x19, cmdsz = cmdsize;
  memcpy(cmd, &cmdv, 4);
  memcpy(cmd + 4, &cmdsz, 4);
  memcpy(cmd + 8, segname, strlen(segname) + 1);
  const uint64_t vmaddr = base, vmsize = 0x10000, maxprot = 7;
  const uint32_t initp = initprot, nsects = 1;
  memcpy(cmd + 24, &vmaddr, 8);
  memcpy(cmd + 32, &vmsize, 8);
  memcpy(cmd + 56, &maxprot, 8);
  memcpy(cmd + 60, &initp, 4);
  memcpy(cmd + 64, &nsects, 4);
  uint8_t* sect = cmd + 72;
  memcpy(sect, sectname, strlen(sectname) + 1);
  memcpy(sect + 16, segname, strlen(segname) + 1);
  const uint64_t addr = base, size = code.size() * 4;
  memcpy(sect + 32, &addr, 8);
  memcpy(sect + 40, &size, 8);
  return img;
}

// The place in an image, as its address, or 0 where there is none.
uint64_t site_in(const Image& img) {
  uint64_t found = 0;
  walk_code_sections(img.header.data(), img.header.size(),
                     [&](uint64_t addr, uint64_t size, const char* name) {
                       (void)name;
                       if (found || size < 32) return;
                       if (addr < img.base || addr + size > img.base + img.code.size() * 4) return;
                       const uint8_t* p =
                           reinterpret_cast<const uint8_t*>(img.code.data()) + (addr - img.base);
                       long off = find(p, size);
                       if (off >= 0) found = addr + off;
                     });
  return found;
}

}  // namespace

int main() {
  // The place is found by its shape.
  {
    std::vector<uint32_t> code = code_with(16);
    const uint8_t* p = reinterpret_cast<const uint8_t*>(code.data());
    check(find(p, code.size() * 4) == 64, "the site is found in the code");
  }
  {
    std::vector<uint32_t> code = code_with(16);
    code[15] = 0xd503201fu;  // nop where the call should be
    const uint8_t* p = reinterpret_cast<const uint8_t*>(code.data());
    check(find(p, code.size() * 4) == -1, "without the call before it, it is no site");
  }
  {
    std::vector<uint32_t> code = code_with(16);
    code[19] = 0xd503201fu;  // nop where the adrp should be
    const uint8_t* p = reinterpret_cast<const uint8_t*>(code.data());
    check(find(p, code.size() * 4) == -1, "without the adrp after it, it is no site");
  }
  {
    std::vector<uint32_t> code = code_with(16);
    code[17] = 0x14000020u;  // a branch where the middle word should be
    const uint8_t* p = reinterpret_cast<const uint8_t*>(code.data());
    check(find(p, code.size() * 4) == -1, "with another word in it, it is no site");
  }
  check(find(nullptr, 0) == -1, "no code, no site");

  // The words that are there say where the place goes: the answer of the lookup goes
  // out at the site + 0x7c, and the list of the names is at the site + 0xc.
  const uint64_t site = 0x1000;
  check(branch_target(kSite[0], site) == site + 0x7c, "the first word goes out");
  check(branch_target(kSite[2], site + 8) == site + 0x7c, "the third word goes out");
  check(branch_target(kPatched[1], site + 4) == site + 0x7c, "the new branch goes out");
  check(branch_target(kPatched[2], site + 8) == site + 0xc, "the new branch goes to the list");
  check(branch_condition(kPatched[1]) == 1, "the new branch is on ne");

  // The new first word compares the answer of the lookup with -1: adds wzr, w0, #1.
  check((kPatched[0] & 0xff8003ffu) == 0x3100001fu, "the new first word is adds wzr, w0, #1");
  check(((kPatched[0] >> 10) & 0xfffu) == 1u, "the new first word compares with -1");

  // ★ And the place is found in an image of the shape of the real one: the segment
  // is named __TEXT, the section of the code in it is named __text (and not after
  // the segment), and the segment may be run.
  {
    Image img = make_image("__TEXT", "__text", 5, code_with(16), 0x184260000);
    check(site_in(img) == 0x184260000 + 64, "the site is found in the image's code");
  }
  {
    Image img = make_image("__TEXT", "__text", 5, code_with(16), 0x184260000);
    img.header[0] = 0;  // not a Mach-O at all
    check(site_in(img) == 0, "an image that is no Mach-O has no site");
  }
  {
    std::vector<uint32_t> code(16, 0xd503201fu);  // no site in it
    Image img = make_image("__TEXT", "__text", 5, code, 0x184260000);
    check(site_in(img) == 0, "code without the place has no site");
  }
  {
    Image img = make_image("__DATA", "__data", 3, code_with(16), 0x184260000);
    check(site_in(img) == 0, "a segment that may not be run has no code to look in");
  }

  printf(g_fails ? "%d FAILED\n" : "all ok\n", g_fails);
  return g_fails ? 1 : 0;
}
