// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <sys/types.h>

namespace idroid::sampler {

// Watches where the guest is: a timer of our own interrupts the guest's thread every
// 20 ms and the place it was at is counted. A guest that spins in one place shows that
// place in the counts, and the place can be named with the dyld's symbols.
void start(pid_t tid);
// The places the guest was at, the busiest first.
void report();

}  // namespace idroid::sampler
