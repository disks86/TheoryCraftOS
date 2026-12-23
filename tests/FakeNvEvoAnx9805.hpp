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

// Host tests only: an Analogix ANX9805 on an I2C bus (DisplayEvo.md 12.14.6), as a hardware::II2cBus, for NvEvoAnx9805Test.
//
// Model, written from 12.14.6 by the same agent as the driver (not an independent reading):
// - Three blocks of 256 byte registers at the link type's main, DDC and AUX addresses; a register write is [reg, value], a read is a
//   write of [reg] then a one-byte read. Every register access is logged ("main w 0x7 0x10", "aux r 0xe9 0x1").
// - DDC: writing 1 to 0x43 starts a read of `0x44` bytes of the EDID at segment 0x41, offset 0x42 (address 0x40 must be 0xa0); 0x46 bit 4
//   stays set for `ddc_busy_polls` reads before each byte; each read of 0x47 returns the next byte. The read only works after the
//   block was reset (main 0x07 bit 4 set then cleared) and 0x43 was set to 5.
// - AUX: writing 1 to 0xe9 runs the request in 0xe5 to 0xe8 against `dpcd` (native, bit 3) or an I2C EDID slave at 0x50 (offset by
//   write, data by read, auto-increment); 0xe9 bit 0 reads set for `aux_busy_polls` reads; `aux_error` sets main 0xf7 bit 0 instead.
//   A write of 1 to main 0xf7 clears the flag.
// - Training: writing 1 to 0xa8 keeps bit 0 for `train_busy_polls` reads (forever with `train_hang`), then 0xa8 reads `train_result`.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"

namespace drivertest {

class FakeNvEvoAnx9805 final : public hardware::II2cBus {
 public:
  FakeNvEvoAnx9805(uint8_t main, uint8_t ddc, uint8_t aux) : main_(main), ddc_(ddc), aux_(aux) {}

  uint8_t main_regs[256] = {}, ddc_regs[256] = {}, aux_regs[256] = {};
  std::vector<uint8_t> edid = std::vector<uint8_t>(512, 0);
  std::vector<uint8_t> dpcd = std::vector<uint8_t>(0x1000, 0);
  uint32_t ddc_busy_polls = 2, aux_busy_polls = 2, train_busy_polls = 3;
  bool ddc_hang = false, aux_hang = false, aux_error = false, train_hang = false;
  uint8_t train_result = 0;
  bool fail = false;
  EventLog log;
  // What the AUX block was asked to do: (request byte 0xe5, address).
  std::vector<std::pair<uint8_t, uint32_t>> aux_requests;

  bool transfer(ArrayView<Message> messages) override {
    if (fail) return false;
    for (Message& m : messages) {
      uint8_t* regs = block(m.address);
      if (regs == nullptr) return false;
      if (!m.read) {
        if (m.data.empty()) return false;
        index_ = m.data[0];
        for (uint64_t k = 1; k < m.data.size(); ++k) write_reg(m.address, regs, index_++, m.data[k]);
      } else {
        for (uint64_t k = 0; k < m.data.size(); ++k) m.data[k] = read_reg(m.address, regs, index_++);
      }
    }
    return true;
  }

 private:
  uint8_t* block(uint8_t address) {
    if (address == main_) return main_regs;
    if (address == ddc_) return ddc_regs;
    if (address == aux_) return aux_regs;
    return nullptr;
  }
  std::string name(uint8_t address) const { return address == main_ ? "main" : address == ddc_ ? "ddc" : "aux"; }

  void write_reg(uint8_t address, uint8_t* regs, uint8_t reg, uint8_t value) {
    log.add(name(address) + " w " + hex(reg) + " " + hex(value));
    if (address == main_ && reg == 0x07) {
      if (value & 0x10) ddc_reset_set_ = true;
      if (!(value & 0x10) && ddc_reset_set_) ddc_reset_ = true, ddc_reset_set_ = false;
    }
    if (address == main_ && reg == 0xf7) {
      if (value & 1) regs[0xf7] = 0;
      return;
    }
    regs[reg] = value;
    if (address == ddc_ && reg == 0x43) {
      if (value == 5) ddc_ready_ = ddc_reset_;
      if (value == 1 && ddc_ready_ && ddc_regs[0x40] == 0xa0) {
        ddc_pos_ = ddc_regs[0x41] * 256u + ddc_regs[0x42];
        ddc_left_ = ddc_regs[0x44];
        ddc_wait_ = ddc_busy_polls;
      }
      if (value == 0) ddc_ready_ = false, ddc_reset_ = false, ddc_left_ = 0;
    }
    if (address == aux_ && reg == 0xe9 && (value & 1)) {
      aux_wait_ = aux_hang ? ~0u : aux_busy_polls;
      run_aux();
    }
    if (address == aux_ && reg == 0xa8 && (value & 1)) train_wait_ = train_hang ? ~0u : train_busy_polls;
  }

  uint8_t read_reg(uint8_t address, uint8_t* regs, uint8_t reg) {
    uint8_t v = regs[reg];
    if (address == ddc_ && reg == 0x46) {
      v = static_cast<uint8_t>(v & ~0x10);
      if (ddc_left_ == 0 || ddc_hang || ddc_wait_ > 0) {
        v |= 0x10;
        if (ddc_wait_ > 0) --ddc_wait_;
      }
    } else if (address == ddc_ && reg == 0x47) {
      v = ddc_left_ > 0 && ddc_pos_ < edid.size() ? edid[ddc_pos_] : 0xff;
      if (ddc_left_ > 0) --ddc_left_, ++ddc_pos_, ddc_wait_ = ddc_busy_polls;
    } else if (address == aux_ && reg == 0xe9) {
      v = aux_wait_ > 0 ? 1 : 0;
      if (aux_wait_ > 0 && aux_wait_ != ~0u) --aux_wait_;
    } else if (address == aux_ && reg == 0xa8) {
      if (train_wait_ > 0) {
        if (train_wait_ != ~0u) --train_wait_;
        v = 1;
      } else {
        v = train_result;
      }
    }
    log.add(name(address) + " r " + hex(reg) + " " + hex(v));
    return v;
  }

  void run_aux() {
    const uint8_t req = aux_regs[0xe5];
    const uint32_t addr = aux_regs[0xe6] | aux_regs[0xe7] << 8 | (aux_regs[0xe8] & 0x0fu) << 16;
    aux_requests.push_back({req, addr});
    if (aux_error) {
      main_regs[0xf7] = 1;
      return;
    }
    const uint32_t size = (req >> 4) + 1u;
    const uint8_t type = req & 0x0f;
    const bool read = type & 1;
    if (type & 8) {
      for (uint32_t n = 0; n < size; ++n) {
        if (addr + n >= dpcd.size()) {
          main_regs[0xf7] = 1;
          return;
        }
        if (read) aux_regs[0xf0 + n] = dpcd[addr + n];
        else dpcd[addr + n] = aux_regs[0xf0 + n];
      }
      return;
    }
    // I2C over AUX to an EDID EEPROM at 0x50: a write sets the offset, a read continues from it.
    if (addr != 0x50) {
      main_regs[0xf7] = 1;
      return;
    }
    for (uint32_t n = 0; n < size; ++n) {
      if (read) aux_regs[0xf0 + n] = edid[i2c_offset_++ % edid.size()];
      else i2c_offset_ = aux_regs[0xf0 + n];
    }
  }

  uint8_t main_, ddc_, aux_;
  uint8_t index_ = 0;
  bool ddc_reset_set_ = false, ddc_reset_ = false, ddc_ready_ = false;
  uint32_t ddc_pos_ = 0, ddc_left_ = 0, ddc_wait_ = 0;
  uint32_t aux_wait_ = 0, train_wait_ = 0;
  uint32_t i2c_offset_ = 0;
};

}  // namespace drivertest
