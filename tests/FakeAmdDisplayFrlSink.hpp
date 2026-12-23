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

// An HDMI 2.1 sink's SCDC (I2C address 0x54) for the AMD display unit's FRL tests, and a fake of the FRL PHY (the VBIOS transmitter calls).
//
// The sink keeps the SCDC register file: update flags 0 (0x10) are write-one-to-clear, the rest plain storage. Link training is modelled
// per rate: when the source writes a non-zero FRL_RATE to 0x31, the sink takes that rate's script of lane requests (0x41/0x42 pairs) and
// raises FLT_UPDATE with the first; each time the source clears FLT_UPDATE the next one follows (after `step_delay_us`, measured on the
// test clock). An exhausted script raises nothing more (the source times out). FLT_READY (0x40 bit 6) comes `ready_after_us` after the
// first read of 0x40, and FRL_START after training succeeded (a {0, 0} entry was consumed) when `frl_start` is set. Transfers can be made
// to fail from the n-th one on.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayFrlTraining.hpp"

namespace amd_display_test {

class FakeFrlSink final : public hardware::II2cBus {
 public:
  struct Request {
    uint8_t ltp01, ltp23;
  };
  struct Write {
    uint8_t offset, value;
  };

  explicit FakeFrlSink(drivertest::FakeDriverTime& time) : time_(time) {
    regs_[0x01] = 1;   // sink version 1
  }

  bool transfer(ArrayView<Message> messages) override {
    ++transfers_;
    if (fail_from_ != 0 && transfers_ >= fail_from_) return false;
    if (messages.size() == 0 || messages[0].address != 0x54 || messages[0].read || messages[0].data.size() == 0) return false;
    const uint8_t offset = messages[0].data[0];
    if (messages.size() == 2) {
      if (!messages[1].read || messages[1].data.size() != 1) return false;
      messages[1].data[0] = read(offset);
      return true;
    }
    if (messages.size() != 1 || messages[0].data.size() != 2) return false;
    write(offset, messages[0].data[1]);
    return true;
  }

  // The script for a rate: the lane requests the sink raises one after the other.
  void script(uint8_t rate, std::vector<Request> requests) { scripts_[rate] = std::move(requests); }
  void set(uint8_t offset, uint8_t value) { regs_[offset] = value; }
  uint8_t get(uint8_t offset) const {
    const auto it = regs_.find(offset);
    return it == regs_.end() ? 0 : it->second;
  }
  void fail_from(uint32_t transfer) { fail_from_ = transfer; }
  uint32_t transfers() const { return transfers_; }
  const std::vector<Write>& writes() const { return writes_; }
  std::vector<uint8_t> writes_to(uint8_t offset) const {
    std::vector<uint8_t> out;
    for (const Write& w : writes_)
      if (w.offset == offset) out.push_back(w.value);
    return out;
  }

  uint64_t ready_after_us = 0;
  uint64_t step_delay_us = 0;
  bool frl_start = true;
  bool flt_update_after_training = false;   // raise FLT_UPDATE (lanes 0) instead of FRL_START after training
  uint32_t requests_served = 0;

 private:
  uint8_t read(uint8_t offset) {
    if (offset == 0x40) {
      if (!ready_asked_) {
        ready_asked_ = true;
        ready_at_ = time_.now_us() + ready_after_us;
      }
      if (time_.now_us() >= ready_at_) regs_[0x40] |= 0x40;
    }
    if (offset == 0x10 && pending_ && time_.now_us() >= pending_at_) {
      pending_ = false;
      raise();
    }
    return get(offset);
  }

  void write(uint8_t offset, uint8_t value) {
    writes_.push_back({offset, value});
    if (offset == 0x10) {
      const uint8_t before = get(0x10);
      regs_[0x10] = uint8_t(before & ~value);
      if ((before & value & 0x20) && training_) {   // FLT_UPDATE cleared: the next request
        pending_ = true;
        pending_at_ = time_.now_us() + step_delay_us;
      }
      return;
    }
    regs_[offset] = value;
    if (offset == 0x31) {
      const uint8_t rate = value & 0xF;
      training_ = rate != 0;
      next_ = 0;
      pending_ = false;
      if (training_) raise();
    }
  }

  void raise() {
    const auto it = scripts_.find(uint8_t(get(0x31) & 0xF));
    if (it == scripts_.end() || next_ >= it->second.size()) {
      if (trained_) {
        trained_ = false;
        training_ = false;
        if (flt_update_after_training) regs_[0x10] |= 0x20;
        else if (frl_start) regs_[0x10] |= 0x10;
      }
      return;
    }
    const Request r = it->second[next_++];
    ++requests_served;
    regs_[0x41] = r.ltp01;
    regs_[0x42] = r.ltp23;
    regs_[0x10] |= 0x20;
    trained_ = r.ltp01 == 0 && (r.ltp23 == 0 || (r.ltp23 & 0xF) == 0);
  }

  drivertest::FakeDriverTime& time_;
  std::map<uint8_t, uint8_t> regs_;
  std::map<uint8_t, std::vector<Request>> scripts_;
  std::vector<Write> writes_;
  uint32_t transfers_ = 0, fail_from_ = 0;
  size_t next_ = 0;
  bool training_ = false, trained_ = false, pending_ = false, ready_asked_ = false;
  uint64_t pending_at_ = 0, ready_at_ = 0;
};

class FakeFrlPhy final : public hardware::amd_display::IAmdDisplayFrlPhy {
 public:
  struct Call {
    char kind;   // 'e' enable, 'd' disable, 'f' FFE
    hardware::amd_display::AmdDisplayFrlPhyLink link;
    uint8_t preset;
    uint32_t clock_10khz;
  };
  bool enable(const hardware::amd_display::AmdDisplayFrlPhyLink& link) override {
    calls.push_back({'e', link, 0, 0});
    return !fail_enable;
  }
  bool disable(const hardware::amd_display::AmdDisplayFrlPhyLink& link) override {
    calls.push_back({'d', link, 0, 0});
    return !fail_disable;
  }
  bool set_ffe(const hardware::amd_display::AmdDisplayFrlPhyLink& link, uint8_t preset, uint32_t clock_10khz) override {
    calls.push_back({'f', link, preset, clock_10khz});
    return !fail_ffe;
  }
  std::vector<uint8_t> presets() const {
    std::vector<uint8_t> out;
    for (const Call& c : calls)
      if (c.kind == 'f') out.push_back(c.preset);
    return out;
  }
  std::vector<Call> calls;
  bool fail_enable = false, fail_disable = false, fail_ffe = false;
};

}  // namespace amd_display_test
