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

// A recording AdrenoIr3StateSink for the host tests of the ir3 unit: it keeps every register write (offset, value, mask) and load-state
// packet in order, can refuse every call after a limit (to drive the SinkRefused paths), and answers "what was last written to this
// register".
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Program.hpp"

namespace hardware::adreno_ir3::testing {

class FakeAdrenoIr3StateSink final : public AdrenoIr3StateSink {
 public:
  struct Write {
    uint32_t offset, value, mask;
  };
  struct Packet {
    uint8_t opcode;
    uint32_t size;
    uint32_t first;   // index of the first payload dword in `dwords`
  };
  static constexpr uint32_t kMaxWrites = 256, kMaxPackets = 16, kMaxDwords = 2048;

  bool write_register(uint32_t offset, uint32_t value, uint32_t mask) override {
    if (calls_++ >= limit || write_count >= kMaxWrites) return false;
    writes[write_count++] = {offset, value, mask};
    return true;
  }
  bool load_state(uint8_t opcode, ArrayView<const uint32_t> payload) override {
    if (calls_++ >= limit || packet_count >= kMaxPackets || payload.size() > kMaxDwords - dword_count) return false;
    packets[packet_count++] = {opcode, static_cast<uint32_t>(payload.size()), dword_count};
    for (const uint32_t d : payload) dwords[dword_count++] = d;
    return true;
  }

  // The last write to `offset`; false when there was none.
  bool last(uint32_t offset, Write* out) const {
    for (uint32_t i = write_count; i > 0; --i) {
      if (writes[i - 1].offset == offset) {
        *out = writes[i - 1];
        return true;
      }
    }
    return false;
  }
  uint32_t count_writes(uint32_t offset) const {
    uint32_t n = 0;
    for (uint32_t i = 0; i < write_count; ++i) n += writes[i].offset == offset;
    return n;
  }
  const uint32_t* payload(uint32_t packet) const { return &dwords[packets[packet].first]; }
  // Number of calls made so far (accepted or refused).
  uint32_t calls() const { return calls_; }
  void reset() {
    write_count = packet_count = dword_count = calls_ = 0;
    limit = 0xffffffffu;
  }

  Write writes[kMaxWrites] = {};
  uint32_t write_count = 0;
  Packet packets[kMaxPackets] = {};
  uint32_t packet_count = 0;
  uint32_t dwords[kMaxDwords] = {};
  uint32_t dword_count = 0;
  uint32_t limit = 0xffffffffu;

 private:
  uint32_t calls_ = 0;
};

}  // namespace hardware::adreno_ir3::testing
