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

// The display-engine behaviour the DCE bring-up of AmdPolarisDisplayEngine waits on, layered over FakeAmdPolarisGpu's register file
// (every other access goes straight through):
// - a running CRTC (CRTC_CONTROL.CRTC_CURRENT_MASTER_EN_STATE, bit 16) reaches CRTC_CURRENT_BLANK_STATE (CRTC_BLANK_CONTROL bit 0) when
//   CRTC_BLANK_DATA_EN (bit 8) is written 1, unless `blank_stuck` (DisplayCore.md 7.1 step 5);
// - MASTER_COMM_CNTL_REG.MASTER_COMM_INTERRUPT (dword 0x1620 on DCE 11.2, bit 0) reads 0 again right after the driver sets it: the DMCU
//   firmware took the command (DisplayCore.md 8.3), unless `dmcu_stuck`;
// - the eight Azalia endpoints' index / data pairs (AZF0ENDPOINT<k>_AZALIA_F0_CODEC_ENDPOINT_INDEX / _DATA, DisplayCore.RegistersDce.md):
//   a write of the index register selects a pin register of that endpoint, the data register then reads and writes it (`pin(k, index)`).
//   Every pin register starts 0 (PORT_CONNECTIVITY 0: connected); a test sets `pin()` to say otherwise.
// Assumptions: the blank state follows at once (real hardware waits for the next frame); a stopped CRTC's blank state does not move.
// Register places come from DisplayCore's map of the version under test (its generated tables), checked against literal offsets of
// DisplayCore.RegistersDce.md in the test.
#pragma once
#include <stdint.h>
#include <mutex>
#include "FakeAmdPolarisGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisHdmiRegisters.hpp"

namespace fakepolaris {

class FakeAmdPolarisDce final : public hardware::driver::IRegisterSpace {
 public:
  using Reg = hardware::amd_display::AmdDisplayReg;

  FakeAmdPolarisDce(FakeAmdPolarisGpu& gpu, const hardware::amd_display::AmdDisplayIdentity& identity)
      : gpu_(gpu), lookup_(gpu, hardware::amd_display::amd_display_register_table(identity.version),
                           hardware::amd_display::amd_display_default_segments(identity)) {}

  // The dword index of a register instance in this version (~0u when it has none).
  uint32_t index(Reg reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return lookup_.offset(reg, instance, &offset) ? static_cast<uint32_t>(offset / 4) : ~0u;
  }
  uint32_t instances(Reg reg) const { return lookup_.instance_count(reg); }

  bool blank_stuck = false;
  bool dmcu_stuck = false;

  static constexpr uint32_t kPins = 0x100;   // the pin registers modelled per endpoint (0x00..0xFF)
  uint32_t& pin(uint32_t endpoint, uint32_t index) { return pins_[endpoint % kEndpoints][index % kPins]; }
  uint32_t pin_writes() const { return pin_writes_; }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (bytes == 4 && (offset & 3) == 0) {
      const uint32_t i = static_cast<uint32_t>(offset / 4);
      std::lock_guard<std::mutex> g(m_);
      for (uint32_t e = 0; e < kEndpoints; ++e) {
        if (i == hardware::amd_polaris::hdmi_registers::kAzaliaEndpointData[e]) return selected_[e] < kPins ? pins_[e][selected_[e]] : 0;
      }
    }
    return static_cast<hardware::driver::IRegisterSpace&>(gpu_).read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    static_cast<hardware::driver::IRegisterSpace&>(gpu_).write(offset, bytes, value);
    if (bytes != 4 || (offset & 3) != 0) return;
    const uint32_t i = static_cast<uint32_t>(offset / 4);
    const uint32_t v = static_cast<uint32_t>(value);
    std::lock_guard<std::mutex> g(m_);
    for (uint32_t e = 0; e < kEndpoints; ++e) {
      namespace hr = hardware::amd_polaris::hdmi_registers;
      if (i == hr::kAzaliaEndpointIndex[e]) selected_[e] = hr::kAzaliaEndpointRegIndex.take(v);
      if (i == hr::kAzaliaEndpointData[e] && selected_[e] < kPins) {
        pins_[e][selected_[e]] = v;
        ++pin_writes_;
      }
    }
    if (i == index(Reg::MasterCommCntlReg) && (v & 1u) != 0 && !dmcu_stuck) gpu_.poke(i, v & ~1u);
    const uint32_t crtcs = instances(Reg::CrtcBlankControl);
    for (uint32_t c = 0; c < crtcs; ++c) {
      if (i != index(Reg::CrtcBlankControl, c)) continue;
      const bool running = (gpu_.peek(index(Reg::CrtcControl, c)) & (1u << 16)) != 0;
      if (running && (v & (1u << 8)) != 0 && !blank_stuck) gpu_.poke(i, v | 1u);
    }
  }
  uint64_t length() const override { return static_cast<const hardware::driver::IRegisterSpace&>(gpu_).length(); }

 private:
  FakeAmdPolarisGpu& gpu_;
  hardware::amd_display::AmdDisplayRegisterMap lookup_;   // only for offsets: never reads or writes
  std::mutex m_;
  static constexpr uint32_t kEndpoints = hardware::amd_polaris::hdmi_registers::kAzaliaEndpoints;
  uint32_t selected_[kEndpoints] = {};
  uint32_t pins_[kEndpoints][kPins] = {};
  uint32_t pin_writes_ = 0;
};

}  // namespace fakepolaris
