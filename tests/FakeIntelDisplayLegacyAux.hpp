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

// A DisplayPort sink behind one AUX channel of the legacy display, on a RegisterModel: a write to the control register with SEND_BUSY
// takes the request out of the five data registers (byte 0 in bits 31:24), answers it as a DisplayPort sink would (native DPCD reads
// and writes on a 1 MiB DPCD, I2C over AUX to devices at 7-bit addresses with an offset pointer and the MOT rule) and puts the reply
// back with DONE and the reply size. Faults are queued per transaction: a hardware timeout, a receive error, a busy channel that never
// finishes, a forbidden reply size, native or I2C DEFER and NACK replies, and partial I2C writes.
#pragma once
#include <stdint.h>
#include <deque>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "RegisterModel.hpp"

namespace intel_display_legacy_test {

class FakeAuxSink {
 public:
  enum class Fault : uint8_t { None, Timeout, ReceiveError, NeverDone, ZeroSize, NativeDefer, NativeNack, I2cDefer, I2cNack, PartialWrite };

  struct Request {
    uint8_t request;
    uint32_t address;
    std::vector<uint8_t> data;   // the payload of a write
    uint32_t length;             // the length field + 1 (0 for a bare address)
    uint32_t control;            // the control value that started it
  };

  FakeAuxSink(drivertest::RegisterModel& mmio, uint32_t control) : mmio_(mmio), control_(control), dpcd_(0x100000, 0) {
    // DONE, TIME_OUT_ERROR and RECEIVE_ERROR are write-one-to-clear; SEND_BUSY is set by the write and cleared by the "hardware".
    mmio_.define(control_).write_one_to_clear(0x52000000u).on_write([this](uint64_t value) { on_control(static_cast<uint32_t>(value)); });
  }

  void queue(Fault fault, uint32_t times = 1) {
    for (uint32_t i = 0; i < times; ++i) faults_.push_back(fault);
  }
  void clear_faults() { faults_.clear(); }
  // Native AUX reads and writes go to `sink` instead of this model's DPCD (an MST branch model, for example); a refused access is
  // answered with a native NACK. I2C over AUX stays with this model.
  void set_forward(hardware::IDpcdAux* sink) { forward_ = sink; }
  void set_dpcd(uint32_t address, std::initializer_list<uint8_t> bytes) {
    for (uint8_t b : bytes) dpcd_.at(address++) = b;
  }
  uint8_t dpcd(uint32_t address) const { return dpcd_.at(address); }
  // An I2C device: `bytes` read from offset 0 up (the offset pointer is set by a one-byte write).
  void add_i2c(uint8_t address, std::vector<uint8_t> bytes) { i2c_[address] = std::move(bytes); }
  // At most this many bytes per I2C read reply (a sink that answers short).
  void set_short_reads(uint32_t max) { short_reads_ = max; }
  // Ends a NeverDone transaction (SEND_BUSY clear, no status bits).
  void release_busy() {
    stuck_ = false;
    mmio_.poke(control_, mmio_.peek(control_) & ~0x80000000u);
  }
  const std::vector<Request>& requests() const { return requests_; }
  void clear_requests() { requests_.clear(); }
  std::vector<std::vector<uint8_t>> i2c_writes(uint8_t address) const {
    auto it = i2c_writes_.find(address);
    return it == i2c_writes_.end() ? std::vector<std::vector<uint8_t>>{} : it->second;
  }
  bool i2c_open() const { return i2c_open_; }
  uint32_t transactions() const { return transactions_; }

 private:
  void on_control(uint32_t value) {
    if ((value & 0x80000000u) == 0 || stuck_) return;   // a status write-back, or a write while the channel is stuck
    ++transactions_;
    const uint32_t size = (value >> 20) & 0x1Fu;
    std::vector<uint8_t> tx;
    for (uint32_t i = 0; i < size; ++i) {
      const uint32_t word = static_cast<uint32_t>(mmio_.peek(control_ + 4 + (i / 4) * 4));
      tx.push_back(static_cast<uint8_t>(word >> (24 - 8 * (i % 4))));
    }
    const Fault fault = faults_.empty() ? Fault::None : faults_.front();
    if (!faults_.empty()) faults_.pop_front();
    if (fault == Fault::NeverDone) {   // SEND_BUSY stays until release_busy()
      stuck_ = true;
      return;
    }
    const uint32_t base = value & ~(0x80000000u | 0x52000000u | (0x1Fu << 20));
    if (fault == Fault::Timeout) {
      mmio_.poke(control_, base | 0x10000000u | 0x40000000u);
      return;
    }
    if (fault == Fault::ReceiveError) {
      mmio_.poke(control_, base | 0x02000000u | 0x40000000u);
      return;
    }
    if (fault == Fault::ZeroSize) {
      mmio_.poke(control_, base | 0x40000000u);
      return;
    }
    std::vector<uint8_t> reply = answer(tx, value, fault);
    for (uint32_t i = 0; i < reply.size(); i += 4) {
      uint32_t word = 0;
      for (uint32_t j = 0; j < 4 && i + j < reply.size(); ++j) word |= uint32_t{reply[i + j]} << (24 - 8 * j);
      mmio_.poke(control_ + 4 + i, word);
    }
    mmio_.poke(control_, base | 0x40000000u | static_cast<uint32_t>(reply.size()) << 20);
  }

  std::vector<uint8_t> answer(const std::vector<uint8_t>& tx, uint32_t control, Fault fault) {
    Request r;
    r.request = tx.at(0) >> 4;
    r.address = (uint32_t{tx.at(0)} & 0xFu) << 16 | uint32_t{tx.at(1)} << 8 | tx.at(2);
    r.length = tx.size() > 3 ? uint32_t{tx[3]} + 1 : 0;
    r.data.assign(tx.begin() + (tx.size() > 4 ? 4 : tx.size()), tx.end());
    r.control = control;
    requests_.push_back(r);
    if (fault == Fault::NativeDefer) return {0x20};
    if (fault == Fault::NativeNack) return {0x10};
    const bool native = (r.request & 0x8) != 0;
    if (native && forward_ != nullptr) {
      if (r.request == 0x9) {
        std::vector<uint8_t> reply(1u + r.length, 0);
        if (!forward_->dpcd_read(r.address, ByteView(reply.data() + 1, r.length))) return {0x10};
        return reply;
      }
      if (!forward_->dpcd_write(r.address, ConstByteView(r.data.data(), r.data.size()))) return {0x10};
      return {0x00};
    }
    if (native) {
      if (r.request == 0x9) {
        std::vector<uint8_t> reply{0x00};
        for (uint32_t i = 0; i < r.length; ++i) reply.push_back(dpcd_.at(r.address + i));
        return reply;
      }
      for (uint32_t i = 0; i < r.data.size(); ++i) dpcd_.at(r.address + i) = r.data[i];
      return {0x00};
    }
    if (fault == Fault::I2cDefer) return {0x80};
    if (fault == Fault::I2cNack) return {0x40};
    const bool mot = (r.request & 0x4) != 0;
    const uint8_t kind = r.request & 0x3;
    const uint8_t dev = static_cast<uint8_t>(r.address & 0x7F);
    auto device = i2c_.find(dev);
    if (device == i2c_.end()) {
      i2c_open_ = mot;
      return {0x40};   // nobody at this address: I2C NACK
    }
    i2c_open_ = mot;
    if (kind == 0x1) {   // read
      std::vector<uint8_t> reply{0x00};
      uint32_t n = r.length < short_reads_ ? r.length : short_reads_;
      for (uint32_t i = 0; i < n; ++i) {
        const size_t at = offsets_[dev]++;
        reply.push_back(at < device->second.size() ? device->second[at] : 0xFF);
      }
      return reply;
    }
    // write or write status update
    if (kind == 0x2 && pending_partial_ != 0) {
      const uint32_t taken = pending_total_;
      pending_partial_ = 0;
      return {0x00, static_cast<uint8_t>(taken)};
    }
    if (r.data.empty()) return {0x00};
    if (fault == Fault::PartialWrite && r.data.size() > 1) {
      pending_partial_ = 1;
      pending_total_ = static_cast<uint32_t>(r.data.size());
      i2c_writes_[dev].push_back(r.data);
      if (r.data.size() == 1) offsets_[dev] = r.data[0];
      return {0x00, 1};
    }
    i2c_writes_[dev].push_back(r.data);
    if (r.data.size() == 1) offsets_[dev] = r.data[0];
    return {0x00};
  }

  drivertest::RegisterModel& mmio_;
  uint32_t control_;
  std::vector<uint8_t> dpcd_;
  std::deque<Fault> faults_;
  std::map<uint8_t, std::vector<uint8_t>> i2c_;
  std::map<uint8_t, size_t> offsets_;
  std::map<uint8_t, std::vector<std::vector<uint8_t>>> i2c_writes_;
  std::vector<Request> requests_;
  uint32_t short_reads_ = 16;
  uint32_t pending_partial_ = 0;
  uint32_t pending_total_ = 0;
  uint32_t transactions_ = 0;
  bool i2c_open_ = false;
  bool stuck_ = false;
  hardware::IDpcdAux* forward_ = nullptr;
};

}  // namespace intel_display_legacy_test
