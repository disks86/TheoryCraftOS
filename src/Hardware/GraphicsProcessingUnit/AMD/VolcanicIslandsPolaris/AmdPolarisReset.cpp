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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisReset.hpp"

namespace hardware::amd_polaris {

bool gfx_idle(uint32_t grbm_status, uint32_t grbm_status2) {
  return ((grbm_status & reg::kGrbmStatus_GuiActive.mask()) == 0) & (grbm_status2 == kGrbmStatus2Idle);
}

bool wait_gfx_idle(AmdPolarisAccess& access) {
  return driver::IRegisterSpace::poll(access.time(), kUsecTimeout, 1,
                                      [&] { return gfx_idle(access.read(reg::kGrbmStatus), access.read(reg::kGrbmStatus2)); });
}

void soft_reset_pulse(AmdPolarisAccess& access, uint32_t index, uint32_t bits, uint32_t delay_us) {
  uint32_t value = access.read(index) | bits;
  access.write(index, value);
  (void)access.read(index);
  access.time().delay_us(delay_us);
  value &= ~bits;
  access.write(index, value);
  (void)access.read(index);
  access.time().delay_us(delay_us);
}

GfxResetReport gfx_soft_reset(AmdPolarisAccess& access, AmdPolarisCp& cp, const GfxConfig& gfx, const GatingContext& gating) {
  GfxResetReport report;
  // 1: every kernel compute queue drained with its waves reset.
  for (uint32_t i = 0; i < cp.compute_count(); ++i) {
    const CpQueueId& id = cp.queues().compute[i];
    {
      AmdPolarisAccess::SrbmSelection selection(access, id.me, id.pipe, id.queue, 0);
      if (!mqd_deactivate(access, kDequeueResetWaves)) [[unlikely]] ++report.queues_not_drained;
    }
    access.time().delay_us(kQueueDrainDelayUs);
  }
  // 2: power gating, then clock gating off.
  report.power_gating = set_gfx_power_gating(access, gating, false, 0);
  report.clock_gating = set_gfx_clock_gating(access, gating, false);
  // 3: the shutdown without the idle waits.
  report.stop = cp.stop(gfx, gating.features.any(), true);
  // 4 to 7.
  const uint32_t stall = reg::kGmconDebug_GfxStall.mask() | reg::kGmconDebug_GfxClear.mask();
  access.update(reg::kGmconDebug, stall, stall);
  access.time().delay_us(kGfxResetDelayUs);
  soft_reset_pulse(access, reg::kGrbmSoftReset, kGfxGrbmResetBits, kGfxResetDelayUs);
  soft_reset_pulse(access, reg::kSrbmSoftReset, kGfxSrbmResetBits, kGfxResetDelayUs);
  access.update(reg::kGmconDebug, stall, 0);
  access.time().delay_us(kGfxResetDelayUs);
  return report;
}

uint32_t mc_soft_reset_bits(uint32_t srbm_status, bool apu) {
  constexpr uint32_t kMcBusy = reg::kSrbmStatus_McbBusy.mask() | reg::kSrbmStatus_McbNonDisplayBusy.mask() |
                               reg::kSrbmStatus_MccBusy.mask() | reg::kSrbmStatus_McdBusy.mask();
  uint32_t bits = 0;
  if (srbm_status & reg::kSrbmStatus_VmcBusy.mask()) bits |= reg::kSrbmSoftReset_SoftResetVmc.mask();
  if (!apu && (srbm_status & kMcBusy)) bits |= reg::kSrbmSoftReset_SoftResetMc.mask();
  return bits;
}

McResetResult mc_soft_reset(AmdPolarisAccess& access, const McAddressMap& map) {
  const uint32_t bits = mc_soft_reset_bits(access.read(reg::kSrbmStatus), access.info().apu);
  if (bits == 0) return McResetResult::NotBusy;
  soft_reset_pulse(access, reg::kSrbmSoftReset, bits, kMcResetDelayUs);
  return mc_program(access, map) == McProgramResult::Ok ? McResetResult::Reset : McResetResult::ProgramFailed;
}

}  // namespace hardware::amd_polaris
