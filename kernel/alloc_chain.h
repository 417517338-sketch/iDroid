// SPDX-License-Identifier: GPL-3.0-or-later

// The chain of metadata in front of the blocks of the dyld's own allocator.
//
// The dyld hands memory out of a pool that lives in the __TPRO_CONST segment of its
// image. In front of every block of that pool stands a piece of metadata that says where
// the block before it is and where the next one starts; the low bits of the second word
// say whether the block is in use and whether it is the last one of the pool. A chain
// that does not add up is what a crash in the allocator is about, so the reading of it is
// kept here on its own: it is pure arithmetic over the two words of a metadata, and the
// host's test can therefore hold it to what it says.
#pragma once
#include <cstdint>

namespace idroid::alloc_chain {

// The flags the low bits of the "next" word carry.
inline constexpr uint64_t kInUse = 0x01ull;
inline constexpr uint64_t kLast = 0x02ull;
inline constexpr uint64_t kFlags = kInUse | kLast;

// The size of a metadata: the block it is in front of starts after it.
inline constexpr uint64_t kMetadataSize = 16;

struct Block {
  uint64_t meta = 0;   // where the metadata stands
  uint64_t prev = 0;   // what it says: the block before this one (low bit: the pool)
  uint64_t next = 0;   // what it says: the next block, with the flags in its low bits
  uint64_t data = 0;   // where the block's own memory starts
  uint64_t size = 0;   // how much of it there is
  bool used = false;   // the block is handed out
  bool last = false;   // it is the last block of the pool
};

// What the two words of a metadata say.
//
// The size of the block is what the dyld itself works out: the distance from the end of
// the metadata to where the next one stands. It is not cut at the end of the pool, because
// the dyld does not cut it either: a block whose next metadata stands outside the pool is
// a block the dyld believes reaches past the pool, and that is worth seeing.
inline Block read(uint64_t meta, uint64_t prev, uint64_t next) {
  Block b;
  b.meta = meta;
  b.prev = prev;
  b.next = next;
  b.used = (next & kInUse) != 0;
  b.last = (next & kLast) != 0;
  b.data = meta + kMetadataSize;
  const uint64_t next_at = next & ~kFlags;
  b.size = next_at > b.data ? next_at - b.data : 0;
  return b;
}

// Where the next metadata stands, and whether the chain still makes sense: it has to
// stand inside the pool and after the one before it.
inline bool next_meta(const Block& b, uint64_t pool, uint64_t pool_size, uint64_t* out) {
  const uint64_t next_at = b.next & ~kFlags;
  if (b.last) return false;
  if (next_at <= b.meta) return false;
  if (next_at < pool || next_at - pool > pool_size) return false;
  *out = next_at;
  return true;
}

}  // namespace idroid::alloc_chain
