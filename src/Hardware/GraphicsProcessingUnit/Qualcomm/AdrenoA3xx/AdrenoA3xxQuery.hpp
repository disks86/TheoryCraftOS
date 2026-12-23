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

// Occlusion queries of A3xx (docs/Hardware/Qualcomm/AdrenoA3xx.md 11.12, Commands.md CP_SET_CONSTANT):
//
//   - a sample point: CP_SET_CONSTANT with bit 31 sets RB_SAMPLE_COUNT_ADDR = CP_SCRATCH_REG4 (the query buffer base) + offset, then
//     RB_SAMPLE_COUNT_CONTROL = COPY, a draw of 0 points that uses the visibility stream, CP_EVENT_WRITE ZPASS_DONE, and the performance
//     counters enabled again (RBBM_PERFCTR_CTL = 1, VBIF_PERF_CNT_EN = CNT0 | CNT1 | PWRCNT0-2);
//   - the per-bin base: CP_WAIT_FOR_IDLE, CP_SCRATCH_REG4 = the query buffer base (also written by the state restore, 11.2);
//   - the result: the hardware writes 16 64-bit counters (128 bytes) per sample point; the samples passed are the sum of counters 0, 4, 8 and 12 of
//     the end sample minus those of the start sample, accumulated over the bins.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a3xx {

inline constexpr uint32_t kQuerySampleBytes = 128;     // 16 x 64-bit counters
inline constexpr uint32_t kQuerySampleAlignment = 32;  // (RB_SAMPLE_COUNT_ADDR is written as a byte address; Mesa's slots are 128-byte aligned)
inline constexpr uint8_t kOpSetConstant = 0x2d;         // CP_SET_CONSTANT (tagged A2xx in the database, used on A3xx: Commands.md 1)

// A sample point written at query buffer base + `offset` (a multiple of 32). The base is in CP_SCRATCH_REG4.
void emit_query_sample(adreno_cs::StreamWriter& out, uint32_t offset);
// At the start of each bin (and of the batch): CP_WAIT_FOR_IDLE, CP_SCRATCH_REG4 = `base`.
void emit_query_base(adreno_cs::StreamWriter& out, uint32_t base);
// Samples passed between the two sample points (each 128 bytes): sum of counters 0, 4, 8, 12 of `end` minus `start`. False on a short view.
[[nodiscard]] bool query_samples_passed(ConstByteView start, ConstByteView end, uint64_t* passed);

}  // namespace hardware::adreno_a3xx
