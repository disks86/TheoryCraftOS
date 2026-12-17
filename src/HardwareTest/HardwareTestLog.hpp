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

#pragma once
#include <stdint.h>
#include "Kernel/Delay.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware_test {

// The last bytes of the kernel's log, for the threads that carry it off the machine (HardwareTestService). Positions count from the start of the
// log and never wrap. One writer at a time (the console, under its own lock); any number of readers, which take no lock, so a reader that was
// stopped in the middle of a read never blocks the console - a panic's least of all.
template <uint64_t N>
class LogRing {
  static_assert(N >= 2 && (N & (N - 1)) == 0, "the capacity is a power of two");

 public:
  static constexpr uint64_t kCapacity = N;
  constexpr LogRing() = default;

  // Adds one byte, over the oldest one when full. NUL bytes are left out: the connection uses them to say that the machine is alive.
  void put(char c) {
    if (c == '\0') return;
    const uint64_t head = __atomic_load_n(&head_, __ATOMIC_RELAXED);
    // (a reader that sees this byte in place of the one it wanted must also see that the head had moved on: see read())
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&bytes_[head & (N - 1)], static_cast<uint8_t>(c), __ATOMIC_RELAXED);
    __atomic_store_n(&head_, head + 1, __ATOMIC_RELEASE);
  }

  // Where the next byte goes: everything before it was written.
  uint64_t end() const { return __atomic_load_n(&head_, __ATOMIC_ACQUIRE); }

  // Copies what is there from *position on, as much as fits `out`, and returns how much. *position is first moved forward to the oldest byte
  // still kept if the one it names is gone (the caller compares to see that some were lost); it is not moved past what was read.
  uint64_t read(uint64_t* position, ByteView out) const {
    for (;;) {
      const uint64_t head = end();
      const uint64_t from = oldest(head) > *position ? oldest(head) : *position;
      if (from >= head) return 0;
      const uint64_t count = head - from < out.size() ? head - from : out.size();
      for (uint64_t i = 0; i < count; ++i) out[i] = __atomic_load_n(&bytes_[(from + i) & (N - 1)], __ATOMIC_RELAXED);
      __atomic_thread_fence(__ATOMIC_ACQUIRE);
      // Good only if the writer did not come round to these bytes meanwhile.
      if (oldest(__atomic_load_n(&head_, __ATOMIC_RELAXED)) > from) continue;
      *position = from;
      return count;
    }
  }

 private:
  // The first position that is certainly intact with the head there: the byte at `head` may be being written, over head - N.
  static constexpr uint64_t oldest(uint64_t head) { return head >= N ? head - N + 1 : 0; }

  uint64_t head_ = 0;
  uint8_t bytes_[N] = {};
};

// The console's copy (console.cpp writes it once capture is on). A megabyte holds a whole boot, so nothing is lost while the network comes up.
inline constinit LogRing<1ull << 20> g_log;
inline constinit bool g_capturing = false;

// Writes a log into a ring with the time in front of each line: kTimeMark, the milliseconds since the kernel's clock started as 8 hexadecimal
// digits, and a blank. The runner takes it off again (scripts/hil-run.py); the text of the log has no such byte.
inline constexpr char kTimeMark = '\x01';

template <class Ring>
class TimedWriter {
 public:
  constexpr explicit TimedWriter(Ring& ring) : ring_(ring) {}

  // `now_us()` gives the time; it is asked once a line.
  template <class Clock>
  void put(char c, Clock&& now_us) {
    if (c == kTimeMark || c == '\0') return;
    if (line_start_) {
      const uint32_t ms = static_cast<uint32_t>(now_us() / 1000);
      ring_.put(kTimeMark);
      for (int shift = 28; shift >= 0; shift -= 4) ring_.put("0123456789abcdef"[(ms >> shift) & 15]);
      ring_.put(' ');
    }
    ring_.put(c);
    line_start_ = c == '\n';
  }

 private:
  Ring& ring_;
  bool line_start_ = true;
};

inline constinit TimedWriter<decltype(g_log)> g_log_writer(g_log);

inline void capture(char c) {
  if (__atomic_load_n(&g_capturing, __ATOMIC_RELAXED)) g_log_writer.put(c, hardware::uptime_us);
}
inline void start_capture() { __atomic_store_n(&g_capturing, true, __ATOMIC_RELAXED); }

}  // namespace hardware_test
