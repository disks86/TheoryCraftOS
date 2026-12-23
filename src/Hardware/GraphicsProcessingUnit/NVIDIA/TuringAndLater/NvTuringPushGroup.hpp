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

// The unit's push-buffer builders append a whole group of methods or nothing. NvTuringPushGroup remembers where the group started
// and rewinds MemoryAndFifo's writer when any write of the group failed, so a caller never submits half a group.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

class NvTuringPushGroup {
 public:
  explicit NvTuringPushGroup(nv_memfifo::NvMemFifoPushWriter& push) : push_(push), start_(push.size()) {}
  NvTuringPushGroup(const NvTuringPushGroup&) = delete;
  NvTuringPushGroup& operator=(const NvTuringPushGroup&) = delete;

  // True when every write succeeded; otherwise the writer is put back to where the group started (and its failed state cleared).
  [[nodiscard]] bool finish(bool ok) {
    if (ok && !push_.failed()) return true;
    (void)push_.rewind(start_);
    return false;
  }

 private:
  nv_memfifo::NvMemFifoPushWriter& push_;
  uint64_t start_;
};

// Consecutive methods with one incrementing header.
template <uint64_t N>
[[nodiscard]] inline bool nv_turing_push_run(nv_memfifo::NvMemFifoPushWriter& push, uint32_t subc, uint32_t method,
                                             const uint32_t (&data)[N]) {
  return push.increasing(subc, method, ArrayView<const uint32_t>(data));
}

}  // namespace hardware::nv_turing
