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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Frequency.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

static_assert(frequency_ratio_to_mhz(0) == 0 && frequency_ratio_to_mhz(1) == 17 && frequency_ratio_to_mhz(2) == 33 &&
              frequency_ratio_to_mhz(3) == 50 && frequency_ratio_to_mhz(72) == 1200 && frequency_ratio_to_mhz(0x1FF) == 8517);

namespace {

constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }
// round(mhz / 50), as the ring table takes its steps.
constexpr uint32_t ring_step(uint32_t mhz) { return (mhz + kRingTableStepMhz / 2) / kRingTableStepMhz; }

}  // namespace

Xe2FrequencyCaps read_frequency_caps(IntelXe2Mmio& mmio, Gt gt) {
  const bool media = gt == Gt::Media;
  Xe2FrequencyCaps caps;
  const uint32_t cap = mmio.read32(media ? reg::kMtlMediapStateCap : reg::kMtlRpStateCap);
  if (cap == 0xFFFFFFFFu) [[unlikely]] {
    caps.dead = true;
    return caps;
  }
  caps.rp0_mhz = frequency_ratio_to_mhz(reg::kMtlRp0CapMask.take(cap));
  caps.rpn_mhz = frequency_ratio_to_mhz(reg::kMtlRpnCapMask.take(cap));
  caps.rpe_mhz = frequency_ratio_to_mhz(reg::kMtlRpeMask.take(mmio.read32(media ? reg::kMtlMpeFrequency : reg::kMtlGtRpeFrequency)));
  caps.rpa_mhz = frequency_ratio_to_mhz(reg::kMtlRpaMask.take(mmio.read32(media ? reg::kMtlMpaFrequency : reg::kMtlGtRpaFrequency)));
  return caps;
}

uint32_t read_actual_frequency_mhz(IntelXe2Mmio& mmio, Gt gt) {
  return frequency_ratio_to_mhz(reg::kMtlCagfMask.take(mmio.read_gt(gt, reg::kMtlMirrorTargetWp1)));
}

RingTableResult send_ring_frequency_table(IntelXe2Pcode& pcode, const Xe2FrequencyCaps& caps) {
  RingTableResult result;
  const uint32_t first = ring_step(caps.rpn_mhz);
  const uint32_t last = ring_step(caps.rp0_mhz);
  if (last <= first) {
    result.skipped = true;
    return result;
  }
  for (uint32_t f = first; f <= last; ++f) {
    PcodeCommand command;
    command.command = pcode::kWriteMinFreqTable;
    command.data0 = (f << kRingRatioShift) | f;
    const PcodeStatus status = pcode.run(command);
    if (status != PcodeStatus::Ok) [[unlikely]] {
      result.status = status;
      return result;
    }
    ++result.entries;
  }
  return result;
}

uint32_t minimum_frequency_floor_mhz(const Xe2Identity& identity, Gt gt) {
  const bool platform_rule = gt == Gt::Primary &&
                             (identity.platform == Xe2Platform::Battlemage || identity.platform == Xe2Platform::CrescentIsland);
  const bool device_rule = device_workarounds(identity).min_frequency_1200_14022085890;
  return (platform_rule || device_rule) ? kMinimumFloorMhz : 0;
}

Xe2FrequencyLimits start_limits(const Xe2FrequencyCaps& caps, Xe2FrequencyLimits requested, uint32_t floor_mhz) {
  Xe2FrequencyLimits l;
  l.max_mhz = min_u32(requested.max_mhz != 0 ? requested.max_mhz : caps.rp0_mhz, caps.rp0_mhz);
  l.min_mhz = requested.min_mhz != 0 ? requested.min_mhz : caps.rpn_mhz;
  l.min_mhz = max_u32(l.min_mhz, min_u32(floor_mhz, caps.rp0_mhz));
  l.min_mhz = min_u32(l.min_mhz, caps.rp0_mhz);
  return l;
}

Xe2FrequencyLimits ggtt_restore_limits(const Xe2FrequencyCaps& caps, Gt gt, bool applies, Xe2FrequencyLimits current) {
  if (!applies) return current;
  const uint32_t cap = gt == Gt::Media ? kGgttRestoreCapMediaMhz : kGgttRestoreCapPrimaryMhz;
  return Xe2FrequencyLimits{min_u32(caps.rpe_mhz, cap), min_u32(caps.rp0_mhz, cap)};
}

}  // namespace hardware::intel_xe2
