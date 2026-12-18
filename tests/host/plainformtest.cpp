// SPDX-License-Identifier: GPL-3.0-or-later

// The plain forms ikernel writes over the instructions a processor lacks, and the sections of an
// image it looks for them in (kernel/plain_forms.h). The cases are those of
// tools/fwprep/cache_test.go: the two must do the same to the same instruction.
#include <cstdio>
#include <vector>

#include "../../kernel/plain_forms.h"

using namespace idroid::plain_forms;

namespace {

int g_fails;

void check(bool ok, const char* what) {
  printf("  %-60s %s\n", what, ok ? "ok" : "FAIL");
  if (!ok) ++g_fails;
}

struct Case {
  const char* name;
  uint32_t in, want;
};

constexpr Case kPauth[] = {
    {"retab", 0xd65f0fffu, 0xd65f03c0u},
    {"retaa", 0xd65f0bffu, 0xd65f03c0u},
    // The same return with a register as the second modifier of the authentication
    // (the compiler's own names: RETABSPPCR and RETAASPPCR): the address is in the link
    // register, and the register is only a modifier, so they are an ordinary return.
    {"retabsppcr x16", 0xd65f0ff0u, 0xd65f03c0u},
    {"retaasppcr x0", 0xd65f0be0u, 0xd65f03c0u},
    {"retaasppcr x29", 0xd65f0bfdu, 0xd65f03c0u},
    {"braa x9, x13 -> br x9", 0xd71f092du, 0xd61f0120u},
    {"blrab x1, x2 -> blr x1", 0xd73f0c22u, 0xd63f0020u},
    {"braaz x3 -> br x3", 0xd61f087fu, 0xd61f0060u},
    {"blrabz x4 -> blr x4", 0xd63f0c9fu, 0xd63f0080u},
    {"pacia x9, x13", 0xdac101a9u, 0xd503201fu},
    {"autdb x1, x2", 0xdac11c41u, 0xd503201fu},
    {"paciza x5", 0xdac123e5u, 0xd503201fu},
    {"autdzb x6", 0xdac13fe6u, 0xd503201fu},
    {"ldraa x0, [x1, #8] -> ldr", 0xf8201420u, 0xf9400420u},
    {"ldrab x2, [sp, #4088] -> ldr", 0xf8bff7e2u, 0xf947ffe2u},
    {"ldraa x0, [x1, #-8] -> ldur", 0xf87ff420u, 0xf85f8020u},
    {"ldrab x0, [sp, #-256] -> ldur", 0xf8fe07e0u, 0xf85003e0u},
    {"ldraa x0, [x1, #-264]: no LDR takes it", 0xf87df420u, 0u},
    {"ldraa x0, [x1, #-4096]: no LDR takes it", 0xf8600420u, 0u},
    {"ldraa x0, [x1, #8]! -> ldr pre-index", 0xf8201c20u, 0xf8408c20u},
    {"ldraa x0, [x1, #-256]! -> ldr pre-index", 0xf87e0c20u, 0xf8500c20u},
    {"ldraa x0, [x1, #248]! -> ldr pre-index", 0xf821fc20u, 0xf84f8c20u},
    {"ldraa x0, [x1, #256]!: no LDR takes it", 0xf8220c20u, 0u},
    {"xpacd x17", 0xdac147f1u, 0xd503201fu},
    {"xpaci x0", 0xdac143e0u, 0xd503201fu},
    {"pacga x0, x1, x2: left", 0x9ac23020u, 0u},
    {"fjcvtzs w0, d1: left", 0x1e7e0020u, 0u},
    {"pacibsp: a hint, left", 0xd503237fu, 0u},
    {"ret", 0xd65f03c0u, 0u},
};

constexpr Case kArm64eV87[] = {
    // The slice's return (0x5520, the compiler's own name for it is "retabsppc") and
    // the slice's authentication (0xf3a0, "autibsppc"). The distance in bits 15:5 is
    // the entry of the function the instruction stands in: the PC the pointer
    // authentication is bound to, not a place to jump to. So the return is an ordinary
    // RET and the authentication a NOP.
    {"the slice's return (0x5520)", 0x5520035fu, 0xd65f03c0u},
    {"the slice's return (0x5520), another distance", 0x5520053fu, 0xd65f03c0u},
    {"the slice's return (0x5523)", 0x55230c3fu, 0xd65f03c0u},
    {"the slice's authentication (0xf3a0)", 0xf3a0001fu, 0xd503201fu},
    {"the slice's authentication (0xf3a0), another distance", 0xf3a0003fu, 0xd503201fu},
    {"the slice's authentication (0xf3a0), a third distance", 0xf3a0045fu, 0xd503201fu},
    {"the slice's authentication (0xf3a2)", 0xf3a2f2ffu, 0xd503201fu},
    {"the slice's return (0x5523)", 0x55230c3fu, 0xd65f03c0u},
    {"the add with a shift (new encoding)", 0x9a082149u, 0x8b080149u},
    {"the add with a shift (new encoding, 32 bits)", 0x1a082149u, 0x0b080149u},
    {"the subtract with a shift (new encoding)", 0xda042063u, 0xcb040063u},
    {"the subtract with a shift (new encoding, 32 bits)", 0x5a042063u, 0x4b040063u},
    {"the multiply and add (new encoding)", 0x9b782140u, 0x9b182140u},
    {"the multiply and add (new encoding, 32 bits)", 0x1b6c75deu, 0x1b0c75deu},
    {"the multiply and add (new encoding, from the cache)", 0x9b6f64f4u, 0x9b0f64f4u},
    // The compiler's own assembler is the judge here (scripts/x1/verify_plain_forms.py
    // does the same for every instruction of the slice): maddpt x0,x1,x2,x3 is
    // 0x9b620c20 and msubpt x0,x1,x2,x3 is 0x9b628c20, and the plain madd and msub of
    // the same registers are 0x9b020c20 and 0x9b028c20. The fields are in the same
    // places; only the two bits above the multiplier differ.
    {"the multiply and add (new encoding)", 0x9b620c20u, 0x9b020c20u},
    {"the multiply and subtract (new encoding)", 0x9b628c20u, 0x9b028c20u},
    {"the multiply and add (new encoding, 32 bits)", 0x1b620c20u, 0x1b020c20u},
    {"the multiply and subtract (new encoding, 32 bits)", 0x1b628c20u, 0x1b028c20u},
    {"the compare and select (new encoding): no plain form", 0x9ac86548u, 0u},
    {"the compare and select (new encoding, 32 bits): no plain form", 0x1ac86929u, 0u},
    {"the select with an immediate: no plain form", 0x11cc2908u, 0u},
    {"the select with an immediate, wide: no plain form", 0x91cc2889u, 0u},
    {"autmga x30, x31", 0xdac1a7feu, 0xd503201fu},
    // The slice's return in its register form (the compiler's own names: RETAASPPCR and
    // RETABSPPCR): they authenticate the address that is held in the link register, with
    // the register in bits 4:0 as the second modifier, and branch to it (Arm's DDI 0602,
    // 2024-12). The register is not the address, so it is an ordinary return.
    {"the slice's return, register form (retabsppcr x16)", 0xd65f0ff0u, 0xd65f03c0u},
    {"the slice's return, register form (retaasppcr x0)", 0xd65f0be0u, 0xd65f03c0u},
    {"the slice's return, register form (retaasppcr x29)", 0xd65f0bfdu, 0xd65f03c0u},
    {"pacmga x2, x3, x4", 0xdac18400u, 0xd503201fu},
    {"ret: left", 0xd65f03c0u, 0u},
};

constexpr Case kRcpc[] = {
    {"ldapr x0, [x1] -> ldar", 0xf8bfc020u, 0xc8dffc20u},
    {"ldapr w2, [x3] -> ldar", 0xb8bfc062u, 0x88dffc62u},
    {"ldaprh w4, [x5] -> ldarh", 0x78bfc0a4u, 0x48dffca4u},
    {"ldaprb w6, [x7] -> ldarb", 0x38bfc0e6u, 0x08dffce6u},
    {"ldar x0, [x1]: left", 0xc8dffc20u, 0},
};

constexpr Case kCntpct[] = {
    {"mrs x0, cntpct_el0 -> cntvct_el0", 0xd53be020u, 0xd53be040u},
    {"mrs x30, cntpct_el0 -> cntvct_el0", 0xd53be03eu, 0xd53be05eu},
    {"mrs xzr, cntpct_el0 -> cntvct_el0", 0xd53be03fu, 0xd53be05fu},
    {"mrs x0, cntvct_el0: left", 0xd53be040u, 0},
    {"mrs x0, cntfrq_el0: left", 0xd53be000u, 0},
};

// The MTE instructions (FEAT_MTE): the guest's memory carries no tags here, so they are
// nops. Their encodings come from the compiler (clang -march=armv8.5-a+memtag):
// stg x3,[x4] = 0xd9200883, ldg x5,[x6] = 0xd96000c5, stzg x10,[x11] = 0xd960096a,
// stz2g x12,[x13] = 0xd9e009ac, irg x0,x1,x2 = 0x9ac21020.
// They are not in the tables above: those are the instructions that depend on what the
// host lacks, and these do not (the guest's tags mean nothing to us either way).
void test_mte() {
  struct MteCase { const char* name; uint32_t in; };
  const MteCase cases[] = {
      {"stg x3, [x4]", 0xd9200883u},
      {"ldg x5, [x6]", 0xd96000c5u},
      {"stzg x10, [x11]", 0xd960096au},
      {"stz2g x12, [x13]", 0xd9e009acu},
      {"irg x0, x1, x2", 0x9ac21020u},
  };
  bool right = true, known = true;
  for (const MteCase& c : cases) {
    const uint32_t got = plain_form(c.in, {});
    if (got != 0xd503201fu) {
      printf("  %s: %#010x -> %#010x, want %#010x\n", c.name, c.in, got, 0xd503201fu);
      right = false;
    }
    if (!is_plain(got) || is_plain(c.in)) known = false;
  }
  // The prefetch is in the space next to the tag instructions and must be left alone.
  if (plain_form(0xd807aa98u, {}) != 0) right = false;
  printf("the tag instructions:\n");
  check(right, "each of them is a nop");
  check(known, "which is known for one, and is left when met again");
}

template <size_t N>
void test_cases(const char* what, const Case (&cases)[N], Lacks lacks) {
  bool right = true, known = true, none = true;
  for (const Case& c : cases) {
    const uint32_t got = plain_form(c.in, lacks);
    if (got != c.want) {
      printf("  %s: %#010x -> %#010x, want %#010x\n", c.name, c.in, got, c.want);
      right = false;
    }
    if (got && (!is_plain(got) || is_plain(c.in) || plain_form(got, lacks))) known = false;
    if (plain_form(c.in, {})) none = false;
  }
  printf("%s:\n", what);
  check(right, "each has its plain form, or none");
  check(known, "which is known for one, and is left when met again");
  check(none, "a processor that lacks nothing keeps them");
}

// An image's header and load commands: __TEXT (the header's segment) with code, with data that
// looks like code, and with a stub section whose end is past the file.
void test_sections() {
  std::vector<uint64_t> words(0x400);
  auto* b = reinterpret_cast<uint8_t*>(words.data());
  const uint64_t at = reinterpret_cast<uint64_t>(b), len = words.size() * 8, base = 0x100000000ull;
  const auto put = [&](uint64_t o, uint32_t v) { memcpy(b + o, &v, 4); };
  const auto put64 = [&](uint64_t o, uint64_t v) { memcpy(b + o, &v, 8); };
  const uint32_t seg = 72 + 3 * 80;
  put(0, 0xfeedfacfu);
  put(4, 0x0100000cu);
  put(16, 2);
  put(20, 16 + seg);
  put(32, 0x1b);  // LC_UUID, cut short: skipped by its size
  put(36, 16);
  const uint64_t lc = 48;
  put(lc, 0x19);
  put(lc + 4, seg);
  put64(lc + 24, base);
  put64(lc + 32, len);
  put64(lc + 48, len);
  put(lc + 64, 3);
  const auto section = [&](int i, uint64_t addr, uint64_t size, uint32_t flags) {
    const uint64_t o = lc + 72 + i * 80;
    put64(o + 32, addr);
    put64(o + 40, size);
    put(o + 64, flags);
  };
  section(0, base + 0x1000, 0x100, 0x80000400u);
  section(1, base + 0x1100, 0x100, 0);
  section(2, base + 0x1f00, 0x200, 0x80000408u);
  std::vector<uint64_t> got;
  const auto each = [&](uint64_t lo, uint64_t hi) { got.insert(got.end(), {lo - at, hi - at}); };
  printf("sections:\n");
  each_code_section(at, len, each);
  check(got == std::vector<uint64_t>{0x1000, 0x1100}, "the code inside the file, and nothing else");
  got.clear();
  each_code_section(at, 40, each);
  check(got.empty(), "nothing where the load commands are cut off");
  put(lc + 4, 4);
  each_code_section(at, len, each);
  check(got.empty(), "nothing of a load command with no size");
  put(lc + 4, seg);
  put(0, 0xbebafecau);
  each_code_section(at, len, each);
  check(got.empty(), "nothing in bytes that are no arm64 Mach-O");
}

void test_corecrypto_kept() {
  std::vector<uint64_t> words(0x400);
  auto* b = reinterpret_cast<uint8_t*>(words.data());
  const uint64_t at = reinterpret_cast<uint64_t>(b), len = words.size() * 8, base = 0x100000000ull;
  const auto put = [&](uint64_t o, uint32_t v) { memcpy(b + o, &v, 4); };
  const auto put64 = [&](uint64_t o, uint64_t v) { memcpy(b + o, &v, 8); };
  static constexpr char kName[] = "/usr/lib/system/libcorecrypto.dylib";
  const uint32_t id_size = (24 + sizeof(kName) + 7) & ~7u;
  const uint32_t seg = 72 + 80;
  put(0, 0xfeedfacfu);
  put(4, 0x0100000cu);
  put(16, 2);
  put(20, id_size + seg);
  put(32, 0xd);  // LC_ID_DYLIB
  put(36, id_size);
  put(40, 24);
  memcpy(b + 32 + 24, kName, sizeof(kName));
  const uint64_t lc = 32 + id_size;
  put(lc, 0x19);
  put(lc + 4, seg);
  put64(lc + 24, base);
  put64(lc + 32, len);
  put64(lc + 48, len);
  put(lc + 64, 1);
  put64(lc + 72 + 32, base + 0x1000);
  put64(lc + 72 + 40, 0x100);
  put(lc + 72 + 64, 0x80000400u);
  std::vector<uint64_t> got;
  each_code_section(at, len, [&](uint64_t lo, uint64_t hi) { got.push_back(lo); got.push_back(hi); });
  check(got.empty(), "libcorecrypto.dylib sections stay excluded");
}

void test_ranges() {
  CodeRanges code;
  code.add(0x1000, 0x1010);
  code.add(0x1014, 0x1020);
  check(code.contains(0x100c) && !code.contains(0x1010) && code.contains(0x1014),
        "one word of data between sections stays untouched");
  code.copy(0x1001, 0x2001, 0x1e);
  check(!code.contains(0x2000) && code.contains(0x2004) && !code.contains(0x2010) &&
        code.contains(0x2018) && !code.contains(0x201c), "only complete words in an unaligned remap");
  code.copy(0x1001, 0x2000, 0x20);
  check(!code.contains(0x2004), "a shifted remap drops the old image and adds no instructions");
  code.forget(0x1005, 0x1007);
  check(code.contains(0x1000) && !code.contains(0x1004) && code.contains(0x1008),
        "forgetting a partial instruction splits its range at word boundaries");
}

}  // namespace

int main() {
  test_mte();
  test_cases("without PAuth", kPauth, {.address_pac = true, .rcpc = false, .cntpct = false});
  test_cases("without RCpc", kRcpc, {.address_pac = false, .rcpc = true, .cntpct = false});
  test_cases("arm64e-v8.7", kArm64eV87,
             {.address_pac = false, .rcpc = false, .cntpct = false, .arm64e_v87 = true});
  test_cases("trapped CNTPCT_EL0", kCntpct, {.address_pac = false, .rcpc = false, .cntpct = true});
  test_sections();
  test_corecrypto_kept();
  test_ranges();
  printf("plainformtest: %s\n", g_fails ? "FAILED" : "all ok");
  return g_fails ? 1 : 0;
}
