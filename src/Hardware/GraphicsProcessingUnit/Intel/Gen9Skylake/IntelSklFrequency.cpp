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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;
using intel_mem::PcodeStatus;

MemStatus read_timestamp_clock(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity, IntelSklTimestamp* out) {
  *out = IntelSklTimestamp{};
  uint32_t ctc = 0;
  if (!uncore.read32(intel_mem::IntelMemClock::kCtcMode, &ctc)) [[unlikely]] return MemStatus::NoWake;
  if (ctc == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  const MemStatus st = intel_mem::IntelMemClock::read(uncore, &out->clock);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  out->divide_logic = (ctc & intel_mem::IntelMemClock::kCtcSourceDivide) != 0;
  const uint64_t expected_millihertz = uint64_t{features_of(identity).expected_timestamp_khz} * 1'000'000;   // kHz to millihertz
  out->as_expected = out->clock.millihertz == expected_millihertz;
  return MemStatus::Ok;
}

PcodeStatus read_efficient_frequency(intel_mem::IntelMemPcode& pcode, const IntelSklIdentity& identity, uint32_t min_units,
                                     uint32_t max_units, uint32_t* rpe_units) {
  *rpe_units = 0;
  if (identity.lp()) [[unlikely]] return PcodeStatus::Unsupported;
  if (min_units > max_units) [[unlikely]] return PcodeStatus::IllegalData;
  uint32_t data0 = 0;
  const PcodeStatus st = pcode.read(intel_mem::IntelMemPcode::command(kPcodeReadEfficientFrequency), &data0);
  if (st != PcodeStatus::Ok) [[unlikely]] return st;
  uint32_t rpe = units_from_50mhz((data0 >> 8) & 0xFFu);
  rpe = rpe < min_units ? min_units : rpe;
  rpe = rpe > max_units ? max_units : rpe;
  *rpe_units = rpe;
  return PcodeStatus::Ok;
}

PcodeStatus write_ring_frequency_table(intel_mem::IntelMemPcode& pcode, const IntelSklIdentity& identity, uint32_t min_units,
                                       uint32_t max_units, uint32_t* written) {
  if (written) *written = 0;
  if (identity.lp()) [[unlikely]] return PcodeStatus::Unsupported;
  if (min_units > max_units) [[unlikely]] return PcodeStatus::IllegalData;
  const uint32_t low = units_to_50mhz(min_units), high = units_to_50mhz(max_units);
  uint32_t count = 0;
  for (uint32_t gpu = high + 1; gpu-- > low;) {   // from the maximum down to the minimum, inclusive
    const PcodeStatus st = pcode.write(intel_mem::IntelMemPcode::command(kPcodeWriteMinFrequencyTable), ring_frequency_entry(gpu, 0, gpu));
    if (st != PcodeStatus::Ok) [[unlikely]] {
      if (written) *written = count;
      return st;
    }
    ++count;
  }
  if (written) *written = count;
  return PcodeStatus::Ok;
}

}  // namespace hardware::intel_skl
