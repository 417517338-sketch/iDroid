// SPDX-License-Identifier: GPL-3.0-or-later

#include "signals.h"

#include <asm/sigcontext.h>
#include <climits>
#include <cstdio>
#include <cstdint>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <fcntl.h>
#include <time.h>
#include <cstdlib>
#include <signal.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cerrno>
#include <cstring>
#include <initializer_list>
#include <vector>
#include <linux/futex.h>

#include "alloc_chain.h"
#include "avc.h"
#include "commpage.h"
#include "darwin.h"
#include "isa_compat.h"
#include "kevent.h"
#include "loader.h"
#include "log.h"
#include "sharedpages.h"
#include "memobj.h"
#include "path.h"
#include "proc.h"
#include "trap.h"
#include "vm.h"

extern "C" void idroid_signal_entry(int, siginfo_t*, void*);
extern "C" __attribute__((visibility("hidden"))) uint32_t g_pending_guest_sigs = 0;
extern "C" __attribute__((visibility("hidden"))) uint8_t g_need_reap_children = 0;
// Read by the clock fast path in entry.S as one byte, like g_need_reap_children.
extern "C" __attribute__((visibility("hidden"))) std::atomic<bool> g_sigchld_autoreap{false};
static_assert(sizeof(std::atomic<bool>) == 1 && std::atomic<bool>::is_always_lock_free);

namespace idroid {
namespace d = darwin;

namespace {
// Host-TLS mirror of this thread's ThreadHost so idroid_enter_guest_regs can load
// ThreadHost* into TPIDR_EL0 even when called from a regular host pthread stack.
thread_local ThreadHost* g_tls_th = nullptr;
}  // namespace

// Darwin POSIX signals that ikernel safely maps to Linux signals for guest delivery/masking.
// Fault signals (SIGILL/SIGTRAP/SIGFPE/SIGBUS/SIGSEGV/SIGSYS), uncatchable signals
// (SIGKILL/SIGSTOP), and ikernel internal signals (kDumpSignal/kSuspendSignal) are excluded.
static constexpr int kDeliverableDarwinSigs[] = {
    1 /*SIGHUP*/,  2 /*SIGINT*/,   3 /*SIGQUIT*/,  6 /*SIGABRT*/,  13 /*SIGPIPE*/,
    14 /*SIGALRM*/, 15 /*SIGTERM*/, 16 /*SIGURG*/,  18 /*SIGTSTP*/, 19 /*SIGCONT*/,
    20 /*SIGCHLD*/, 21 /*SIGTTIN*/, 22 /*SIGTTOU*/, 23 /*SIGIO*/,   24 /*SIGXCPU*/,
    25 /*SIGXFSZ*/, 26 /*SIGVTALRM*/, 27 /*SIGPROF*/, 28 /*SIGWINCH*/, 30 /*SIGUSR1*/,
    31 /*SIGUSR2*/,
};

static bool is_deliverable_darwin_sig(int dsig) {
  for (int s : kDeliverableDarwinSigs)
    if (s == dsig) return true;
  return false;
}

static int deliverable_linux_to_darwin(int lsig) {
  if (lsig == SIGSYS || lsig == SIGSEGV || lsig == SIGBUS || lsig == SIGILL ||
      lsig == SIGTRAP || lsig == SIGFPE || lsig == kDumpSignal || lsig == kSuspendSignal)
    return 0;
  int dsig = proc::linux_signal_to_darwin(lsig);
  return is_deliverable_darwin_sig(dsig) ? dsig : 0;
}

static constexpr uint32_t kUncatchableDarwinMask = (1u << (9 - 1)) | (1u << (17 - 1));

int create_host_thread(pthread_t* t, const pthread_attr_t* attr, void* (*main)(void*), void* arg) {
  sigset_t set, old;
  sigemptyset(&set);
  sigaddset(&set, kDumpSignal);
  sigaddset(&set, kSuspendSignal);
  for (int dsig : kDeliverableDarwinSigs) {
    int lsig = proc::darwin_signal_to_linux(dsig);
    if (lsig > 0) sigaddset(&set, lsig);
  }
  pthread_sigmask(SIG_BLOCK, &set, &old);
  int r = pthread_create(t, attr, main, arg);
  pthread_sigmask(SIG_SETMASK, &old, nullptr);
  return r;
}

// kDumpSignal reaches guest threads only: the signal entry finds a thread's block from its
// alternate stack, which the kernel's own threads (timers, the panel's link) do not have.
// The process starts with it blocked, and a thread takes it while it can run guest code.
static void dump_signal_mask(int how) {
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, kDumpSignal);
  sigaddset(&set, kSuspendSignal);
  pthread_sigmask(how, &set, nullptr);
}
extern char g_exe_path[1024];

namespace {

// The blocks (a thread's ThreadHost and the stack its traps run on) of threads that have
// ended. A thread cannot unmap the stack it is ending on, so its block waits here until
// the thread is gone and the next new thread takes it over.
struct Retired {
  uint64_t base;
  int32_t tid;
};
constexpr int kMaxRetired = 256;
Retired g_retired[kMaxRetired];
int g_nretired = 0;
std::atomic<int> g_retired_lock{0};

struct RetiredHold {
  RetiredHold() { while (g_retired_lock.exchange(1, std::memory_order_acquire)) sched_yield(); }
  ~RetiredHold() { g_retired_lock.store(0, std::memory_order_release); }
};

bool thread_gone(int32_t tid) { return syscall(SYS_tgkill, getpid(), tid, 0) != 0 && errno == ESRCH; }

// A retired block whose thread is gone (0: none).
uint64_t take_retired() {
  RetiredHold h;
  for (int i = 0; i < g_nretired; ++i)
    if (thread_gone(g_retired[i].tid)) {
      uint64_t base = g_retired[i].base;
      g_retired[i] = g_retired[--g_nretired];
      return base;
    }
  return 0;
}

// The threads that can run guest code, for thread_suspend_port to find by their ports.
constexpr int kMaxLive = 1024;
std::atomic<ThreadHost*> g_live[kMaxLive];

void live_add(ThreadHost* th) {
  for (auto& slot : g_live) {
    ThreadHost* none = nullptr;
    if (slot.compare_exchange_strong(none, th)) return;
  }
  logf("ikernel: more than %d threads: thread_suspend will not find thread %d", kMaxLive, th->host_tid);
}

void live_remove(ThreadHost* th) {
  for (auto& slot : g_live) {
    ThreadHost* was = th;
    if (slot.compare_exchange_strong(was, nullptr)) return;
  }
}

ThreadHost* live_find(uint32_t port) {
  if (!port) return nullptr;
  for (auto& slot : g_live) {
    ThreadHost* th = slot.load(std::memory_order_acquire);
    if (th && __atomic_load_n(&th->thread_port, __ATOMIC_ACQUIRE) == port) return th;
  }
  return nullptr;
}

long futex(int32_t* word, int op, int32_t val, const struct timespec* ts = nullptr) {
  return syscall(SYS_futex, word, op, val, ts, nullptr, 0);
}

int32_t load(const int32_t* w) { return __atomic_load_n(w, __ATOMIC_SEQ_CST); }

// Stands still with the guest registers `uc` while the thread is suspended.
void park(ThreadHost* th, ucontext_t* uc) {
  int saved = errno;
  for (;;) {
    th->stopped_uc = uc;
    __atomic_store_n(&th->stopped, 1, __ATOMIC_SEQ_CST);
    futex(&th->stopped, FUTEX_WAKE_PRIVATE, INT32_MAX);
    for (int32_t c; (c = load(&th->suspend_count)) > 0;) futex(&th->suspend_count, FUTEX_WAIT_PRIVATE, c);
    __atomic_store_n(&th->stopped, 0, __ATOMIC_SEQ_CST);
    // A suspend between the count reaching 0 and `stopped` clearing saw the thread stopped:
    // it stays so.
    if (load(&th->suspend_count) == 0) break;
  }
  errno = saved;
}

// Darwin arm64 signal ABI structures (public XNU/Darwin layouts for 64-bit arm64).
struct DarwinSigInfo {
  int32_t signo;
  int32_t err;
  int32_t code;
  int32_t pid;
  uint32_t uid;
  int32_t status;
  uint64_t addr;
  uint64_t value;
  int64_t band;
  uint64_t pad[7];
};
static_assert(sizeof(DarwinSigInfo) == 104);

struct DarwinSigAltStack {
  uint64_t ss_sp;
  uint64_t ss_size;
  int32_t ss_flags;
  int32_t _pad;
};
static_assert(sizeof(DarwinSigAltStack) == 24);

struct DarwinUContext64 {
  int32_t uc_onstack;
  uint32_t uc_sigmask;
  DarwinSigAltStack uc_stack;
  uint64_t uc_link;
  uint64_t uc_mcsize;
  uint64_t uc_mcontext;
};
static_assert(sizeof(DarwinUContext64) == 56);

struct DarwinExceptionState64 {
  uint64_t far;
  uint32_t esr;
  uint32_t exception;
};

struct DarwinThreadState64 {
  uint64_t x[29];
  uint64_t fp;
  uint64_t lr;
  uint64_t sp;
  uint64_t pc;
  uint32_t cpsr;
  uint32_t pad;
};
static_assert(sizeof(DarwinThreadState64) == 272);

struct DarwinNeonState64 {
  uint64_t v[64];
  uint32_t fpsr;
  uint32_t fpcr;
  uint64_t pad;
};
static_assert(sizeof(DarwinNeonState64) == 528);

struct DarwinMContext64 {
  DarwinExceptionState64 es;
  DarwinThreadState64 ss;
  DarwinNeonState64 ns;
};
static_assert(sizeof(DarwinMContext64) == 816);

struct alignas(16) DarwinSigFrame {
  DarwinSigInfo si;
  uint8_t _pad0[8];
  DarwinUContext64 uc;
  uint8_t _pad1[8];
  DarwinMContext64 mc;
};
static_assert(__builtin_offsetof(DarwinSigFrame, uc) == 112);
static_assert(__builtin_offsetof(DarwinSigFrame, mc) == 176);
static_assert((sizeof(DarwinSigFrame) & 15) == 0);

constexpr int kDarwinSaOnstack = 0x0001;
constexpr int kDarwinSaRestart = 0x0002;
constexpr int kDarwinSaResethand = 0x0004;
constexpr int kDarwinSaNocldstop = 0x0008;
constexpr int kDarwinSaNodefer = 0x0010;
constexpr int kDarwinSaNocldwait = 0x0020;
constexpr int kDarwinSaSiginfo = 0x0040;
constexpr int kDarwinSsOnstack = 0x0001;
constexpr int kDarwinSsDisable = 0x0004;
constexpr int kUcTrad = 1;
constexpr int kUcFlavor = 30;
constexpr uint32_t kUcSetAltStack = 0x40000000u;
constexpr uint32_t kUcResetAltStack = 0x80000000u;

struct GuestSigAction {
  uint64_t handler;  // 0 = SIG_DFL, 1 = SIG_IGN, else user handler
  uint64_t tramp;    // _sigtramp address from libsystem_platform
  uint32_t mask;     // Darwin 32-bit sa_mask
  int32_t flags;     // Darwin SA_* flags
};

GuestSigAction g_guest_actions[32];
std::atomic<int> g_sigact_lock{0};
std::atomic<bool> g_sigchld_caught{false};
siginfo_t g_pending_siginfo[32];
int32_t g_pending_sender_pid[32];

int32_t translate_sender_pid(const siginfo_t* lsi) {
  if (!lsi) return 0;
  int32_t gpid = (lsi->si_pid > 0) ? proc::guest_pid_of_signal_safe(lsi->si_pid) : -1;
  return gpid > 0 ? gpid : lsi->si_pid;
}

struct SigActHold {
  SigActHold() { while (g_sigact_lock.exchange(1, std::memory_order_acquire)) sched_yield(); }
  ~SigActHold() { g_sigact_lock.store(0, std::memory_order_release); }
};

fpsimd_context* find_fpsimd(mcontext_t& m) {
  auto* p = m.__reserved;
  auto* end = p + sizeof m.__reserved;
  while (static_cast<size_t>(end - p) >= sizeof(_aarch64_ctx)) {
    auto* hdr = reinterpret_cast<_aarch64_ctx*>(p);
    if (hdr->size < sizeof *hdr || (hdr->size & 15) || hdr->size > end - p) break;
    if (hdr->magic == FPSIMD_MAGIC && hdr->size == sizeof(fpsimd_context))
      return reinterpret_cast<fpsimd_context*>(p);
    p += hdr->size;
  }
  return nullptr;
}

void sync_host_sigmask(uint32_t dmask) {
  sigset_t add{}, del{};
  sigemptyset(&add);
  sigemptyset(&del);
  for (int dsig : kDeliverableDarwinSigs) {
    int lsig = proc::darwin_signal_to_linux(dsig);
    if (lsig <= 0) continue;
    if (dmask & (1u << (dsig - 1))) sigaddset(&add, lsig);
    else sigaddset(&del, lsig);
  }
  pthread_sigmask(SIG_BLOCK, &add, nullptr);
  pthread_sigmask(SIG_UNBLOCK, &del, nullptr);
}

uint32_t read_host_sigmask_darwin() {
  sigset_t cur{};
  sigemptyset(&cur);
  pthread_sigmask(SIG_SETMASK, nullptr, &cur);
  uint32_t dmask = 0;
  for (int dsig : kDeliverableDarwinSigs) {
    int lsig = proc::darwin_signal_to_linux(dsig);
    if (lsig > 0 && sigismember(&cur, lsig) == 1) dmask |= 1u << (dsig - 1);
  }
  return dmask;
}

void apply_darwin_mask_to_sigset(uint32_t dmask, sigset_t* set) {
  for (int dsig : kDeliverableDarwinSigs) {
    int lsig = proc::darwin_signal_to_linux(dsig);
    if (lsig <= 0) continue;
    if (dmask & (1u << (dsig - 1))) sigaddset(set, lsig);
    else sigdelset(set, lsig);
  }
}

bool deliver_guest_signal_frame(ThreadHost* th, ucontext_t* uc, int dsig, const GuestSigAction& act,
                                const siginfo_t* lsi, int32_t sender_pid, uint32_t saved_dmask,
                                bool from_host_signal) {
  if (act.handler <= 1 || !act.tramp || !vm::in_guest(act.tramp)) return false;
  auto& m = uc->uc_mcontext;
  uint64_t frame_sp = 0;
  bool use_alt = false;
  if ((act.flags & kDarwinSaOnstack) && th && !(th->altstack_flags & kDarwinSsDisable) &&
      !th->on_altstack && th->altstack_sp && th->altstack_size >= sizeof(DarwinSigFrame) + 128) {
    frame_sp = (th->altstack_sp + th->altstack_size - sizeof(DarwinSigFrame)) & ~15ull;
    use_alt = true;
  } else {
    if (m.sp < sizeof(DarwinSigFrame) + 128) return false;
    frame_sp = (m.sp - 128 - sizeof(DarwinSigFrame)) & ~15ull;
  }
  if (!vm::range_in_guest(frame_sp, sizeof(DarwinSigFrame))) return false;

  DarwinSigFrame frame{};
  frame.si.signo = dsig;
  if (lsi) {
    frame.si.err = lsi->si_errno ? d::err(lsi->si_errno) : 0;
    frame.si.code = lsi->si_code;
    frame.si.pid = sender_pid;
    frame.si.uid = lsi->si_uid;
    frame.si.status = lsi->si_status;
  }
  frame.uc.uc_onstack = (th && th->on_altstack) ? 1 : 0;
  frame.uc.uc_sigmask = saved_dmask;
  if (th) {
    frame.uc.uc_stack.ss_sp = th->altstack_sp;
    frame.uc.uc_stack.ss_size = th->altstack_size;
    frame.uc.uc_stack.ss_flags = th->altstack_flags | (th->on_altstack ? kDarwinSsOnstack : 0);
  } else {
    frame.uc.uc_stack.ss_flags = kDarwinSsDisable;
  }
  frame.uc.uc_mcsize = sizeof(DarwinMContext64);
  frame.uc.uc_mcontext = frame_sp + offsetof(DarwinSigFrame, mc);

  for (int i = 0; i < 29; ++i) frame.mc.ss.x[i] = m.regs[i];
  frame.mc.ss.fp = m.regs[29];
  frame.mc.ss.lr = m.regs[30];
  frame.mc.ss.sp = m.sp;
  frame.mc.ss.pc = m.pc;
  frame.mc.ss.cpsr = static_cast<uint32_t>(m.pstate & 0xffffffffull);

  if (th && uc == &th->fast_uc) {
    memcpy(frame.mc.ns.v, th->fast_q, sizeof frame.mc.ns.v);
    uint64_t fpsr = 0, fpcr = 0;
    asm volatile("mrs %0, fpsr" : "=r"(fpsr));
    asm volatile("mrs %0, fpcr" : "=r"(fpcr));
    frame.mc.ns.fpsr = static_cast<uint32_t>(fpsr);
    frame.mc.ns.fpcr = static_cast<uint32_t>(fpcr);
  } else if (fpsimd_context* fp = find_fpsimd(m)) {
    memcpy(frame.mc.ns.v, fp->vregs, sizeof frame.mc.ns.v);
    frame.mc.ns.fpsr = fp->fpsr;
    frame.mc.ns.fpcr = fp->fpcr;
  }

  memcpy(reinterpret_cast<void*>(frame_sp), &frame, sizeof frame);

  uint32_t new_dmask = saved_dmask | act.mask;
  if (!(act.flags & kDarwinSaNodefer)) new_dmask |= 1u << (dsig - 1);
  new_dmask &= ~kUncatchableDarwinMask;
  if (th) {
    th->guest_sigmask = new_dmask;
    if (use_alt) th->on_altstack = 1;
  }
  if (from_host_signal) {
    apply_darwin_mask_to_sigset(new_dmask, &uc->uc_sigmask);
  } else {
    sync_host_sigmask(new_dmask);
  }

  const uint64_t orig_pc = m.pc;
  m.regs[0] = act.handler;
  m.regs[1] = (act.flags & kDarwinSaSiginfo) ? kUcFlavor : kUcTrad;
  m.regs[2] = static_cast<uint64_t>(dsig);
  m.regs[3] = frame_sp + offsetof(DarwinSigFrame, si);
  m.regs[4] = frame_sp + offsetof(DarwinSigFrame, uc);
  m.regs[5] = 0;
  m.regs[30] = orig_pc;
  m.sp = frame_sp;
  m.pc = act.tramp;
  m.pstate &= ~0xf0000000ull;
  return true;
}

__attribute__((noinline)) void deliver_pending_guest_signal(ThreadHost* th, ucontext_t* uc) {
  if (__atomic_exchange_n(&g_need_reap_children, 0, __ATOMIC_ACQ_REL) ||
      (g_sigchld_autoreap.load(std::memory_order_acquire) &&
       !g_sigchld_caught.load(std::memory_order_acquire) && proc::take_child_exited())) {
    proc::reap_auto_reaped_children();
  }
  if (!th) return;
  const bool from_sigsuspend = th->has_sigsuspend_restore != 0;
  const uint32_t check_mask = from_sigsuspend ? th->sigsuspend_temp_mask : th->guest_sigmask;
  const uint32_t restore_mask = from_sigsuspend ? th->sigsuspend_restore_mask : th->guest_sigmask;
  const bool can_restart = th->can_restart != 0;
  th->can_restart = 0;

  uint32_t th_pend = __atomic_load_n(&th->pending_sigs, __ATOMIC_ACQUIRE);
  uint32_t gl_pend = __atomic_load_n(&g_pending_guest_sigs, __ATOMIC_ACQUIRE);
  uint32_t avail = (th_pend | gl_pend) & ~check_mask;
  if (!avail) {
    if (from_sigsuspend) th->has_sigsuspend_restore = 0;
    return;
  }

  for (int dsig = 1; dsig <= 31; ++dsig) {
    uint32_t bit = 1u << (dsig - 1);
    if (!(avail & bit)) continue;
    bool claimed = false;
    if (th_pend & bit) {
      if (__atomic_fetch_and(&th->pending_sigs, ~bit, __ATOMIC_ACQ_REL) & bit) claimed = true;
    }
    if (!claimed && (gl_pend & bit)) {
      if (__atomic_fetch_and(&g_pending_guest_sigs, ~bit, __ATOMIC_ACQ_REL) & bit) claimed = true;
    }
    if (!claimed) continue;

    GuestSigAction act{};
    {
      SigActHold h;
      act = g_guest_actions[dsig];
      if (act.handler > 1 && (act.flags & kDarwinSaResethand)) {
        g_guest_actions[dsig] = {};
        if (dsig == 20) {
          g_sigchld_autoreap.store(false, std::memory_order_release);
          g_sigchld_caught.store(false, std::memory_order_release);
        }
        int lsig = proc::darwin_signal_to_linux(dsig);
        if (lsig > 0) signal(lsig, SIG_DFL);
      }
    }
    siginfo_t si_copy = g_pending_siginfo[dsig];
    int32_t sender_pid = g_pending_sender_pid[dsig];
    if (act.handler > 1 && act.tramp) {
      th->has_sigsuspend_restore = 0;
      if (can_restart && (act.flags & kDarwinSaRestart)) {
        uc->uc_mcontext.pc = th->restart_pc;
        uc->uc_mcontext.regs[0] = th->restart_x0;
        uc->uc_mcontext.regs[16] = th->restart_x16;
        uc->uc_mcontext.pstate = th->restart_pstate;
      }
      if (deliver_guest_signal_frame(th, uc, dsig, act, &si_copy, sender_pid, restore_mask, false)) return;
    }
  }
  if (from_sigsuspend) th->has_sigsuspend_restore = 0;
}

// The system call a thread is in: entered, and left (where it stops if suspended meanwhile).
// call_state is 1 in a call, 2 once a suspender has taken the call's registers as the
// thread's (the thread is then stopped without a signal, which would interrupt the call).
inline void call_enter(ThreadHost* th, ucontext_t* uc) {
  th->in_call = uc;
  __atomic_store_n(&th->call_state, 1, __ATOMIC_SEQ_CST);
}

inline void call_leave(ThreadHost* th, ucontext_t* uc) {
  int32_t was = __atomic_exchange_n(&th->call_state, 0, __ATOMIC_SEQ_CST);
  if (__builtin_expect(was == 2 || load(&th->suspend_count) > 0, 0)) park(th, uc);
  th->in_call = nullptr;
  // Fast path after the SEQ_CST exchange above: skip atomic RMWs and signal delivery when
  // no pending signal, autoreap state, or syscall restart/sigsuspend restore is active.
  const uint32_t work =
      __atomic_load_n(&th->pending_sigs, __ATOMIC_RELAXED) |
      __atomic_load_n(&g_pending_guest_sigs, __ATOMIC_RELAXED) |
      static_cast<uint32_t>(__atomic_load_n(&g_need_reap_children, __ATOMIC_RELAXED)) |
      static_cast<uint32_t>(g_sigchld_autoreap.load(std::memory_order_relaxed)) |
      th->can_restart | th->has_sigsuspend_restore;
  if (__builtin_expect(work != 0, 0)) deliver_pending_guest_signal(th, uc);
}

}  // namespace

void stop_if_suspended(ThreadHost* th, ucontext_t* uc) {
  if (load(&th->suspend_count) > 0) park(th, uc);
}

int thread_suspend_port(uint32_t port) {
  ThreadHost* th = live_find(port);
  if (!th) {
    logf("ikernel: thread_suspend: no thread of port %#x", port);
    return 4;  // KERN_INVALID_ARGUMENT
  }
  if (th == g_tls_th) return 4;  // suspending oneself: nothing would resume it here
  if (__atomic_fetch_add(&th->suspend_count, 1, __ATOMIC_SEQ_CST) > 0) return 0;
  for (int tries = 0; tries < 500; ++tries) {
    if (load(&th->stopped)) return 0;
    int32_t in = 1;
    if (__atomic_compare_exchange_n(&th->call_state, &in, 2, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) ||
        in == 2)
      return 0;
    if (syscall(SYS_tgkill, getpid(), th->host_tid, kSuspendSignal) != 0 && errno == ESRCH) return 0;
    struct timespec ts = {0, 2 * 1000 * 1000};
    futex(&th->stopped, FUTEX_WAIT_PRIVATE, 0, &ts);
  }
  logf("ikernel: thread_suspend: thread %d did not stop in a second", th->host_tid);
  __atomic_fetch_sub(&th->suspend_count, 1, __ATOMIC_SEQ_CST);
  futex(&th->suspend_count, FUTEX_WAKE_PRIVATE, INT32_MAX);
  return 5;  // KERN_FAILURE
}

int thread_resume_port(uint32_t port) {
  ThreadHost* th = live_find(port);
  if (!th) return 4;
  for (int32_t c = load(&th->suspend_count);;) {
    if (c <= 0) return 5;  // KERN_FAILURE: not suspended
    if (__atomic_compare_exchange_n(&th->suspend_count, &c, c - 1, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
      if (c == 1) futex(&th->suspend_count, FUTEX_WAKE_PRIVATE, INT32_MAX);
      return 0;
    }
  }
}

int thread_get_state_port(uint32_t port, uint32_t flavor, uint32_t* out, uint32_t* count) {
  ThreadHost* th = live_find(port);
  if (!th) return 4;
  constexpr uint32_t kWords = 68;   // ARM_THREAD_STATE64_COUNT
  constexpr uint32_t kNeonWords = 132;  // ARM_NEON_STATE64_COUNT
  uint32_t head = flavor == 1 ? 2 : 0;
  if (flavor == 17 ? *count < kNeonWords
                   : ((flavor != 6 && flavor != 1) || *count < head + kWords)) {
    logf("ikernel: thread_get_state: flavor %u count %u", flavor, *count);
    return 4;
  }
  ucontext_t* uc = nullptr;
  if (th == g_tls_th) {
    uc = th->in_call;
  } else {
    if (load(&th->suspend_count) <= 0) {
      logf("ikernel: thread_get_state of thread %d, which is not suspended", th->host_tid);
      return 5;
    }
    uc = load(&th->stopped) ? th->stopped_uc : __atomic_load_n(&th->in_call, __ATOMIC_ACQUIRE);
  }
  if (!uc) return 5;
  auto& m = uc->uc_mcontext;
  if (flavor == 17) {  // ARM_NEON_STATE64: v0..v31, fpsr, fpcr, two zero pad words
    fpsimd_context* fp = find_fpsimd(m);
    if (!fp && uc == &th->fast_uc) {
      // A fast svc's frame carries no fpsimd record: entry.S saved the registers in fast_q
      // and the status/control pair beside it.
      memcpy(out, th->fast_q, sizeof th->fast_q);
      out[128] = th->fast_fpsr;
      out[129] = th->fast_fpcr;
    } else if (!fp) {
      return 5;
    } else {
      memcpy(out, fp->vregs, sizeof fp->vregs);
      out[128] = fp->fpsr;
      out[129] = fp->fpcr;
    }
    out[130] = out[131] = 0;
    *count = 132;
    return 0;
  }
  // arm_thread_state64: x0..x28, fp, lr, sp, pc, cpsr, flags (NO_PTRAUTH: plain pointers)
  uint64_t st[34];
  for (int i = 0; i < 29; ++i) st[i] = m.regs[i];
  st[29] = m.regs[29];
  st[30] = m.regs[30];
  st[31] = m.sp;
  st[32] = m.pc;
  uint32_t tail[2] = {static_cast<uint32_t>(m.pstate), 1};
  memcpy(&st[33], tail, 8);
  if (head) {
    out[0] = 6;  // ARM_THREAD_STATE64
    out[1] = kWords;
  }
  memcpy(out + head, st, sizeof st);
  *count = head + kWords;
  return 0;
}

namespace {

enum class ProcStat { kOk, kGone, kError };

ProcStat read_proc_thread_stat(int32_t host_tid, uint64_t* user_us, uint64_t* sys_us, char* state) {
  char path[64];
  snprintf(path, sizeof path, "/proc/self/task/%d/stat", host_tid);
  int fd;
  do {
    fd = open(path, O_RDONLY | O_CLOEXEC);
  } while (fd < 0 && errno == EINTR);
  if (fd < 0) return (errno == ENOENT || errno == ESRCH) ? ProcStat::kGone : ProcStat::kError;
  char buf[1024];
  size_t total = 0;
  int rerr = 0;
  while (total < sizeof buf - 1) {
    ssize_t n = read(fd, buf + total, sizeof buf - 1 - total);
    if (n > 0) {
      total += static_cast<size_t>(n);
      continue;
    }
    if (n == 0) break;
    if (errno == EINTR) continue;
    rerr = errno;
    break;
  }
  close(fd);
  if (rerr != 0) return (rerr == ENOENT || rerr == ESRCH) ? ProcStat::kGone : ProcStat::kError;
  if (total == 0) return ProcStat::kError;
  buf[total] = 0;
  // comm in (...) may contain spaces or ')': locate the last ')' before field 3 (state).
  const char* rp = strrchr(buf, ')');
  if (!rp) return ProcStat::kError;
  char st = 0;
  unsigned long long ut = 0, kt = 0;
  if (sscanf(rp + 1, " %c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu %llu", &st, &ut, &kt) != 3)
    return ProcStat::kError;
  long hz = sysconf(_SC_CLK_TCK);
  if (hz <= 0) hz = 100;
  const uint64_t h = static_cast<uint64_t>(hz);
  auto ticks_to_us = [h](unsigned long long ticks) -> uint64_t {
    return (ticks / h) * 1000000ull + ((ticks % h) * 1000000ull) / h;
  };
  *user_us = ticks_to_us(ut);
  *sys_us = ticks_to_us(kt);
  *state = st;
  return ProcStat::kOk;
}

void read_proc_thread_comm(int32_t host_tid, char out[64]) {
  memset(out, 0, 64);
  char path[64];
  snprintf(path, sizeof path, "/proc/self/task/%d/comm", host_tid);
  int fd;
  do {
    fd = open(path, O_RDONLY | O_CLOEXEC);
  } while (fd < 0 && errno == EINTR);
  if (fd < 0) return;
  ssize_t n;
  do {
    n = read(fd, out, 63);
  } while (n < 0 && errno == EINTR);
  close(fd);
  if (n <= 0) {
    out[0] = 0;
    return;
  }
  out[n] = 0;
  while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = 0;
}

}  // namespace

int thread_info_port(uint32_t port, int32_t flavor, uint32_t* out, uint32_t* count) {
  if (!out || !count) return 4;
  ThreadHost* th = (port && g_tls_th &&
                    __atomic_load_n(&g_tls_th->thread_port, __ATOMIC_ACQUIRE) == port)
                       ? g_tls_th
                       : live_find(port);
  if (!th) return 4;  // KERN_INVALID_ARGUMENT

  const bool self = (th == g_tls_th);
  const int32_t host_tid = th->host_tid;
  const uint64_t tsd = __atomic_load_n(&th->tsd, __ATOMIC_RELAXED);
  const int32_t susp = load(&th->suspend_count);

  if (flavor == 4) {  // THREAD_IDENTIFIER_INFO (6 words)
    constexpr uint32_t kWords = 6;
    if (*count < kWords) return 4;
    if (!self && thread_gone(host_tid)) return 4;
    uint64_t v[3] = {static_cast<uint64_t>(host_tid), tsd, 0};
    memcpy(out, v, sizeof v);
    // XNU's THREAD_IDENTIFIER_INFO does not overwrite *thread_info_outCnt on return.
    return 0;
  }

  if (flavor == 10) {  // THREAD_SCHED_TIMESHARE_INFO (mach/policy.h)
    if (*count < 5 || (!self && thread_gone(host_tid))) return 4;
    // Same default priorities as THREAD_EXTENDED_INFO: maximum, base, current.
    // The thread is not depressed and has no saved priority.
    const int32_t info[5] = {63, 31, 31, 0, -1};
    memcpy(out, info, sizeof info);
    *count = 5;
    return 0;
  }

  if (flavor != 3 && flavor != 5) {
    ILOG(kMissing, "thread_info: flavor %d count %u", flavor, *count);
    return 4;
  }

  const uint32_t need = flavor == 3 ? 10u : 28u;
  if (*count < need) return 4;

  uint64_t user_us = 0, sys_us = 0;
  char st = 'R';
  if (self) {
    struct rusage ru{};
    if (getrusage(RUSAGE_THREAD, &ru) == 0) {
      auto tv_to_us = [](const struct timeval& tv) -> uint64_t {
        if (tv.tv_sec < 0) return 0;
        uint64_t u = tv.tv_usec > 0 ? static_cast<uint64_t>(tv.tv_usec) : 0;
        return static_cast<uint64_t>(tv.tv_sec) * 1000000ull + u;
      };
      user_us = tv_to_us(ru.ru_utime);
      sys_us = tv_to_us(ru.ru_stime);
    } else {
      struct timespec ts{};
      if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0 && ts.tv_sec >= 0) {
        uint64_t ns = ts.tv_nsec > 0 ? static_cast<uint64_t>(ts.tv_nsec) : 0;
        user_us = static_cast<uint64_t>(ts.tv_sec) * 1000000ull + ns / 1000ull;
      }
    }
  } else {
    ProcStat ps = read_proc_thread_stat(host_tid, &user_us, &sys_us, &st);
    if (ps == ProcStat::kGone) return 4;  // KERN_INVALID_ARGUMENT
    if (ps != ProcStat::kOk) return thread_gone(host_tid) ? 4 : 5;  // KERN_INVALID_ARGUMENT / KERN_FAILURE
  }

  int32_t run_state = 1;  // TH_STATE_RUNNING
  if (susp > 0 || st == 'T' || st == 't') run_state = 2;       // TH_STATE_STOPPED
  else if (!self && (st == 'S' || st == 'D')) run_state = 3;   // TH_STATE_WAITING

  if (flavor == 3) {  // THREAD_BASIC_INFO (10 words)
    auto split_tv = [](uint64_t us, int32_t* sec, int32_t* usec) {
      uint64_t s = us / 1000000ull;
      *sec = s > static_cast<uint64_t>(INT32_MAX) ? INT32_MAX : static_cast<int32_t>(s);
      *usec = static_cast<int32_t>(us % 1000000ull);
    };
    int32_t info[10] = {};
    split_tv(user_us, &info[0], &info[1]);
    split_tv(sys_us, &info[2], &info[3]);
    info[4] = 0;          // cpu_usage (placeholder)
    info[5] = 1;          // POLICY_TIMESHARE
    info[6] = run_state;  // run_state
    info[7] = 0;          // flags
    info[8] = susp;       // suspend_count
    info[9] = 0;          // sleep_time (placeholder)
    memcpy(out, info, sizeof info);
    *count = 10;
    return 0;
  }

  // THREAD_EXTENDED_INFO (28 words, 112 bytes): measured CPU times plus placeholder
  // cpu_usage/sleep_time (0) and default Mach timeshare priorities (31/31/63).
  uint8_t ext[112] = {};
  uint64_t times_ns[2] = {user_us * 1000ull, sys_us * 1000ull};
  int32_t meta[8] = {0, 1 /*POLICY_TIMESHARE*/, run_state, 0, 0, 31, 31, 63};
  memcpy(ext, times_ns, 16);
  memcpy(ext + 16, meta, 32);
  read_proc_thread_comm(host_tid, reinterpret_cast<char*>(ext + 48));
  memcpy(out, ext, sizeof ext);
  *count = 28;
  return 0;
}

void thread_retire() {
  ThreadHost* th = g_tls_th ? g_tls_th : current_thread();
  if (!th) return;
  g_tls_th = nullptr;
  dump_signal_mask(SIG_BLOCK);
  live_remove(th);
  RetiredHold h;
  if (g_nretired == kMaxRetired) {
    // Full: give back the ones whose threads are gone.
    for (int i = 0; i < g_nretired;) {
      if (thread_gone(g_retired[i].tid)) {
        munmap(reinterpret_cast<void*>(g_retired[i].base), ThreadHost::kStackSize);
        g_retired[i] = g_retired[--g_nretired];
      } else {
        ++i;
      }
    }
  }
  if (g_nretired < kMaxRetired) g_retired[g_nretired++] = {reinterpret_cast<uint64_t>(th), static_cast<int32_t>(gettid())};
}

void threads_retired_reset() {
  // After fork: the list's lock may have been held by a thread that is not here. The
  // blocks listed are threads' of the parent, gone here: the next new threads take them.
  g_retired_lock.store(0);
  // The threads of the parent but this one are not here.
  for (auto& slot : g_live)
    if (slot.load() != g_tls_th) slot.store(nullptr);
}

ThreadHost* thread_prepare() {
  // 256 KiB, aligned to its size so the handler finds the block from sp.
  constexpr uint64_t kSize = ThreadHost::kStackSize;
  uint64_t base = take_retired();
  if (!base) {
    auto* raw = static_cast<uint8_t*>(mmap(nullptr, 2 * kSize, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (raw == MAP_FAILED) fatal("alt stack");
    base = (reinterpret_cast<uint64_t>(raw) + kSize - 1) & ~(kSize - 1);
    if (base > reinterpret_cast<uint64_t>(raw)) munmap(raw, base - reinterpret_cast<uint64_t>(raw));
    uint64_t end = reinterpret_cast<uint64_t>(raw) + 2 * kSize;
    if (end > base + kSize) munmap(reinterpret_cast<void*>(base + kSize), end - base - kSize);
  }
  auto* th = reinterpret_cast<ThreadHost*>(base);
  memset(th, 0, offsetof(ThreadHost, fast_q));
  th->fast_uc.uc_mcontext.fault_address = 0;
  th->magic = ThreadHost::kMagic;
  uint64_t x18;
  asm volatile("mov %0, x18" : "=r"(x18));
  th->host_x18 = x18;
  uint64_t tpidr;
  asm volatile("mrs %0, tpidr_el0" : "=r"(tpidr));
  th->host_tpidr = tpidr;
  th->host_tid = static_cast<int32_t>(gettid());
  th->suspend_count = 0;
  th->stopped = 0;
  th->stopped_uc = nullptr;
  th->call_state = 0;
  th->pending_sigs = 0;
  th->sigsuspend_restore_mask = 0;
  th->sigsuspend_temp_mask = 0;
  th->has_sigsuspend_restore = 0;
  th->on_altstack = 0;
  th->altstack_sp = 0;
  th->altstack_size = 0;
  th->altstack_flags = kDarwinSsDisable;
  th->can_restart = 0;
  th->thread_port_key = 0;
  g_tls_th = th;
  live_add(th);
  stack_t ss{};
  ss.ss_sp = reinterpret_cast<void*>(base + ThreadHost::kAltStackOffset);
  ss.ss_size = kSize - ThreadHost::kAltStackOffset;
  if (sigaltstack(&ss, nullptr) != 0) fatal("sigaltstack");
  dump_signal_mask(SIG_UNBLOCK);
  if (th->host_tid == getpid()) {
    th->guest_sigmask = read_host_sigmask_darwin();
  } else {
    // Non-leader threads inherit the creator's mask in host_thread_main (threads.cpp).
    th->guest_sigmask = 0;
  }
  // Apple's code signs pointers; with the address keys off every PAC* leaves the
  // pointer as it is and every AUT* passes, as the preprocessed cache expects.
  // A processor without PAuth has no keys (its PAC instructions trap: isa_compat.cpp); one
  // with them cannot run the cache with its keys on, which needs the key-control prctl
  // (Linux 5.13, or a backport such as Android 5.10 GKI) to turn off.
  if (prctl(60 /* PR_PAC_SET_ENABLED_KEYS */, 0xf, 0, 0, 0) != 0 && (getauxval(AT_HWCAP) & HWCAP_PACA))
    fatal("the processor has pointer authentication, and its keys cannot be turned off "
          "(PR_PAC_SET_ENABLED_KEYS needs Linux 5.13 or later, or a kernel with the backport)");
  return th;
}

ThreadHost* current_thread() {
  uint64_t sp = reinterpret_cast<uint64_t>(__builtin_frame_address(0));
  auto* th = reinterpret_cast<ThreadHost*>(sp & ~(ThreadHost::kStackSize - 1));
  return th->magic == ThreadHost::kMagic ? th : nullptr;
}

void log_guest_frames(uint64_t fp) {
  // Frame-pointer walk through guest frames.
  for (int i = 0; i < 32 && vm::in_guest(fp) && (fp & 7) == 0; ++i) {
    uint64_t next = reinterpret_cast<uint64_t*>(fp)[0], ret = reinterpret_cast<uint64_t*>(fp)[1];
    logf("  frame %2d %#llx", i, (unsigned long long)(ret & 0x0000007FFFFFFFFFull));
    if (next <= fp) break;
    fp = next;
  }
}

namespace {

// Reads guest memory that may not be mapped: false where any of it is not.
bool read_guest(uint64_t addr, void* out, size_t n) {
  iovec local = {out, n}, remote = {reinterpret_cast<void*>(addr), n};
  return process_vm_readv(static_cast<pid_t>(syscall(SYS_getpid)), &local, 1, &remote, 1, 0) ==
         static_cast<ssize_t>(n);
}

// A C string of the guest's, for the log: up to cap - 1 bytes, as far as it can be read.
void read_guest_string(uint64_t addr, char* out, size_t cap) {
  size_t n = 0;
  while (n + 1 < cap) {
    // To the end of the page, so that a string that ends before unmapped memory is read.
    size_t want = std::min<size_t>(cap - 1 - n, vm::kPage - (addr + n) % vm::kPage);
    if (!read_guest(addr + n, out + n, want)) break;
    if (void* nul = memchr(out + n, 0, want)) {
      n = static_cast<char*>(nul) - out;
      break;
    }
    n += want;
  }
  out[n] = 0;
  for (char* c = out; *c; ++c)
    if (*c == '\n') *c = ' ';
}

}  // namespace

// A piece of the guest's memory, written out to a file of its own.
static void write_guest_bytes(const char* name, uint64_t addr, uint64_t size) {
  if (!addr || !size || size > (1u << 20)) return;
  int fd = open(name, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    logf("ikernel: cannot write %s: %s", name, strerror(errno));
    return;
  }
  std::vector<uint8_t> buf(size);
  if (!read_guest(addr, buf.data(), size)) {
    logf("ikernel: %s: the memory at %#llx cannot be read", name, (unsigned long long)addr);
    close(fd);
    return;
  }
  if (write(fd, buf.data(), size) != static_cast<ssize_t>(size))
    logf("ikernel: %s: write failed", name);
  close(fd);
  logf("ikernel: %s: %llu bytes at %#llx", name, (unsigned long long)size, (unsigned long long)addr);
}

// The dyld's own allocator: a pool of memory with a chain of metadata in front of each
// block. The metadata says where the block before it is (_prev; the low bit set means it
// is the pool itself) and where the next one starts (_next; two flags sit in its low
// bits, 1 = this block is in use and 2 = it is the last one). The block follows its own
// metadata. A chain that does not add up, or a block that overlaps another, is what a
// crash in the allocator is about, so the chain is written out as it stands.
static void dump_allocator_chain(uint64_t pool, uint64_t size) {
  if (!pool || !size) return;
  logf("ikernel: the dyld's allocator: the pool at %#llx+%#llx", (unsigned long long)pool,
       (unsigned long long)size);
  uint64_t at = pool;
  for (uint32_t i = 0; i < 64; ++i) {
    uint64_t meta[2];
    if (!read_guest(at, meta, sizeof meta)) {
      logf("ikernel:   block %u: the metadata at %#llx cannot be read", i,
           (unsigned long long)at);
      return;
    }
    const alloc_chain::Block b = alloc_chain::read(at, meta[0], meta[1]);
    logf("ikernel:   block %u: metadata %#llx, data %#llx-%#llx (%llu bytes), prev %#llx, "
         "next %#llx, %s%s", i, (unsigned long long)b.meta, (unsigned long long)b.data,
         (unsigned long long)(b.data + b.size), (unsigned long long)b.size,
         (unsigned long long)b.prev, (unsigned long long)b.next,
         b.used ? "in use" : "free", b.last ? ", the last one" : "");
    if (b.data + b.size > pool + size)
      logf("ikernel:   the block reaches past the end of the pool (%llu bytes past it)",
           (unsigned long long)(b.data + b.size - pool - size));
    uint64_t next = 0;
    if (!alloc_chain::next_meta(b, pool, size, &next)) {
      if (!b.last) logf("ikernel:   the chain leaves the pool here");
      return;
    }
    at = next;
  }
}

// What the process's libraries left for the crash reporter: each image of the shared cache
// may have a __crash_info section (crashreporter_annotations_t: a version, then pointers to
// a message, a signature, a backtrace and a second message), where abort(), assertions,
// the Swift runtime, libdispatch and others put the reason before they stop the process.
// On a phone the reason is in the crash log; here it is logged with the fault.
void log_crash_messages() {
  const uint64_t base = loader::g_cache.base;
  uint32_t images[2];  // imagesOffset, imagesCount
  if (!base || !read_guest(base + 0x1c0, images, sizeof images) || images[1] > 20000) return;
  for (uint32_t i = 0; i < images[1]; ++i) {
    struct { uint64_t address, mod_time, inode; uint32_t path_offset, pad; } info;
    if (!read_guest(base + images[0] + i * sizeof info, &info, sizeof info)) return;
    uint32_t mh[8];  // mach_header_64: magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds
    if (!read_guest(info.address, mh, sizeof mh) || mh[0] != 0xfeedfacf || mh[5] > (1u << 20)) continue;
    static uint8_t cmds[1u << 16];
    const uint32_t size = std::min<uint32_t>(mh[5], sizeof cmds);
    if (!read_guest(info.address + sizeof mh, cmds, size)) continue;
    for (uint32_t at = 0, k = 0; k < mh[4] && at + 8 <= size; ++k) {
      uint32_t cmd, len;
      memcpy(&cmd, cmds + at, 4);
      memcpy(&len, cmds + at + 4, 4);
      if (len < 8 || len > size - at) break;
      if (cmd == 0x19 && len >= 72) {  // LC_SEGMENT_64, its sections after 72 bytes, 80 each
        uint32_t nsects;
        memcpy(&nsects, cmds + at + 64, 4);
        for (uint32_t n = 0; n < nsects && 72 + (n + 1) * 80ull <= len; ++n) {
          const uint8_t* sect = cmds + at + 72 + n * 80;
          if (strncmp(reinterpret_cast<const char*>(sect), "__crash_info", 16) != 0) continue;
          uint64_t addr, fields[5];
          memcpy(&addr, sect + 32, 8);
          if (!read_guest(addr, fields, sizeof fields)) continue;
          static const char* const kNames[] = {nullptr, "message", "signature", "backtrace", "message 2"};
          for (int f = 1; f < 5; ++f) {
            if (!fields[f]) continue;
            char text[1024], path[256];
            read_guest_string(fields[f], text, sizeof text);
            read_guest_string(base + info.path_offset, path, sizeof path);
            const char* name = strrchr(path, '/');
            if (text[0]) logf("  %s's %s: %s", name ? name + 1 : path, kNames[f], text);
          }
        }
      }
      at += len;
    }
  }
}

namespace {

// --probe: debugging breakpoints in guest code. A probe logs the registers when its
// address is reached, up to its hit limit. The instruction is put back to run; a second
// breakpoint on the next instruction re-arms the probe (not after a branch: one hit).
struct Probe {
  uint64_t addr;
  uint32_t orig, next_orig;
  int hits_left;
  bool armed, rearm_armed;
  int reg;         // -1, or: also log the 8 bytes at x[reg] + off
  int64_t off;
  int64_t off2;    // INT64_MIN, or: and the 8 bytes at that value + off2
};
Probe g_probes[64];
int g_nprobes = 0;
bool g_decoder_registration = false;
// A second thread may already have fetched a breakpoint while the first
// restores it. Never block in a signal handler (SA_NODEFER permits nesting).
std::atomic_flag g_probe_busy = ATOMIC_FLAG_INIT;
struct ReleaseProbe {
  ~ReleaseProbe() { g_probe_busy.clear(std::memory_order_release); }
};
constexpr uint32_t kProbeBrk = 0xD420FA00, kRearmBrk = 0xD420FA20;  // brk #0x7d0 / #0x7d1

bool poke(uint64_t addr, uint32_t insn) { return vm::write_code(addr, &insn, 4); }

bool is_branch(uint32_t i) {
  return (i & 0x7C000000) == 0x14000000 ||  // b, bl
         (i & 0xFF000010) == 0x54000000 ||  // b.cond
         (i & 0x7E000000) == 0x34000000 ||  // cbz, cbnz
         (i & 0x7E000000) == 0x36000000 ||  // tbz, tbnz
         (i & 0xFE000000) == 0xD6000000;    // br, blr, ret (and the authenticated forms)
}

// Whether the break the guest hit is one the probes of an earlier build left in its
// files (they are written into the file itself, so they outlive the build that wrote them).
bool old_probe_break(ucontext_t* uc) {
  auto& m = uc->uc_mcontext;
  if (!vm::range_in_guest(m.pc, 4)) return false;
  uint32_t insn = 0;
  memcpy(&insn, reinterpret_cast<void*>(m.pc), sizeof insn);
  return insn == kProbeBrk || insn == kRearmBrk;
}

bool probe_hit(ucontext_t* uc) {
  auto& m = uc->uc_mcontext;
  // The configured addresses are immutable while guest threads run. Don't
  // turn an unrelated breakpoint into a retry if the probe happens to be busy.
  int i = 0;
  while (i < g_nprobes && m.pc != g_probes[i].addr && m.pc != g_probes[i].addr + 4) ++i;
  if (i == g_nprobes) return false;

  // VTRegisterVideoDecoderWithInfo(codec, info, factory). Two threads can
  // trap before either restores the instruction. Update each saved context
  // before retrying, even if the other thread owns the patching step.
  if (g_decoder_registration && m.pc == avc::kRegistration) {
    if ((avc::requested & avc::kAvc) && m.regs[0] == 0x61766331 && m.regs[2] == avc::kFactory) {
      m.regs[2] = reinterpret_cast<uintptr_t>(&avc::create);
      if (!(avc::registered.fetch_or(avc::kAvc) & avc::kAvc)) logf("ikernel: registered Android AVC decoder");
    } else if ((avc::requested & avc::kHevc) && m.regs[0] == 0x68766331 && m.regs[2] == avc::kHevcFactory) {
      m.regs[2] = reinterpret_cast<uintptr_t>(&avc::create_hevc);
      if (!(avc::registered.fetch_or(avc::kHevc) & avc::kHevc)) logf("ikernel: registered Android HEVC decoder");
    }
  }
  if (g_probe_busy.test_and_set(std::memory_order_acquire)) return true;
  ReleaseProbe release;
  for (int k = i; k < g_nprobes; ++k) {
    Probe& p = g_probes[k];
    if (m.pc == p.addr && p.armed) {
      if (g_decoder_registration) {
        if (avc::registered == avc::requested) p.hits_left = 1;
      } else {
        logf("probe %#llx tid %d: x0 %#llx x1 %#llx x2 %#llx x3 %#llx x8 %#llx x9 %#llx x19 %#llx x20 %#llx lr %#llx",
             (unsigned long long)p.addr, static_cast<int>(gettid()), (unsigned long long)m.regs[0],
             (unsigned long long)m.regs[1], (unsigned long long)m.regs[2], (unsigned long long)m.regs[3],
             (unsigned long long)m.regs[8], (unsigned long long)m.regs[9], (unsigned long long)m.regs[19],
             (unsigned long long)m.regs[20], (unsigned long long)m.regs[30]);
      }
      if (p.reg >= 0) {
        uint64_t a = m.regs[p.reg] + p.off, v = 0, v2 = 0;
        if (vm::range_in_guest(a, 8)) memcpy(&v, reinterpret_cast<void*>(a), 8);
        if (p.off2 != INT64_MIN && vm::range_in_guest(v + p.off2, 8))
          memcpy(&v2, reinterpret_cast<void*>(v + p.off2), 8);
        logf("  [x%d+%#llx] = %#llx%s%#llx", p.reg, (unsigned long long)p.off, (unsigned long long)v,
             p.off2 != INT64_MIN ? " -> " : " ", (unsigned long long)v2);
      }
      if (!poke(p.addr, p.orig)) return false;
      p.armed = false;
      if (--p.hits_left > 0 && !is_branch(p.orig)) {
        memcpy(&p.next_orig, reinterpret_cast<void*>(p.addr + 4), 4);
        p.rearm_armed = poke(p.addr + 4, kRearmBrk);
      }
      return true;
    }
    if (m.pc == p.addr + 4 && p.rearm_armed) {
      if (!poke(p.addr + 4, p.next_orig)) return false;
      p.rearm_armed = false;
      p.armed = poke(p.addr, kProbeBrk);
      return true;
    }
    // A stale trap may resume only at an instruction we actually restored.
    if (m.pc == p.addr || m.pc == p.addr + 4) {
      uint32_t saved = m.pc == p.addr ? p.orig : p.next_orig;
      uint32_t now;
      if (saved && (saved & 0xffe0001f) != 0xd4200000 && vm::range_in_guest(m.pc, 4)) {
        memcpy(&now, reinterpret_cast<void*>(m.pc), 4);
        if (now == saved) return true;
      }
    }
  }
  return false;
}

// The guest's own words at the fault: the instructions it was executing, and what the
// pointers it held point at. A crash in the guest is usually a word that was never filled
// in, so the memory those pointers name is as telling as the registers themselves.
static void log_guest_context(uint64_t pc, const uint64_t* regs) {
  // The instructions around the fault: the ones before it say where the guest came
  // from and what it was doing, the ones after it say what it meant to do next.
  uint32_t insns[8];
  if (pc && read_guest(pc, insns, sizeof insns))
    logf("  insns @%#llx: %08x %08x %08x %08x %08x %08x %08x %08x", (unsigned long long)pc,
         insns[0], insns[1], insns[2], insns[3], insns[4], insns[5], insns[6], insns[7]);
  uint32_t before_insns[32], after_insns[32];
  if (pc >= 128 && read_guest(pc - 128, before_insns, sizeof before_insns)) {
    logf("  insns before @%#llx:", (unsigned long long)(pc - 128));
    for (uint32_t i = 0; i < 32; ++i) logf("    %08x", before_insns[i]);
  }
  if (read_guest(pc + 32, after_insns, sizeof after_insns)) {
    logf("  insns after @%#llx:", (unsigned long long)(pc + 32));
    for (uint32_t i = 0; i < 32; ++i) logf("    %08x", after_insns[i]);
  }
  // The global the fault was about: the instruction that loaded the pointer says where the
  // global itself is (a load from a base register with an immediate offset), and the words
  // around it are the other globals of that image.
  uint32_t before[8];
  if (pc >= 32 && read_guest(pc - 32, before, sizeof before)) {
    for (uint32_t insn : before) {
      if ((insn & 0xffc00000) != 0xf9400000) continue;  // LDR (64-bit, unsigned offset)
      uint32_t rt = insn & 0x1f, rn = (insn >> 5) & 0x1f, imm = (insn >> 10) & 0xfff;
      if (rt != 10 || rn != 8) continue;
      uint64_t slot = regs[8] + static_cast<uint64_t>(imm) * 8;
      uint64_t w[8];
      if (!read_guest(slot, w, sizeof w)) continue;
      logf("  global @%#llx: %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx",
           (unsigned long long)slot, (unsigned long long)w[0], (unsigned long long)w[1],
           (unsigned long long)w[2], (unsigned long long)w[3], (unsigned long long)w[4],
           (unsigned long long)w[5], (unsigned long long)w[6], (unsigned long long)w[7]);
    }
  }
  // The pointers that are worth the words around them: the ones the crash is about
  // (the vector the guest pushes an image into is in x23, its neighbour in x21).
  static const int kPointers[] = {8, 9, 10, 11, 19, 20, 21, 22, 23, 26};
  for (int r : kPointers) {
    uint64_t addr = regs[r];
    uint64_t w[16];
    if (!addr || !read_guest(addr, w, sizeof w)) continue;
    logf("  [x%-2d %#llx]: %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx", r,
         (unsigned long long)addr, (unsigned long long)w[0], (unsigned long long)w[1],
         (unsigned long long)w[2], (unsigned long long)w[3], (unsigned long long)w[4],
         (unsigned long long)w[5], (unsigned long long)w[6], (unsigned long long)w[7]);
    logf("             : %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx",
         (unsigned long long)w[8], (unsigned long long)w[9], (unsigned long long)w[10],
         (unsigned long long)w[11], (unsigned long long)w[12], (unsigned long long)w[13],
         (unsigned long long)w[14], (unsigned long long)w[15]);
  }
}

// The call the guest made before it faulted: the branch is the instruction before the
// return address, and its target is the code the guest was in.
static void log_call_before(uint64_t lr) {
  if (lr < 4) return;
  uint32_t insn = 0;
  if (!read_guest(lr - 4, &insn, 4)) return;
  if ((insn >> 26) != 0x25) return;  // BL
  int64_t imm = static_cast<int64_t>(insn & 0x03ffffffu);
  if (insn & 0x02000000u) imm -= 0x04000000;
  imm <<= 2;
  // The branch is at lr - 4, and a branch is taken from the address of its own
  // instruction: the target is that address and the distance, not the return address and it.
  const uint64_t target = (lr - 4) + static_cast<uint64_t>(imm);
  logf("ikernel: the call before the fault: %08x at %#llx -> %#llx", insn,
       (unsigned long long)(lr - 4), (unsigned long long)target);
  // The code of the function the guest called last: 512 bytes of it, so that a whole
  // small function is in the log and not only its first words.
  uint32_t code[128];
  if (read_guest(target, code, sizeof code)) {
    for (int i = 0; i < 128; i += 8)
      logf("ikernel:   the code at %#llx: %08x %08x %08x %08x %08x %08x %08x %08x",
           (unsigned long long)(target + i * 4), code[i], code[i + 1], code[i + 2],
           code[i + 3], code[i + 4], code[i + 5], code[i + 6], code[i + 7]);
  }
}

// The dyld on the disk: the copy that runs first on a device. Its file and the bytes of
// it as they are in memory are written out, so that what the guest found in it can be
// compared with what the file has in it. A crash in the dyld on the disk is about the
// data it found in itself: the table of its images, its allocator, and the vector it
// pushes an image into.
static void dump_disk_dyld_at(uint64_t pc) {
  const uint64_t mh_addr = loader::g_disk_dyld_mh;
  if (!mh_addr) return;
  // Only when the fault is in the dyld on the disk: a crash elsewhere in the guest says
  // nothing about it, and its file and its segments are megabytes.
  const uint64_t img_base = loader::g_disk_dyld_base, img_size = loader::g_disk_dyld_size;
  if (!pc || pc < img_base || pc >= img_base + img_size) return;
  uint32_t mh[8];
  if (!read_guest(mh_addr, mh, sizeof mh) || mh[0] != 0xfeedfacf) return;
  static uint8_t cmds[1u << 16];
  const uint32_t size = std::min<uint32_t>(mh[5], sizeof cmds);
  if (!read_guest(mh_addr + sizeof mh, cmds, size)) return;

  // The slide: the segment the header is in is the one the header was mapped at.
  uint64_t slide = 0;
  for (uint32_t at = 0, k = 0; k < mh[4] && at + 8 <= size; ++k) {
    uint32_t cmd = 0, len = 0;
    memcpy(&cmd, cmds + at, 4);
    memcpy(&len, cmds + at + 4, 4);
    if (len < 8 || len > size - at) break;
    if (cmd == 0x19 && len >= 72) {
      uint64_t vmaddr = 0, fileoff = 0;
      memcpy(&vmaddr, cmds + at + 24, 8);
      memcpy(&fileoff, cmds + at + 40, 8);
      if (fileoff == 0) {
        slide = mh_addr - vmaddr;
        break;
      }
    }
    at += len;
  }
  logf("ikernel: the dyld on the disk: the header at %#llx, the slide at %#llx, %llu bytes, %s",
       (unsigned long long)mh_addr, (unsigned long long)slide,
       (unsigned long long)loader::g_disk_dyld_size, loader::g_disk_dyld_path);

  for (uint32_t at = 0, k = 0; k < mh[4] && at + 8 <= size; ++k) {
    uint32_t cmd = 0, len = 0;
    memcpy(&cmd, cmds + at, 4);
    memcpy(&len, cmds + at + 4, 4);
    if (len < 8 || len > size - at) break;
    if (cmd == 0x19 && len >= 72) {
      char name[17] = {};
      uint64_t vmaddr = 0, vmsize = 0, fileoff = 0, filesize = 0;
      int32_t initprot = 0;
      memcpy(name, cmds + at + 8, 16);
      memcpy(&vmaddr, cmds + at + 24, 8);
      memcpy(&vmsize, cmds + at + 32, 8);
      memcpy(&fileoff, cmds + at + 40, 8);
      memcpy(&filesize, cmds + at + 48, 8);
      memcpy(&initprot, cmds + at + 60, 4);
      const uint64_t at_addr = vmaddr + slide;
      logf("ikernel:   segment %s at %#llx+%#llx (file %#llx+%#llx, prot %d)", name,
           (unsigned long long)at_addr, (unsigned long long)vmsize,
           (unsigned long long)fileoff, (unsigned long long)filesize, initprot);
      uint32_t nsects = 0;
      memcpy(&nsects, cmds + at + 64, 4);
      for (uint32_t i = 0; i < nsects && 72 + (i + 1) * 80 <= len; ++i) {
        const uint8_t* s = cmds + at + 72 + i * 80;
        char sn[17] = {}, sg[17] = {};
        uint64_t addr = 0, ssize = 0, soff = 0;
        memcpy(sn, s, 16);
        memcpy(sg, s + 16, 16);
        memcpy(&addr, s + 32, 8);
        memcpy(&ssize, s + 40, 8);
        memcpy(&soff, s + 48, 8);
        logf("ikernel:     section %s,%s at %#llx+%#llx (file %#llx)", sg, sn,
             (unsigned long long)(addr + slide), (unsigned long long)ssize,
             (unsigned long long)soff);
        if (!memcmp(sn, "__allocator", 12)) {
          // The pool the dyld on the disk hands memory out of: the chain of metadata in
          // front of every block says how much of it is used.
          dump_allocator_chain(addr + slide, ssize);
        }
      }
      // The bytes of the segment as they are in memory now: what the guest found there.
      if (filesize && filesize < (16u << 20)) {
        char file_path[64];
        snprintf(file_path, sizeof file_path, "dyld-disk-%s.bin", name[2] ? name + 2 : "seg");
        int fd = open(file_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
          logf("  cannot write %s: %s", file_path, strerror(errno));
        } else {
          static uint8_t buf[1u << 20];
          uint64_t left = filesize, cur = at_addr;
          bool bad = false;
          while (left) {
            size_t want = left < sizeof buf ? static_cast<size_t>(left) : sizeof buf;
            if (!read_guest(cur, buf, want)) { bad = true; break; }
            if (write(fd, buf, want) != static_cast<ssize_t>(want)) { bad = true; break; }
            cur += want;
            left -= want;
          }
          close(fd);
          logf("  %s: %llu bytes at %#llx%s", file_path, (unsigned long long)filesize,
               (unsigned long long)at_addr, bad ? " (incomplete)" : "");
        }
      }
    }
    at += len;
  }

  // The file the dyld was mapped from: what the guest found in the dyld on the disk and
  // what that file has in it are two things, and a crash is often about the difference.
  {
    char host[path::kMax], guest[path::kMax];
    if (path::resolve(loader::g_disk_dyld_path, true, host, guest) == 0) {
      int fd = open(host, O_RDONLY | O_CLOEXEC);
      if (fd >= 0) {
        const off_t end = lseek(fd, 0, SEEK_END);
        if (end > 0 && end < (32u << 20)) {
          lseek(fd, 0, SEEK_SET);
          int out = open("dyld-disk-file.bin", O_WRONLY | O_CREAT | O_TRUNC, 0644);
          if (out >= 0) {
            static char buf[1u << 20];
            off_t left = end;
            while (left > 0) {
              size_t want = left < static_cast<off_t>(sizeof buf) ? static_cast<size_t>(left) : sizeof buf;
              ssize_t got = read(fd, buf, want);
              if (got <= 0) break;
              if (write(out, buf, got) != got) break;
              left -= got;
            }
            close(out);
            logf("ikernel: dyld-disk-file.bin: %lld bytes of %s", (long long)end, host);
          }
        } else {
          logf("ikernel: the dyld on the disk: %s is %lld bytes, too big to write out", host,
               (long long)end);
        }
        close(fd);
      } else {
        logf("ikernel: the dyld on the disk: cannot open %s: %s", host, strerror(errno));
      }
    }
  }
}
// The image the fault is in, written out: the shared cache's dyld is where the crash is,
// and its code says which global was never set up. The bytes are better than a guess.
static void dump_crashing_image(uint64_t pc) {
  const uint64_t mh_addr = loader::g_cache.dyld_mh;
  if (!mh_addr) return;
  uint32_t mh[8];
  if (!read_guest(mh_addr, mh, sizeof mh) || mh[0] != 0xfeedfacf) return;
  static uint8_t cmds[1u << 16];
  const uint32_t size = std::min<uint32_t>(mh[5], sizeof cmds);
  if (!read_guest(mh_addr + sizeof mh, cmds, size)) return;
  for (uint32_t at = 0, k = 0; k < mh[4] && at + 8 <= size; ++k) {
    uint32_t cmd, len;
    memcpy(&cmd, cmds + at, 4);
    memcpy(&len, cmds + at + 4, 4);
    if (len < 8 || len > size - at) break;
    if (cmd == 0x19 && len >= 72) {  // LC_SEGMENT_64
      char name[17] = {0};
      uint64_t vmaddr, vmsize, fileoff, filesize;
      int32_t initprot;
      memcpy(name, cmds + at + 8, 16);
      memcpy(&vmaddr, cmds + at + 24, 8);
      memcpy(&vmsize, cmds + at + 32, 8);
      memcpy(&fileoff, cmds + at + 40, 8);
      memcpy(&filesize, cmds + at + 48, 8);
      memcpy(&initprot, cmds + at + 56, 4);
      // The TPRO_CONST segment is where the dyld keeps its own allocator: the pool it
      // hands out memory from, the metadata that chains its free blocks, and the
      // objects it has already made. A crash inside the dyld's allocator says nothing
      // about what the allocator's state was, so it goes out with the rest.
      const bool wanted = strncmp(name, "__TEXT", 6) == 0 || strncmp(name, "__DATA", 6) == 0 ||
                          strncmp(name, "__TPRO_CONST", 16) == 0;
      // The dyld's allocator: the pool it hands memory out from is a section of the TPRO
      // segment of its own image. The chain of metadata in that pool says how much of it
      // is used and whether the chain still makes sense.
      if (strncmp(name, "__TPRO_CONST", 16) == 0) {
        uint32_t nsects = 0;
        memcpy(&nsects, cmds + at + 64, 4);
        for (uint32_t i = 0; i < nsects && i < 16; ++i) {
          const uint8_t* s = cmds + at + 72 + i * 80;
          if (memcmp(s, "__allocator", 16)) continue;
          uint64_t sec_addr = 0, sec_size = 0;
          memcpy(&sec_addr, s + 32, 8);
          memcpy(&sec_size, s + 40, 8);
          dump_allocator_chain(sec_addr, sec_size);
          // The first block of the pool is the copy of the image table the dyld makes for
          // itself; the table it works with has to point at it.
          if (sec_addr) {
            uint64_t copy = sec_addr + 16;
            logf("ikernel: the dyld's copy of the image table: the block at %#llx", (unsigned long long)copy);
            write_guest_bytes("dyld-ALL_IMAGE_INFO-copy.bin", copy, 0x100);
            for (uint64_t off = 0; off < 0x40; off += 8) {
              uint64_t v = 0;
              if (read_guest(copy + off, &v, 8))
                logf("ikernel:   +0x%02x = %#llx", off, (unsigned long long)v);
            }
          }
          break;
        }
      }
      if (wanted && filesize && filesize < (64u << 20)) {
        const uint64_t start = vmaddr;
        const uint64_t end = vmaddr + vmsize;
        const bool in_it = pc >= start && pc < end;
        char path[64];
        snprintf(path, sizeof path, "dyld-%s.bin", name[2] ? name + 2 : "seg");
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
          logf("  cannot write %s: %s", path, strerror(errno));
        } else {
          static uint8_t buf[1u << 20];
          uint64_t left = filesize;
          uint64_t at_addr = start;
          while (left) {
            size_t want = left < sizeof buf ? static_cast<size_t>(left) : sizeof buf;
            if (!read_guest(at_addr, buf, want)) {
              logf("  %s: stopped at %#llx", path, (unsigned long long)at_addr);
              break;
            }
            if (write(fd, buf, want) != static_cast<ssize_t>(want)) {
              logf("  %s: write failed", path);
              break;
            }
            at_addr += want;
            left -= want;
          }
          close(fd);
          logf("  %s: %s at %#llx, %llu bytes%s", path, name, (unsigned long long)start,
               (unsigned long long)filesize, in_it ? " (the fault is here)" : "");
        }
      }
    }
    at += len;
  }
}

// A segment of an image of the shared cache, as its load command says it.
struct CacheSeg {
  char name[17] = {0};
  uint64_t vmaddr = 0, vmsize = 0, filesize = 0;
};

// The segments of the image whose mach header is at mh. The load command of a segment
// (LC_SEGMENT_64) says: the name at +8, the address in memory at +24, the size in memory
// at +32, the offset in the file at +40 and the size in the file at +48. The size in memory
// is the range the segment covers; the size in the file is how much of that range has code
// or data in it, the rest being zero fill.
static int cache_image_segments(uint64_t mh_addr, CacheSeg* out, int max) {
  uint32_t mh[8];
  if (!read_guest(mh_addr, mh, sizeof mh) || mh[0] != 0xfeedfacf) return 0;
  static uint8_t cmds[1u << 16];
  const uint32_t size = std::min<uint32_t>(mh[5], sizeof cmds);
  if (!read_guest(mh_addr + sizeof mh, cmds, size)) return 0;
  int n = 0;
  for (uint32_t at = 0, k = 0; k < mh[4] && at + 8 <= size; ++k) {
    uint32_t cmd, len;
    memcpy(&cmd, cmds + at, 4);
    memcpy(&len, cmds + at + 4, 4);
    if (len < 8 || len > size - at) break;
    if (cmd == 0x19 && len >= 72 && n < max) {  // LC_SEGMENT_64
      CacheSeg& s = out[n++];
      memcpy(s.name, cmds + at + 8, 16);
      memcpy(&s.vmaddr, cmds + at + 24, 8);
      memcpy(&s.vmsize, cmds + at + 32, 8);
      memcpy(&s.filesize, cmds + at + 48, 8);
    }
    at += len;
  }
  return n;
}

// The segments of an image of the shared cache, written out: the code of the function that
// faults, and the data of the structure it walks. A number in the log says nothing about
// either; the bytes do.
//
// The text of a big library is bigger than a log package should carry, so for those only
// the part around the fault is written out, and the rest is left in the cache.
static void dump_cache_image_segments(uint64_t mh_addr, uint64_t addr, const char* image_path) {
  if (!mh_addr) return;
  CacheSeg segs[96];
  const int n = cache_image_segments(mh_addr, segs, 96);
  if (!n) return;
  // The files carry the image's own name, so that two images do not write over each other:
  // "crash-libobjc.A.dylib-TEXT.bin".
  char tag[96] = {0};
  const char* slash = strrchr(image_path, '/');
  snprintf(tag, sizeof tag, "crash-%s", slash ? slash + 1 : image_path);
  // One image is written out once: a library that crashes again and again would otherwise
  // fill the log package with the same bytes.
  {
    static char done[24][96];
    static int n_done = 0;
    for (int i = 0; i < n_done; ++i) {
      if (!strcmp(done[i], tag)) return;
    }
    if (n_done < 24) snprintf(done[n_done++], sizeof done[0], "%s", tag);
  }
  for (int i = 0; i < n; ++i) {
    const CacheSeg& s = segs[i];
    const bool wanted = strncmp(s.name, "__TEXT", 6) == 0 || strncmp(s.name, "__DATA", 6) == 0;
    if (!wanted || !s.filesize || s.filesize >= (64u << 20)) continue;
    const bool in_it = addr >= s.vmaddr && addr < s.vmaddr + s.vmsize;
    // The address has to be in the part of the segment that holds code or data: the rest
    // of it is zero fill, and there is nothing to write out there.
    const bool in_file = addr >= s.vmaddr && addr < s.vmaddr + s.filesize;
    // A very big segment is not written out whole: only the part around the address is,
    // and the name of the file says that it is a part. The text of a library that is
    // megabytes big is written out whole: the function that faults and the function it
    // called are both in it, and they are what the log is about.
    uint64_t start = s.vmaddr, end = s.vmaddr + s.filesize;
    if (s.filesize > (8u << 20) && in_file) {
      const uint64_t around = 0x10000;
      start = addr > around && addr - around > s.vmaddr ? addr - around : s.vmaddr;
      end = addr + around < s.vmaddr + s.filesize ? addr + around : s.vmaddr + s.filesize;
    }
    if (end <= start) continue;
    char path[192];
    snprintf(path, sizeof path, "%s-%s.bin", tag, s.name[2] ? s.name + 2 : "seg");
    if (end - start != s.filesize) {
      char near[208];
      snprintf(near, sizeof near, "%s-near.bin", path);
      snprintf(path, sizeof path, "%s", near);
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
      logf("  cannot write %s: %s", path, strerror(errno));
      continue;
    }
    static uint8_t buf[1u << 20];
    uint64_t left = end - start, at_addr = start;
    while (left) {
      size_t want = left < sizeof buf ? static_cast<size_t>(left) : sizeof buf;
      if (!read_guest(at_addr, buf, want)) {
        logf("  %s: stopped at %#llx", path, (unsigned long long)at_addr);
        break;
      }
      if (write(fd, buf, want) != static_cast<ssize_t>(want)) {
        logf("  %s: write failed", path);
        break;
      }
      at_addr += want;
      left -= want;
    }
    close(fd);
    if (end - start != s.filesize)
      logf("ikernel:   %s: %s at %#llx, %llu bytes, only the %llu bytes around %#llx",
           path, s.name, (unsigned long long)s.vmaddr, (unsigned long long)s.filesize,
           (unsigned long long)(end - start), (unsigned long long)addr);
    else
      logf("ikernel:   %s: %s at %#llx, %llu bytes%s", path, s.name,
           (unsigned long long)s.vmaddr, (unsigned long long)s.filesize,
           in_it ? " (the address is here)" : "");
  }
}


// The dyld's own allocator, seen from the outside. The dyld keeps a pool of memory in
// a section of its own image (lsl/Allocator.h: the Pool, and the AllocationMetadata that
// chains the free blocks), and every object the dyld makes for the guest lives in it. A
// chain of free blocks that does not add up is the reason for a fault far away, so the
// state of the pool is written down whenever it changes: the moment it stops making sense
// is then in the log, and not only the state it had when the fault came.
namespace {

struct PoolLayout {
  uint64_t data = 0, data_size = 0;    // the segment's __data: the pool object is there
  uint64_t alloc = 0, alloc_size = 0;  // the segment's __allocator: the pool's memory
};

// Where the pool is in the image of the cache's dyld. It is looked for once: the load
// commands of the image do not change while it runs.
bool pool_layout(PoolLayout& out) {
  static PoolLayout cached;
  static bool have_cached = false;
  static bool found = false;
  if (have_cached) {
    out = cached;
    return found;
  }
  have_cached = true;
  const uint64_t mh_addr = loader::g_cache.dyld_mh;
  if (!mh_addr) return false;
  uint32_t mh[8];
  if (!read_guest(mh_addr, mh, sizeof mh) || mh[0] != 0xfeedfacf) return false;
  static uint8_t cmds[1u << 16];
  const uint32_t size = std::min<uint32_t>(mh[5], sizeof cmds);
  if (!read_guest(mh_addr + sizeof mh, cmds, size)) return false;
  for (uint32_t at = 0, k = 0; k < mh[4] && at + 8 <= size; ++k) {
    uint32_t cmd, len;
    memcpy(&cmd, cmds + at, 4);
    memcpy(&len, cmds + at + 4, 4);
    if (len < 8 || len > size - at) break;
    if (cmd == 0x19 && len >= 72 && !memcmp(cmds + at + 8, "__TPRO_CONST", 12)) {
      uint32_t nsects = 0;
      memcpy(&nsects, cmds + at + 64, 4);
      for (uint32_t i = 0; i < nsects && i < 16; ++i) {
        const uint8_t* s = cmds + at + 72 + i * 80;
        char sect[17] = {0};
        memcpy(sect, s, 16);
        uint64_t addr = 0, ssize = 0;
        memcpy(&addr, s + 32, 8);
        memcpy(&ssize, s + 40, 8);
        if (!strcmp(sect, "__data")) {
          cached.data = addr;
          cached.data_size = ssize;
        } else if (!strcmp(sect, "__allocator")) {
          cached.alloc = addr;
          cached.alloc_size = ssize;
        }
      }
    }
    at += len;
  }
  found = cached.alloc != 0;
  out = cached;
  return found;
}

// The state of the pool, written down when it changes.
void dump_pool_state(const char* tag) {
  PoolLayout lay;
  if (!pool_layout(lay)) return;
  // The pool object is the one in __data that holds the pool's own memory: the Pool
  // of lsl/Allocator.h keeps it at +0x20 (the address) and +0x28 (the size), and the
  // other fields are the allocator (+0x00), the block of its own (+0x08), the pool before
  // it (+0x10), the last free metadata (+0x18), the high water mark (+0x30) and the flags
  // (+0x39 and +0x3a). The pair of the address and the size is what tells it apart from
  // the other words of the section: the last free metadata is the same address at first.
  uint64_t pool_obj = 0;
  for (uint64_t off = 0; off + 16 <= lay.data_size && off < 0x200; off += 8) {
    uint64_t addr = 0, size = 0;
    if (!read_guest(lay.data + off, &addr, 8) || !read_guest(lay.data + off + 8, &size, 8)) break;
    if (addr == lay.alloc && size == lay.alloc_size) {
      pool_obj = lay.data + off - 0x20;
      break;
    }
  }
  uint64_t now[16] = {0};
  size_t n = 0;
  if (pool_obj) {
    read_guest(pool_obj, now, 0x40);
    n = 8;
  }
  read_guest(lay.alloc, now + n, 0x40);
  n += 8;
  static uint64_t prev[16] = {0};
  static bool have_prev = false;
  if (have_prev && !memcmp(prev, now, sizeof now)) return;
  memcpy(prev, now, sizeof now);
  have_prev = true;

  logf("ikernel: the dyld's pool (%s): the memory at %#llx, %llu bytes", tag,
       (unsigned long long)lay.alloc, (unsigned long long)lay.alloc_size);
  if (pool_obj) {
    logf("ikernel:   the pool object at %#llx: the allocator %#llx, its own block %#llx, "
         "the previous pool %#llx, the last free metadata %#llx, the memory %#llx+%#llx, "
         "the high water mark %#llx, the tags %llu, the asan %llu",
         (unsigned long long)pool_obj, (unsigned long long)now[0], (unsigned long long)now[1],
         (unsigned long long)now[2], (unsigned long long)now[3], (unsigned long long)now[4],
         (unsigned long long)now[5], (unsigned long long)now[6],
         (unsigned long long)((now[7] >> 8) & 0xff), (unsigned long long)((now[7] >> 16) & 0xff));
  }
  const uint64_t* md = now + (pool_obj ? 8 : 0);
  logf("ikernel:   the first metadata: the previous %#llx (%s), the next %#llx (%s%s)",
       (unsigned long long)md[0], (md[0] & 1) ? "is the pool" : "is a metadata",
       (unsigned long long)md[1], (md[1] & 1) ? "the space is used" : "the space is free",
       (md[1] & 2) ? ", it is the last of the pool" : "");
  logf("ikernel:   what the pool handed out first: %#llx %#llx %#llx %#llx %#llx %#llx",
       md[2], md[3], md[4], md[5], md[6], md[7]);
}

}  // namespace

// The shared cache's header, written out: the map of the cache dyld is running from.
// dyld reads the image list from it, and the list is empty in a crash like this one,
// so the header is the thing to look at.
//
// The image array's place in the header is not assumed: dyld itself reads the count at
// offset 0x1c4 and the offset of the array at 0x1c0 (dyld+0x55474, `ldr w9,[x0,#0x1c4]`
// and `ldr w9,[x20,#0x1c0]`), and the array follows the header at that offset.
static void dump_cache_header() {
  const uint64_t base = loader::g_cache.base;
  if (!base) return;
  uint8_t head[0x1000];
  if (!read_guest(base, head, sizeof head)) {
    logf("  cannot read the cache's header at %#llx", (unsigned long long)base);
    return;
  }
  int fd = open("cache-header.bin", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    logf("  cannot write cache-header.bin: %s", strerror(errno));
  } else {
    if (write(fd, head, sizeof head) != static_cast<ssize_t>(sizeof head))
      logf("  cache-header.bin: write failed");
    close(fd);
    logf("  cache-header.bin: the cache's header at %#llx, %u bytes", (unsigned long long)base,
         (unsigned)sizeof head);
  }

  // The image list dyld is supposed to walk: the header says where it is and how long.
  uint32_t imagesOffset = 0, imagesCount = 0;
  memcpy(&imagesOffset, head + 0x1c0, sizeof imagesOffset);
  memcpy(&imagesCount, head + 0x1c4, sizeof imagesCount);
  if (!imagesOffset || !imagesCount || imagesCount > 100000) {
    logf("  the header says no image list (offset %#x, count %u)", imagesOffset, imagesCount);
    return;
  }
  // The whole list of images, not the first few: with it any address of the cache can
  // be named later, without the guest running again.
  static uint8_t images[4u << 20];
  const size_t image_bytes = (size_t)imagesCount * 32;
  if (image_bytes > sizeof images) {
    logf("  the image list is too long: %zu bytes", image_bytes);
    return;
  }
  if (!read_guest(base + imagesOffset, images, image_bytes)) {
    logf("  cannot read the image list at %#llx", (unsigned long long)(base + imagesOffset));
    return;
  }
  // What the kernel told dyld about the shared region: the dynamic region it wrote next to
  // the cache (the cryptex's path is in it, and the dyld looks for the cache there).
  if (loader::g_cache.dynamic_offset && loader::g_cache.dynamic_size) {
    uint8_t dyn[0x100];
    if (read_guest(base + loader::g_cache.dynamic_offset, dyn, sizeof dyn)) {
      fd = open("cache-dynamic.bin", O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (fd >= 0) {
        if (write(fd, dyn, sizeof dyn) != static_cast<ssize_t>(sizeof dyn))
          logf("  cache-dynamic.bin: write failed");
        close(fd);
        logf("  cache-dynamic.bin: the dynamic region at %#llx, %u bytes",
             (unsigned long long)(base + loader::g_cache.dynamic_offset), (unsigned)sizeof dyn);
      }
    }
  }

  // The list is the same every time it is asked for: it is written out once, not once
  // for every crash.
  static bool images_written = false;
  if (images_written) return;
  fd = open("cache-images.bin", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    logf("  cannot write cache-images.bin: %s", strerror(errno));
    return;
  }
  if (write(fd, images, image_bytes) != static_cast<ssize_t>(image_bytes))
    logf("  cache-images.bin: write failed");
  close(fd);
  images_written = true;
  logf("  cache-images.bin: %u images at %#llx, %zu bytes", imagesCount,
       (unsigned long long)(base + imagesOffset), image_bytes);
}

// The path of the image of the shared cache the address is in, or nothing: the cache's
// image list says where every image's code is, and where its path is. A fault in a
// library of the cache is otherwise only a number, and the number is all the log has.
// The image of the shared cache the address is in, and where in it the address is.
//
// The cache's image list says where every image's code is, and where its path is. The
// segments of one image are not next to each other: its code is at one end of the cache
// and its data at the other, so the address has to be looked for in the segments of the
// image, one segment at a time. A load command of a segment (LC_SEGMENT_64) says: the
// name at +8, the address in memory at +24, the size in memory at +32, the offset in the
// file at +40 and the size in the file at +48. The size in memory is the range the
// segment covers; the size in the file is how much of that range holds code or data.
struct CacheHit {
  uint64_t mh = 0;        // the mach header of the image
  char path[256] = {0};   // the path of the image
  char seg[17] = {0};     // the name of the segment the address is in
  uint64_t seg_vmaddr = 0, seg_vmsize = 0, seg_filesize = 0;
  uint64_t off_in_seg = 0;  // the address - the start of the segment
  // The images the address lies between, when it is in none of them.
  uint64_t below = 0, below_path = 0;
  uint64_t above = 0, above_path = 0;
};

// The image of the cache the address is in, or nothing. When no image holds the address,
// the two images it lies between are written down as well: the address is then not in the
// cache at all, or it is in a part of it that the list of images does not cover.
static bool cache_image_containing(uint64_t addr, CacheHit* hit) {
  const uint64_t base = loader::g_cache.base;
  if (!base) return false;
  uint32_t images[2];  // imagesOffset, imagesCount
  if (!read_guest(base + 0x1c0, images, sizeof images) || images[1] > 200000) return false;
  for (uint32_t i = 0; i < images[1]; ++i) {
    struct { uint64_t address, mod_time, inode; uint32_t path_offset, pad; } info;
    if (!read_guest(base + images[0] + i * sizeof info, &info, sizeof info)) return false;
    if (info.address > addr) {
      if (!hit->above || info.address < hit->above) {
        hit->above = info.address;
        hit->above_path = base + info.path_offset;
      }
      continue;
    }
    if (!hit->below || info.address > hit->below) {
      hit->below = info.address;
      hit->below_path = base + info.path_offset;
    }
    uint32_t mh[8];  // mach_header_64: magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds
    if (!read_guest(info.address, mh, sizeof mh) || mh[0] != 0xfeedfacf) continue;
    static uint8_t cmds[1u << 16];
    const uint32_t size = std::min<uint32_t>(mh[5], sizeof cmds);
    if (!read_guest(info.address + sizeof mh, cmds, size)) continue;
    for (uint32_t at = 0, k = 0; k < mh[4] && at + 8 <= size; ++k) {
      uint32_t cmd, len;
      memcpy(&cmd, cmds + at, 4);
      memcpy(&len, cmds + at + 4, 4);
      if (len < 8 || len > size - at) break;
      if (cmd == 0x19 && len >= 72) {  // LC_SEGMENT_64
        uint64_t vmaddr, vmsize, filesize;
        memcpy(&vmaddr, cmds + at + 24, 8);
        memcpy(&vmsize, cmds + at + 32, 8);
        memcpy(&filesize, cmds + at + 48, 8);
        if (addr >= vmaddr && addr < vmaddr + vmsize) {
          hit->mh = info.address;
          read_guest_string(base + info.path_offset, hit->path, sizeof hit->path);
          memcpy(hit->seg, cmds + at + 8, 16);
          hit->seg_vmaddr = vmaddr;
          hit->seg_vmsize = vmsize;
          hit->seg_filesize = filesize;
          hit->off_in_seg = addr - vmaddr;
          return true;
        }
      }
      at += len;
    }
  }
  return false;
}


// The paths of all the images of the cache, written out: they are one long run of
// strings in the cache, and with them any address of the cache can be named later,
// without the guest running again.
static void dump_cache_paths() {
  // The paths are the same every time they are asked for: they are written out once.
  static bool written = false;
  if (written) return;
  const uint64_t base = loader::g_cache.base;
  if (!base) return;
  uint32_t images[2];  // imagesOffset, imagesCount
  if (!read_guest(base + 0x1c0, images, sizeof images) || images[1] > 20000) return;
  uint32_t lo = 0xffffffffu, hi = 0;
  for (uint32_t i = 0; i < images[1]; ++i) {
    struct { uint64_t address, mod_time, inode; uint32_t path_offset, pad; } info;
    if (!read_guest(base + images[0] + i * sizeof info, &info, sizeof info)) return;
    if (info.path_offset < lo) lo = info.path_offset;
    if (info.path_offset > hi) hi = info.path_offset;
  }
  if (hi < lo || hi - lo > (4u << 20)) return;
  const uint64_t len = hi - lo + 512;
  int fd = open("cache-paths.bin", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    logf("  cannot write cache-paths.bin: %s", strerror(errno));
    return;
  }
  static uint8_t buf[1u << 20];
  uint64_t left = len, at_addr = base + lo;
  while (left) {
    const size_t want = left < sizeof buf ? static_cast<size_t>(left) : sizeof buf;
    if (!read_guest(at_addr, buf, want)) {
      logf("  cache-paths.bin: stopped at %#llx", (unsigned long long)at_addr);
      break;
    }
    if (write(fd, buf, want) != static_cast<ssize_t>(want)) {
      logf("  cache-paths.bin: write failed");
      break;
    }
    at_addr += want;
    left -= want;
  }
  close(fd);
  written = true;
  logf("ikernel: cache-paths.bin: %llu bytes at %#llx (%u images)",
       (unsigned long long)len, (unsigned long long)(base + lo), images[1]);
}

// The bytes of the guest at an address, written out: what the guest's own code walks
// is in them, and a number in the log says nothing of them.
static void dump_guest_bytes(uint64_t addr, uint64_t len, const char* path) {
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    logf("  cannot write %s: %s", path, strerror(errno));
    return;
  }
  static uint8_t buf[4096];
  uint64_t left = len, at_addr = addr;
  while (left) {
    const size_t want = left < sizeof buf ? static_cast<size_t>(left) : sizeof buf;
    if (!read_guest(at_addr, buf, want)) {
      logf("  %s: stopped at %#llx", path, (unsigned long long)at_addr);
      break;
    }
    if (write(fd, buf, want) != static_cast<ssize_t>(want)) {
      logf("  %s: write failed", path);
      break;
    }
    at_addr += want;
    left -= want;
  }
  close(fd);
  logf("ikernel:   %s: %llu bytes at %#llx", path, (unsigned long long)len,
       (unsigned long long)addr);
}

void crash_report(int sig, siginfo_t* si, ucontext_t* uc, const char* why) {
  auto& m = uc->uc_mcontext;
  if (sig == SIGTRAP || sig == SIGSEGV) kevent::dump_recent();
  logf("ikernel: guest %s (%s pid %d): signal %d code %d pc %#llx lr %#llx sp %#llx fault %#llx", why,
       g_exe_path, proc::self_pid(), sig, si->si_code, (unsigned long long)m.pc, (unsigned long long)m.regs[30],
       (unsigned long long)m.sp, (unsigned long long)reinterpret_cast<uint64_t>(si->si_addr));
  // Which library of the shared cache the fault is in, when it is in one: the image list
  // says where every image's code is, and where its path is.
  {
    CacheHit hit;
    if (cache_image_containing(m.pc, &hit)) {
      logf("ikernel:   the fault is in the cache image %s", hit.path);
      // Where in the image: the offset from its header is what the symbol table of the
      // cache is indexed by, so the offset is the number that names the function.
      logf("ikernel:   the image is at %#llx, the fault is %llu bytes into it",
           (unsigned long long)hit.mh, (unsigned long long)(m.pc - hit.mh));
      // Which segment of it: the segments of one image are far apart, so the segment
      // says where in the library the fault is.
      logf("ikernel:   the segment is %s at %#llx (%llu bytes in memory, %llu in the file), the fault is %llu bytes into it",
           hit.seg, (unsigned long long)hit.seg_vmaddr, (unsigned long long)hit.seg_vmsize,
           (unsigned long long)hit.seg_filesize, (unsigned long long)hit.off_in_seg);
      // Its code and its data, written out: the function that faults is in them, and so is
      // the structure it walks. A number in the log says nothing about either.
      dump_cache_image_segments(hit.mh, m.pc, hit.path);
    } else {
      // The address is in no image of the cache: the two images it lies between say
      // where it is.
      char below[256] = {0}, above[256] = {0};
      if (hit.below_path) read_guest_string(hit.below_path, below, sizeof below);
      if (hit.above_path) read_guest_string(hit.above_path, above, sizeof above);
      logf("ikernel:   the fault at %#llx is in no image of the cache", (unsigned long long)m.pc);
      logf("ikernel:   it lies between the image at %#llx (%s) and the image at %#llx (%s)",
           (unsigned long long)hit.below, below, (unsigned long long)hit.above, above);
    }
    // The structure the faulting code walks is often in another image: the code of one
    // library, the data of another. Which one says where the structure's fields come from.
    if (m.regs[19]) {
      CacheHit sh;
      if (cache_image_containing(m.regs[19], &sh)) {
        logf("ikernel:   the structure at %#llx is in the cache image %s, in the segment %s",
             (unsigned long long)m.regs[19], sh.path, sh.seg);
        dump_cache_image_segments(sh.mh, m.regs[19], sh.path);
      } else {
        logf("ikernel:   the structure at %#llx is in no image of the cache",
             (unsigned long long)m.regs[19]);
      }
      // The bytes of the structure itself, and of the table it points at: what the
      // guest's own code walks is in them.
      dump_guest_bytes(m.regs[19], 0x1000, "crash-struct.bin");
      uint64_t table = 0;
      if (read_guest(m.regs[19], &table, 8) && table)
        dump_guest_bytes(table, 0x1000, "crash-table.bin");
    }
  }
  for (int i = 0; i < 30; i += 4)
    logf("  x%-2d %016llx x%-2d %016llx x%-2d %016llx x%-2d %016llx", i,
         (unsigned long long)m.regs[i], i + 1, (unsigned long long)m.regs[i + 1], i + 2,
         (unsigned long long)(i + 2 < 31 ? m.regs[i + 2] : 0), i + 3,
         (unsigned long long)(i + 3 < 31 ? m.regs[i + 3] : 0));
  log_guest_context(m.pc, reinterpret_cast<const uint64_t*>(m.regs));
  // What the guest was doing when it died: the call it made last.
  logf("ikernel: the guest's last call: %s", trap::bsd_last_call_name());
  log_call_before(m.regs[30]);
  // Only what this file can do by itself: a signal handler that calls into another
  // translation unit may call it on a stack the handler has already disturbed, and then
  // the report of the crash is lost with the crash. The cache's mappings and the image
  // table are written out where they are made (dump_cache_maps, fill_image_table), not
  // from here.
  dump_crashing_image(m.pc);
  dump_disk_dyld_at(m.pc);
  // The instructions the host did in software for the guest: on a processor that lacks
  // them the guest traps instead. Where they are, and what they computed, says whether
  // the guest's own arithmetic is what went wrong.
  isa_compat::dump_emulated();
  dump_cache_header();
  dump_cache_paths();
  log_guest_frames(m.regs[29]);
  log_crash_messages();
}

// Apple implementation-defined system registers some cache code touches; emulated
// here because the host CPU has none of them.
//
// The guest writes one of them and reads it back to see whether it took (the dyld does
// that with the register the TBI state lives in, and it repeats its whole start-up until
// the two agree). So what is written has to be kept: a register that always reads zero
// makes that check fail for ever, and the guest never gets past its own start.
namespace {
// The values written into the emulated registers, by their number.
std::atomic<uint64_t> g_sysreg[16];
}  // namespace

bool emulate_sysreg(ucontext_t* uc) {
  auto& m = uc->uc_mcontext;
  uint32_t insn;
  memcpy(&insn, reinterpret_cast<void*>(m.pc), 4);
  if ((insn & 0xFFD00000) != 0xD5100000) return false;  // MSR/MRS (op0=2/3)
  bool read = insn & (1u << 21);
  uint32_t reg = (insn >> 5) & 0xFFFF;
  uint32_t rt = insn & 31;
  uint64_t value = 0;
  switch (reg) {
    case 0xF78D:  // S3_6_C15_C1_5: SPRR/TPRO permission (JIT write protect)
      value = g_sysreg[0].load(std::memory_order_relaxed);
      break;
    case 0xDE85:  // S3_3_C13_C0_5: TPIDR2_EL0 (SME) when the host lacks it
      value = g_sysreg[1].load(std::memory_order_relaxed);
      break;
    case 0xE7D6:  // S3_4_C15_C10_6: ACNTPCT_EL0
    case 0xE7D5:  // S3_4_C15_C10_5
      value = commpage::absolute_time() - *reinterpret_cast<const uint64_t*>(vm::kCommpage + 0x88);
      break;
    default:
      // The pointer authentication registers (S3_3_C4_C0_2 to _7) are the ones the host
      // has not got; the guest reads them to see what state the keys are in.
      if (reg >= 0x9400 && reg <= 0x9405) {
        value = g_sysreg[2 + (reg - 0x9400)].load(std::memory_order_relaxed);
        break;
      }
      return false;
  }
  if (read) {
    if (rt != 31) m.regs[rt] = value;
  } else {
    // What was written is kept: the guest writes one of these and reads it back.
    switch (reg) {
      case 0xF78D: g_sysreg[0].store(m.regs[rt], std::memory_order_relaxed); break;
      case 0xDE85: g_sysreg[1].store(m.regs[rt], std::memory_order_relaxed); break;
      default:
        if (reg >= 0x9400 && reg <= 0x9405)
          g_sysreg[2 + (reg - 0x9400)].store(m.regs[rt], std::memory_order_relaxed);
        break;
    }
  }
  m.pc += 4;
  return true;
}

// kDumpSignal. The thread the process's signal reaches sends it on to each of the others,
// one at a time so that their lines do not mix, and then answers for itself.
void dump_guest_threads(siginfo_t* si, ucontext_t* uc) {
  int saved = errno;
  int self = static_cast<int>(gettid());
  if (si->si_code == SI_USER) {
    int fd = open("/proc/self/task", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    char buf[4096];
    for (long n; fd >= 0 && (n = syscall(SYS_getdents64, fd, buf, sizeof buf)) > 0;) {
      for (long at = 0; at < n;) {
        // linux_dirent64: ino, off, reclen (u16 at 16), type, name (at 19)
        uint16_t len;
        memcpy(&len, buf + at + 16, 2);
        int tid = atoi(buf + at + 19);
        at += len;
        if (tid <= 0 || tid == self) continue;
        if (syscall(SYS_tgkill, syscall(SYS_getpid), tid, kDumpSignal) == 0) {
          struct timespec ts = {0, 20 * 1000 * 1000};
          nanosleep(&ts, nullptr);
        }
      }
    }
    if (fd >= 0) close(fd);
  }
  ThreadHost* th = current_thread();
  ucontext_t* g = vm::in_guest(uc->uc_mcontext.pc) ? uc : th ? th->in_call : nullptr;
  if (!g) {
    logf("ikernel: thread %d (%s pid %d): not in guest code", self, g_exe_path, proc::self_pid());
  } else {
    auto& m = g->uc_mcontext;
    logf("ikernel: thread %d (%s pid %d): %s pc %#llx lr %#llx x16 %lld x0 %#llx x1 %#llx x2 %#llx", self,
         g_exe_path, proc::self_pid(), g == uc ? "running" : "in a call", (unsigned long long)m.pc,
         (unsigned long long)m.regs[30], (long long)m.regs[16], (unsigned long long)m.regs[0],
         (unsigned long long)m.regs[1], (unsigned long long)m.regs[2]);
    log_guest_frames(m.regs[29]);
  }
  errno = saved;
}

}  // namespace

// The shared cache's dyld is checked for the tail calls that an old preparation broke.
// The slice's authentication (the compiler's own name "autibsppc") was written as a RET
// by the fwprep of before the 18th of December 2026, so every tail call of the guest's
// code became a return: the dyld's allocator lost the metadata of its blocks that way
// (the constructor of a new piece of metadata was never called), and every allocation
// handed out the same memory again.
//
// The preparation of today writes that authentication as a NOP, and the NOP stands right
// before the tail call that belongs to it. So the nops that are followed by a branch tell
// the two preparations apart: the dyld of a cache prepared today has 221 of them, and the
// dyld of a cache prepared by the old fwprep has 39 (the nops of the code itself). The
// dyld on the disk, which is prepared by nobody, has none.
//
// The returns that are followed by a branch are counted as well, but they do not tell the
// two apart: the slice's own return (the compiler's name "retabsppc") is written as a
// return too, so the dyld of a cache prepared today has 236 of them (229 of them the
// slice's tail calls), where the old preparation has 418 and the dyld on the disk has 7.
//
// The counts are written down at every boot, so a firmware prepared by an old fwprep is
// seen at once, and not after a fault in the middle of the allocator.
bool check_cache_tail_calls() {
  const uint64_t mh_addr = loader::g_cache.dyld_mh;
  if (!mh_addr) return false;
  uint32_t mh[8];
  if (!read_guest(mh_addr, mh, sizeof mh) || mh[0] != 0xfeedfacf) return false;
  static uint8_t cmds[1u << 16];
  const uint32_t size = std::min<uint32_t>(mh[5], sizeof cmds);
  if (!read_guest(mh_addr + sizeof mh, cmds, size)) return false;
  // The __text section of the image: the code of the dyld.
  uint64_t text_addr = 0, text_size = 0;
  for (uint32_t at = 0, k = 0; k < mh[4] && at + 8 <= size; ++k) {
    uint32_t cmd, len;
    memcpy(&cmd, cmds + at, 4);
    memcpy(&len, cmds + at + 4, 4);
    if (len < 8 || len > size - at) break;
    if (cmd == 0x19 && len >= 72 && !memcmp(cmds + at + 8, "__TEXT", 7)) {
      uint32_t nsects = 0;
      memcpy(&nsects, cmds + at + 64, 4);
      for (uint32_t i = 0; i < nsects && i < 32; ++i) {
        if (at + 72 + i * 80 + 80 > size) break;
        const uint8_t* s = cmds + at + 72 + i * 80;
        char sect[17] = {0};
        memcpy(sect, s, 16);
        if (!strcmp(sect, "__text")) {
          memcpy(&text_addr, s + 32, 8);
          memcpy(&text_size, s + 40, 8);
        }
      }
    }
    at += len;
  }
  if (!text_addr || !text_size) return false;
  // The scan: a NOP (0xd503201f) or a RET (0xd65f03c0) whose next word is a branch
  // (B, B.cond or BL).
  unsigned nop_branch = 0, ret_branch = 0;
  uint64_t first[4] = {0};
  uint8_t buf[64 * 1024];
  uint64_t at = text_addr, left = text_size;
  uint32_t prev = 0;
  bool have_prev = false;
  while (left >= 4) {
    const size_t want = std::min<size_t>(left, sizeof buf) & ~size_t(3);
    if (!want) break;
    if (!read_guest(at, buf, want)) break;
    for (size_t i = 0; i + 4 <= want; i += 4) {
      uint32_t w;
      memcpy(&w, buf + i, 4);
      if (have_prev && (w & 0x7c000000u) == 0x14000000u) {
        if (prev == 0xd503201fu) ++nop_branch;
        else if (prev == 0xd65f03c0u) {
          if (ret_branch < 4) first[ret_branch] = at + i - 4;
          ++ret_branch;
        }
      }
      prev = w;
      have_prev = true;
    }
    at += want;
    left -= want;
  }
  // A cache prepared today has 221 nops before a branch; one prepared by the old
  // fwprep has 39. The number between them is far from both.
  const bool old = nop_branch < 100;
  logf("ikernel: the cache's dyld: %u nops are followed by a branch (a preparation of today has "
       "221 of them, one of the old fwprep has 39), %u returns are followed by a branch (the dyld "
       "on the disk has 7)%s",
       nop_branch, ret_branch,
       old ? ": THE CACHE WAS PREPARED BY AN OLD fwprep, its tail calls are broken" : "");
  if (old) {
    for (unsigned i = 0; i < ret_branch && i < 4; i++)
      logf("ikernel:   one of the returns at %#llx", (unsigned long long)first[i]);
  }
  return old;
}

// The dyld on the disk is written out on request as well: when the guest goes quiet, the
// place it was at is only a number, and this is what makes it a name.
void dump_disk_dyld() {
  const uint64_t base = loader::g_disk_dyld_base;
  if (!base) return;
  dump_disk_dyld_at(base);
}

extern "C" ThreadHost* idroid_thread_host_for_enter() {
  // Always prefer host TLS (set in thread_prepare): calling current_thread() from a
  // regular bionic pthread stack could probe its guard page at (sp & ~(256KiB - 1)).
  if (g_tls_th) return g_tls_th;
  return current_thread();
}

extern "C" void idroid_fast_svc_dispatch(ThreadHost* th, ucontext_t* uc) {
  // The first calls of the guest through the fast path are written down: the place they
  // were made at and which call it was. A guest that never gets here never reaches the
  // kernel, and that is worth knowing.
  {
    static std::atomic<uint32_t> seen{0};
    const uint32_t n = seen.fetch_add(1, std::memory_order_relaxed);
    if (n < 64) {
      const auto& m = uc->uc_mcontext;
      logf("ikernel: the guest's fast call %u: x16 %llu, back to %#llx", n,
           (unsigned long long)m.regs[16], (unsigned long long)m.pc);
    }
  }
  // The state of the dyld's own allocator, every time the guest comes into the kernel:
  // it is written down when it changes, so the moment the pool stops making sense is in
  // the log and not only the state it had when the fault came.
  {
    static std::atomic<uint32_t> seen{0};
    const uint32_t n = seen.fetch_add(1, std::memory_order_relaxed);
    if (n < 512) dump_pool_state("the fast call");
  }
  call_enter(th, uc);
  trap::dispatch(uc);
  call_leave(th, uc);
}

extern "C" void idroid_signal_dispatch(int sig, siginfo_t* si, void* ctx) {
  auto* uc = static_cast<ucontext_t*>(ctx);
  uint64_t pc = uc->uc_mcontext.pc;
  if (sig == kDumpSignal) {
    dump_guest_threads(si, uc);
    return;
  }
  if (sig == kSuspendSignal) {
    // thread_suspend_port: in guest code the thread stands here; in a call the suspender
    // takes the call's registers (call_state); elsewhere (on the way in or out of a call)
    // the suspender sends again.
    ThreadHost* th = current_thread();
    if (th && vm::in_guest(pc)) stop_if_suspended(th, uc);
    return;
  }
  if (int dsig = deliverable_linux_to_darwin(sig)) {
    // Capture guest sender PID before signalling autoreap, so deferred delivery still sees
    // the child's guest PID even if automatic reaping retires its Proc slot first.
    const int32_t sender_pid = translate_sender_pid(si);
    if (dsig == 20 /*SIGCHLD*/ && g_sigchld_autoreap.load(std::memory_order_acquire)) {
      __atomic_store_n(&g_need_reap_children, 1, __ATOMIC_RELEASE);
    }
    ThreadHost* th = current_thread();
    if (!th) th = g_tls_th;
    if (vm::in_guest(pc) && th && g_sigact_lock.exchange(1, std::memory_order_acquire) == 0) {
      GuestSigAction act = g_guest_actions[dsig];
      if (act.handler > 1 && (act.flags & kDarwinSaResethand)) {
        g_guest_actions[dsig] = {};
        if (dsig == 20) {
          g_sigchld_autoreap.store(false, std::memory_order_release);
          g_sigchld_caught.store(false, std::memory_order_release);
        }
        signal(sig, SIG_DFL);
      }
      g_sigact_lock.store(0, std::memory_order_release);
      if (act.handler > 1 && act.tramp) {
        uint32_t saved_mask = th->guest_sigmask;
        if (deliver_guest_signal_frame(th, uc, dsig, act, si, sender_pid, saved_mask, true)) return;
      }
      return;
    }
    if (dsig == 20 && g_sigchld_autoreap.load(std::memory_order_acquire) &&
        !g_sigchld_caught.load(std::memory_order_acquire)) {
      return;
    }
    if (si) g_pending_siginfo[dsig] = *si;
    g_pending_sender_pid[dsig] = sender_pid;
    uint32_t bit = 1u << (dsig - 1);
    if (th) __atomic_fetch_or(&th->pending_sigs, bit, __ATOMIC_RELEASE);
    else __atomic_fetch_or(&g_pending_guest_sigs, bit, __ATOMIC_RELEASE);
    return;
  }
  // A write into memory that is being made shareable: it waited, and goes again.
  if (sig == SIGSEGV && vm::write_held(reinterpret_cast<uint64_t>(si->si_addr))) return;
  // Lazily realize a cross-task mach_vm_map / mach_vm_remap published into this task.
  if (sig == SIGSEGV && memobj::on_remote_fault(reinterpret_cast<uint64_t>(si->si_addr))) return;
  // A write into a write-protected CoW snapshot range: restore writability and retry.
  if (sig == SIGSEGV &&
      memobj::handle_write_fault(sig, si->si_code, pc, reinterpret_cast<uint64_t>(si->si_addr))) return;
  // A fault accessing a guest word in store32 or cas32 returns -1.
  if ((sig == SIGSEGV || sig == SIGBUS) &&
      pc >= reinterpret_cast<uint64_t>(idroid_guest_word_fault_lo) &&
      pc < reinterpret_cast<uint64_t>(idroid_guest_word_fault_hi)) {
    uc->uc_mcontext.pc = reinterpret_cast<uint64_t>(idroid_guest_word_recover);
    return;
  }
  if (!vm::in_guest(pc)) {
    // A fault in the kernel itself: report and die with the default action.
    logf("ikernel: host fault signal %d pc %#llx lr %#llx addr %#llx (%s)", sig, (unsigned long long)pc,
         (unsigned long long)uc->uc_mcontext.regs[30],
         (unsigned long long)reinterpret_cast<uint64_t>(si->si_addr), g_exe_path);
    // Host frame chain (symbolize with llvm-addr2line -e build/android/ikernel).
    uint64_t fp = uc->uc_mcontext.regs[29];
    for (int i = 0; i < 12 && fp && !(fp & 7); ++i) {
      uint64_t f[2];
      memcpy(f, reinterpret_cast<void*>(fp), 16);
      logf("  host frame %d %#llx", i, (unsigned long long)f[1]);
      if (f[0] <= fp) break;
      fp = f[0];
    }
    if (si->si_code <= 0) {
      // Sent by kill(1): dump guest stacks of threads waiting in syscalls and recent kevents.
      for (auto& slot : g_live) {
        ThreadHost* lt = slot.load(std::memory_order_acquire);
        if (!lt) continue;
        ucontext_t* guc = lt->in_call;
        if (guc && vm::in_guest(guc->uc_mcontext.pc)) {
          logf("  guest tid %d pc %#llx lr %#llx", lt->host_tid,
               (unsigned long long)guc->uc_mcontext.pc,
               (unsigned long long)guc->uc_mcontext.regs[30]);
          log_guest_frames(guc->uc_mcontext.regs[29]);
        }
      }
      kevent::dump_recent();
    }
    signal(sig, SIG_DFL);
    return;
  }
  proc::stay_if_ending();  // (nor does a fault of such a thread count)
  switch (sig) {
    case SIGSYS: {
      ThreadHost* th = current_thread();
      if (th) call_enter(th, uc);
      trap::dispatch(uc);
      if (th) {
        call_leave(th, uc);
        // Linux rt_sigreturn restores uc_sigmask on return from SIGSYS; mirror the
        // thread's final Darwin mask so sigprocmask/sigreturn/signal delivery persist.
        apply_darwin_mask_to_sigset(th->guest_sigmask, &uc->uc_sigmask);
      }
      return;
    }
    case SIGILL:
      if (si->si_code == ILL_ILLOPC && isa_compat::emulate(uc)) return;
      if (emulate_sysreg(uc)) return;
      // The word the processor refused, as it is now: the page of the guest's code may be
      // rewritten in the handling of the trap, and then the word in memory is not the one
      // that failed. The one that failed is the one the processor had.
      // It is written down only here, where the guest is really going to die: the trap
      // itself comes a hundred thousand times a minute, and one line for each of them
      // buried the log in paper.
      {
        uint32_t insn = 0;
        if (read_guest(pc, &insn, sizeof insn))
          logf("ikernel:   the instruction at %#llx is %08x", (unsigned long long)pc, insn);
      }
      crash_report(sig, si, uc, "illegal instruction");
      break;
    case SIGTRAP:
      if (probe_hit(uc)) return;
      // A break that an earlier build left in the guest's file: the probes are not armed
      // any more, but the break is still in the code, and the instruction it stands for is
      // lost. Say what it is: the firmware has to be installed again, and the file comes
      // back clean (the system volume and the cryptex are unpacked again every time).
      crash_report(sig, si, uc, old_probe_break(uc)
                                       ? "a break left in the guest's file by an earlier build"
                                       : "breakpoint (brk)");
      break;
    case SIGSEGV:
      // The page XNU maps for the continuous time is 212 TB up: the host cannot map
      // anything that high ("Out of memory"), and the guest reads that page before it
      // does anything else. The read is answered here.
      if (shared_pages::emulate_clock_read(uc, reinterpret_cast<uint64_t>(si->si_addr))) return;
      crash_report(sig, si, uc, "fault");
      break;
    default:
      crash_report(sig, si, uc, "fault");
      break;
  }
  trap::guest_crashed(sig);
}

void probe_add(uint64_t addr, int hits, int reg, int64_t off, int64_t off2) {
  if (g_nprobes < 64) g_probes[g_nprobes++] = {addr, 0, 0, hits, false, false, reg, off, off2};
}

bool g_probes_on = false;
std::atomic<uint32_t> g_probe_traps{0};
uint32_t g_probe_after = 2000;  // --probe-after N: arm at the program's Nth trap
extern int g_npokes;
void probes_arm();
static bool has_decoder_abi() {
  uint64_t fingerprint = 14695981039346656037ull;
  for (uint8_t b : loader::g_cache.uuid) fingerprint = (fingerprint ^ b) * 1099511628211ull;
  if (fingerprint != avc::kCacheFingerprint) return false;
  for (uintptr_t pc : {avc::kRegistration, avc::kResolve, avc::kFactory, avc::kHevcFactory}) {
    if (pc == avc::kFactory && !(avc::requested & avc::kAvc)) continue;
    if (pc == avc::kHevcFactory && !(avc::requested & avc::kHevc)) continue;
    memobj::Region r{};
    constexpr int rx = PROT_READ | PROT_EXEC;
    if (!memobj::region(pc, &r) || r.lo > pc || r.hi < pc + 8 || (r.prot & rx) != rx) return false;
  }
  return true;
}

void probes_enable(bool on) {
  if (g_decoder_registration) {
    avc::registered = 0;
    g_decoder_registration = false;
    g_nprobes = 0;
  }
  g_probes_on = on;
  g_probe_traps = 0;  // counted from this program's start
  // The optional decoder uses the existing process-local probe for registration
  // only. An explicit debugger session takes precedence. Nothing is written to
  // the firmware, and the probe retires before the first frame is decoded.
  if (avc::requested && !probes_configured() && !strcmp(g_exe_path, avc::kService) && has_decoder_abi()) {
    g_decoder_registration = true;
    g_probes_on = false;
    probe_add(avc::kRegistration, 32);
    probes_arm();
  }
}
bool probes_configured() { return g_nprobes > 0 || g_npokes > 0; }
void probe_tick() {
  if (g_probes_on && (g_nprobes || g_npokes) && g_probe_traps.fetch_add(1) == g_probe_after) probes_arm();
}

// --poke ADDR=INSN: an instruction written over guest code (experiments before a patch
// goes into tools/fwprep/cache.go); applied with the probes.
struct Poke { uint64_t addr; uint32_t insn; };
Poke g_pokes[16];
int g_npokes = 0;
void poke_add(uint64_t addr, uint32_t insn) {
  if (g_npokes < 16) g_pokes[g_npokes++] = {addr, insn};
}

// Do not copy a half-restored instruction or another thread's held flag into a child.
void probes_before_fork() {
  if (!g_nprobes && !g_npokes) return;
  while (g_probe_busy.test_and_set(std::memory_order_acquire)) asm volatile("yield");
}
void probes_after_fork() {
  if (g_nprobes || g_npokes) g_probe_busy.clear(std::memory_order_release);
}

void probes_arm() {
  while (g_probe_busy.test_and_set(std::memory_order_acquire)) asm volatile("yield");
  ReleaseProbe release;
  for (int k = 0; k < g_npokes; ++k)
    logf("ikernel: poke %#llx = %#x: %s", (unsigned long long)g_pokes[k].addr, g_pokes[k].insn,
         poke(g_pokes[k].addr, g_pokes[k].insn) ? "done" : "cannot write");
  for (int k = 0; k < g_nprobes; ++k) {
    Probe& p = g_probes[k];
    memcpy(&p.orig, reinterpret_cast<void*>(p.addr), 4);
    // A trap that is already there is the guest's own (the dyld has traps of its own) or
    // the one a probe of an earlier run left in the file it runs from. Putting another
    // trap over it would make the instruction that is put back when the probe fires the
    // trap itself, and the guest's code would stay broken. So such a place is left alone.
    if ((p.orig & 0xffe00000u) == 0xd4200000u) {
      logf("ikernel: the probe at %#llx is not armed: there is already a trap there "
           "(%#08x); the guest's file has to be installed again for it to be clean",
           (unsigned long long)p.addr, p.orig);
      p.armed = false;
      continue;
    }
    p.armed = poke(p.addr, kProbeBrk);
    if (!g_decoder_registration)
      logf("ikernel: probe %#llx (%#x): %s", (unsigned long long)p.addr, p.orig, p.armed ? "armed" : "cannot write");
  }
}

void install_signal_handlers() {
  isa_compat::init();
  struct sigaction sa{};
  sa.sa_sigaction = reinterpret_cast<void (*)(int, siginfo_t*, void*)>(idroid_signal_entry);
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
  sigemptyset(&sa.sa_mask);
  for (int s : {SIGSYS, SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE})
    if (sigaction(s, &sa, nullptr) != 0) fatal("sigaction %d", s);
  sa.sa_flags |= SA_RESTART;
  if (sigaction(kDumpSignal, &sa, nullptr) != 0) fatal("sigaction %d", kDumpSignal);
  if (sigaction(kSuspendSignal, &sa, nullptr) != 0) fatal("sigaction %d", kSuspendSignal);
  dump_signal_mask(SIG_BLOCK);
}

int guest_sigaction(int dsig, uint64_t nsa_addr, uint64_t osa_addr) {
  if (dsig < 1 || dsig > 31) return d::EINVAL_;
  if (nsa_addr && (dsig == 9 || dsig == 17)) return d::EINVAL_;
  if (osa_addr && !vm::range_in_guest(osa_addr, 16)) return d::EFAULT_;
  if (nsa_addr && !vm::range_in_guest(nsa_addr, 24)) return d::EFAULT_;

  GuestSigAction old_act{};
  GuestSigAction new_act{};
  if (nsa_addr) {
    const auto* src = reinterpret_cast<const uint8_t*>(nsa_addr);
    memcpy(&new_act.handler, src + 0, 8);
    memcpy(&new_act.tramp, src + 8, 8);
    memcpy(&new_act.mask, src + 16, 4);
    memcpy(&new_act.flags, src + 20, 4);
    new_act.mask &= ~kUncatchableDarwinMask;
  }

  {
    SigActHold h;
    old_act = g_guest_actions[dsig];
    if (old_act.handler == 0 && is_deliverable_darwin_sig(dsig)) {
      int lsig = proc::darwin_signal_to_linux(dsig);
      struct sigaction cur{};
      if (lsig > 0 && sigaction(lsig, nullptr, &cur) == 0 && cur.sa_handler == SIG_IGN)
        old_act.handler = 1;
    }
    if (nsa_addr) {
      g_guest_actions[dsig] = new_act;
      if (is_deliverable_darwin_sig(dsig)) {
        int lsig = proc::darwin_signal_to_linux(dsig);
        if (lsig > 0) {
          struct sigaction sa{};
          sigemptyset(&sa.sa_mask);
          if (dsig == 20 /*SIGCHLD*/) {
            bool autoreap = (new_act.handler == 1) || ((new_act.flags & kDarwinSaNocldwait) != 0);
            bool caught = (new_act.handler > 1 && new_act.tramp && vm::in_guest(new_act.tramp));
            g_sigchld_autoreap.store(autoreap, std::memory_order_release);
            g_sigchld_caught.store(caught, std::memory_order_release);
            if (autoreap) __atomic_store_n(&g_need_reap_children, 1, __ATOMIC_RELEASE);
            // Never forward SIG_IGN or SA_NOCLDWAIT on SIGCHLD to Linux: kernel auto-reaping
            // would bypass ikernel's waitpid cleanup and leak shared Proc table slots.
            // When SIGCHLD is not caught by the guest (SIG_DFL, SIG_IGN, or SIG_DFL|SA_NOCLDWAIT),
            // keep Linux SIG_DFL so exiting children never interrupt blocking syscalls (read,
            // poll, select, pselect, nanosleep, ...) with EINTR; ikernel reaps zombies internally.
            if (!caught) {
              sa.sa_handler = SIG_DFL;
              if (new_act.flags & kDarwinSaNocldstop) sa.sa_flags |= SA_NOCLDSTOP;
              sigaction(lsig, &sa, nullptr);
            } else {
              sa.sa_sigaction = reinterpret_cast<void (*)(int, siginfo_t*, void*)>(idroid_signal_entry);
              sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
              if (new_act.flags & kDarwinSaNodefer) sa.sa_flags |= SA_NODEFER;
              if (new_act.flags & kDarwinSaNocldstop) sa.sa_flags |= SA_NOCLDSTOP;
              apply_darwin_mask_to_sigset(new_act.mask, &sa.sa_mask);
              sigaction(lsig, &sa, nullptr);
            }
          } else if (new_act.handler == 0 || new_act.handler == 1) {
            sa.sa_handler = (new_act.handler == 1) ? SIG_IGN : SIG_DFL;
            sigaction(lsig, &sa, nullptr);
          } else if (new_act.tramp && vm::in_guest(new_act.tramp)) {
            // Do not set Linux SA_RESTART: caught signals must interrupt blocking host
            // syscalls so call_leave delivers the guest handler immediately; eligible
            // syscalls with guest SA_RESTART are rewound in deliver_pending_guest_signal.
            sa.sa_sigaction = reinterpret_cast<void (*)(int, siginfo_t*, void*)>(idroid_signal_entry);
            sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
            if (new_act.flags & kDarwinSaNodefer) sa.sa_flags |= SA_NODEFER;
            apply_darwin_mask_to_sigset(new_act.mask, &sa.sa_mask);
            sigaction(lsig, &sa, nullptr);
          }
        }
      }
    }
  }

  if (osa_addr) {
    auto* dst = reinterpret_cast<uint8_t*>(osa_addr);
    memset(dst, 0, 16);
    memcpy(dst + 0, &old_act.handler, 8);
    memcpy(dst + 8, &old_act.mask, 4);
    memcpy(dst + 12, &old_act.flags, 4);
  }
  return 0;
}

int guest_sigprocmask(ThreadHost* th, int how, uint64_t set_addr, uint64_t oset_addr) {
  if (oset_addr && !vm::range_in_guest(oset_addr, 4)) return d::EFAULT_;
  if (set_addr && !vm::range_in_guest(set_addr, 4)) return d::EFAULT_;
  if (set_addr && how != 1 && how != 2 && how != 3) return d::EINVAL_;
  uint32_t old = th ? th->guest_sigmask : read_host_sigmask_darwin();
  if (oset_addr) memcpy(reinterpret_cast<void*>(oset_addr), &old, 4);
  if (set_addr) {
    uint32_t dmask = 0;
    memcpy(&dmask, reinterpret_cast<const void*>(set_addr), 4);
    dmask &= ~kUncatchableDarwinMask;
    uint32_t next = old;
    if (how == 1 /*SIG_BLOCK*/) next = old | dmask;
    else if (how == 2 /*SIG_UNBLOCK*/) next = old & ~dmask;
    else next = dmask;
    if (th) th->guest_sigmask = next;
    sync_host_sigmask(next);
  }
  return 0;
}

int guest_sigsuspend(ThreadHost* th, uint32_t dmask) {
  dmask &= ~kUncatchableDarwinMask;
  const uint32_t old_dmask = th ? th->guest_sigmask : read_host_sigmask_darwin();
  // Block all deliverable host signals before checking pending bits so a signal arriving
  // right before ::sigsuspend cannot be queued without waking the wait (lost wakeup).
  sigset_t all_deliv{}, saved_lmask{}, lmask{};
  sigemptyset(&all_deliv);
  for (int dsig : kDeliverableDarwinSigs) {
    int lsig = proc::darwin_signal_to_linux(dsig);
    if (lsig > 0) sigaddset(&all_deliv, lsig);
  }
  pthread_sigmask(SIG_BLOCK, &all_deliv, &saved_lmask);
  lmask = saved_lmask;
  apply_darwin_mask_to_sigset(dmask, &lmask);

  for (;;) {
    if (__atomic_exchange_n(&g_need_reap_children, 0, __ATOMIC_ACQ_REL) ||
        (g_sigchld_autoreap.load(std::memory_order_acquire) &&
         !g_sigchld_caught.load(std::memory_order_acquire) && proc::take_child_exited())) {
      proc::reap_auto_reaped_children();
    }
    uint32_t th_pend = th ? __atomic_load_n(&th->pending_sigs, __ATOMIC_ACQUIRE) : 0;
    uint32_t gl_pend = __atomic_load_n(&g_pending_guest_sigs, __ATOMIC_ACQUIRE);
    if (((th_pend | gl_pend) & ~dmask) != 0) {
      if (th) {
        th->sigsuspend_restore_mask = old_dmask;
        th->sigsuspend_temp_mask = dmask;
        th->has_sigsuspend_restore = 1;
      }
      pthread_sigmask(SIG_SETMASK, &saved_lmask, nullptr);
      return d::EINTR_;
    }
    ::sigsuspend(&lmask);
  }
}

int guest_sigaltstack(ThreadHost* th, uint64_t nss_addr, uint64_t oss_addr) {
  if (oss_addr && !vm::range_in_guest(oss_addr, sizeof(DarwinSigAltStack))) return d::EFAULT_;
  if (nss_addr && !vm::range_in_guest(nss_addr, sizeof(DarwinSigAltStack))) return d::EFAULT_;
  if (oss_addr) {
    DarwinSigAltStack oss{};
    if (th) {
      oss.ss_sp = th->altstack_sp;
      oss.ss_size = th->altstack_size;
      oss.ss_flags = th->altstack_flags | (th->on_altstack ? kDarwinSsOnstack : 0);
    } else {
      oss.ss_flags = kDarwinSsDisable;
    }
    memcpy(reinterpret_cast<void*>(oss_addr), &oss, sizeof oss);
  }
  if (nss_addr && th) {
    if (th->on_altstack) return d::EPERM_;
    DarwinSigAltStack nss{};
    memcpy(&nss, reinterpret_cast<const void*>(nss_addr), sizeof nss);
    if (nss.ss_flags & ~kDarwinSsDisable) return d::EINVAL_;
    if (nss.ss_flags & kDarwinSsDisable) {
      th->altstack_sp = 0;
      th->altstack_size = 0;
      th->altstack_flags = kDarwinSsDisable;
    } else {
      if (nss.ss_size < 32768) return d::ENOMEM_;
      th->altstack_sp = nss.ss_sp;
      th->altstack_size = nss.ss_size;
      th->altstack_flags = 0;
    }
  }
  return 0;
}

bool guest_sigreturn(ThreadHost* th, ucontext_t* uc, uint64_t uctx_addr, int infostyle, int* err_out) {
  *err_out = 0;
  if (uctx_addr == 0) {
    uint32_t style = static_cast<uint32_t>(infostyle);
    if (th) {
      if (style == kUcSetAltStack) th->on_altstack = 1;
      else if (style == kUcResetAltStack) th->on_altstack = 0;
    }
    return false;
  }
  if (!vm::range_in_guest(uctx_addr, sizeof(DarwinUContext64))) {
    *err_out = d::EFAULT_;
    return false;
  }
  DarwinUContext64 duc{};
  memcpy(&duc, reinterpret_cast<const void*>(uctx_addr), sizeof duc);
  if (!vm::range_in_guest(duc.uc_mcontext, sizeof(DarwinMContext64))) {
    *err_out = d::EFAULT_;
    return false;
  }
  DarwinMContext64 dmc{};
  memcpy(&dmc, reinterpret_cast<const void*>(duc.uc_mcontext), sizeof dmc);
  if (!vm::in_guest(dmc.ss.pc)) {
    *err_out = d::EINVAL_;
    return false;
  }

  auto& m = uc->uc_mcontext;
  for (int i = 0; i < 29; ++i) m.regs[i] = dmc.ss.x[i];
  m.regs[29] = dmc.ss.fp;
  m.regs[30] = dmc.ss.lr;
  m.sp = dmc.ss.sp;
  m.pc = dmc.ss.pc;
  m.pstate = (m.pstate & ~0xf0000000ull) | (static_cast<uint64_t>(dmc.ss.cpsr) & 0xf0000000ull);

  if (th && uc == &th->fast_uc) {
    memcpy(th->fast_q, dmc.ns.v, sizeof dmc.ns.v);
  } else if (fpsimd_context* fp = find_fpsimd(m)) {
    memcpy(fp->vregs, dmc.ns.v, sizeof dmc.ns.v);
    fp->fpsr = dmc.ns.fpsr;
    fp->fpcr = dmc.ns.fpcr;
  }

  uint32_t restored_mask = duc.uc_sigmask & ~kUncatchableDarwinMask;
  if (th) {
    th->on_altstack = (duc.uc_onstack != 0) ? 1 : 0;
    th->guest_sigmask = restored_mask;
  }
  sync_host_sigmask(restored_mask);
  return true;
}

bool guest_signal_is_caught(int dsig) {
  if (dsig < 1 || dsig > 31 || !is_deliverable_darwin_sig(dsig)) return false;
  SigActHold h;
  return g_guest_actions[dsig].handler > 1 && g_guest_actions[dsig].tramp != 0;
}

bool guest_signal_has_pending(ThreadHost* th) {
  uint32_t mask = th ? th->guest_sigmask : 0;
  uint32_t th_pend = th ? __atomic_load_n(&th->pending_sigs, __ATOMIC_ACQUIRE) : 0;
  uint32_t gl_pend = __atomic_load_n(&g_pending_guest_sigs, __ATOMIC_ACQUIRE);
  return ((th_pend | gl_pend) & ~mask) != 0;
}

bool guest_sigchld_autoreap() {
  return g_sigchld_autoreap.load(std::memory_order_acquire);
}

void guest_signals_set_mask(ThreadHost* th, uint32_t dmask) {
  dmask &= ~kUncatchableDarwinMask;
  if (th) th->guest_sigmask = dmask;
  sync_host_sigmask(dmask);
}

void guest_signals_reset_default(uint32_t dmask) {
  SigActHold h;
  for (int dsig : kDeliverableDarwinSigs) {
    if (!(dmask & (1u << (dsig - 1)))) continue;
    g_guest_actions[dsig] = {};
    if (dsig == 20) {
      g_sigchld_autoreap.store(false, std::memory_order_release);
      g_sigchld_caught.store(false, std::memory_order_release);
    }
    int lsig = proc::darwin_signal_to_linux(dsig);
    if (lsig > 0) signal(lsig, SIG_DFL);
  }
}

void guest_signals_on_fork(ThreadHost* th) {
  g_sigact_lock.store(0, std::memory_order_relaxed);
  __atomic_store_n(&g_pending_guest_sigs, 0, __ATOMIC_RELAXED);
  __atomic_store_n(&g_need_reap_children, 0, __ATOMIC_RELAXED);
  memset(g_pending_sender_pid, 0, sizeof g_pending_sender_pid);
  if (th) {
    th->pending_sigs = 0;
    th->has_sigsuspend_restore = 0;
    th->can_restart = 0;
    th->thread_port_key = 0;
  }
}

void guest_signals_on_exec(ThreadHost* th) {
  {
    SigActHold h;
    for (int dsig = 1; dsig <= 31; ++dsig) {
      if (g_guest_actions[dsig].handler > 1) {
        g_guest_actions[dsig] = {};
        if (dsig == 20) {
          g_sigchld_autoreap.store(false, std::memory_order_release);
          g_sigchld_caught.store(false, std::memory_order_release);
        }
        if (is_deliverable_darwin_sig(dsig)) {
          int lsig = proc::darwin_signal_to_linux(dsig);
          if (lsig > 0) signal(lsig, SIG_DFL);
        }
      }
    }
  }
  __atomic_store_n(&g_pending_guest_sigs, 0, __ATOMIC_RELAXED);
  __atomic_store_n(&g_need_reap_children, 0, __ATOMIC_RELAXED);
  memset(g_pending_sender_pid, 0, sizeof g_pending_sender_pid);
  if (th) {
    th->pending_sigs = 0;
    th->has_sigsuspend_restore = 0;
    th->can_restart = 0;
    th->on_altstack = 0;
    th->altstack_sp = 0;
    th->altstack_size = 0;
    th->altstack_flags = kDarwinSsDisable;
    th->thread_port_key = 0;
  }
}

void install_seccomp() {
  // Trap every syscall whose pc is in [kGuestLo, kGuestHi): the guest's code.
  struct sock_filter f[] = {
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, instruction_pointer) + 4),
      BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, static_cast<uint32_t>(vm::kGuestLo >> 32), 0, 2),
      BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, static_cast<uint32_t>(vm::guest_hi() >> 32), 1, 0),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
  };
  struct sock_fprog prog = {sizeof f / sizeof f[0], f};
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) fatal("no_new_privs");
  // TSYNC: every thread of the process gets the filter.
  if (syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &prog) != 0)
    fatal("seccomp: %s", strerror(errno));
}

}  // namespace idroid
