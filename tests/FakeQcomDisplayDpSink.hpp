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

// A model of the Qualcomm DP controller's AHB and AUX register regions with a DisplayPort sink behind the AUX channel, written from
// docs/Hardware/Qualcomm/DisplayMdpDpu.md 12.7.1 and 13.4 (not from any driver). What it models:
//  - INTR_STATUS / INTR_STATUS2 / INTR_STATUS4 as status / acknowledge / mask triplets: a status bit stays set until its acknowledge
//    bit (b << 1) is written; mask bits are stored; INTR_STATUS4 is acknowledged by its bits shifted left by one.
//  - The HPD block: HPD_INT_STATUS [31:29] holds the state, [3:0] the pending events until HPD_INT_ACK clears them.
//  - The AUX command FIFO: AUX_DATA words written with WRITE (bit 0 clear) push byte [15:8]; INDEX_WRITE (bit 31) restarts the index.
//    A TRANS_CTRL write with GO decodes the 4-byte header (addr[19:16] | read << 4, addr[15:8], addr[7:0], len - 1), answers from the
//    DPCD array (native) or the I2C devices (0x50 EDID with the offset pointer, 0x30 segment pointer), and raises the interrupt.
//  - The reply FIFO: AUX_DATA = INDEX_WRITE | READ restarts it; the first read is the reply command byte, data byte i reads with
//    index i in [23:16]; past the end of a (possibly short) reply the index no longer matches.
//  - With `native` set, native AUX requests go to that IDpcdAux (a training sink) instead of the local DPCD array; a refused request is
//    a NACK. End-to-end tests join this AUX model to tests/FakeQcomDisplayDpLinkSink.hpp that way.
//  - Scripted misbehaviour per request: NACK, NACK_DEFER, WRONG_ADDR, hardware time-out, I2C NACK / DEFER (with or without DONE), a PHY
//    AUX error, no interrupt at all, or a short reply.
// Assumptions where the document is silent: the reply command byte is 0 (ACK); bytes past the reply read as index 0xff.
#pragma once
#include <stdint.h>
#include <deque>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpController.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeQcomDisplayDpSink {
 public:
  enum class Misbehave : uint8_t { None, Nack, NackDefer, WrongAddr, HwTimeout, I2cNack, I2cDefer, I2cDeferDone, AuxError, NoInterrupt, Short };
  struct Script {
    Misbehave what = Misbehave::None;
    uint32_t short_bytes = 0;   // Short: how many bytes the reply holds
  };
  struct Request {
    bool i2c = false, read = false;
    uint32_t address = 0, length = 0;
    uint32_t trans_ctrl = 0;
    std::vector<uint8_t> data;   // written bytes
  };

  RegisterModel ahb;
  RegisterModel aux;
  std::vector<uint8_t> dpcd = std::vector<uint8_t>(0x100000, 0);
  std::vector<uint8_t> edid;   // whole blocks; empty: no device at 0x50 (I2C NACK)
  std::deque<Script> script;
  std::vector<Request> requests;
  uint8_t segment = 0, offset = 0;
  uint32_t hpd_state = 2;      // HPD_INT_STATUS [31:29]
  uint32_t hpd_events = 0;     // HPD_INT_STATUS [3:0]
  uint32_t status1 = 0, status2 = 0, status4 = 0;
  uint32_t mask1 = 0, mask2 = 0;
  bool phy_cleared_sequence_ok = true;   // every PHY clear was 0x1f, 0x9f, 0
  uint32_t phy_clears = 0;
  hardware::IDpcdAux* native = nullptr;   // where native requests go (null: the `dpcd` array)

  explicit FakeQcomDisplayDpSink(EventLog* log = nullptr) : ahb("ahb", 0x100, log), aux("aux", 0x100, log) {
    namespace r = hardware::qcom_display::dp_reg::dp_controller;
    ahb.define(r::kRegDpHwVersion).reset_value(r::kDpHwVersion12).read_only();
    ahb.define(r::kRegDpIntrStatus).on_read([this](uint64_t) -> uint64_t { return status1 | mask1; }).on_write([this](uint64_t v) {
      mask1 = static_cast<uint32_t>(v) & kMaskBits;
      status1 &= ~((static_cast<uint32_t>(v) >> 1) & kStatusBits);
    });
    ahb.define(r::kRegDpIntrStatus2).on_read([this](uint64_t) -> uint64_t { return status2 | mask2; }).on_write([this](uint64_t v) {
      mask2 = static_cast<uint32_t>(v) & kMaskBits;
      status2 &= ~((static_cast<uint32_t>(v) >> 1) & kStatusBits);
    });
    ahb.define(r::kRegDpIntrStatus4).on_read([this](uint64_t) -> uint64_t { return status4; }).on_write([this](uint64_t v) {
      status4 &= ~(static_cast<uint32_t>(v) >> 1);
    });
    aux.define(r::kRegDpDpHpdIntStatus).on_read([this](uint64_t) -> uint64_t { return (hpd_state << 29) | hpd_events; });
    aux.define(r::kRegDpDpHpdIntAck).on_write([this](uint64_t v) { hpd_events &= ~static_cast<uint32_t>(v); });
    aux.define(r::kRegDpAuxData).on_write([this](uint64_t v) { data_write(static_cast<uint32_t>(v)); }).on_read([this](uint64_t) -> uint64_t {
      return data_read();
    });
    aux.define(r::kRegDpAuxTransCtrl).on_write([this](uint64_t v) {
      if (v & r::kDpAuxTransCtrlGo) go(static_cast<uint32_t>(v));
    });
    aux.define(r::kRegDpPhyAuxInterruptClear).on_write([this](uint64_t v) {
      static constexpr uint32_t kSequence[3] = {0x1f, 0x9f, 0};
      if (v != kSequence[clear_step_]) phy_cleared_sequence_ok = false;
      clear_step_ = (clear_step_ + 1) % 3;
      if (clear_step_ == 0) ++phy_clears;
    });
  }

  void raise_hpd(uint32_t events) { hpd_events |= events; }

 private:
  static constexpr uint32_t kStatusBits = 0x09249249, kMaskBits = kStatusBits << 2;

  void data_write(uint32_t v) {
    namespace r = hardware::qcom_display::dp_reg::dp_controller;
    if (v & r::kDpAuxDataRead) {
      if (v & r::kDpAuxDataIndexWrite) read_index_ = 0;
      return;
    }
    if (v & r::kDpAuxDataIndexWrite) fifo_.clear();
    fifo_.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
  }

  uint32_t data_read() {
    // Word k: k = 0 the command byte, k >= 1 data byte k - 1 with that index.
    const uint32_t k = read_index_++;
    if (k == 0) return 0;
    if (k - 1 >= reply_.size()) return 0xffu << 16;
    return ((k - 1) << 16) | (static_cast<uint32_t>(reply_[k - 1]) << 8);
  }

  void interrupt(uint32_t bits) { status1 |= bits; }

  void go(uint32_t trans) {
    namespace st = hardware::qcom_display::dp_aux_status;
    Request q;
    q.trans_ctrl = trans;
    q.i2c = (trans & 0x100) != 0;
    if (fifo_.size() >= 4) {
      q.read = (fifo_[0] & 0x10) != 0;
      q.address = (static_cast<uint32_t>(fifo_[0] & 0xf) << 16) | (static_cast<uint32_t>(fifo_[1]) << 8) | fifo_[2];
      q.length = fifo_[3] + 1u;
      q.data.assign(fifo_.begin() + 4, fifo_.end());
    }
    requests.push_back(q);
    reply_.clear();
    Script s;
    if (!script.empty()) {
      s = script.front();
      script.pop_front();
    }
    switch (s.what) {
      case Misbehave::NoInterrupt: return;
      case Misbehave::NackDefer: return interrupt(st::kNackDefer | st::kDone);
      case Misbehave::WrongAddr: return interrupt(st::kWrongAddr);
      case Misbehave::HwTimeout: return interrupt(st::kTimeout);
      case Misbehave::I2cNack: return interrupt(st::kI2cNack);
      case Misbehave::I2cDefer: return interrupt(st::kI2cDefer);
      case Misbehave::I2cDeferDone: return interrupt(st::kI2cDefer | st::kDone);
      case Misbehave::AuxError: return interrupt(st::kAuxError);
      case Misbehave::Nack: return interrupt(st::kNackDefer);
      default: break;
    }
    if (!q.i2c && native) {
      if (q.read) {
        reply_.resize(q.length);
        if (!native->dpcd_read(q.address, ByteView(reply_.data(), reply_.size()))) {
          reply_.clear();
          return interrupt(st::kNackDefer);
        }
      } else if (!native->dpcd_write(q.address, ConstByteView(q.data.data(), q.data.size()))) {
        return interrupt(st::kNackDefer);
      }
    } else if (!q.i2c) {
      if (q.read) {
        for (uint32_t i = 0; i < q.length && q.address + i < dpcd.size(); ++i) reply_.push_back(dpcd[q.address + i]);
      } else {
        for (uint32_t i = 0; i < q.data.size() && q.address + i < dpcd.size(); ++i) dpcd[q.address + i] = q.data[i];
      }
    } else if (q.address == 0x30) {
      if (!q.read && !q.data.empty()) segment = q.data[0];
    } else if (q.address == 0x50 && !edid.empty()) {
      if (q.read) {
        for (uint32_t i = 0; i < q.length; ++i) {
          const uint64_t at = uint64_t{segment} * 256 + offset;
          reply_.push_back(at < edid.size() ? edid[at] : 0xff);
          offset = static_cast<uint8_t>(offset + 1);
        }
        segment = 0;   // the segment pointer lasts one read
      } else if (!q.data.empty()) {
        offset = q.data[0];
      }
    } else {
      return interrupt(st::kI2cNack);
    }
    if (s.what == Misbehave::Short && reply_.size() > s.short_bytes) reply_.resize(s.short_bytes);
    interrupt(st::kDone);
  }

  std::vector<uint8_t> fifo_;
  std::vector<uint8_t> reply_;
  uint32_t read_index_ = 0;
  uint32_t clear_step_ = 0;
};

}  // namespace drivertest
