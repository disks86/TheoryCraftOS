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

// A made-up native AUX engine of DCE5 (docs/Hardware/AMD/RadeonKmsCore.md 12.12) on a RegisterModel, with a DisplayPort sink behind
// it: a DPCD of 4 KiB and an I2C device at one address (an EDID). The engine collects the bytes written to AUX_SW_DATA, and on GO
// decodes the request (header and payload as the document lays them out), answers it from the sink and sets AUX_SW_STATUS (done and
// the reply byte count) and the reply bytes that reads of AUX_SW_DATA return. It checks the framing the document asks for: the byte
// count written to AUX_SW_CONTROL matches the bytes sent, the first data write has auto-increment disable and index 0, the done
// acknowledge is written before GO. Scripted faults: DEFER answers, a NACK, a hung engine, status error bits, an empty reply.
#pragma once
#include <stdint.h>
#include <mutex>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdRadeonAuxEngine {
 public:
  FakeAmdRadeonAuxEngine(RegisterModel& mmio, uint32_t engine_offset) : mmio_(mmio), off_(engine_offset) {
    dpcd.assign(0x1000, 0);
    for (uint32_t i = 0; i < 256; ++i) edid.push_back(static_cast<uint8_t>(i ^ 0x5a));
    mmio_.define(0x6218 + off_)
        .on_write([this](uint64_t v) { data_write(static_cast<uint32_t>(v)); })
        .on_read([this](uint64_t) { return data_read(); });
    mmio_.define(0x6204 + off_).on_write([this](uint64_t v) { control_write(static_cast<uint32_t>(v)); });
    mmio_.define(0x620c + off_).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      if ((v & 0x2) != 0) acked_ = true;
    });
  }

  // The sink.
  std::vector<uint8_t> dpcd;
  std::vector<uint8_t> edid;
  uint8_t i2c_address = 0x50;
  // Faults.
  uint32_t defers = 0;             // the next requests answered with DEFER (native)
  uint32_t i2c_defers = 0;         // the next I2C requests answered with I2C DEFER
  bool nack = false;               // every request answered with NACK
  bool hang = false;               // done never set
  uint32_t status_bits = 0;        // set in the status with done
  bool empty_reply = false;        // done with a reply byte count of 0
  // What happened.
  uint32_t transactions = 0;
  uint32_t framing_errors = 0;
  std::vector<std::vector<uint8_t>> requests;   // the bytes of each request (header and payload)

 private:
  void data_write(uint32_t v) {
    std::lock_guard<std::mutex> guard(mutex_);
    if ((v & 0x1) != 0) {   // read select: reply bytes from index (bits 20:16)
      read_index_ = (v >> 16) & 0x1f;
      return;
    }
    if ((v & 0x80000000u) != 0) {
      if (((v >> 16) & 0x1f) != 0) ++framing_errors;
      sent_.clear();
    } else if (sent_.empty()) {
      ++framing_errors;   // the first byte needs auto-increment disable and index 0
    }
    sent_.push_back(static_cast<uint8_t>(v >> 8));
  }

  uint64_t data_read() {
    std::lock_guard<std::mutex> guard(mutex_);
    const uint8_t byte = read_index_ < reply_.size() ? reply_[read_index_] : 0;
    ++read_index_;
    return uint64_t{byte} << 8;
  }

  void control_write(uint32_t v) {
    std::lock_guard<std::mutex> guard(mutex_);
    const uint32_t count = (v >> 16) & 0x1f;
    if ((v & 0x1) == 0) return;
    ++transactions;
    if (count != sent_.size() || !acked_) ++framing_errors;
    acked_ = false;
    requests.push_back(sent_);
    if (hang) {
      mmio_.poke(0x6210 + off_, 0);
      return;
    }
    answer();
    uint32_t status = 0x1 | status_bits | static_cast<uint32_t>(empty_reply ? 0 : reply_.size()) << 24;
    mmio_.poke(0x6210 + off_, status);
  }

  void answer() {
    reply_.clear();
    if (sent_.size() < 3) {
      ++framing_errors;
      reply_.push_back(0x10);
      return;
    }
    const uint8_t request = sent_[0] >> 4;
    const uint32_t address = (uint32_t{sent_[0]} & 0xf) << 16 | uint32_t{sent_[1]} << 8 | sent_[2];
    const bool address_only = sent_.size() == 3;
    const uint32_t size = address_only ? 0 : sent_[3] + 1u;
    const bool write = (request & 0x1) == 0;
    const bool native = (request & 0x8) != 0;
    if (!address_only && write && sent_.size() != 4 + size) ++framing_errors;
    if (nack) {
      reply_.push_back(native ? 0x10 : 0x40);
      return;
    }
    if (native && defers > 0) {
      --defers;
      reply_.push_back(0x20);
      return;
    }
    if (!native && i2c_defers > 0) {
      --i2c_defers;
      reply_.push_back(0x80);
      return;
    }
    if (native) {
      reply_.push_back(0x00);
      for (uint32_t i = 0; i < size; ++i) {
        const uint32_t at = address + i;
        if (write) {
          if (at < dpcd.size()) dpcd[at] = sent_[4 + i];
        } else {
          reply_.push_back(at < dpcd.size() ? dpcd[at] : 0);
        }
      }
      return;
    }
    if ((address & 0x7f) != i2c_address) {
      reply_.push_back(0x40);   // I2C NACK
      return;
    }
    reply_.push_back(0x00);
    if (write) {
      if (size > 0) i2c_pointer_ = sent_[4];
    } else {
      for (uint32_t i = 0; i < size; ++i) reply_.push_back(edid[(i2c_pointer_++) & 0xff]);
    }
  }

  RegisterModel& mmio_;
  uint32_t off_;
  std::mutex mutex_;
  std::vector<uint8_t> sent_;
  std::vector<uint8_t> reply_;
  uint32_t read_index_ = 0;
  bool acked_ = false;
  uint32_t i2c_pointer_ = 0;
};

}  // namespace drivertest
