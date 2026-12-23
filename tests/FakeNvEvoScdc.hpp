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

// Host tests only: an HDMI sink's SCDC (I2C address 0x54) as a hardware::II2cBus, for the NvEvo HDMI tests (DisplayEvo.md 12.8.2, 12.18.3).
//
// Model, written from 12.18.3 and the HDMI 2.0 SCDC layout (drm_scdc.h) by the same agent as the driver, so not an independent reading:
// - 256 byte registers; a write message is the offset then data with auto-increment; a read continues at the last offset written.
// - 0x10 (update flags 0) is write-one-to-clear.
// - 0x40 bit 6 (FLT_READY) is `flt_ready` (after `ready_after_polls` reads of 0x40).
// - FRL: writing 0x31 with a non-zero FRL_Rate r starts the script of rate r (`requests[r]`, each entry the 0x41 | 0x42 << 8 word):
//   the first entry is posted at once (FLT_UPDATE set, 0x41/0x42 loaded); when the source clears FLT_UPDATE after reading the requests,
//   the next entry is posted on the next read of 0x10. When the posted entry was all-zero on the rate's lanes (training done; lane 3 is
//   not used at rates 1 and 2) the next read of 0x10 instead
//   shows FRL_START (if `send_frl_start`). An exhausted script posts nothing more (the source times out). Writing 0x31 = 0 stops it.
// - `fail` makes every transfer fail (no sink, a broken bus).
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"

namespace drivertest {

class FakeNvEvoScdc final : public hardware::II2cBus {
 public:
  explicit FakeNvEvoScdc(EventLog* log = nullptr) : log_(log) { regs[0x01] = 1; }

  uint8_t regs[256] = {};
  bool fail = false;
  bool flt_ready = true;
  uint32_t ready_after_polls = 0;
  bool send_frl_start = true;
  std::map<uint8_t, std::vector<uint16_t>> requests;   // rate -> lane request words
  std::vector<std::pair<uint8_t, uint8_t>> writes;     // every register written (offset, value)
  uint32_t rate_writes = 0;                            // writes of 0x31 with a non-zero rate

  bool transfer(ArrayView<Message> messages) override {
    if (fail) return false;
    for (Message& m : messages) {
      if (m.address != 0x54) return false;
      if (!m.read) {
        if (m.data.empty()) continue;
        offset_ = m.data[0];
        for (uint64_t k = 1; k < m.data.size(); ++k) write_reg(offset_++, m.data[k]);
      } else {
        for (uint64_t k = 0; k < m.data.size(); ++k) m.data[k] = read_reg(offset_++);
      }
    }
    return true;
  }

  std::vector<uint8_t> writes_to(uint8_t offset) const {
    std::vector<uint8_t> out;
    for (const auto& w : writes)
      if (w.first == offset) out.push_back(w.second);
    return out;
  }

 private:
  void write_reg(uint8_t offset, uint8_t value) {
    writes.push_back({offset, value});
    if (log_) log_->add("scdc w " + hex(offset) + " " + hex(value));
    if (offset == 0x10) {
      if ((value & 0x20) && (regs[0x10] & 0x20) && requests_read_) posted_consumed_ = true;
      regs[0x10] = static_cast<uint8_t>(regs[0x10] & ~value);
      return;
    }
    regs[offset] = value;
    if (offset == 0x31) {
      script_.clear();
      at_ = 0;
      posted_consumed_ = false;
      requests_read_ = false;
      last_done_ = false;
      const uint8_t rate = value & 0x0f;
      rate_ = rate;
      if (rate != 0) {
        ++rate_writes;
        auto it = requests.find(rate);
        if (it != requests.end()) script_ = it->second;
        post_next();
      }
    }
  }

  uint8_t read_reg(uint8_t offset) {
    if (offset == 0x40) {
      if (polls_ < ready_after_polls) {
        ++polls_;
        return static_cast<uint8_t>(regs[0x40] & ~0x40);
      }
      return static_cast<uint8_t>(flt_ready ? regs[0x40] | 0x40 : regs[0x40] & ~0x40);
    }
    if (offset == 0x10 && posted_consumed_) {
      posted_consumed_ = false;
      requests_read_ = false;
      if (last_done_) {
        if (send_frl_start) regs[0x10] |= 0x10;
      } else {
        post_next();
      }
    }
    if (offset == 0x41 || offset == 0x42) requests_read_ = true;
    return regs[offset];
  }

  void post_next() {
    if (at_ >= script_.size()) return;
    const uint16_t r = script_[at_++];
    regs[0x41] = static_cast<uint8_t>(r & 0xff);
    regs[0x42] = static_cast<uint8_t>(r >> 8);
    regs[0x10] |= 0x20;
    last_done_ = (r & (rate_ <= 2 ? 0x0fffu : 0xffffu)) == 0;   // lane 3 does not count at the 3-lane rates
  }

  EventLog* log_;
  uint8_t offset_ = 0, rate_ = 0;
  uint32_t polls_ = 0;
  std::vector<uint16_t> script_;
  uint64_t at_ = 0;
  bool posted_consumed_ = false, requests_read_ = false, last_done_ = false;
};

}  // namespace drivertest
