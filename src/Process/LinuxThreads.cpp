/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "Process/LinuxThreads.hpp"
#include "Process/LinuxProcess.hpp"
#include "Utility/ByteStream.hpp"

namespace process {
namespace linuxabi {

namespace {

constexpr int64_t kEperm = 1, kEdeadlk = 35, kE2big = 7, kEagain = 11, kEfault = 14, kEinval = 22, kEnosys = 38, kEintr = 4, kEtimedout = 110, kEnomem = 12;
uint64_t error(int64_t e) { return uint64_t(-e); }

constexpr uint64_t kCloneVm = 0x100, kCloneFs = 0x200, kCloneFiles = 0x400, kCloneSighand = 0x800, kCloneThread = 0x10000, kCloneSysvsem = 0x40000,
                   kCloneSettls = 0x80000, kCloneParentSettid = 0x100000, kCloneChildCleartid = 0x200000, kCloneDetached = 0x400000, kCloneChildSettid = 0x1000000;
constexpr uint64_t kCloneRequired = kCloneVm | kCloneFs | kCloneFiles | kCloneSighand | kCloneThread;
constexpr uint64_t kCloneAllowed = kCloneRequired | kCloneSysvsem | kCloneSettls | kCloneParentSettid | kCloneChildCleartid | kCloneDetached | kCloneChildSettid;

uint64_t current_tid(Process& p) { return p.runtime() ? p.runtime()->current_thread_id() : p.main_thread_id(); }

Process::LinuxThreadState::Thread* find_thread(Process& p, uint64_t tid) {
  for (Process::LinuxThreadState::Thread& t : p.linux_threads().threads)
    if (t.used && t.tid == tid) return &t;
  return nullptr;
}

// Priority-inheritance futexes (FUTEX_LOCK_PI, TRYLOCK_PI, UNLOCK_PI, LOCK_PI2): the word holds the owner's thread id and FUTEX_WAITERS while threads
// wait in the kernel, as on Linux, so glibc's PTHREAD_PRIO_INHERIT mutexes (and its check that the kernel has them) work. No priority is lent to the
// owner: the scheduler has no priority donation, so these are fair sleeping locks.
constexpr uint32_t kFutexWaiters = 0x80000000u, kFutexTidMask = 0x3FFFFFFFu;      // (FUTEX_OWNER_DIED, 0x40000000, is kept as it is)

bool read_word(Process& p, uint64_t address, uint32_t* out) {
  uint8_t raw[4];
  if (!p.read_user(address, ByteView(raw, sizeof(raw)))) [[unlikely]] return false;
  ByteReader reader{ConstByteView(raw, sizeof(raw))};
  *out = reader.le32();
  return true;
}

// How many to wake, from a call's argument: an int, and a negative one wakes nobody.
uint32_t wake_count(uint64_t value) { return static_cast<uint32_t>(value) > 0x7FFFFFFFu ? 0 : static_cast<uint32_t>(value); }

uint64_t futex_deadline(Process& p, uint64_t timeout, bool realtime, uint64_t* deadline) {      // (an absolute time on the chosen clock)
  *deadline = ~uint64_t{0};
  if (!timeout) return 0;
  uint64_t seconds = 0, nanos = 0;
  if (!p.read_user_u64(timeout, &seconds) || !p.read_user_u64(timeout + 8, &nanos)) [[unlikely]] return error(kEfault);
  if (int64_t(seconds) < 0 || nanos >= 1000000000u) [[unlikely]] return error(kEinval);
  const uint64_t now = p.host().monotonic_ns();
  const uint64_t max_seconds = (~uint64_t{0} - 999999999u) / 1000000000u;
  const uint64_t ns = seconds > max_seconds ? ~uint64_t{0} : seconds * 1000000000u + nanos;
  const uint64_t clock_now = realtime ? p.host().realtime_ns() : now;
  *deadline = ns <= clock_now ? now : (ns - clock_now > ~uint64_t{0} - now ? ~uint64_t{0} : now + (ns - clock_now));
  return 0;
}

uint64_t futex_lock_pi(Process& p, uint64_t address, bool try_only, uint64_t deadline) {
  IProcessRuntime* runtime = p.runtime();
  const uint32_t self = uint32_t(current_tid(p)) & kFutexTidMask;
  for (;;) {
    uint32_t seen = 0;
    if (!p.compare_exchange_user32(address, 0, self, &seen)) [[unlikely]] return error(kEfault);
    if (seen == 0) return 0;
    const uint32_t owner = seen & kFutexTidMask;
    if (owner == self) [[unlikely]] return error(kEdeadlk);
    if (owner == 0) {      // (no owner, only the waiters bit, or the owner died: it is ours, the bits kept)
      uint32_t again = 0;
      if (!p.compare_exchange_user32(address, seen, self | (seen & kFutexWaiters), &again)) [[unlikely]] return error(kEfault);
      if (again == seen) return 0;
      continue;
    }
    if (try_only) return error(kEagain);
    if (!runtime) [[unlikely]] return error(kEnosys);
    if (!(seen & kFutexWaiters)) {      // (the owner must come to the kernel to unlock now)
      uint32_t again = 0;
      if (!p.compare_exchange_user32(address, seen, seen | kFutexWaiters, &again)) [[unlikely]] return error(kEfault);
      if (again != seen) continue;
    }
    Process::LinuxThreadState::Waiter* w = nullptr;
    for (Process::LinuxThreadState::Waiter& candidate : p.linux_threads().waiters)
      if (!candidate.used) { w = &candidate; break; }
    if (!w) [[unlikely]] return error(kEnomem);
    w->used = true;
    w->woken = false;
    w->address = address;
    w->bitset = ~0u;
    uint64_t result = 0;
    while (!w->woken) {
      if (runtime->interrupted() || p.exited()) { result = error(kEintr); break; }
      uint64_t left = ~uint64_t{0};
      if (deadline != ~uint64_t{0}) {
        const uint64_t now = p.host().monotonic_ns();
        if (now >= deadline) { result = error(kEtimedout); break; }
        left = deadline - now;
      }
      runtime->wait(p.wait_slice(left));
    }
    w->used = false;
    if (result) return result;
  }
}

uint64_t futex_unlock_pi(Process& p, uint64_t address) {
  const uint32_t self = uint32_t(current_tid(p)) & kFutexTidMask;
  uint32_t waiting = 0;
  for (const Process::LinuxThreadState::Waiter& w : p.linux_threads().waiters)
    if (w.used && !w.woken && w.address == address) ++waiting;
  for (;;) {
    uint8_t raw[4];
    if (!p.read_user(address, ByteView(raw, 4))) [[unlikely]] return error(kEfault);
    const uint32_t seen = uint32_t{raw[0]} | (uint32_t{raw[1]} << 8) | (uint32_t{raw[2]} << 16) | (uint32_t{raw[3]} << 24);
    if ((seen & kFutexTidMask) != self) [[unlikely]] return error(kEperm);
    uint32_t again = 0;
    if (!p.compare_exchange_user32(address, seen, waiting > 1 ? kFutexWaiters : 0, &again)) [[unlikely]] return error(kEfault);
    if (again == seen) break;
  }
  if (waiting) futex_wake(p, address, 1, ~0u);      // (it takes the lock itself, or waits again if another thread was quicker)
  return 0;
}

}  // namespace

uint64_t futex_wake(Process& p, uint64_t address, uint64_t count, uint32_t bitset) {
  uint64_t woken = 0;
  for (Process::LinuxThreadState::Waiter& w : p.linux_threads().waiters) {
    if (woken >= count) break;
    if (w.used && !w.woken && w.address == address && (w.bitset & bitset) != 0) {
      w.woken = true;
      ++woken;
    }
  }
  if (woken && p.runtime()) p.runtime()->notify();
  return woken;
}

uint64_t sys_clone(Process& p, UserArch arch, const uint64_t* a) {
  IProcessRuntime* runtime = p.runtime();
  const uint64_t flags = a[0], stack = a[1], parent_tid = a[2];
  // x86-64: clone(flags, stack, parent_tid, child_tid, tls); the generic table (AArch64, RISC-V): clone(flags, stack, parent_tid, tls, child_tid)
  // x86-64 and LoongArch take (flags, stack, parent_tid, child_tid, tls); AArch64 and RISC-V swap the last two.
  const bool tls_last = arch == UserArch::X86_64 || arch == UserArch::LoongArch64;
  const uint64_t child_tid = tls_last ? a[3] : a[4];
  const uint64_t tls = tls_last ? a[4] : a[3];
  if (!(flags & kCloneThread)) {
    // Not a thread: a process (fork, vfork, what posix_spawn calls). With CLONE_VM the child would run in the parent's memory, and with CLONE_VFORK the parent
    // would wait until it has exec'd; here it is a copy that runs beside its parent (LinuxProcess.hpp). The low byte is the signal the parent would get at the
    // child's end (SIGCHLD), which nothing delivers. Anything that would share more than that (the descriptors, the handlers) or make a namespace is refused.
    constexpr uint64_t kCloneVfork = 0x4000;
    constexpr uint64_t kForkAllowed = 0xFF | kCloneVm | kCloneVfork | kCloneSettls | kCloneParentSettid | kCloneChildCleartid | kCloneChildSettid;
    if (flags & ~kForkAllowed) [[unlikely]] return error(kEinval);
    ForkOptions options;
    options.stack = stack;
    options.set_tls = (flags & kCloneSettls) != 0;
    options.tls = tls;
    options.parent_tid_at = (flags & kCloneParentSettid) ? parent_tid : 0;
    options.set_child_tid = (flags & kCloneChildSettid) ? child_tid : 0;
    options.clear_child_tid = (flags & kCloneChildCleartid) ? child_tid : 0;
    return sys_fork(p, options);
  }
  if (!runtime || !runtime->supports_linux_threads()) [[unlikely]] return error(kEnosys);
  if ((flags & 0xFF) != 0) [[unlikely]] return error(kEinval);      // (an exit signal belongs to a process)
  if ((flags & kCloneRequired) != kCloneRequired || (flags & ~(kCloneAllowed | 0xFF)) != 0) [[unlikely]] return error(kEnosys);
  Process::LinuxThreadState& state = p.linux_threads();
  if (state.clone.pending) return error(kEagain);
  Process::LinuxThreadState::Thread* slot = nullptr;
  for (Process::LinuxThreadState::Thread& t : state.threads)
    if (!t.used) { slot = &t; break; }
  if (!slot) return error(kEagain);
  const uint64_t tid = p.next_thread_id() & 0x7FFFFFFFu;
  if (flags & kCloneParentSettid) {
    if (!p.write_user_u32(parent_tid, uint32_t(tid))) [[unlikely]] return error(kEfault);
  }
  if (flags & kCloneChildSettid) {
    if (!p.write_user_u32(child_tid, uint32_t(tid))) [[unlikely]] return error(kEfault);
  }
  slot->used = true;
  slot->tid = tid;
  inherit_thread_mask(p, tid);      // (a new thread blocks what the thread that made it blocks)
  slot->clear_child_tid = (flags & kCloneChildCleartid) ? child_tid : 0;
  state.clone.pending = true;
  state.clone.tid = tid;
  state.clone.stack = stack;
  state.clone.set_tls = (flags & kCloneSettls) != 0;
  state.clone.tls = tls;
  return tid;
}

uint64_t sys_clone3(Process& p, UserArch arch, uint64_t arguments, uint64_t size) {
  // struct clone_args: flags, pidfd, child_tid, parent_tid, exit_signal, stack, stack_size, tls (the first version, 64 bytes), then set_tid,
  // set_tid_size, cgroup. Only what a thread library asks for: no pidfd, no exit signal (that is fork), no set_tid and no cgroup.
  constexpr uint64_t kVersion0 = 64, kLargest = 88;
  if (size < kVersion0 || size > 4096) [[unlikely]] return error(kEinval);
  uint8_t raw[kLargest] = {};
  if (!p.read_user(arguments, ByteView(raw, size < kLargest ? size : kLargest))) [[unlikely]] return error(kEfault);
  auto word = [&](uint32_t index) {
    uint64_t v = 0;
    for (uint32_t i = 0; i < 8; ++i) v |= uint64_t(raw[index * 8 + i]) << (8 * i);
    return v;
  };
  const uint64_t flags = word(0), pidfd = word(1), child_tid = word(2), parent_tid = word(3), exit_signal = word(4), stack = word(5), stack_size = word(6), tls = word(7);
  (void)pidfd;      // (only read with CLONE_PIDFD, which is not supported; glibc fills it in anyway)
  if (exit_signal > 64 || (flags & 0xFF) || (flags & 0x1000u)) [[unlikely]] return error(kEinval);      // (0x1000: CLONE_PIDFD)
  if (exit_signal != 0 && (flags & kCloneThread)) [[unlikely]] return error(kEinval);      // (an exit signal belongs to a process: without CLONE_THREAD this is a fork)
  if (size >= kLargest && (word(8) != 0 || word(9) != 0 || word(10) != 0)) [[unlikely]] return error(kEinval);
  if (size > kLargest) {      // (a newer structure: what this does not know must be zero)
    uint8_t rest[64];
    for (uint64_t at = kLargest; at < size; at += sizeof(rest)) {
      const uint64_t n = size - at < sizeof(rest) ? size - at : sizeof(rest);
      if (!p.read_user(arguments + at, ByteView(rest, n))) [[unlikely]] return error(kEfault);
      for (uint64_t i = 0; i < n; ++i) if (rest[i]) [[unlikely]] return error(kE2big);
    }
  }
  if ((stack == 0) != (stack_size == 0) || (stack && stack_size > ~uint64_t{0} - stack)) [[unlikely]] return error(kEinval);
  const uint64_t top = stack ? stack + stack_size : 0;      // (clone3 names the lowest address and the size; the thread starts at the top)
  const bool tls_last = arch == UserArch::X86_64 || arch == UserArch::LoongArch64;
  const uint64_t a[5] = {flags | exit_signal, top, parent_tid, tls_last ? child_tid : tls, tls_last ? tls : child_tid};
  return sys_clone(p, arch, a);
}

uint64_t sys_set_tid_address(Process& p, uint64_t address) {
  const uint64_t tid = current_tid(p);
  if (Process::LinuxThreadState::Thread* t = find_thread(p, tid)) t->clear_child_tid = address;
  return tid;
}

uint64_t sys_gettid(Process& p) { return current_tid(p); }

uint64_t sys_thread_exit(Process& p, uint32_t code) {
  const uint64_t tid = current_tid(p);
  if (Process::LinuxThreadState::Thread* t = find_thread(p, tid)) {
    const uint64_t clear = t->clear_child_tid;
    t->used = false;
    t->clear_child_tid = 0;
    if (clear && p.write_user_u32(clear, 0)) futex_wake(p, clear, 1, ~0u);      // pthread_join waits on this word
  }
  thread_gone(p, tid);      // (its signal mask and the like)
  uint32_t live = 0;
  for (const Process::LinuxThreadState::Thread& t : p.linux_threads().threads) live += t.used ? 1 : 0;
  if (live == 0 || !p.runtime()) p.terminate(code);
  else p.request_thread_exit(code);
  return 0;
}

uint64_t sys_futex(Process& p, uint64_t address, uint64_t op, uint64_t value, uint64_t timeout_or_count, uint64_t address2, uint64_t value3) {
  const uint32_t command = static_cast<uint32_t>(op & ~uint64_t{128 | 256});
  const bool realtime = (op & 256) != 0;
  IProcessRuntime* runtime = p.runtime();
  switch (command) {
    case 1:      // FUTEX_WAKE
      return futex_wake(p, address, static_cast<uint32_t>(value) > 0x7FFFFFFFu ? 0 : static_cast<uint32_t>(value), ~0u);
    case 10:     // FUTEX_WAKE_BITSET
      if (static_cast<uint32_t>(value3) == 0) [[unlikely]] return error(kEinval);
      return futex_wake(p, address, static_cast<uint32_t>(value) > 0x7FFFFFFFu ? 0 : static_cast<uint32_t>(value), static_cast<uint32_t>(value3));
    case 3: case 4: {      // FUTEX_REQUEUE, FUTEX_CMP_REQUEUE: wake `value`, move up to `timeout_or_count` more to address2
      uint8_t raw[4];
      if (command == 4) {
        if (!p.read_user(address, ByteView(raw, 4))) [[unlikely]] return error(kEfault);
        const uint32_t current = uint32_t{raw[0]} | (uint32_t{raw[1]} << 8) | (uint32_t{raw[2]} << 16) | (uint32_t{raw[3]} << 24);
        if (current != static_cast<uint32_t>(value3)) return error(kEagain);
      }
      uint64_t woken = futex_wake(p, address, static_cast<uint32_t>(value) > 0x7FFFFFFFu ? 0 : static_cast<uint32_t>(value), ~0u);
      uint64_t moved = 0;
      const uint64_t limit = static_cast<uint32_t>(timeout_or_count) > 0x7FFFFFFFu ? 0 : static_cast<uint32_t>(timeout_or_count);
      for (Process::LinuxThreadState::Waiter& w : p.linux_threads().waiters) {
        if (moved >= limit) break;
        if (w.used && !w.woken && w.address == address) { w.address = address2; ++moved; }
      }
      return woken + moved;
    }
    case 5: {      // FUTEX_WAKE_OP: changes the word at address2, wakes `value` at address and, if the old word compares as asked, `timeout_or_count` at address2
      uint32_t old_word = 0;
      if (!read_word(p, address2, &old_word)) [[unlikely]] return error(kEfault);
      const uint32_t encoded = static_cast<uint32_t>(value3);
      const uint32_t operation = (encoded >> 28) & 7, comparison = (encoded >> 24) & 0xF;
      int32_t operand = static_cast<int32_t>((encoded >> 12) & 0xFFF) << 20 >> 20;
      const int32_t compared = static_cast<int32_t>(encoded & 0xFFF) << 20 >> 20;
      if (encoded & 0x80000000u) {      // FUTEX_OP_OPARG_SHIFT: the operand is a bit number
        if (operand < 0 || operand > 31) [[unlikely]] return error(kEinval);
        operand = static_cast<int32_t>(uint32_t{1} << operand);
      }
      uint32_t new_word;
      switch (operation) {
        case 0: new_word = static_cast<uint32_t>(operand); break;
        case 1: new_word = old_word + static_cast<uint32_t>(operand); break;
        case 2: new_word = old_word | static_cast<uint32_t>(operand); break;
        case 3: new_word = old_word & ~static_cast<uint32_t>(operand); break;
        case 4: new_word = old_word ^ static_cast<uint32_t>(operand); break;
        default: return error(kEnosys);
      }
      const int32_t old_signed = static_cast<int32_t>(old_word);
      bool second;
      switch (comparison) {
        case 0: second = old_signed == compared; break;
        case 1: second = old_signed != compared; break;
        case 2: second = old_signed < compared; break;
        case 3: second = old_signed <= compared; break;
        case 4: second = old_signed > compared; break;
        case 5: second = old_signed >= compared; break;
        default: return error(kEnosys);
      }
      uint8_t raw[4];
      ByteWriter writer{ByteView(raw, sizeof(raw))};
      writer.le32(new_word);
      if (!p.write_user(address2, ConstByteView(raw, sizeof(raw)))) [[unlikely]] return error(kEfault);
      uint64_t woken = futex_wake(p, address, wake_count(value), ~0u);
      if (second) woken += futex_wake(p, address2, wake_count(timeout_or_count), ~0u);
      return woken;
    }
    case 0: case 9: {      // FUTEX_WAIT, FUTEX_WAIT_BITSET
      if (!runtime) [[unlikely]] return error(kEnosys);
      const uint32_t bitset = command == 9 ? static_cast<uint32_t>(value3) : ~0u;
      if (bitset == 0) [[unlikely]] return error(kEinval);
      uint8_t raw[4];
      if (!p.read_user(address, ByteView(raw, 4))) [[unlikely]] return error(kEfault);
      const uint32_t current = uint32_t{raw[0]} | (uint32_t{raw[1]} << 8) | (uint32_t{raw[2]} << 16) | (uint32_t{raw[3]} << 24);
      if (current != static_cast<uint32_t>(value)) return error(kEagain);
      uint64_t deadline = ~uint64_t{0};
      if (timeout_or_count) {
        uint64_t seconds = 0, nanos = 0;
        if (!p.read_user_u64(timeout_or_count, &seconds) || !p.read_user_u64(timeout_or_count + 8, &nanos)) [[unlikely]] return error(kEfault);
        if (int64_t(seconds) < 0 || nanos >= 1000000000u) [[unlikely]] return error(kEinval);
        const uint64_t now = p.host().monotonic_ns();
        const uint64_t max_seconds = (~uint64_t{0} - 999999999u) / 1000000000u;
        const uint64_t ns = seconds > max_seconds ? ~uint64_t{0} : seconds * 1000000000u + nanos;
        if (command == 9) {      // an absolute time on the chosen clock
          const uint64_t clock_now = realtime ? p.host().realtime_ns() : now;
          deadline = ns <= clock_now ? now : (ns - clock_now > ~uint64_t{0} - now ? ~uint64_t{0} : now + (ns - clock_now));
        } else {
          deadline = ns > ~uint64_t{0} - now ? ~uint64_t{0} : now + ns;
        }
      }
      Process::LinuxThreadState::Waiter* w = nullptr;
      for (Process::LinuxThreadState::Waiter& candidate : p.linux_threads().waiters)
        if (!candidate.used) { w = &candidate; break; }
      if (!w) [[unlikely]] return error(kEnomem);
      w->used = true;
      w->woken = false;
      w->address = address;
      w->bitset = bitset;
      uint64_t result = 0;
      while (!w->woken) {
        if (runtime->interrupted() || p.exited() || p.signal_interrupts()) { result = error(kEintr); break; }
        uint64_t left = ~uint64_t{0};
        if (deadline != ~uint64_t{0}) {
          const uint64_t now = p.host().monotonic_ns();
          if (now >= deadline) { result = error(kEtimedout); break; }
          left = deadline - now;
        }
        runtime->wait(p.wait_slice(left));
      }
      w->used = false;
      return result;
    }
    case 6: case 13: case 8: {      // FUTEX_LOCK_PI (a CLOCK_REALTIME deadline), FUTEX_LOCK_PI2 (monotonic unless FUTEX_CLOCK_REALTIME), FUTEX_TRYLOCK_PI
      if (address & 3) [[unlikely]] return error(kEinval);
      uint64_t deadline = ~uint64_t{0};
      if (command != 8)
        if (const uint64_t r = futex_deadline(p, timeout_or_count, command == 6 || realtime, &deadline); r) return r;
      return futex_lock_pi(p, address, command == 8, deadline);
    }
    case 7:      // FUTEX_UNLOCK_PI
      if (address & 3) [[unlikely]] return error(kEinval);
      return futex_unlock_pi(p, address);
    default:
      return error(kEnosys);
  }
}

// --- the newer futex calls: futex_waitv (what Wine and Proton wait for several objects with), futex_wake, futex_wait, futex_requeue ----------------------
// Each futex has flags of its own: the size of the word (only 32 bits exist, FUTEX2_SIZE_U32) and "private" (which is all there is here).

namespace {

constexpr uint32_t kFutex2SizeMask = 3, kFutex2Size32 = 2, kFutex2Private = 128;

bool futex2_flags_ok(uint64_t flags) { return (flags & kFutex2SizeMask) == kFutex2Size32 && (flags & ~uint64_t{kFutex2SizeMask | kFutex2Private}) == 0; }

// struct futex_waitv { val (8), uaddr (8), flags (4), reserved (4) }
struct WaitvEntry { uint64_t value = 0, address = 0; };
uint64_t read_waitv(Process& p, uint64_t at, WaitvEntry* out) {
  uint8_t raw[24];
  if (!p.read_user(at, ByteView(raw, sizeof(raw)))) [[unlikely]] return error(kEfault);
  ByteReader reader{ConstByteView(raw, sizeof(raw))};
  out->value = reader.le64();
  out->address = reader.le64();
  const uint32_t flags = reader.le32(), reserved = reader.le32();
  if (!futex2_flags_ok(flags) || reserved != 0 || (out->value >> 32) != 0 || (out->address & 3) != 0) [[unlikely]] return error(kEinval);
  return 0;
}

// Waits until one of `count` words is woken (each must still hold its value when the wait begins): the index of one that was, or an error.
uint64_t wait_on_words(Process& p, const WaitvEntry* entries, uint32_t count, uint32_t bitset, uint64_t deadline) {
  IProcessRuntime* runtime = p.runtime();
  if (!runtime) [[unlikely]] return error(kEnosys);
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t current = 0;
    if (!read_word(p, entries[i].address, &current)) [[unlikely]] return error(kEfault);
    if (current != static_cast<uint32_t>(entries[i].value)) return error(kEagain);
  }
  // The waiters this thread takes are marked with its id (in `owner`) so that it finds and gives back exactly its own.
  Process::LinuxThreadState& threads = p.linux_threads();
  const uint64_t self = current_tid(p);
  uint32_t taken = 0;
  for (Process::LinuxThreadState::Waiter& w : threads.waiters) {
    if (taken == count) break;
    if (w.used) continue;
    w.used = true;
    w.woken = false;
    w.address = entries[taken].address;
    w.bitset = bitset;
    w.owner = self;
    w.index = taken;
    ++taken;
  }
  auto give_back = [&]() {
    for (Process::LinuxThreadState::Waiter& w : threads.waiters)
      if (w.used && w.owner == self) w = Process::LinuxThreadState::Waiter();
  };
  if (taken != count) [[unlikely]] {
    give_back();
    return error(kEnomem);
  }
  uint64_t result = 0;
  for (;;) {
    bool woken = false;
    for (const Process::LinuxThreadState::Waiter& w : threads.waiters)
      if (w.used && w.owner == self && w.woken) { woken = true; result = w.index; }
    if (woken) break;
    if (runtime->interrupted() || p.exited() || p.signal_interrupts()) { result = error(kEintr); break; }
    uint64_t left = ~uint64_t{0};
    if (deadline != ~uint64_t{0}) {
      const uint64_t now = p.host().monotonic_ns();
      if (now >= deadline) { result = error(kEtimedout); break; }
      left = deadline - now;
    }
    runtime->wait(p.wait_slice(left));
  }
  give_back();
  return result;
}

}  // namespace

// futex_waitv(struct futex_waitv* waiters, count, flags, struct timespec* timeout, clock): the timeout is a time on the clock (CLOCK_REALTIME or MONOTONIC).
uint64_t sys_futex_waitv(Process& p, uint64_t waiters, uint64_t count, uint64_t flags, uint64_t timeout, uint64_t clock) {
  constexpr uint32_t kMost = 128;
  if (flags != 0 || count == 0 || count > kMost || (timeout != 0 && clock > 1)) [[unlikely]] return error(kEinval);
  WaitvEntry entries[kMost];
  for (uint32_t i = 0; i < count; ++i)
    if (const uint64_t r = read_waitv(p, waiters + uint64_t{i} * 24, &entries[i]); r != 0) return r;
  uint64_t deadline = ~uint64_t{0};
  if (const uint64_t r = futex_deadline(p, timeout, clock == 0, &deadline); r != 0) return r;
  return wait_on_words(p, entries, static_cast<uint32_t>(count), ~0u, deadline);
}

// futex_wake(address, mask, count, flags)
uint64_t sys_futex2_wake(Process& p, uint64_t address, uint64_t mask, uint64_t count, uint64_t flags) {
  if (!futex2_flags_ok(flags) || static_cast<uint32_t>(mask) == 0 || (mask >> 32) != 0 || (address & 3) != 0 || static_cast<int32_t>(count) < 0) [[unlikely]] return error(kEinval);
  return futex_wake(p, address, static_cast<uint32_t>(count), static_cast<uint32_t>(mask));
}

// futex_wait(address, value, mask, flags, struct timespec* timeout, clock)
uint64_t sys_futex2_wait(Process& p, uint64_t address, uint64_t value, uint64_t mask, uint64_t flags, uint64_t timeout, uint64_t clock) {
  if (!futex2_flags_ok(flags) || static_cast<uint32_t>(mask) == 0 || (mask >> 32) != 0 || (value >> 32) != 0 || (address & 3) != 0 || (timeout != 0 && clock > 1)) [[unlikely]] return error(kEinval);
  uint64_t deadline = ~uint64_t{0};
  if (const uint64_t r = futex_deadline(p, timeout, clock == 0, &deadline); r != 0) return r;
  WaitvEntry entry;
  entry.value = value;
  entry.address = address;
  const uint64_t r = wait_on_words(p, &entry, 1, static_cast<uint32_t>(mask), deadline);
  return static_cast<int64_t>(r) < 0 ? r : 0;
}

// futex_requeue(struct futex_waitv waiters[2], flags, wake, requeue): if the first word still holds its value, wakes `wake` of its waiters and moves up
// to `requeue` more to the second word.
uint64_t sys_futex2_requeue(Process& p, uint64_t waiters, uint64_t flags, uint64_t wake, uint64_t requeue) {
  if (flags != 0 || static_cast<int32_t>(wake) < 0 || static_cast<int32_t>(requeue) < 0) [[unlikely]] return error(kEinval);
  WaitvEntry from, to;
  if (const uint64_t r = read_waitv(p, waiters, &from); r != 0) return r;
  if (const uint64_t r = read_waitv(p, waiters + 24, &to); r != 0) return r;
  uint32_t current = 0;
  if (!read_word(p, from.address, &current)) [[unlikely]] return error(kEfault);
  if (current != static_cast<uint32_t>(from.value)) return error(kEagain);
  const uint64_t woken = futex_wake(p, from.address, static_cast<uint32_t>(wake), ~0u);
  uint64_t moved = 0;
  for (Process::LinuxThreadState::Waiter& w : p.linux_threads().waiters) {
    if (moved >= static_cast<uint32_t>(requeue)) break;
    if (w.used && !w.woken && w.address == from.address) { w.address = to.address; ++moved; }
  }
  return woken + moved;
}

uint64_t sys_sched_getaffinity(Process& p, uint64_t size, uint64_t mask_address) {
  if (size < 8 || (size & 7) != 0) [[unlikely]] return error(kEinval);
  const uint32_t cpus = p.runtime() ? p.runtime()->processor_count() : 1;
  const uint64_t mask = cpus >= 64 ? ~uint64_t{0} : (uint64_t{1} << cpus) - 1;
  uint8_t zeros[128] = {};
  const uint64_t n = size < sizeof(zeros) ? size : sizeof(zeros);
  for (uint32_t i = 0; i < 8; ++i) zeros[i] = uint8_t(mask >> (8 * i));
  if (!p.write_user(mask_address, ConstByteView(zeros, n))) [[unlikely]] return error(kEfault);
  return n;
}

}  // namespace linuxabi
}  // namespace process
