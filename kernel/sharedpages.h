// SPDX-License-Identifier: GPL-3.0-or-later

// The page XNU maps for the continuous time, at the address the guest's own code uses.
//
// The dyld of /usr/lib/dyld reads it before it makes its first system call (its own
// _mach_continuous_time, disassembly of the dyld on the disk of this firmware):
//
//   0xC098FFFF0000   the byte at -8 says which counter to read (2: CNTPCT_EL0,
//                    3: CNTPCTSS_EL0), the byte at -7 says whether the timebase is in
//                    memory (0) or in the counter, the word at +0 is the timebase and
//                    the word at +0x10 the base of the counter.
//
// It is read with the word read twice and the read repeated until the two reads agree,
// so what is on the page has to be still. A page whose word keeps moving makes the guest
// spin in its own startup: it says nothing, it crashes nowhere, and it never gets past
// its first system call.
//
// The absolute time is read from the commpage (kernel/commpage.cpp), which the kernel
// fills when it installs it; that one is only looked at here, so that the log says what
// the guest will find.
//
// The address is the one in the guest's own code, checked with the compiler: the two
// instructions that make it are 0xb2704ff3 (mov x19, #0xfffff0000) and 0xf2981313
// (movk x19, #0xc098).
#pragma once
#include <ucontext.h>

#include <cstddef>
#include <cstdint>

namespace idroid::shared_pages {

inline constexpr uint64_t kContPage = 0xC098FFFF0000ull;

// The family of pages XNU maps for the kernel's own state: the timebase page, the
// continuous time page and the ones the TBI state and the kdebug flags live in. They sit
// 212 TB up, where the host cannot map anything, so a read of them is answered where it
// faults.
inline constexpr uint64_t kSharedLo = 0xC088FFFEF000ull;
inline constexpr uint64_t kSharedHi = 0xC108FFFF1000ull;

// Maps the page if it is not there or not what the guest needs, and says what was there.
// Call once, after vm::reserve_all().
void install();

// Whether the address can be read, without faulting.
bool peek(uint64_t addr, void* buf, size_t n);

// Answers the guest's read of that page when the host cannot map anything that high: the
// read gives zero, so the flags say the timebase is in memory and it does not move, and
// the guest's two reads agree at once. True when the read was answered.
bool emulate_clock_read(ucontext_t* uc, uint64_t fault_addr);

}  // namespace idroid::shared_pages
