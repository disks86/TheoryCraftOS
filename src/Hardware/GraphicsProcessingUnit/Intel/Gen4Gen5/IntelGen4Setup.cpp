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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Setup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Registers.hpp"

namespace hardware::intel_gen4 {

using intel_mem::MemStatus;

MemStatus apply_clock_gating(IntelGen4Mmio& mmio, Group group) {
  switch (group) {
    case Group::I965G:
      mmio.write32(reg::kRenclkGateD1, reg::kRcz | reg::kRcc | reg::kRcpb | reg::kIsc | reg::kFbc);
      mmio.write32(reg::kRenclkGateD2, 0);
      mmio.masked_set(reg::kMiArbState, reg::kMiArbDisplayTrickleFeedDisable);
      break;
    case Group::I965GM:
      mmio.write32(reg::kRenclkGateD1, reg::kRcc);
      mmio.write32(reg::kRenclkGateD2, 0);
      mmio.write32(reg::kRamclkGateD, 0);
      mmio.write16(reg::kDeuc, 0);
      mmio.masked_set(reg::kMiArbState, reg::kMiArbDisplayTrickleFeedDisable);
      break;
    case Group::G45:
    case Group::GM45:
      mmio.write32(reg::kRenclkGateD1, 0);
      mmio.write32(reg::kRenclkGateD2, reg::kVfUnitClockGateDisable | reg::kGsUnitClockGateDisable | reg::kClUnitClockGateDisable);
      mmio.write32(reg::kRamclkGateD, 0);
      break;
    case Group::Ironlake:
      mmio.write32(reg::kPch3dCgDis0, reg::kMariUnitClockGateDisable | reg::kSvsmUnitClockGateDisable);
      mmio.write32(reg::kPch3dCgDis1, reg::kVfmUnitClockGateDisable);
      break;
  }
  // Posting read of the last register written (section 6). Every value written above has bits that read 0 (D1 bit 31, D2 bits 31:10,
  // the PCH registers' bit 31), so all-ones means the device does not answer.
  const uint32_t last = group == Group::Ironlake ? reg::kPch3dCgDis1 : (group == Group::I965G ? reg::kRenclkGateD2 : reg::kRamclkGateD);
  if (mmio.read32(last) == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

MemStatus apply_workarounds(IntelGen4Mmio& mmio, Group group) {
  const bool g4x_or_ilk = group == Group::G45 || group == Group::GM45 || group == Group::Ironlake;
  // 1: render-cache operational flush off (all chips).
  mmio.masked_clear(reg::kCacheMode0, reg::kCacheMode0RenderCacheOperationalFlush);
  // 2: pipelined render-cache flush disabled (G4X, ILK).
  if (g4x_or_ilk) mmio.masked_set(reg::kCacheMode0, reg::kCacheMode0PipelinedRenderFlushDisable);
  // 3: _3D_CHICKEN2 WM read pipelined (ILK).
  if (group == Group::Ironlake) mmio.masked_set(reg::k3dChicken2, reg::k3dChicken2WmReadPipelined);
  // 4: VS timer dispatch (all chips).
  mmio.masked_set(reg::kRenderMiMode, reg::kMiModeVsTimerDispatch);
  // 5: constant buffer not saved or restored with the context (all but ILK).
  if (group != Group::Ironlake) mmio.masked_set(reg::kRenderEcoskpd, reg::kEcoskpdConstantBufferSaveRestoreDisable);

  if (group != Group::I965G) {
    const uint32_t mode = mmio.read32(reg::kRenderMiMode);
    if (mode == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    if ((mode & reg::kMiModeVsTimerDispatch) == 0) [[unlikely]] return MemStatus::Invalid;
  }
  return MemStatus::Ok;
}

MemStatus read_render_standby(IntelGen4Mmio& mmio, Group group, RenderStandby* out) {
  if (group != Group::Ironlake) return MemStatus::Unsupported;
  const uint32_t value = mmio.read32(reg::kRstdbyctl);
  if (value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  out->state = static_cast<uint8_t>((value & reg::kRstdbyctlStateMask) >> reg::kRstdbyctlStateShift);
  out->enabled = (value & reg::kRstdbyctlSoftwareExit) == 0;
  return MemStatus::Ok;
}

const char* render_standby_state_name(uint8_t state) {
  constexpr const char* kNames[8] = {"on", "RC1", "RC1E", "RS1", "RS2 (RC6)", "reserved", "RS3", "reserved"};
  return kNames[state & 7u];
}

}  // namespace hardware::intel_gen4
