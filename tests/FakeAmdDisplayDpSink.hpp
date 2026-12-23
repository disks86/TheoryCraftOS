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

// A DisplayPort sink's DPCD for the AMD display unit's tests: plain byte storage at any address, a log of every AUX write, hooks that
// run on a write (to model the sink reacting to a training pattern or a payload table) and before a read (to change status over time),
// and a switch that makes every transaction fail (a sink that went away).
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"

namespace amd_display_test {

class FakeDpSink final : public hardware::IDpcdAux {
 public:
  struct Write {
    uint32_t address;
    std::vector<uint8_t> data;
  };

  bool dpcd_read(uint32_t address, ByteView out) override {
    ++reads_;
    if (fail_) return false;
    if (before_read) before_read(address, out.size());
    for (size_t i = 0; i < out.size(); ++i) out[i] = get(address + uint32_t(i));
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (fail_) return false;
    Write w{address, {}};
    for (size_t i = 0; i < data.size(); ++i) {
      w.data.push_back(data[i]);
      bytes_[address + uint32_t(i)] = data[i];
    }
    writes_.push_back(w);
    if (on_write) on_write(address, w.data);
    return true;
  }

  uint8_t get(uint32_t address) const {
    const auto it = bytes_.find(address);
    return it == bytes_.end() ? 0 : it->second;
  }
  void set(uint32_t address, uint8_t value) { bytes_[address] = value; }
  void set_failing(bool fail) { fail_ = fail; }
  const std::vector<Write>& writes() const { return writes_; }
  // The writes to one address, in order.
  std::vector<std::vector<uint8_t>> writes_to(uint32_t address) const {
    std::vector<std::vector<uint8_t>> out;
    for (const Write& w : writes_)
      if (w.address == address) out.push_back(w.data);
    return out;
  }
  uint32_t reads() const { return reads_; }
  void clear_log() { writes_.clear(); reads_ = 0; }

  std::function<void(uint32_t address, const std::vector<uint8_t>& data)> on_write;
  std::function<void(uint32_t address, size_t size)> before_read;

 private:
  std::map<uint32_t, uint8_t> bytes_;
  std::vector<Write> writes_;
  uint32_t reads_ = 0;
  bool fail_ = false;
};

}  // namespace amd_display_test
