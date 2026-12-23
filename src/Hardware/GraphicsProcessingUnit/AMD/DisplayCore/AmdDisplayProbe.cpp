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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayProbe.hpp"

namespace hardware::amd_display {

AmdDisplayStatus amd_display_probe_registers(AmdDisplayRegisterMap& registers, uint32_t* value) {
  constexpr AmdDisplayReg kCandidates[] = {AmdDisplayReg::DmcubCntl, AmdDisplayReg::OtgControl, AmdDisplayReg::CrtcStatus};
  for (const AmdDisplayReg reg : kCandidates) {
    if (!registers.has(reg, 0)) continue;   // the next candidate
    uint32_t raw = 0;
    if (!registers.read(reg, 0, &raw)) [[unlikely]] return AmdDisplayStatus::MissingRegister;
    if (value != nullptr) *value = raw;
    return raw == 0xFFFFFFFFu ? AmdDisplayStatus::Failed : AmdDisplayStatus::Ok;
  }
  return AmdDisplayStatus::MissingRegister;
}

}  // namespace hardware::amd_display
