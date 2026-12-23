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

// Host tests only: the Raspberry Pi PM block as far as V3D uses it (docs/Hardware/Broadcom/VideoCoreVIandVII.md 4 and 15.1,
// docs/Hardware/Broadcom/VideoCoreIV.md 15): PM_GRAFX (0x10c) with the GRAFX power switch, PM_GRAFX_2712 (0x304), the `asb` window's BRDG_ID and
// the `rpivid_asb` window's V3D bridge controls, and the V3D clock as the firmware switches it.
//
// Assumptions of this model:
//   - A PM or ASB write without 0x5a in bits 31:24 is ignored by the hardware and counted in `password_violations`.
//   - GRAFX: POWOK follows POWUP once INRUSH has reached `powok_at_inrush` (never when `powok_never`); MRDONE follows MEMREP unless `mrdone_never`.
//   - ASB: both bridges start stopped (REQ_STOP and ACK set); ACK follows REQ_STOP at once unless the bridge's `*_stuck` switch is set (then ACK keeps its old value).
//   - The V3D clock is a counted on/off switch that logs "clock on" / "clock off"; `refuse` makes set_enabled fail.
#pragma once
#include <stdint.h>
#include <string>
#include "DriverEventLog.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dPower.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeVc6V3dClock final : public hardware::vc6_v3d::IVc6V3dClock {
 public:
  explicit FakeVc6V3dClock(EventLog* log) : log_(log) {}
  hardware::driver::ResourceStatus set_enabled(bool on) override {
    if (refuse) return hardware::driver::ResourceStatus::Failed;
    on_ = on;
    ++switches;
    if (log_) log_->add(on ? "clock on" : "clock off");
    return hardware::driver::ResourceStatus::Ok;
  }
  hardware::driver::ResourceStatus set_rate(uint64_t hertz) override {
    rate_ = hertz;
    return hardware::driver::ResourceStatus::Ok;
  }
  uint64_t rate() override { return rate_; }
  bool on() const { return on_; }
  bool refuse = false;
  int switches = 0;

 private:
  EventLog* log_;
  bool on_ = false;
  uint64_t rate_ = 500'000'000;
};

class FakeVc6V3dPm {
 public:
  static constexpr uint64_t kGrafx = 0x10c, kGrafx2712 = 0x304, kAsbSlave = 0x08, kAsbMaster = 0x0c, kBridgeId = 0x20;
  static constexpr uint32_t kPowup = 1, kPowok = 2, kIspow = 4, kMemrep = 8, kMrdone = 16, kIsfunc = 32, kRstn = 64;

  explicit FakeVc6V3dPm(EventLog* log, bool firmware_powered = false) : pm("pm", 0x604, log), asb("asb", 0x24, log), rpivid_asb("rpivid_asb", 0x20, log) {
    define_pm(kGrafx, true);
    define_pm(kGrafx2712, false);
    if (firmware_powered) {
      last_[kGrafx] = kPowup | kPowok | kIspow | kMemrep | kMrdone | kIsfunc;
      pm.poke(kGrafx, last_[kGrafx]);
    }
    asb.define(kBridgeId).reset_value(0x62726467).read_only();
    define_bridge(kAsbSlave, slave_stuck);
    define_bridge(kAsbMaster, master_stuck);
    // Both bridges start stopped (REQ_STOP and ACK set), as with the domain off.
    for (const uint64_t b : {kAsbSlave, kAsbMaster}) {
      last_[b + 0x1000] = 3;
      rpivid_asb.poke(b, 3);
    }
  }

  uint32_t grafx() const { return static_cast<uint32_t>(pm.peek(kGrafx)); }
  uint32_t grafx_2712() const { return static_cast<uint32_t>(pm.peek(kGrafx2712)); }
  uint32_t bridge(uint64_t offset) const { return static_cast<uint32_t>(rpivid_asb.peek(offset)); }

  RegisterModel pm, asb, rpivid_asb;
  uint32_t powok_at_inrush = 1;
  bool powok_never = false, mrdone_never = false, slave_stuck = false, master_stuck = false;
  int password_violations = 0;

 private:
  void define_pm(uint64_t offset, bool grafx_switch) {
    pm.define(offset).on_write([this, offset, grafx_switch](uint64_t v) {
      uint32_t value = static_cast<uint32_t>(v);
      if ((value >> 24) != 0x5a) {
        ++password_violations;
        pm.poke(offset, last_[offset]);
        return;
      }
      value &= 0x00FFFFFF;
      if (grafx_switch) {
        const uint32_t inrush = (value >> 13) & 3;
        value &= ~(kPowok | kMrdone);
        if ((value & kPowup) && !powok_never && inrush >= powok_at_inrush) value |= kPowok;
        if ((last_[offset] & kPowok) && (value & kPowup)) value |= kPowok;   // stays good while switched on
        if ((value & kMemrep) && !mrdone_never) value |= kMrdone;
        if ((last_[offset] & kMrdone) && (value & kMemrep)) value |= kMrdone;
      }
      last_[offset] = value;
      pm.poke(offset, value);
    });
  }
  void define_bridge(uint64_t offset, bool& stuck) {
    rpivid_asb.define(offset).on_write([this, offset, &stuck](uint64_t v) {
      uint32_t value = static_cast<uint32_t>(v);
      if ((value >> 24) != 0x5a) {
        ++password_violations;
        rpivid_asb.poke(offset, last_[offset + 0x1000]);
        return;
      }
      value &= 0x00FFFFFF;
      const uint32_t old_ack = last_[offset + 0x1000] & 2;
      value = (value & ~2u) | (stuck ? old_ack : ((value & 1u) ? 2u : 0u));
      last_[offset + 0x1000] = value;
      rpivid_asb.poke(offset, value);
    });
  }
  uint32_t last_[0x2000] = {};
};

}  // namespace drivertest
