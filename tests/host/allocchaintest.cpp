// SPDX-License-Identifier: GPL-3.0-or-later

// The reading of the dyld's allocator chain (kernel/alloc_chain.h): what the two words
// of a metadata mean. A crash in the allocator is read out of this, so what it says has
// to be right about the numbers that are really there.
#include <cstdio>

#include "../../kernel/alloc_chain.h"

using namespace idroid::alloc_chain;

namespace {

int g_fails;

void check(bool ok, const char* what) {
  printf("  %-60s %s\n", what, ok ? "ok" : "FAIL");
  if (!ok) ++g_fails;
}

}  // namespace

int main() {
  // The pool of the dyld of the A20 Pro's cache: it starts at 0x1edc2c1b0 and is 0x20000
  // long. The first metadata says: the block before is the pool itself (the low bit is
  // set) and the next block is the end of the pool (the low bits are 2, "the last one").
  {
    const uint64_t pool = 0x1edc2c1b0ull, pool_size = 0x20000ull;
    const Block b = read(pool, pool | kInUse, (pool + pool_size) | kLast);
    check(b.meta == pool, "the first metadata is at the start of the pool");
    check(b.used == false, "the first block is free");
    check(b.last == true, "the first block is the last one of the pool");
    check(b.data == pool + kMetadataSize, "the block's memory starts after its metadata");
    check(b.size == pool_size - kMetadataSize, "the block is the rest of the pool");
    uint64_t next = 0;
    check(next_meta(b, pool, pool_size, &next) == false, "the chain ends after it");
  }
  // A block that is handed out, with another one after it.
  {
    const uint64_t pool = 0x1edc2c1b0ull, pool_size = 0x20000ull;
    const uint64_t meta = pool + kMetadataSize;      // the second metadata
    const uint64_t next_meta_addr = meta + 0x200;    // the next one, 0x200 further on
    const Block b = read(meta, pool, (next_meta_addr) | kInUse);
    check(b.used == true, "a block with the low bit set is in use");
    check(b.last == false, "a block with only the low bit set is not the last one");
    check(b.data == meta + kMetadataSize, "the block's memory starts after its metadata");
    check(b.size == 0x200 - kMetadataSize, "the block runs to the next metadata");
    uint64_t next = 0;
    check(next_meta(b, pool, pool_size, &next) && next == next_meta_addr,
          "the chain goes on at the next metadata");
  }
  // A chain that leaves the pool: the metadata points outside it, which is what a
  // miscounted size does.
  {
    const uint64_t pool = 0x1edc2c1b0ull, pool_size = 0x20000ull;
    const uint64_t meta = pool + kMetadataSize;
    const Block b = read(meta, pool, (pool + pool_size + 0x1000ull));
    uint64_t next = 0;
    check(next_meta(b, pool, pool_size, &next) == false, "a next block outside the pool ends it");
    // The size is what the dyld itself works out, and it does not cut it at the end of
    // the pool: a block that reaches past the pool is a block the dyld believes in.
    check(b.size == (pool + pool_size + 0x1000ull) - b.data, "the block says how long it is");
  }
  // A chain that goes backwards.
  {
    const uint64_t pool = 0x1edc2c1b0ull, pool_size = 0x20000ull;
    const uint64_t meta = pool + kMetadataSize;
    const Block b = read(meta, pool, pool);
    uint64_t next = 0;
    check(next_meta(b, pool, pool_size, &next) == false, "a next block before this one ends it");
  }
  if (g_fails) {
    printf("  %d check(s) failed\n", g_fails);
    return 1;
  }
  printf("  all ok\n");
  return 0;
}
