// SPDX-License-Identifier: GPL-3.0-or-later

// The guest's whereabouts: a timer of our own interrupts the guest's thread every 20 ms
// and the place it was at is counted. The guest runs in this process, so the place is its
// own address and the dyld's symbols can name it.
//
// The signal is one of our own (a real-time signal the guest never uses): the kernel
// does not pass it on to the guest, and the guest's own signal mask does not touch it.

#include "sampler.h"

#include <signal.h>
#include <time.h>

#include <atomic>
#include <cstring>

#include "log.h"

namespace idroid::sampler {
namespace {

// A real-time signal of our own: 38 is SIGRTMIN + 6 on Linux (SIGRTMIN is not a
// constant there, it is a call).
constexpr int kSig = 38;
constexpr int kPlaces = 64;

std::atomic<uint64_t> g_pc[kPlaces];
std::atomic<uint64_t> g_count[kPlaces];
std::atomic<uint64_t> g_samples{0};
std::atomic<uint64_t> g_missed{0};

void on_signal(int sig, siginfo_t* si, void* ctxv) {
  (void)sig;
  (void)si;
  auto* uc = static_cast<ucontext_t*>(ctxv);
  if (!uc) return;
  const uint64_t pc = uc->uc_mcontext.pc;
  g_samples.fetch_add(1, std::memory_order_relaxed);
  for (int i = 0; i < kPlaces; ++i) {
    const uint64_t cur = g_pc[i].load(std::memory_order_relaxed);
    if (cur == pc) {
      g_count[i].fetch_add(1, std::memory_order_relaxed);
      return;
    }
    if (cur == 0) {
      uint64_t expected = 0;
      if (g_pc[i].compare_exchange_strong(expected, pc, std::memory_order_relaxed)) {
        g_count[i].store(1, std::memory_order_relaxed);
        return;
      }
    }
  }
  g_missed.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace

void start(pid_t tid) {
  struct sigaction sa{};
  sa.sa_sigaction = on_signal;
  sa.sa_flags = SA_SIGINFO | SA_RESTART;
  sigemptyset(&sa.sa_mask);
  if (sigaction(kSig, &sa, nullptr) != 0) {
    logf("ikernel: the sampler does not run: %s", strerror(errno));
    return;
  }
  struct sigevent sev{};
  sev.sigev_notify = SIGEV_THREAD_ID;
  sev.sigev_signo = kSig;
#if defined(sigev_notify_thread_id)
  sev.sigev_notify_thread_id = static_cast<pid_t>(tid);
#else
  sev._sigev_un._tid = static_cast<pid_t>(tid);
#endif
  timer_t timer;
  if (timer_create(CLOCK_MONOTONIC, &sev, &timer) != 0) {
    logf("ikernel: the sampler does not run: %s", strerror(errno));
    return;
  }
  struct itimerspec its{};
  its.it_interval.tv_nsec = 20 * 1000 * 1000;
  its.it_value.tv_nsec = 20 * 1000 * 1000;
  if (timer_settime(timer, 0, &its, nullptr) != 0) {
    logf("ikernel: the sampler does not run: %s", strerror(errno));
    timer_delete(timer);
    return;
  }
  logf("ikernel: the sampler watches the guest every 20 ms");
}

void report() {
  const uint64_t samples = g_samples.load(std::memory_order_relaxed);
  if (!samples) {
    logf("ikernel: the sampler has not seen the guest at all");
    return;
  }
  struct Row {
    uint64_t pc, count;
  };
  Row rows[kPlaces];
  int n = 0;
  for (int i = 0; i < kPlaces; ++i) {
    const uint64_t pc = g_pc[i].load(std::memory_order_relaxed);
    const uint64_t count = g_count[i].load(std::memory_order_relaxed);
    if (!pc || !count) continue;
    rows[n++] = {pc, count};
  }
  for (int i = 0; i < n; ++i)
    for (int j = i + 1; j < n; ++j)
      if (rows[j].count > rows[i].count) {
        const Row t = rows[i];
        rows[i] = rows[j];
        rows[j] = t;
      }
  logf("ikernel: the sampler took %llu samples of the guest (%llu of them in no place we kept):",
       (unsigned long long)samples, (unsigned long long)g_missed.load(std::memory_order_relaxed));
  for (int i = 0; i < n && i < 12; ++i)
    logf("ikernel:   %#llx %llu times", (unsigned long long)rows[i].pc,
         (unsigned long long)rows[i].count);
}

}  // namespace idroid::sampler
