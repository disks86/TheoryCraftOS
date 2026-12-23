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

// The hazard rules of docs/Hardware/Qualcomm/Ir3ShaderIsa.md section 6.1, as data a scheduler and legaliser query: the fixed delay an
// ALU result needs before each kind of consumer, which scoreboard ((ss) or (sy)) a variable-latency producer sets, which instructions
// read their sources late (write-after-read), and the two ways to fill delay slots ((rptN)nop and the A6xx+ (nopN) modifier).
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3EncodingTable.hpp"

namespace hardware::adreno_ir3 {

// The scoreboard a result is tracked by: none (fixed latency or no register result), (ss) "short", (sy) "long".
enum class Sync : uint8_t { None, Short, Long };

// The scoreboard an instruction's register (or constant) result sets. `real_destination`: false for the forms that write no register
// (resinfo/resbase and ldc without a destination are not tracked). ldc.k/ldg.k (constant writes) are Long, stc/stsc Short.
Sync result_sync(Encoding e, bool real_destination = true);

// The flag an instruction must carry when it overwrites a source register of `reader` that is still outstanding (write-after-read):
// Long for (sy) producers, Short for the other instructions that read their sources late (cat4, cat5 and cat6 memory, stc), else None.
Sync write_after_read_sync(Encoding reader);

// Whether the encoding has the (ss) bit (cat0-cat4 and cat7); cat5 and cat6 do not, so their wait goes on a preceding (ss)nop.
bool has_ss_bit(Encoding e);
// Fixed-latency producers: cat1, cat2 and cat3.
bool is_alu(Encoding e);

struct DelayQuery {
  Encoding producer = Encoding::Nop;
  Encoding consumer = Encoding::Nop;
  uint8_t source = 1;                   // which source of the consumer reads the value (1-based; source 3 of mad* is read late)
  bool half_full_mismatch = false;      // merged registers: an ALU consumer reads a half value produced as full, or the reverse
  bool address_register = false;        // the value is a0.x/a1.x written by mov/mova
  bool scalar_alu_same_size = false;    // scalar-ALU consumer of a scalar-ALU result of the same size (A6xx gen3+)
};

// The instruction slots needed between a fixed-latency producer and its consumer (6.1). 0 when the producer is not an ALU instruction
// (its result is tracked by a scoreboard instead), for an `end`/`chmask` consumer, and for the scalar-ALU case on chips with it.
uint32_t required_delay(const ChipInfo& chip, const DelayQuery& query);

// The (rptN)nop that fills `slots` slots (1..6): REPEAT = slots - 1. Larger gaps take several nops.
[[nodiscard]] bool nop_for_slots(uint32_t slots, uint64_t* word);

// Puts the A6xx+ (nopN) modifier (N = 1..3 extra nop slots after the instruction) on a cat2 or cat3 word: SRC1_R (bit 43) and SRC2_R
// (bit 51 in cat2, bit 15 in cat3) hold N when REPEAT is 0. False (word unchanged) before A6xx, on other categories, for N outside
// 0..3, when the word has a repeat, or when the relative-source bits are already in use.
[[nodiscard]] bool set_nop_modifier(const ChipInfo& chip, Encoding e, uint32_t n, uint64_t* word);
// The (nopN) count of a cat2/cat3 word on A6xx+ (0 when REPEAT is set, since the bits then mean relative sources).
uint32_t nop_modifier(const ChipInfo& chip, Encoding e, uint64_t word);

// Soft latencies the scheduler uses (6.1, measured on A6xx with cached data), in nop slots. `fragment_or_compute` selects the
// double-rate column. `components` is 1..4 for textures and loads.
uint32_t soft_latency(Encoding producer, bool fragment_or_compute, uint32_t components);

}  // namespace hardware::adreno_ir3
