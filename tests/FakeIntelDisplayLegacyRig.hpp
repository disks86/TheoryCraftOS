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

// A test rig for the register sequences of the Intel legacy display: a RegisterModel of the whole MMIO BAR (2 MiB, enough for the
// Valleyview/Cherryview display block at 0x180000), the mailbox models of FakeIntelDisplayLegacyMailboxes.hpp, a FakeDriverTime, a chip of
// the platform asked for, its RegisterMap, a Sideband and the DisplayIo over all of them.
//
// Punit model (DisplayLegacy.md section 7.7), switched on with model_punit(): a write to PUNIT_REG_PWRGT_CTRL (0x60) makes
// PUNIT_REG_PWRGT_STATUS (0x61) follow it, and a write to the control fields of PUNIT_REG_DSPSSPM (0x36, bits 2*pipe+1:2*pipe) moves
// the status fields (bits 2*pipe+17:2*pipe+16) to the same values. Wells listed in `stuck_wells` (bit per index) never follow.
// Assumption: the status follows at once; the document gives only the 100 ms budget.
#pragma once
#include <stdint.h>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplayLegacyMailboxes.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "RegisterModel.hpp"

namespace intel_display_legacy_test {

inline hardware::intel_display_legacy::Chip make_chip(hardware::intel_display_legacy::Platform platform,
                                                       hardware::intel_display_legacy::Pch pch = hardware::intel_display_legacy::Pch::None,
                                                       bool mobile = false, bool ult = false) {
  hardware::intel_display_legacy::Chip chip;
  chip.platform = platform;
  chip.pch = pch;
  chip.mobile = mobile;
  chip.ult = ult;
  return chip;
}

struct Rig {
  drivertest::RegisterModel mmio{"mmio", 0x200000};
  FakeMailboxes boxes{mmio};
  drivertest::FakeDriverTime time;
  hardware::intel_display_legacy::Chip chip;
  hardware::intel_display_legacy::RegisterMap map;
  hardware::intel_display_legacy::Sideband sideband{mmio, time};
  hardware::intel_display_legacy::DisplayIo io;
  uint32_t stuck_wells = 0;

  explicit Rig(hardware::intel_display_legacy::Platform platform,
               hardware::intel_display_legacy::Pch pch = hardware::intel_display_legacy::Pch::None, bool mobile = false, bool ult = false,
               bool with_sideband = true)
      : chip(make_chip(platform, pch, mobile, ult)), map(chip), io(mmio, time, chip, map, with_sideband ? &sideband : nullptr) {}

  void model_punit() {
    boxes.on_iosf_write([this](uint8_t port, uint32_t address, uint32_t value) {
      if (port != 0x04) return;
      if (address == 0x60) {
        uint32_t status = boxes.iosf(0x04, 0x61);
        for (uint32_t well = 0; well < 16; ++well) {
          if (stuck_wells & (1u << well)) continue;
          const uint32_t mask = 3u << (2 * well);
          status = (status & ~mask) | (value & mask);
        }
        boxes.set_iosf(0x04, 0x61, status);
      } else if (address == 0x36) {
        uint32_t next = value & 0x0000FFFFu;
        for (uint32_t pipe = 0; pipe < 3; ++pipe) {
          const uint32_t field = (value >> (2 * pipe)) & 3u;
          const uint32_t old = (value >> (2 * pipe + 16)) & 3u;
          next |= ((stuck_wells & (1u << (16 + pipe))) ? old : field) << (2 * pipe + 16);
        }
        boxes.set_iosf(0x04, 0x36, next | (value & 0xFFC00000u));
      }
    });
  }
};

// The writes of the model to the registers in [first, last] (the mailbox registers excluded unless asked for), in order.
inline std::vector<drivertest::RegisterModel::Write> writes_between(const drivertest::RegisterModel& mmio, uint64_t first, uint64_t last) {
  std::vector<drivertest::RegisterModel::Write> out;
  for (const auto& w : mmio.writes()) {
    if (w.offset >= first && w.offset <= last) out.push_back(w);
  }
  return out;
}

inline bool same_writes(const std::vector<drivertest::RegisterModel::Write>& got, const std::vector<drivertest::RegisterModel::Write>& want) {
  if (got.size() != want.size()) return false;
  for (size_t i = 0; i < got.size(); ++i) {
    if (got[i].offset != want[i].offset || got[i].value != want[i].value) return false;
  }
  return true;
}

// The display registers only: every write except the IOSF, SBI and pcode mailboxes.
inline std::vector<drivertest::RegisterModel::Write> display_writes(const drivertest::RegisterModel& mmio) {
  std::vector<drivertest::RegisterModel::Write> out;
  for (const auto& w : mmio.writes()) {
    const bool mailbox = (w.offset >= 0x182100 && w.offset <= 0x182108) || (w.offset >= 0xC6000 && w.offset <= 0xC6008) ||
                         (w.offset >= 0x138124 && w.offset <= 0x13812C);
    if (!mailbox) out.push_back(w);
  }
  return out;
}

}  // namespace intel_display_legacy_test
