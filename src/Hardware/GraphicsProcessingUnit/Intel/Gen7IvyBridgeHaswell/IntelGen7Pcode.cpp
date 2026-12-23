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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Pcode.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IntelMemPcode;
using intel_mem::PcodeStatus;

PcodeStatus gen7_pcode_code(uint32_t code) {
  switch (code & 0xFFu) {
    case 0x00: return PcodeStatus::Ok;
    case 0x01: return PcodeStatus::IllegalCommand;
    case 0x02: return PcodeStatus::FirmwareTimeout;
    case 0x03: return PcodeStatus::IllegalData;
    case 0x10: return PcodeStatus::MinFrequencyRatioOutOfRange;
    default: return PcodeStatus::UnknownError;
  }
}

PcodeStatus IntelGen7Pcode::gen7(PcodeStatus status) {
  switch (status) {
    case PcodeStatus::IllegalSubcommand: case PcodeStatus::Locked: case PcodeStatus::Rejected: case PcodeStatus::Unimplemented:
      return PcodeStatus::UnknownError;
    default: return status;
  }
}

MinFrequencyEntry ring_frequency_entry(const Gen7Variant& variant, uint32_t g, uint32_t max_g, uint32_t dclk, uint32_t cpu_max_mhz) {
  MinFrequencyEntry entry;
  entry.gpu = static_cast<uint8_t>(g);
  if (variant.hsw()) {
    const uint32_t min_ring = ((dclk & 0xFu) * 8 + 1) / 3;   // round(memory clock x 8 / 3), 100 MHz units
    const uint32_t scaled = g * 5 / 4;
    const uint32_t ring = min_ring > scaled ? min_ring : scaled;
    entry.ring = static_cast<uint8_t>(ring > 0xFFu ? 0xFFu : ring);
    return entry;
  }
  if (g < 15) {
    entry.ia = 8;   // 800 MHz
    return entry;
  }
  const int64_t mhz = int64_t{cpu_max_mhz} - int64_t{max_g > g ? max_g - g : 0} * 180 / 2;
  const int64_t ia = mhz <= 0 ? 0 : (mhz + 50) / 100;
  entry.ia = static_cast<uint8_t>(ia > 0xFF ? 0xFF : ia);
  return entry;
}

PcodeStatus IntelGen7Pcode::write_min_frequency(const MinFrequencyEntry& entry) {
  if (variant_.byt()) [[unlikely]] return PcodeStatus::Unsupported;
  return gen7(mailbox_.write(IntelMemPcode::command(kPcodeWriteMinFreqTable), entry.pack()));
}

PcodeStatus IntelGen7Pcode::read_min_frequency(uint8_t gpu, MinFrequencyEntry* entry) {
  if (variant_.byt()) [[unlikely]] return PcodeStatus::Unsupported;
  uint32_t data = gpu;
  const PcodeStatus status = gen7(mailbox_.read(IntelMemPcode::command(kPcodeReadMinFreqTable), &data));
  if (status != PcodeStatus::Ok) [[unlikely]] return status;
  *entry = MinFrequencyEntry::unpack(data);
  return PcodeStatus::Ok;
}

PcodeStatus IntelGen7Pcode::read_overclocking(bool* supported, uint8_t* max) {
  if (variant_.byt()) [[unlikely]] return PcodeStatus::Unsupported;
  uint32_t data = 0;
  const PcodeStatus status = gen7(mailbox_.read(IntelMemPcode::command(kPcodeReadOcParams), &data));
  if (status != PcodeStatus::Ok) [[unlikely]] return status;
  *supported = (data & (1u << 31)) != 0;
  *max = static_cast<uint8_t>(data);
  return PcodeStatus::Ok;
}

PcodeStatus IntelGen7Pcode::read_efficient(uint8_t rpn, uint8_t rp0, uint8_t* rpe) {
  if (!variant_.hsw()) [[unlikely]] return PcodeStatus::Unsupported;
  if (rpn > rp0) [[unlikely]] return PcodeStatus::IllegalData;
  uint32_t data = 0;   // DATA0 = 0 going in
  const PcodeStatus status = gen7(mailbox_.read(IntelMemPcode::command(kPcodeDynamicDutyCycle), &data));
  if (status != PcodeStatus::Ok) [[unlikely]] return status;
  const uint8_t value = static_cast<uint8_t>(data >> 8);
  *rpe = value < rpn ? rpn : (value > rp0 ? rp0 : value);
  return PcodeStatus::Ok;
}

PcodeStatus IntelGen7Pcode::program_ring_table(uint32_t min_g, uint32_t max_g, uint32_t dclk, uint32_t cpu_max_mhz, uint32_t* written) {
  if (written) *written = 0;
  if (variant_.byt()) [[unlikely]] return PcodeStatus::Unsupported;
  if (min_g > max_g || max_g > 0xFFu) [[unlikely]] return PcodeStatus::IllegalData;
  for (uint32_t g = max_g + 1; g-- > min_g;) {
    const PcodeStatus status = write_min_frequency(ring_frequency_entry(variant_, g, max_g, dclk, cpu_max_mhz));
    if (status != PcodeStatus::Ok) [[unlikely]] return status;
    if (written) ++*written;
  }
  return PcodeStatus::Ok;
}

}  // namespace hardware::intel_gen7
