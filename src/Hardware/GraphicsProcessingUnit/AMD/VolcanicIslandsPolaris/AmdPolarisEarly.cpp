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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisEarly.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"

namespace hardware::amd_polaris {

bool read_disabled_rom(AmdPolarisAccess& access, ByteView out) {
  if (access.info().apu || (out.size() & 3) != 0) [[unlikely]] return false;
  const uint32_t bus_cntl = access.read(reg::kBusCntl);
  const uint32_t d1vga = access.read(reg::kD1vgaControl);
  const uint32_t d2vga = access.read(reg::kD2vgaControl);
  const uint32_t vga_render = access.read(reg::kVgaRenderControl);
  const uint32_t rom_cntl = access.smc_read(reg::kRomCntl);

  access.write(reg::kBusCntl, bus_cntl & ~reg::kBusCntl_BiosRomDis.mask());
  access.write(reg::kD1vgaControl, d1vga & ~(reg::kD1vgaControl_D1vgaModeEnable.mask() | reg::kD1vgaControl_D1vgaTimingSelect.mask()));
  access.write(reg::kD2vgaControl, d2vga & ~(reg::kD2vgaControl_D2vgaModeEnable.mask() | reg::kD2vgaControl_D2vgaTimingSelect.mask()));
  access.write(reg::kVgaRenderControl, vga_render & ~reg::kVgaRenderControl_VgaVstatusCntl.mask());
  access.smc_write(reg::kRomCntl, rom_cntl | reg::kRomCntl_SckOverwrite.mask());

  const bool read = access.read_rom(out);

  access.write(reg::kBusCntl, bus_cntl);
  access.write(reg::kD1vgaControl, d1vga);
  access.write(reg::kD2vgaControl, d2vga);
  access.write(reg::kVgaRenderControl, vga_render);
  access.smc_write(reg::kRomCntl, rom_cntl);
  return read;
}

const char* reset_reason_name(ResetReason reason) {
  switch (reason) {
    case ResetReason::None: return "none";
    case ResetReason::AppleNoFramebuffer: return "Apple board without a frame buffer";
    case ResetReason::QuirkTable: return "board quirk";
    case ResetReason::SmcRunning: return "SMC already running";
  }
  return "?";
}

bool reset_quirk(const Identity& identity) {
  if (identity.chip != Chip::Polaris11 || identity.device != 0x67EF || identity.subsystem_vendor != kAppleVendorId) return false;
  const uint16_t sub = identity.subsystem_device;
  const uint8_t r = identity.revision;
  return (sub == 0x0190 && r == 0xE3) || (sub == 0x018F && r == 0xC2) || (sub == 0x017A && r == 0xC7);
}

ResetReason needs_reset_on_init(AmdPolarisAccess& access, const Identity& identity) {
  if (identity.subsystem_vendor == kAppleVendorId && reg::kMcVmFbLocation_FbBase.take(access.read(reg::kMcVmFbLocation)) == 0) {
    return ResetReason::AppleNoFramebuffer;
  }
  if (reset_quirk(identity)) return ResetReason::QuirkTable;
  if (!access.info().apu) {
    const bool clock_on = reg::kSmcSysconClockCntl0_CkDisable.take(access.smc_read(reg::kSmcSysconClockCntl0)) == 0;
    if (clock_on && access.smc_read(reg::kSmcPcC) >= amd_fw::kSmcRunningPc) return ResetReason::SmcRunning;
  }
  return ResetReason::None;
}

bool polaris10_regulator_quirk(const Identity& identity) {
  if (identity.chip != Chip::Polaris10 || identity.device != 0x67DF || identity.revision != 0xC7) return false;
  const uint32_t sub = (uint32_t{identity.subsystem_vendor} << 16) | identity.subsystem_device;
  return sub == 0x10020B37u || sub == 0x104304A8u || sub == 0x16809480u;
}

void common_init(AmdPolarisAccess& access) {
  apply_golden(access, common_golden(access.info().chip));
  if (!access.info().apu) {
    access.update(reg::kBifDoorbellAperEn, reg::kBifDoorbellAperEn_BifDoorbellAperEn.mask(), reg::kBifDoorbellAperEn_BifDoorbellAperEn.mask());
  }
}

void common_fini(AmdPolarisAccess& access) {
  if (!access.info().apu) access.update(reg::kBifDoorbellAperEn, reg::kBifDoorbellAperEn_BifDoorbellAperEn.mask(), 0);
}

}  // namespace hardware::amd_polaris
