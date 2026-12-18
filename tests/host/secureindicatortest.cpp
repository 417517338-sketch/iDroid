// SPDX-License-Identifier: GPL-3.0-or-later

// The place in CoreAnimation's code where the name of a secure indicator layer is
// checked, and what the kernel makes of it (kernel/secure_indicator.h). The words are
// the ones of the guest's own cache (the QuartzCore of the x1 cache of the Duo), so
// that the words this test knows are the words the kernel looks for.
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

// A buffer of code with the place in it: the site at the word `at`, the call
// before it and the adrp after it.
std::vector<uint32_t> buffer_with(size_t at) {
  std::vector<uint32_t> code(at + 8, 0xd503201fu);  // nop
  code[at - 1] = kBefore;
  code[at] = kSite[0];
  code[at + 1] = kSite[1];
  code[at + 2] = kSite[2];
  code[at + 3] = kAfter;
  return code;
}

}  // namespace

int main() {
  // The site is found by its shape.
  {
    std::vector<uint32_t> code = buffer_with(16);
    const uint8_t* p = reinterpret_cast<const uint8_t*>(code.data());
    check(find(p, code.size() * 4) == 64, "the site is found in the code");
  }
  {
    std::vector<uint32_t> code = buffer_with(16);
    code[15] = 0xd503201fu;  // nop where the call should be
    const uint8_t* p = reinterpret_cast<const uint8_t*>(code.data());
    check(find(p, code.size() * 4) == -1, "without the call before it, it is no site");
  }
  {
    std::vector<uint32_t> code = buffer_with(16);
    code[19] = 0xd503201fu;  // nop where the adrp should be
    const uint8_t* p = reinterpret_cast<const uint8_t*>(code.data());
    check(find(p, code.size() * 4) == -1, "without the adrp after it, it is no site");
  }
  {
    std::vector<uint32_t> code = buffer_with(16);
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

  printf(g_fails ? "%d FAILED\n" : "all ok\n", g_fails);
  return g_fails ? 1 : 0;
}
