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

// Host tests only: the MDP5 and MDP4 cores of an older Qualcomm display board (DisplayMdpDpu.md 5.16, 5.17, 10.4, 14.3) as register
// models whose "hardware" runs on the virtual clock.
//   FakeQcomDisplayMdp5Model: MDP_HW_VERSION of the configuration's minor; INTR_STATUS / INTR_CLEAR; every CTL_FLUSH accumulates the bits
//     written and the next frame (16 ms later) latches them: CTL_FLUSH reads 0 again and the vsync of every INTF whose timing engine
//     runs is raised.
//   FakeQcomDisplayMdp4Model: VERSION 4.<revision>; INTR_STATUS / INTR_CLEAR; each running timing engine raises its vsync every 16 ms
//     (DTV: EXTERNAL_VSYNC; LCDC and DSI: PRIMARY_VSYNC).
// Shared by the MDP5 / MDP4 path tests and the registration test.
#pragma once
#include <stdint.h>
#include <functional>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp4Mdp5Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp5.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp5Catalog.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeQcomDisplayMdp5Model {
 public:
  static constexpr uint64_t kMdpBytes = 0x90000;
  static constexpr uint64_t kFrameUs = 16'000;

  FakeQcomDisplayMdp5Model(const hardware::qcom_display::Mdp5Config& config, FakeDriverTime& time, EventLog* log = nullptr)
      : config(config), time(time), mdp("mdp5", kMdpBytes, log) {
    namespace r = hardware::qcom_display::mdp_reg::mdp5;
    mdp.define(r::kHwVersion).reset_value((1u << 28) | (uint32_t{config.minor} << 16)).read_only();
    status_ = config.mdp_base + r::kIntrStatus;
    enable_ = config.mdp_base + r::kIntrEn;
    mdp.define(status_).read_only();
    mdp.define(config.mdp_base + r::kIntrClear).write_one_to_clear().clears(status_);
    for (uint32_t i = 0; i < config.ctl.count; ++i) {
      const uint64_t flush = config.ctl.base[i] + r::kCtlFlush;
      mdp.define(flush).on_write([this, i, flush](uint64_t value) {
        ++flushes;
        pending_[i] |= static_cast<uint32_t>(value);
        mdp.poke(flush, pending_[i]);
        if (value == 0 || !latch_flushes) return;
        this->time.at(kFrameUs, [this, i, flush] {
          pending_[i] = 0;
          mdp.poke(flush, 0);
          if (vsync_stopped) return;
          for (uint32_t n = 0; n < 4; ++n)
            if (timing_engine_on(n)) raise(hardware::qcom_display::mdp5_irq_intf_vsync(n));
        });
      });
    }
  }

  // The hardware raises interrupt bits (INTR_STATUS).
  void raise(uint32_t bits) {
    mdp.poke_bits(status_, bits);
    if (on_raise) on_raise();
  }
  // An enabled interrupt is pending: the MDSS wrapper's MDP child bit.
  bool any_pending() const { return (mdp.peek(status_) & mdp.peek(enable_)) != 0; }
  bool timing_engine_on(uint32_t intf) const {
    namespace r = hardware::qcom_display::mdp_reg::mdp5;
    if (intf >= config.intf.count || config.intf.base[intf] == 0) return false;
    return (mdp.peek(config.intf.base[intf] + r::kIntfTimingEngineEn) & 1) != 0;
  }

  const hardware::qcom_display::Mdp5Config& config;
  FakeDriverTime& time;
  RegisterModel mdp;
  bool latch_flushes = true;   // false: CTL_FLUSH stays pending
  bool vsync_stopped = false;  // true: flushes latch but no vsync interrupt is raised
  uint32_t flushes = 0;
  std::function<void()> on_raise;

 private:
  uint64_t status_ = 0, enable_ = 0;
  uint32_t pending_[6] = {};
};

class FakeQcomDisplayMdp4Model {
 public:
  static constexpr uint64_t kMdpBytes = 0x100000;
  static constexpr uint64_t kFrameUs = 16'000;

  FakeQcomDisplayMdp4Model(FakeDriverTime& time, uint32_t revision, EventLog* log = nullptr) : time(time), mdp("mdp4", kMdpBytes, log) {
    namespace r = hardware::qcom_display::mdp_reg::mdp4;
    namespace irq = hardware::qcom_display::mdp_reg::mdp4_irq;
    mdp.define(r::kVersion).reset_value((4u << r::kVersionMajorShift) | (revision << r::kVersionMinorShift)).read_only();
    mdp.define(r::kIntrStatus).read_only();
    mdp.define(r::kIntrClear).write_one_to_clear().clears(r::kIntrStatus);
    engine(0, r::kDtvEnable, irq::kExternalVsync);
    engine(1, r::kLcdcEnable, irq::kPrimaryVsync);
    engine(2, r::kDsiEnable, irq::kPrimaryVsync);
  }

  void raise(uint32_t bits) {
    namespace r = hardware::qcom_display::mdp_reg::mdp4;
    mdp.poke_bits(r::kIntrStatus, bits);
    if (on_raise) on_raise();
  }
  bool any_pending() const {
    namespace r = hardware::qcom_display::mdp_reg::mdp4;
    return (mdp.peek(r::kIntrStatus) & mdp.peek(r::kIntrEnable)) != 0;
  }
  bool dtv_on() const { return (mdp.peek(hardware::qcom_display::mdp_reg::mdp4::kDtvEnable) & 1) != 0; }
  bool dsi_on() const { return (mdp.peek(hardware::qcom_display::mdp_reg::mdp4::kDsiEnable) & 1) != 0; }

  FakeDriverTime& time;
  RegisterModel mdp;
  bool vsync_stopped = false;   // true: the engines run but raise no vsync
  uint32_t vsyncs = 0;
  std::function<void()> on_raise;

 private:
  // A timing engine whose ENABLE register starts a vsync every frame while bit 0 is set.
  void engine(uint32_t index, uint64_t enable, uint32_t vsync_bit) {
    mdp.define(enable).on_write([this, index, enable, vsync_bit](uint64_t value) {
      if ((value & 1) == 0 || running_[index]) return;
      running_[index] = true;
      tick(index, enable, vsync_bit);
    });
  }
  void tick(uint32_t index, uint64_t enable, uint32_t vsync_bit) {
    time.at(kFrameUs, [this, index, enable, vsync_bit] {
      if ((mdp.peek(enable) & 1) == 0) {
        running_[index] = false;
        return;
      }
      if (!vsync_stopped) {
        ++vsyncs;
        raise(vsync_bit);
      }
      tick(index, enable, vsync_bit);
    });
  }
  bool running_[3] = {};
};

}  // namespace drivertest
