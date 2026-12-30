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

// The fifth block of the GC 11 bring-up (Navi3x.md 7.1 step 5) as amd_core::IAmdBlock for AmdCore's sequencer, over AmdNavi3xSmu:
//
//   - sw_init: the SMU's traits and mailbox for the discovery table's MP1 version (prepare);
//   - hw_init (phase 2, after the PSP loaded the PMFW image and the platform checked it): the swsmu bring-up of FirmwarePspSmu 7.3
//     (start); on the discrete chips this runs before the GC block, as 7.1 step 5 asks;
//   - suspend / resume: 15.10 and 7.3 again (AmdNavi3xSmu::suspend / resume);
//   - hw_fini: the interrupts off, PrepareMp1ForUnload, the tables given back (stop);
//   - no clock or power gating of its own: the SMU gates other blocks when they ask through their own messages.
//
// Not thread-safe: the device's bring-up thread runs the block.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSmu.hpp"

namespace hardware::amd_navi3x {

struct SmuBlockConfig {
  IpVersion mp1;
  IpVersion thm;   // absent: no THM in the discovery table
  bool apu = false;
  SmuConfig smu;
};

class AmdNavi3xSmuBlock final : public amd_core::IAmdBlock {
 public:
  AmdNavi3xSmuBlock(AmdNavi3xSmu& smu, const SmuBlockConfig& config) : smu_(smu), config_(config) {}
  ~AmdNavi3xSmuBlock() = default;
  AmdNavi3xSmuBlock(const AmdNavi3xSmuBlock&) = delete;
  AmdNavi3xSmuBlock& operator=(const AmdNavi3xSmuBlock&) = delete;

  amd_core::BlockGroup group() const override { return amd_core::BlockGroup::kSmu; }
  [[nodiscard]] bool sw_init() override;
  [[nodiscard]] bool hw_init() override;
  [[nodiscard]] bool late_init() override { return smu_.running(); }
  void set_clock_gating(bool) override {}   // the SMU has no gating of its own (see the header comment)
  void set_power_gating(bool) override {}
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  void hw_fini() override { smu_.stop(); }
  void sw_fini() override { smu_.stop(); }

  // The last start or resume (step kNone after a success), and the last suspend.
  const SmuReport& report() const { return report_; }
  amd_fw::SmuStatus suspend_status() const { return suspend_status_; }

 private:
  AmdNavi3xSmu& smu_;
  const SmuBlockConfig& config_;
  SmuReport report_;
  amd_fw::SmuStatus suspend_status_ = amd_fw::SmuStatus::Ok;
};

}  // namespace hardware::amd_navi3x
