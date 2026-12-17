// SPDX-License-Identifier: GPL-3.0-or-later

// Logging that is safe to call from the trap handler: formats into a stack buffer and
// writes it with one write(2). No allocation.
#pragma once
#include <cstdarg>
#include <cstdint>

namespace idroid {

enum class Log : uint32_t {
  kTrap = 1u << 0,     // every trap with arguments and result
  kMissing = 1u << 1,  // unimplemented traps, sysctls, MIG routines
  kLoad = 1u << 2,     // loader decisions
  kVm = 1u << 3,       // address space changes
  kPath = 1u << 4,     // guest path resolution
  kEnter = 1u << 5,    // every trap at entry (to see calls that block)
  kCaller = 1u << 6,   // with trap: the guest return address of each call
  kFrames = 1u << 7,   // the display: swaps a second and how long each waited for its picture;
                       // a moving finger's samples a second and how they were spaced
};

extern uint32_t g_log_mask;
// --only PROG,PROG: the detailed kinds (trap, enter, vm, path) only in these programs.
extern char g_log_only[256];
uint32_t g_log_full_mask();
// Called when a process takes on a program: applies --only.
void log_program(const char* base);
// The kernel's own log descriptor (a dup of the host stderr at a high number); the guest
// cannot close or replace it.
inline constexpr int kLogFd = 1000;
void log_init();
// True if fd / host path is the kernel log's file (the guest must not truncate it).
bool is_log_file(int fd, const char* path = nullptr);
inline bool log_on(Log l) { return (g_log_mask & static_cast<uint32_t>(l)) != 0; }

void logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// The kernel's own words and the guest's output also go into a file of their own, in the
// working directory: "dyld-guest-out.bin". The app collects files whose names begin with
// "dyld-", so this one comes with the log when the log is exported. It matters because
// the program's output otherwise sits in a pipe that nobody reads until the program ends:
// a guest that is told to stop loses everything it has said, and a guest that is stuck
// says nothing at all until it is killed.
void note_words(const char* s, size_t n);
void vlogf(const char* fmt, va_list ap);
[[noreturn]] void fatal(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

}  // namespace idroid

#define ILOG(kind, ...)                                     \
  do {                                                      \
    if (::idroid::log_on(::idroid::Log::kind)) ::idroid::logf(__VA_ARGS__); \
  } while (0)
