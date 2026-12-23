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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvdDpm.hpp"

namespace hardware::amd_radeon {

uint32_t ci_uvd_boot_level(bool smu_uvd_dpm, uint32_t entries) { return smu_uvd_dpm || entries == 0 ? 0 : entries - 1; }

uint32_t ci_uvd_enabled_mask(ArrayView<const uint32_t> voltages, uint32_t max_vddc, bool uvd_dpm) {
  uint32_t mask = 0;
  const uint64_t count = voltages.size() < 32 ? voltages.size() : 32;   // (levels are bits of a 32-bit mask)
  for (uint64_t i = count; i-- > 0;) {
    if (voltages[i] > max_vddc) continue;
    mask |= 1u << i;
    if (!uvd_dpm) break;   // only the highest level the voltage allows
  }
  return mask;
}

UvdStatus AmdRadeonCiUvdDpm::set_active(IAmdRadeonSmu& smu, bool active, uint32_t boot_level, uint32_t enabled_mask) {
  if (active) {
    uint32_t table = 0;
    if (!smu.smc_read(kCiDpmTable475, &table)) [[unlikely]] return UvdStatus::SmuFailed;
    table = (table & 0x00ffffffu) | (boot_level & 0xff) << 24;
    if (!smu.smc_write(kCiDpmTable475, table)) [[unlikely]] return UvdStatus::SmuFailed;
    if (!smu.smc_message_with_parameter(smc_msg::kUvdDpmSetEnabledMask, enabled_mask)) [[unlikely]] return UvdStatus::SmuFailed;
    if (!took_level0_ && (mclk_mask_ & 1) != 0) {
      if (!smu.smc_message_with_parameter(smc_msg::kMclkDpmSetEnabledMask, mclk_mask_ & ~1u)) [[unlikely]] return UvdStatus::SmuFailed;
      mclk_mask_ &= ~1u;
      took_level0_ = true;
    }
    if (!smu.smc_message(smc_msg::kUvdDpmEnable)) [[unlikely]] return UvdStatus::SmuFailed;
    active_ = true;
    return UvdStatus::Ok;
  }
  if (took_level0_) {
    if (!smu.smc_message_with_parameter(smc_msg::kMclkDpmSetEnabledMask, mclk_mask_ | 1u)) [[unlikely]] return UvdStatus::SmuFailed;
    mclk_mask_ |= 1u;
    took_level0_ = false;
  }
  if (!smu.smc_message(smc_msg::kUvdDpmDisable)) [[unlikely]] return UvdStatus::SmuFailed;
  active_ = false;
  return UvdStatus::Ok;
}

UvdStatus kv_uvd_power_gate(AmdRadeonUvd& uvd, AmdRadeonRegisterAccess& access, IAmdRadeonSmu& smu, bool gate, const KvUvdPowerGate& state) {
  const AmdRadeonChip& chip = access.chip();
  if (!(chip.is(Family::Kaveri) || chip.is(Family::Kabini) || chip.is(Family::Mullins))) [[unlikely]] return UvdStatus::Unsupported;
  if (gate) {
    if (state.active_streams != 0) return UvdStatus::Busy;   // (the documented rule: no gating under a running decode)
    uvd.stop();
    const UvdStatus cg = uvd_clock_gating(access, false);
    if (cg != UvdStatus::Ok) [[unlikely]] return cg;
    if (!smu.smc_message(smc_msg::kUvdDpmDisable)) [[unlikely]] return UvdStatus::SmuFailed;
    return smu.smc_message(smc_msg::kUvdPowerOff) ? UvdStatus::Ok : UvdStatus::SmuFailed;
  }
  if (state.ring == nullptr || !state.ring->ready()) [[unlikely]] return UvdStatus::BadRing;
  if (!smu.smc_message(smc_msg::kUvdPowerOn)) [[unlikely]] return UvdStatus::SmuFailed;
  UvdStatus status = uvd.resume();
  uint32_t wptr = 0;
  if (status == UvdStatus::Ok) status = uvd.start(state.ring_address, state.ring->size_words() * 4, &wptr);
  if (status == UvdStatus::Ok && !state.ring->restart_at(wptr)) [[unlikely]] {
    uvd.stop();
    status = UvdStatus::BadRing;
  }
  if (status != UvdStatus::Ok) [[unlikely]] {
    (void)smu.smc_message(smc_msg::kUvdPowerOff);   // back to gated: nothing left powered
    return status;
  }
  status = uvd_clock_gating(access, true);
  if (status == UvdStatus::Ok &&
      !smu.smc_message_with_parameter(smc_msg::kUvdDpmSetEnabledMask, kv_uvd_dpm_mask(state.boot_level, state.all_levels))) [[unlikely]] {
    status = UvdStatus::SmuFailed;
  }
  if (status == UvdStatus::Ok && !smu.smc_message(smc_msg::kUvdDpmEnable)) [[unlikely]] status = UvdStatus::SmuFailed;
  if (status != UvdStatus::Ok) [[unlikely]] {
    uvd.stop();
    (void)uvd_clock_gating(access, false);
    (void)smu.smc_message(smc_msg::kUvdPowerOff);
  }
  return status;
}

}  // namespace hardware::amd_radeon
