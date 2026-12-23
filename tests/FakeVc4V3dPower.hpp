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

// Host test models of what powers V3D on a Raspberry Pi (docs/Hardware/Broadcom/VideoCoreIV.md sections 8 and 15): the PM block's PM_GRAFX register
// (POWOK follows POWUP, MRDONE follows MEMREP, every write must carry the password), the ASB bridge controls (ACK follows REQ_STOP), and a pretend
// firmware that answers property messages in place (SET/GET_DOMAIN_STATE, SET_CLOCK_STATE, the clock rates). Every step goes into one ordered log.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dRegisters.hpp"
#include "RegisterModel.hpp"

namespace vc4v3dtest {

using namespace hardware;
using namespace hardware::vc4_v3d;

class PmModel {
 public:
  drivertest::RegisterModel pm{"pm", 0x114};
  drivertest::RegisterModel asb{"asb", 0x24};
  std::vector<std::string>* log;
  bool power_good_works = true;   // POWOK follows POWUP
  uint32_t power_good_from_step = 0;   // POWOK only comes at this inrush step or later
  bool repair_works = true;
  bool master_acks = true, slave_acks = true;
  uint32_t bad_password_writes = 0;
  std::function<void()> changed;   // after every PM_GRAFX or bridge write (a board recomputes the block's power from it)

  explicit PmModel(std::vector<std::string>* shared_log) : log(shared_log) {
    pm.define(reg::kPmGrafx).on_write([this](uint64_t v) { grafx_written(static_cast<uint32_t>(v)); });
    asb.define(reg::kAsbBridgeId).reset_value(reg::kAsbBridgeIdValue).read_only();
    asb.define(reg::kAsbV3dMasterCtrl).on_write([this](uint64_t v) { bridge_written(reg::kAsbV3dMasterCtrl, static_cast<uint32_t>(v), master_acks, "master"); });
    asb.define(reg::kAsbV3dSlaveCtrl).on_write([this](uint64_t v) { bridge_written(reg::kAsbV3dSlaveCtrl, static_cast<uint32_t>(v), slave_acks, "slave"); });
  }
  uint32_t grafx() const { return static_cast<uint32_t>(pm.peek(reg::kPmGrafx)) & 0x00ffffff; }

 private:
  void grafx_written(uint32_t v) {
    if ((v & 0xff000000) != reg::kPmPassword) ++bad_password_writes;
    uint32_t value = v & 0x00ffffff;
    const uint32_t step = reg::kPmGrafx_Inrush.take(value);
    value &= ~(reg::kPmGrafx_Powok.mask() | reg::kPmGrafx_Mrdone.mask());
    if ((value & reg::kPmGrafx_Powup.mask()) && power_good_works && step >= power_good_from_step) value |= reg::kPmGrafx_Powok.mask();
    if ((value & reg::kPmGrafx_Memrep.mask()) && repair_works) value |= reg::kPmGrafx_Mrdone.mask();
    pm.poke(reg::kPmGrafx, value);
    char line[64];
    snprintf(line, sizeof(line), "grafx %06x", static_cast<unsigned>(v & 0x00ffffff));
    log->push_back(line);
    if (changed) changed();
  }
  void bridge_written(uint32_t offset, uint32_t v, bool acks, const char* name) {
    if ((v & 0xff000000) != reg::kPmPassword) ++bad_password_writes;
    uint32_t value = v & 0x00ffffff;
    const bool stop = (value & reg::kAsbRequestStop) != 0;
    // A working bridge acknowledges what was asked (ACK = REQ_STOP); a stuck one keeps the ACK it had.
    const uint32_t old_ack = static_cast<uint32_t>(asb.peek(offset)) & reg::kAsbAcknowledge;
    value &= ~reg::kAsbAcknowledge;
    value |= acks ? (stop ? reg::kAsbAcknowledge : 0u) : old_ack;
    asb.poke(offset, value);
    log->push_back(std::string(name) + (stop ? " stop" : " go"));
    if (changed) changed();
  }
};

// A firmware that answers the property message in place, as the real one does.
class FirmwareModel final : public IVcMailboxPort, public IVcMessageMemory {
 public:
  static constexpr uint32_t kBus = 0xc0001000;
  std::vector<std::string>* log;
  bool domain_interface = true;   // false: an old firmware that leaves GET_DOMAIN_STATE's answer as it was
  bool refuse_domain = false;     // SET_DOMAIN_STATE answers the old state
  bool clock_missing = false;     // SET_CLOCK_STATE answers "does not exist"
  bool refuse_all = false;        // the whole message fails
  bool wrong_clock_id = false;
  uint32_t fail_clock_after = ~0u;   // SET_CLOCK_STATE calls before the clock stops answering
  uint32_t clock_calls = 0;
  uint32_t domain_state[32] = {};
  uint32_t clock_on = 0;
  uint32_t rate = 250000000;
  uint32_t probes = 0;

  explicit FirmwareModel(std::vector<std::string>* shared_log) : log(shared_log) {}
  ArrayView<uint32_t> words() override { return words_; }
  uint32_t bus_address() const override { return kBus; }
  bool send(uint32_t channel, uint32_t value) override {
    if (channel != kVcMailboxPropertyChannel || value != kBus) return false;
    answer();
    pending_ = true;
    return true;
  }
  bool receive(uint32_t channel, uint32_t* value) override {
    if (!pending_ || channel != kVcMailboxPropertyChannel) return false;
    pending_ = false;
    *value = kBus;
    return true;
  }

 private:
  void answer() {
    if (refuse_all) {
      words_[1] = 0x80000001;
      return;
    }
    words_[1] = 0x80000000;
    uint32_t at = 2;
    while (at + 3 <= 64 && words_[at] != 0) {
      const uint32_t id = words_[at], bytes = words_[at + 1];
      uint32_t* v = &words_[at + 3];
      uint32_t used = 8;
      char line[64];
      if (id == Vc4V3dFirmware::kTagGetDomainState) {
        ++probes;
        if (domain_interface) v[1] = v[0] < 32 ? domain_state[v[0]] : 0;
        snprintf(line, sizeof(line), "fw get-domain %u", static_cast<unsigned>(v[0]));
      } else if (id == Vc4V3dFirmware::kTagSetDomainState) {
        if (!refuse_domain && v[0] < 32) domain_state[v[0]] = v[1];
        if (refuse_domain) v[1] = !v[1];
        snprintf(line, sizeof(line), "fw domain %u %u", static_cast<unsigned>(v[0]), static_cast<unsigned>(v[1]));
      } else if (id == vc_tag::kSetClockState) {
        const bool works = clock_calls++ < fail_clock_after;
        snprintf(line, sizeof(line), "fw clock %u %u", static_cast<unsigned>(v[0]), static_cast<unsigned>(v[1] & 1));
        if (clock_missing) v[1] = 2;
        else if (!works) v[1] = (v[1] & 1) ^ 1;
        else if (v[0] == vc_clock::kV3d) clock_on = v[1] & 1;
        if (wrong_clock_id) v[0] = vc_clock::kArm;
      } else if (id == vc_tag::kGetClockRate || id == vc_tag::kGetMaxClockRate || id == vc_tag::kGetMinClockRate) {
        v[1] = id == vc_tag::kGetClockRate ? rate : id == vc_tag::kGetMaxClockRate ? 300000000 : 250000000;
        if (wrong_clock_id) v[0] = vc_clock::kArm;
        snprintf(line, sizeof(line), "fw get-rate %u", static_cast<unsigned>(v[0]));
      } else if (id == vc_tag::kSetClockRate) {
        rate = v[1];
        if (wrong_clock_id) v[0] = vc_clock::kArm;
        snprintf(line, sizeof(line), "fw set-rate %u", static_cast<unsigned>(v[1]));
      } else {
        used = 0;
        snprintf(line, sizeof(line), "fw ? %08x", static_cast<unsigned>(id));
      }
      log->push_back(line);
      words_[at + 2] = 0x80000000 | used;
      at += 3 + bytes / 4;
    }
  }
  uint32_t words_[64] = {};
  bool pending_ = false;
};

}  // namespace vc4v3dtest
