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

// The pcode commands Ivy Bridge and Haswell use (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 6 "Pcode mailbox", section 15
// "RPS" and "Ring and CPU minimum frequency table"), over the MemoryAndSubmission unit's mailbox protocol (intel_mem::IntelMemPcode:
// busy check, DATA0/DATA1, the busy-then-sleeping polls, one transaction at a time):
//
//   0x08 write minimum frequency table   gpu | ia << 8 | ring << 16
//   0x09 read minimum frequency table    the same layout (DATA0 carries the GPU frequency in, the entry out)
//   0x0c read overclocking parameters    bit 31 supported, bits 7:0 the overclocked maximum
//   0x1a Haswell dynamic duty cycle      DATA0 = 0 in; bits 15:8 the efficient frequency, clamped to [RPn, RP0]
//
// and the ring / IA frequency table of section 15 with its rounding. Bay Trail has no pcode mailbox (its power unit is behind the IOSF
// sideband): every call answers Unsupported there.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"

namespace hardware::intel_gen7 {

inline constexpr uint8_t kPcodeWriteMinFreqTable = 0x08, kPcodeReadMinFreqTable = 0x09, kPcodeReadOcParams = 0x0c,
                         kPcodeDynamicDutyCycle = 0x1a;
static_assert(kPcodeWriteMinFreqTable == intel_mem::IntelMemPcode::kWriteMinFrequencyTable &&
              kPcodeReadMinFreqTable == intel_mem::IntelMemPcode::kReadMinFrequencyTable &&
              kPcodeReadOcParams == intel_mem::IntelMemPcode::kReadOverclockParams &&
              kPcodeDynamicDutyCycle == intel_mem::IntelMemPcode::kDynamicDutyCycleControl);

// The Gen7 completion codes of section 6: 0 success, 1 illegal command, 2 timed out, 3 illegal data, 0x10 a minimum-frequency-table
// frequency out of range; any other code is UnknownError (section 6 lists no other).
intel_mem::PcodeStatus gen7_pcode_code(uint32_t code);

// One entry of the minimum frequency table: frequencies in 50 MHz (gpu) and 100 MHz (ia, ring) units.
struct MinFrequencyEntry {
  uint8_t gpu = 0, ia = 0, ring = 0;
  constexpr uint32_t pack() const { return uint32_t{gpu} | (uint32_t{ia} << 8) | (uint32_t{ring} << 16); }
  static constexpr MinFrequencyEntry unpack(uint32_t data) {
    return {static_cast<uint8_t>(data), static_cast<uint8_t>(data >> 8), static_cast<uint8_t>(data >> 16)};
  }
};

// The ring and IA frequencies for GPU frequency `g` (section 15). `max_g` the largest GPU frequency value; `dclk` the DCLK register
// (bits 3:0 the memory clock in 266.67 MHz units); `cpu_max_mhz` the CPU's maximum frequency.
//   Haswell:     ring = max(round(dclk x 8 / 3), g x 5 / 4), ia = 0.
//   Ivy Bridge:  ring = 0; ia = round(800 / 100) below g = 15, else round((cpu_max_mhz - (max_g - g) x 180 / 2) / 100) (0 when that is
//                not positive).
MinFrequencyEntry ring_frequency_entry(const Gen7Variant& variant, uint32_t g, uint32_t max_g, uint32_t dclk, uint32_t cpu_max_mhz);

class IntelGen7Pcode {
 public:
  IntelGen7Pcode(intel_mem::IntelMemPcode& mailbox, const Gen7Variant& variant) : mailbox_(mailbox), variant_(variant) {}

  [[nodiscard]] intel_mem::PcodeStatus write_min_frequency(const MinFrequencyEntry& entry);
  // `gpu` in; the firmware's entry for it out.
  [[nodiscard]] intel_mem::PcodeStatus read_min_frequency(uint8_t gpu, MinFrequencyEntry* entry);
  // Command 0x0c: `*supported` bit 31, `*max` bits 7:0 (meaningful only when supported).
  [[nodiscard]] intel_mem::PcodeStatus read_overclocking(bool* supported, uint8_t* max);
  // Command 0x1a (Haswell only; Unsupported elsewhere): RPe clamped to [rpn, rp0]. IllegalData (nothing sent) when rpn > rp0.
  [[nodiscard]] intel_mem::PcodeStatus read_efficient(uint8_t rpn, uint8_t rp0, uint8_t* rpe);
  // Writes the table for every GPU frequency from `max_g` down to `min_g` (section 15). Stops at the first failure. Unsupported on Bay
  // Trail; IllegalData (nothing sent) when min_g > max_g or max_g > 255.
  [[nodiscard]] intel_mem::PcodeStatus program_ring_table(uint32_t min_g, uint32_t max_g, uint32_t dclk, uint32_t cpu_max_mhz,
                                                          uint32_t* written = nullptr);

 private:
  // The wave 1 decoder knows codes of later generations (4, 6, 0x11); on Gen7 they are not listed and read as UnknownError.
  static intel_mem::PcodeStatus gen7(intel_mem::PcodeStatus status);

  intel_mem::IntelMemPcode& mailbox_;
  Gen7Variant variant_;
};

}  // namespace hardware::intel_gen7
