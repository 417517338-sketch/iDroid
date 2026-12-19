// SPDX-License-Identifier: GPL-3.0-or-later

// CoreAnimation's budget for a synchronous request to the render server, and what the
// kernel makes of it. Nothing of the guest's process here, so that
// tests/host/cabudgettest.cpp runs the same code.
//
// The place is in CA's render context (render-context.cpp:1876, the request named
// "request_synchronize"): the budget is the shorter of the caller's own timeout and
// five seconds, and the request is given up when the deadline is past.
//
//   mov  w8, #5000        ; five seconds, in milliseconds
//   umin w8, w24, w8      ; the caller's timeout, the smaller of the two
//   ucvtf d1, w8
//   ...
//   fmadd d8, d1, d2, d0  ; the deadline: now + the budget
//
// The words of the two first are the ones of the guest's own cache (the QuartzCore of
// the x1 cache of the Duo, at 0x1843a3928), so that the words this test knows are the
// words the kernel looks for.
//
// On this host the first request waits for the device (the Metal device is made, and
// the pipeline's first use is compiled), so five seconds is too short: the request is
// given up, and the daemon that asked for it (chronod) aborts (its abort() in
// libsystem_c, at 0x187e07b44 in the cache of the Duo). The budget is made forty
// seconds instead, as upstream does for the phone cache (tools/fwprep/cache.go, the
// QuartzCore query_displays): the retry interval, the success path and the permanent
// errors stay the same.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace idroid::ca_budget {

// The two words that tell the place from any other: the five seconds, and the umin
// that takes the smaller of the two timeouts.
constexpr uint32_t kFiveSeconds[2] = {0x52827108u, 0x1ac86f08u};

// What the five seconds become: forty seconds (40000 milliseconds).
constexpr uint32_t kFortySeconds = 0x52938808u;

// The place in a buffer of code, as its offset, or -1 where there is none.
inline long find(const uint8_t* code, size_t bytes) {
  if (!code || bytes < 8) return -1;
  for (size_t off = 0; off + 8 <= bytes; off += 4) {
    uint32_t w[2];
    memcpy(w, code + off, sizeof w);
    if (w[0] != kFiveSeconds[0] || w[1] != kFiveSeconds[1]) continue;
    return static_cast<long>(off);
  }
  return -1;
}

}  // namespace idroid::ca_budget
