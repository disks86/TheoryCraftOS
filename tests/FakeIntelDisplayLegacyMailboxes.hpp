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

// Models of the three mailboxes of the Intel legacy display (DisplayLegacy.md section 6), written on a RegisterModel of the MMIO BAR:
//   - IOSF (6.2): VLV_IOSF_DOORBELL_REQ/DATA/ADDR. A doorbell write with bit 0 performs the access on a store of unit registers
//     (port, address) and keeps the busy bit set for `iosf_busy_reads` reads.
//   - SBI (6.3): SBI_ADDR/DATA/CTL_STAT, with the failure response (bits 2:1 = 1) on request.
//   - Pcode (6.4): GEN6_PCODE_MAILBOX/DATA, with a completion code and per-command replies.
// Each can be held busy (before a request) or made to never complete, and every request is logged with what it carried.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <utility>
#include <vector>
#include "RegisterModel.hpp"

namespace intel_display_legacy_test {

class FakeMailboxes {
 public:
  static constexpr uint32_t kIosfDoorbell = 0x182100, kIosfData = 0x182104, kIosfAddress = 0x182108;
  static constexpr uint32_t kSbiAddress = 0xC6000, kSbiData = 0xC6004, kSbiControl = 0xC6008;
  static constexpr uint32_t kPcodeMailbox = 0x138124, kPcodeData0 = 0x138128, kPcodeData1 = 0x13812C;

  struct IosfRequest {
    uint8_t port, opcode, byte_enables;
    uint32_t address, data;
  };
  struct SbiRequest {
    bool mphy;
    uint8_t opcode;
    uint16_t offset;
    uint32_t data;
  };
  struct PcodeRequest {
    uint8_t command;
    uint32_t data0, data1;
  };

  explicit FakeMailboxes(drivertest::RegisterModel& mmio) : mmio_(mmio) {
    mmio_.define(kIosfDoorbell).on_write([this](uint64_t v) { iosf_doorbell(static_cast<uint32_t>(v)); }).on_read([this](uint64_t v) {
      return busy_value(v, iosf_busy_left_, iosf_held_, iosf_stuck_, 1u);
    });
    mmio_.define(kSbiControl).on_write([this](uint64_t v) { sbi_request(static_cast<uint32_t>(v)); }).on_read([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      const bool busy = sbi_held_ || sbi_stuck_active_ || sbi_busy_left_ > 0;
      if (sbi_busy_left_ > 0) --sbi_busy_left_;
      uint64_t value = (v & ~uint64_t{0x7}) | sbi_response_;
      return busy ? value | 1 : value;
    });
    mmio_.define(kPcodeMailbox).on_write([this](uint64_t v) { pcode_request(static_cast<uint32_t>(v)); }).on_read([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      const bool busy = pcode_held_ || pcode_stuck_active_ || pcode_busy_left_ > 0;
      if (pcode_busy_left_ > 0) --pcode_busy_left_;
      return busy ? v | 0x80000000u : v & ~uint64_t{0x80000000u};
    });
  }

  // --- IOSF
  void set_iosf(uint8_t port, uint32_t address, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    iosf_units_[{port, address}] = value;
  }
  uint32_t iosf(uint8_t port, uint32_t address) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = iosf_units_.find({port, address});
    return found == iosf_units_.end() ? 0 : found->second;
  }
  void hold_iosf_busy(bool held) {
    std::lock_guard<std::mutex> guard(mutex_);
    iosf_held_ = held;
  }
  void iosf_never_completes(bool stuck) {
    std::lock_guard<std::mutex> guard(mutex_);
    iosf_stuck_ = stuck;
  }
  void set_iosf_busy_reads(uint32_t reads) {
    std::lock_guard<std::mutex> guard(mutex_);
    iosf_busy_reads_ = reads;
  }
  // Called after every IOSF write the model stores (unlocked: it may call set_iosf), to model units whose status follows a request.
  void on_iosf_write(std::function<void(uint8_t port, uint32_t address, uint32_t value)> hook) {
    std::lock_guard<std::mutex> guard(mutex_);
    iosf_write_hook_ = std::move(hook);
  }
  std::vector<IosfRequest> iosf_requests() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return iosf_log_;
  }

  // --- SBI
  void set_sbi(bool mphy, uint16_t offset, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    sbi_units_[{mphy, offset}] = value;
  }
  uint32_t sbi(bool mphy, uint16_t offset) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = sbi_units_.find({mphy, offset});
    return found == sbi_units_.end() ? 0 : found->second;
  }
  void hold_sbi_busy(bool held) {
    std::lock_guard<std::mutex> guard(mutex_);
    sbi_held_ = held;
  }
  void sbi_never_completes(bool stuck) {
    std::lock_guard<std::mutex> guard(mutex_);
    sbi_stuck_ = stuck;
  }
  void sbi_fails(bool fail) {
    std::lock_guard<std::mutex> guard(mutex_);
    sbi_fail_ = fail;
  }
  std::vector<SbiRequest> sbi_requests() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return sbi_log_;
  }

  // --- Pcode
  void set_pcode_reply(uint8_t command, uint32_t data0) {
    std::lock_guard<std::mutex> guard(mutex_);
    pcode_replies_[command] = data0;
  }
  void set_pcode_error(uint8_t error) {
    std::lock_guard<std::mutex> guard(mutex_);
    pcode_error_ = error;
  }
  void hold_pcode_busy(bool held) {
    std::lock_guard<std::mutex> guard(mutex_);
    pcode_held_ = held;
  }
  void pcode_never_completes(bool stuck) {
    std::lock_guard<std::mutex> guard(mutex_);
    pcode_stuck_ = stuck;
  }
  std::vector<PcodeRequest> pcode_requests() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return pcode_log_;
  }

 private:
  uint64_t busy_value(uint64_t v, uint32_t& left, bool held, bool stuck, uint64_t bit) {
    std::lock_guard<std::mutex> guard(mutex_);
    const bool busy = held || (stuck && iosf_pending_) || left > 0;
    if (left > 0) --left;
    if (!busy) iosf_pending_ = false;
    return busy ? v | bit : v & ~bit;
  }

  void iosf_doorbell(uint32_t v) {
    if ((v & 1) == 0) return;
    const uint32_t address = static_cast<uint32_t>(mmio_.peek(kIosfAddress));
    const uint32_t data = static_cast<uint32_t>(mmio_.peek(kIosfData));
    const IosfRequest request{static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>((v >> 4) & 0xF), address, data};
    uint32_t reply = 0;
    bool read = false;
    std::function<void(uint8_t, uint32_t, uint32_t)> hook;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      iosf_log_.push_back(request);
      iosf_pending_ = true;
      iosf_busy_left_ = iosf_busy_reads_;
      if (iosf_stuck_) return;
      read = request.opcode == 0x00 || request.opcode == 0x06;
      if (read) {
        const auto found = iosf_units_.find({request.port, address});
        reply = found == iosf_units_.end() ? 0 : found->second;
      } else {
        iosf_units_[{request.port, address}] = data;
        hook = iosf_write_hook_;
      }
    }
    if (read) mmio_.poke(kIosfData, reply);
    if (hook) hook(request.port, address, data);
  }

  void sbi_request(uint32_t v) {
    if ((v & 1) == 0) return;
    const uint16_t offset = static_cast<uint16_t>(mmio_.peek(kSbiAddress) >> 16);
    const uint32_t data = static_cast<uint32_t>(mmio_.peek(kSbiData));
    const SbiRequest request{(v & (1u << 16)) != 0, static_cast<uint8_t>(v >> 8), offset, data};
    uint32_t reply = 0;
    bool read = false;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      sbi_log_.push_back(request);
      sbi_busy_left_ = 2;
      sbi_stuck_active_ = sbi_stuck_;
      sbi_response_ = sbi_fail_ ? 0x2 : 0x0;
      if (sbi_stuck_ || sbi_fail_) return;
      read = (request.opcode & 1) == 0;
      if (read) {
        const auto found = sbi_units_.find({request.mphy, offset});
        reply = found == sbi_units_.end() ? 0 : found->second;
      } else {
        sbi_units_[{request.mphy, offset}] = data;
      }
    }
    if (read) mmio_.poke(kSbiData, reply);
  }

  void pcode_request(uint32_t v) {
    if ((v & 0x80000000u) == 0) return;
    const PcodeRequest request{static_cast<uint8_t>(v & 0xFF), static_cast<uint32_t>(mmio_.peek(kPcodeData0)),
                               static_cast<uint32_t>(mmio_.peek(kPcodeData1))};
    bool reply = false, stuck = false;
    uint32_t data0 = 0;
    uint8_t error = 0;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      pcode_log_.push_back(request);
      pcode_busy_left_ = 2;
      pcode_stuck_active_ = pcode_stuck_;
      stuck = pcode_stuck_;
      error = pcode_error_;
      const auto found = pcode_replies_.find(request.command);
      if (found != pcode_replies_.end()) reply = true, data0 = found->second;
    }
    if (stuck) return;
    if (reply) mmio_.poke(kPcodeData0, data0);
    mmio_.poke(kPcodeMailbox, (v & 0xFFFFFF00u) | error);
  }

  drivertest::RegisterModel& mmio_;
  mutable std::mutex mutex_;
  std::map<std::pair<uint8_t, uint32_t>, uint32_t> iosf_units_;
  std::vector<IosfRequest> iosf_log_;
  std::function<void(uint8_t, uint32_t, uint32_t)> iosf_write_hook_;
  uint32_t iosf_busy_reads_ = 2, iosf_busy_left_ = 0;
  bool iosf_held_ = false, iosf_stuck_ = false, iosf_pending_ = false;
  std::map<std::pair<bool, uint16_t>, uint32_t> sbi_units_;
  std::vector<SbiRequest> sbi_log_;
  uint32_t sbi_busy_left_ = 0, sbi_response_ = 0;
  bool sbi_held_ = false, sbi_stuck_ = false, sbi_stuck_active_ = false, sbi_fail_ = false;
  std::map<uint8_t, uint32_t> pcode_replies_;
  std::vector<PcodeRequest> pcode_log_;
  uint32_t pcode_busy_left_ = 0;
  uint8_t pcode_error_ = 0;
  bool pcode_held_ = false, pcode_stuck_ = false, pcode_stuck_active_ = false;
};

}  // namespace intel_display_legacy_test
