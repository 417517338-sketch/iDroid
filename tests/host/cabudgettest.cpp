// SPDX-License-Identifier: GPL-3.0-or-later

// The place in CoreAnimation's code where the budget for a synchronous request to the
// render server is, what the kernel makes of it, and how it finds it in a cache's image
// (kernel/ca_budget.h). The words are the ones of the guest's own cache (the
// QuartzCore of the x1 cache of the Duo), so that the words this test knows are the
// words the kernel looks for. The walk of the image is the kernel's own: an image of
// the shape of the real one is made here, and the place must be found in it.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../../kernel/ca_budget.h"
#include "../../kernel/secure_indicator.h"

using namespace idroid::ca_budget;
using idroid::secure_indicator::walk_code_sections;

namespace {

int g_fails;

void check(bool ok, const char* what) {
  printf("  %-60s %s\n", what, ok ? "ok" : "FAIL");
  if (!ok) ++g_fails;
}

// The code with the place in it, at `at` words from its start.
std::vector<uint32_t> code_with(size_t at) {
  std::vector<uint32_t> code(at + 8, 0xd503201fu);  // nop
  code[at] = kFiveSeconds[0];
  code[at + 1] = kFiveSeconds[1];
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
    check(find(p, code.size() * 4) == 64, "the place is found in the code");
  }
  {
    std::vector<uint32_t> code = code_with(16);
    code[17] = 0xd503201fu;  // nop where the umin should be
    const uint8_t* p = reinterpret_cast<const uint8_t*>(code.data());
    check(find(p, code.size() * 4) == -1, "without the umin after it, it is no place");
  }
  {
    std::vector<uint32_t> code = code_with(16);
    code[16] = 0xd503201fu;  // nop where the five seconds should be
    const uint8_t* p = reinterpret_cast<const uint8_t*>(code.data());
    check(find(p, code.size() * 4) == -1, "without the five seconds, it is no place");
  }
  {
    std::vector<uint32_t> code = code_with(16);
    code[16] = kFortySeconds;  // the place is already patched
    const uint8_t* p = reinterpret_cast<const uint8_t*>(code.data());
    check(find(p, code.size() * 4) == -1, "a place already made forty seconds is no place");
  }
  check(find(nullptr, 0) == -1, "no code, no place");

  // The words say what they are: the five seconds are five thousand milliseconds in w8,
  // and the forty seconds are forty thousand.
  check((kFiveSeconds[0] & 0xFF80001Fu) == 0x52800008u, "the first word is a movz into w8");
  check(((kFiveSeconds[0] >> 5) & 0xFFFFu) == 5000u, "the first word is five thousand");
  check((kFortySeconds & 0xFF80001Fu) == 0x52800008u, "the new word is a movz into w8");
  check(((kFortySeconds >> 5) & 0xFFFFu) == 40000u, "the new word is forty thousand");

  // And the place is found in an image of the shape of the real one.
  {
    Image img = make_image("__TEXT", "__text", 5, code_with(16), 0x184260000);
    check(site_in(img) == 0x184260000 + 64, "the place is found in the image's code");
  }
  {
    Image img = make_image("__TEXT", "__text", 5, code_with(16), 0x184260000);
    img.header[0] = 0;  // not a Mach-O at all
    check(site_in(img) == 0, "an image that is no Mach-O has no place");
  }
  {
    std::vector<uint32_t> code(16, 0xd503201fu);  // no place in it
    Image img = make_image("__TEXT", "__text", 5, code, 0x184260000);
    check(site_in(img) == 0, "code without the place has no place");
  }
  {
    Image img = make_image("__DATA", "__data", 3, code_with(16), 0x184260000);
    check(site_in(img) == 0, "a segment that may not be run has no code to look in");
  }

  printf(g_fails ? "%d FAILED\n" : "all ok\n", g_fails);
  return g_fails ? 1 : 0;
}
