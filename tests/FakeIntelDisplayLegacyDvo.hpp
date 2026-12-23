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

// A DVO chip bus for the host tests (DisplayLegacy.md section 12.13.3): byte-register chips at their addresses, the IVCH's 16-bit VR
// registers, a log of every register write, the bit-banging state each transfer saw, and failure injection.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDvo.hpp"

namespace intel_display_legacy_test {

namespace dl = hardware::intel_display_legacy;

class FakeDvoBus final : public dl::IDvoBus {
 public:
  struct Write {
    uint8_t address;
    uint8_t reg;
    uint16_t value;
  };

  // Byte-register chips by 7-bit address.
  std::map<uint8_t, std::map<uint8_t, uint8_t>> chips;
  // A 16-bit VR chip (the IVCH) by address.
  std::map<uint8_t, std::map<uint8_t, uint16_t>> vr_chips;
  // A chip answers only when this says so (the NS2501 wants the DVO 2x clock); empty: always.
  std::map<uint8_t, std::function<bool()>> alive;
  // Called after every register write (to model a chip reacting).
  std::function<void(uint8_t address, uint8_t reg, uint16_t value)> on_write;

  std::vector<Write> writes;
  uint32_t transfers = 0;
  uint32_t transfers_not_bit_banged = 0;
  uint32_t fail_after = 0xFFFFFFFFu;   // transfers that still succeed
  bool bit_banging = false;
  std::vector<bool> bit_banging_calls;

  bool transfer(ArrayView<hardware::II2cBus::Message> messages) override {
    if (!step()) return false;
    if (messages.size() == 1 && !messages[0].read) {
      const auto& m = messages[0];
      if (!answers(m.address) || m.data.empty()) return false;
      if (vr_chips.count(m.address)) {
        if (m.data.size() != 3) return false;
        const uint16_t value = static_cast<uint16_t>(m.data[1] | m.data[2] << 8);
        vr_chips[m.address][m.data[0]] = value;
        log(m.address, m.data[0], value);
        return true;
      }
      if (m.data.size() != 2) return false;
      chips[m.address][m.data[0]] = m.data[1];
      log(m.address, m.data[0], m.data[1]);
      return true;
    }
    if (messages.size() == 2 && !messages[0].read && messages[1].read && messages[0].data.size() == 1 && messages[1].data.size() == 1) {
      const uint8_t address = messages[0].address;
      if (!answers(address) || vr_chips.count(address) || messages[1].address != address) return false;
      auto& regs = chips[address];
      const auto it = regs.find(messages[0].data[0]);
      messages[1].data[0] = it == regs.end() ? 0 : it->second;
      return true;
    }
    return false;
  }

  bool read_after_register(uint8_t address, uint8_t reg, ByteView out) override {
    if (!step()) return false;
    if (!answers(address) || !vr_chips.count(address) || out.size() != 2) return false;
    auto& regs = vr_chips[address];
    const auto it = regs.find(reg);
    const uint16_t value = it == regs.end() ? 0 : it->second;
    out[0] = static_cast<uint8_t>(value);
    out[1] = static_cast<uint8_t>(value >> 8);
    return true;
  }

  void set_bit_banging(bool on) override {
    bit_banging = on;
    bit_banging_calls.push_back(on);
  }

  // The writes to one chip, in order.
  std::vector<Write> writes_to(uint8_t address) const {
    std::vector<Write> out;
    for (const Write& w : writes)
      if (w.address == address) out.push_back(w);
    return out;
  }
  void clear_log() { writes.clear(); }

 private:
  bool step() {
    ++transfers;
    if (!bit_banging) ++transfers_not_bit_banged;
    if (fail_after == 0) return false;
    if (fail_after != 0xFFFFFFFFu) --fail_after;
    return true;
  }
  bool answers(uint8_t address) {
    if (!chips.count(address) && !vr_chips.count(address)) return false;
    const auto it = alive.find(address);
    return it == alive.end() || !it->second || it->second();
  }
  void log(uint8_t address, uint8_t reg, uint16_t value) {
    writes.push_back({address, reg, value});
    if (on_write) on_write(address, reg, value);
  }
};

}  // namespace intel_display_legacy_test
