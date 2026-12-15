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

// Reading a server's answer in a way that can be interrupted.
#pragma once
#include "Stream/IStream.hpp"

namespace database {

// How often a wait for the server looks up to see whether the statement is to be cancelled.
constexpr uint32_t kCancelPollMs = 100;

// Fills `buffer` like stream::read_exactly(), waiting at most `timeout_ms` for each piece, and calls `on_wait()` every kCancelPollMs while nothing
// arrives: the driver sends its cancel request from there (on the thread that is reading, so the stream is never used by two). When on_wait() returns
// false the wait ends with Cancelled. Sets the stream's read timeout.
template <class OnWait>
[[nodiscard]] stream::StreamStatus read_exactly_polling(stream::IStream& in, ByteView buffer, uint32_t timeout_ms, OnWait&& on_wait) {
  uint64_t done = 0;
  uint32_t waited = 0;
  in.set_read_timeout(kCancelPollMs);
  while (done < buffer.size()) {
    uint64_t got = 0;
    const stream::StreamStatus s = in.read(buffer.subview(done), &got);
    if (s == stream::StreamStatus::TimedOut) {
      if (!on_wait()) return stream::StreamStatus::Cancelled;
      waited = waited < stream::kInfiniteTimeout - kCancelPollMs ? waited + kCancelPollMs : waited;
      if (timeout_ms != stream::kInfiniteTimeout && waited >= timeout_ms) return stream::StreamStatus::TimedOut;
      continue;
    }
    if (s != stream::StreamStatus::Ok) [[unlikely]] return s;
    if (got == 0) return stream::StreamStatus::EndOfStream;
    done += got;
    waited = 0;
  }
  return stream::StreamStatus::Ok;
}

}  // namespace database
