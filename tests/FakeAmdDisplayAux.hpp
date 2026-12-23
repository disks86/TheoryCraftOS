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

// A DisplayPort sink behind one AUX engine of a RegisterModel (DisplayCore.md 12.14 as the engine's registers show it): the header and
// data bytes written through AUX_SW_DATA, GO, SW_DONE with the reply byte count and the error bits, the reply read back through
// AUX_SW_DATA, the arbitration grant and the AUX reset handshake. The sink has 1 MiB of DPCD and an EDID EEPROM (0x50, with the segment
// pointer at 0x30) for I2C over AUX. Forced outcomes (defers, NACKs, timeouts, invalid replies, a gone sink, short replies, partial I2C
// writes) are queued per transaction.
#pragma once
#include <stdint.h>
#include <deque>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdDisplayAux {
 public:
  enum class Force : uint8_t { Defer, Nack, I2cDefer, I2cNack, Timeout, Invalid, Disconnect, Short, I2cPartial, Silent };
  struct Forced {
    Force kind;
    uint32_t value = 0;   // Short: data bytes returned; I2cPartial: M
  };
  struct Seen {
    uint8_t command;
    uint32_t address;
    uint32_t length;      // 0 for an address-only transaction
    std::vector<uint8_t> data;
  };

  FakeAmdDisplayAux(RegisterModel& mmio, hardware::amd_display::AmdDisplayRegisterMap& map, uint32_t aux) : mmio_(mmio), map_(map), aux_(aux) {
    using Fd = hardware::amd_display::AmdDisplayField;
    using R = hardware::amd_display::AmdDisplayReg;
    dpcd_.assign(0x100000, 0);
    edid_.assign(256, 0);
    mmio.define(at(R::AuxSwData)).on_write([this](uint64_t v) { on_data(uint32_t(v)); }).on_read([this](uint64_t v) { return read_data(v); });
    mmio.define(at(R::AuxSwControl)).on_write([this](uint64_t v) {
      if (map_.field(Fd::AuxSwControl_AuxSwGo).take(uint32_t(v))) go(map_.field(Fd::AuxSwControl_AuxSwWrBytes).take(uint32_t(v)));
    });
    mmio.define(at(R::AuxInterruptControl)).on_write([this](uint64_t v) {
      if (map_.field(Fd::AuxInterruptControl_AuxSwDoneAck).take(uint32_t(v))) set(Fd::AuxSwStatus_AuxSwDone, 0);
    });
    mmio.define(at(R::AuxArbControl)).on_write([this](uint64_t v) {
      const bool request = map_.field(Fd::AuxArbControl_AuxSwUseAuxRegReq).take(uint32_t(v)) != 0;
      set(Fd::AuxArbControl_AuxRegRwCntlStatus, request ? (dmcu_owns ? 2u : 1u) : 0u);
    });
    mmio.define(at(R::AuxControl)).on_write([this](uint64_t v) {
      if (map_.has_field(Fd::AuxControl_AuxResetDone)) set(Fd::AuxControl_AuxResetDone, map_.field(Fd::AuxControl_AuxReset).take(uint32_t(v)));
    });
  }

  std::vector<uint8_t> dpcd_;
  std::vector<uint8_t> edid_;
  std::deque<Forced> forced;
  std::vector<Seen> seen;
  bool dmcu_owns = false;
  uint32_t protocol_errors = 0;   // WR_BYTES that did not match the bytes written, data written without a header

 private:
  uint64_t at(hardware::amd_display::AmdDisplayReg reg) const {
    uint64_t offset = 0;
    return map_.offset(reg, aux_, &offset) ? offset : ~uint64_t{0};
  }
  void set(hardware::amd_display::AmdDisplayField f, uint32_t v) {
    uint64_t offset = 0;
    if (!map_.offset(hardware::amd_display::kAmdDisplayFieldRegister[uint32_t(f)], aux_, &offset)) return;
    mmio_.poke_bits(offset, map_.field(f).place(v), map_.field(f).mask());
  }
  void on_data(uint32_t v) {
    using Fd = hardware::amd_display::AmdDisplayField;
    const uint8_t byte = uint8_t(map_.field(Fd::AuxSwData_AuxSwData).take(v));
    const bool index_reset = map_.field(Fd::AuxSwData_AuxSwAutoincrementDisable).take(v) != 0;
    const bool rw = map_.field(Fd::AuxSwData_AuxSwDataRw).take(v) != 0;
    if (index_reset && rw) {
      read_index_ = 0;
    } else if (index_reset) {
      tx_.assign(1, byte);
    } else {
      if (tx_.empty()) ++protocol_errors;
      tx_.push_back(byte);
    }
  }
  uint64_t read_data(uint64_t stored) {
    using Fd = hardware::amd_display::AmdDisplayField;
    const uint8_t byte = read_index_ < reply_.size() ? reply_[read_index_] : 0;
    ++read_index_;
    return (stored & ~uint64_t(map_.field(Fd::AuxSwData_AuxSwData).mask())) | map_.field(Fd::AuxSwData_AuxSwData).place(byte);
  }
  void finish(uint32_t status_bits_field_value_done, std::initializer_list<hardware::amd_display::AmdDisplayField> errors) {
    using Fd = hardware::amd_display::AmdDisplayField;
    uint64_t offset = 0;
    if (!map_.offset(hardware::amd_display::AmdDisplayReg::AuxSwStatus, aux_, &offset)) return;
    uint32_t value = map_.field(Fd::AuxSwStatus_AuxSwDone).place(status_bits_field_value_done) |
                     map_.field(Fd::AuxSwStatus_AuxSwReplyByteCount).place(uint32_t(reply_.size()));
    for (const auto f : errors) value |= map_.field(f).place(1);
    mmio_.poke(offset, value);
  }
  void go(uint32_t wr_bytes) {
    using Fd = hardware::amd_display::AmdDisplayField;
    reply_.clear();
    if (tx_.size() < 3 || tx_.size() != wr_bytes) ++protocol_errors;
    if (tx_.size() < 3) { finish(1, {Fd::AuxSwStatus_AuxSwRxRecvNoDet}); return; }
    Seen s{uint8_t(tx_[0] >> 4), uint32_t(tx_[0] & 0xF) << 16 | uint32_t(tx_[1]) << 8 | tx_[2], 0, {}};
    if (tx_.size() > 3) {
      s.length = uint32_t(tx_[3]) + 1;
      s.data.assign(tx_.begin() + 4, tx_.end());
    }
    seen.push_back(s);
    tx_.clear();
    if (!forced.empty()) {
      const Forced f = forced.front();
      forced.pop_front();
      switch (f.kind) {
        case Force::Defer: reply_ = {0x20}; finish(1, {}); return;
        case Force::Nack: reply_ = {0x10}; finish(1, {}); return;
        case Force::I2cDefer: reply_ = {0x80}; finish(1, {}); return;
        case Force::I2cNack: reply_ = {0x40}; finish(1, {}); return;
        case Force::Timeout: finish(1, {Fd::AuxSwStatus_AuxSwRxTimeout}); return;
        case Force::Invalid: reply_ = {0x00}; finish(1, {Fd::AuxSwStatus_AuxSwRxInvalidStop}); return;
        case Force::Disconnect: finish(1, {Fd::AuxSwStatus_AuxSwHpdDiscon}); return;
        case Force::Silent: return;   // SW_DONE never comes
        case Force::Short: short_reply_ = int32_t(f.value); break;
        case Force::I2cPartial: partial_ = int32_t(f.value); break;
      }
    }
    serve(s);
    finish(1, {});
  }
  void serve(const Seen& s) {
    const bool mot = (s.command & 0x4) != 0;
    switch (s.command) {
      case 0x9: {   // native read
        reply_ = {0x00};
        uint32_t n = short_reply_ >= 0 ? uint32_t(short_reply_) : s.length;
        short_reply_ = -1;
        for (uint32_t i = 0; i < n && s.address + i < dpcd_.size(); ++i) reply_.push_back(dpcd_[s.address + i]);
        return;
      }
      case 0x8:     // native write
        for (uint32_t i = 0; i < s.data.size() && s.address + i < dpcd_.size(); ++i) dpcd_[s.address + i] = s.data[i];
        reply_ = {0x00};
        return;
      default:
        break;
    }
    const uint8_t code = s.command & 0x3;
    if (s.address != 0x50 && s.address != 0x30) { reply_ = {0x40}; return; }   // nobody there: I2C NACK
    if (code == 0x0) {   // I2C write
      uint32_t take = uint32_t(s.data.size());
      if (partial_ >= 0) { take = uint32_t(partial_); pending_write_ = std::vector<uint8_t>(s.data.begin() + take, s.data.end()); }
      for (uint32_t i = 0; i < take; ++i) i2c_byte(s.address, s.data[i]);
      reply_ = {0x00};
      if (partial_ >= 0) reply_.push_back(uint8_t(take));
      partial_ = -1;
      written_ = take;
    } else if (code == 0x2) {   // write status: the rest is taken now
      for (const uint8_t b : pending_write_) i2c_byte(s.address, b);
      written_ += uint32_t(pending_write_.size());
      pending_write_.clear();
      reply_ = {0x00, uint8_t(written_)};
    } else {   // I2C read
      reply_ = {0x00};
      for (uint32_t i = 0; i < s.length; ++i) reply_.push_back(edid_[(segment_ * 256 + offset_++) % edid_.size()]);
    }
    if (!mot) { segment_ = 0; first_write_ = true; }   // the stop
  }
  void i2c_byte(uint32_t address, uint8_t b) {
    if (address == 0x30) { segment_ = b; return; }
    if (first_write_) { offset_ = b; first_write_ = false; return; }
    edid_[offset_++ % edid_.size()] = b;
  }

  RegisterModel& mmio_;
  hardware::amd_display::AmdDisplayRegisterMap& map_;
  uint32_t aux_;
  std::vector<uint8_t> tx_, reply_, pending_write_;
  uint32_t read_index_ = 0, segment_ = 0, offset_ = 0, written_ = 0;
  int32_t short_reply_ = -1, partial_ = -1;
  bool first_write_ = true;
};

}  // namespace drivertest
