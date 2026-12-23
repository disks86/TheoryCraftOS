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

// A register model of a Navi 1x register BAR for the unit's host tests (docs/Hardware/AMD/Navi1x.md): a 512 KiB BAR, the RLC safe-mode
// handshake of 6.5 (the RLC clears RLC_SAFE_MODE.CMD unless told to hang), the GRBM CAM of 6.7 (a write to a user-config alias lands
// in the real register once the CAM is programmed or `cam_active` is set), and registers banked by GRBM_GFX_INDEX (per SE and SA)
// and by GRBM_GFX_CNTL (per VMID), so that a test sees what each instance received.
#pragma once
#include <stdint.h>
#include <map>
#include <utility>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "RegisterModel.hpp"

namespace navi1xtest {

namespace reg = hardware::amd_navi1x::reg;

class FakeAmdNavi1xDevice {
 public:
  static constexpr uint64_t kBarBytes = 0x80000;

  FakeAmdNavi1xDevice() : bar("navi1x", kBarBytes), mmio(bar, time), gc(mmio) {
    bar.define(reg::gc::kRlcCntl).reset_value(1);   // RLC running
    bar.define(reg::gc::kRlcSafeMode).on_write([this](uint64_t value) {
      ++safe_mode_writes;
      if ((value & 1) != 0 && !rlc_hangs) bar.poke(reg::gc::kRlcSafeMode, value & ~uint64_t{1});
    });
    bar.define(reg::gc::kGrbmGfxIndex).reset_value(0xE0000000u);
    // The CAM: the alias forwards to the real register once active.
    for (const hardware::amd_navi1x::CamPair& pair : hardware::amd_navi1x::kCamPairs) {
      const uint32_t real = pair.real;
      bar.define(pair.alias).on_write([this, real](uint64_t value) {
        if (cam_active) bar.poke(real, value);
      });
    }
    bar.define(reg::gc::kGrbmCamData).on_write([this](uint64_t value) {
      cam_data.push_back(static_cast<uint32_t>(value));
      if (cam_data.size() == 7) cam_active = true;
    });
  }

  // The SMN space behind the PCIE pair of 6.2 (PCIE_INDEX2 at byte 0x38, PCIE_DATA2 at 0x3C, amd_core's fallback pair).
  void enable_smn() {
    bar.define(kPcieData).on_read([this](uint64_t) -> uint64_t {
      const auto found = smn.find(static_cast<uint32_t>(bar.peek(kPcieIndex)));
      return found == smn.end() ? 0 : found->second;
    }).on_write([this](uint64_t value) {
      const uint32_t address = static_cast<uint32_t>(bar.peek(kPcieIndex));
      smn[address] = static_cast<uint32_t>(value);
      smn_writes.push_back({address, static_cast<uint32_t>(value)});
    });
  }
  static constexpr uint32_t kPcieIndex = 0x38, kPcieData = 0x3C;

  // A register banked by GRBM_GFX_INDEX: reads return the value of the selected (SE, SA), writes go to it (broadcast writes to all).
  void bank_by_instance(uint32_t offset) {
    bar.define(offset)
        .on_read([this, offset](uint64_t) -> uint64_t {
          const auto found = banked.find({offset, selected_instance()});
          return found == banked.end() ? 0 : found->second;
        })
        .on_write([this, offset](uint64_t value) { banked[{offset, selected_instance()}] = static_cast<uint32_t>(value); });
  }
  void set_banked(uint32_t offset, uint32_t se, uint32_t sa, uint32_t value) { banked[{offset, (se << 8) | sa}] = value; }
  uint32_t banked_value(uint32_t offset, uint32_t se, uint32_t sa) {
    const auto found = banked.find({offset, (se << 8) | sa});
    return found == banked.end() ? 0 : found->second;
  }
  // A register banked by GRBM_GFX_CNTL.VMID.
  void bank_by_vmid(uint32_t offset) {
    bar.define(offset).on_write([this, offset](uint64_t value) {
      by_vmid[{offset, (static_cast<uint32_t>(bar.peek(reg::gc::kGrbmGfxCntl)) >> 4) & 0xF}] = static_cast<uint32_t>(value);
    });
  }
  bool vmid_written(uint32_t offset, uint32_t vmid, uint32_t* value) {
    const auto found = by_vmid.find({offset, vmid});
    if (found == by_vmid.end()) return false;
    *value = found->second;
    return true;
  }

  // (SE << 8 | SA) of the current GRBM_GFX_INDEX; broadcast selections map to 0xFFFF.
  uint32_t selected_instance() const {
    const uint32_t index = static_cast<uint32_t>(bar.peek(reg::gc::kGrbmGfxIndex));
    if ((index & 0xA0000000u) != 0) return 0xFFFF;
    return ((index >> 16) & 0xFF) << 8 | ((index >> 8) & 0xFF);
  }

  drivertest::RegisterModel bar;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  hardware::amd_navi1x::AmdNavi1xGc gc;
  bool rlc_hangs = false;
  bool cam_active = false;
  uint32_t safe_mode_writes = 0;
  std::vector<uint32_t> cam_data;
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> banked, by_vmid;
  std::map<uint32_t, uint32_t> smn;
  std::vector<std::pair<uint32_t, uint32_t>> smn_writes;
};

}  // namespace navi1xtest
