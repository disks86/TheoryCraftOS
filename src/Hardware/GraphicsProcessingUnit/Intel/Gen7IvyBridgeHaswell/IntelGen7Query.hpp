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

// Queries on the render engine (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md sections 5, 10 and 11): occlusion (PS depth count by a
// PIPE_CONTROL post-sync write with depth stall), timestamps and elapsed time (PIPE_CONTROL timestamp write after a CS stall; the
// counter is 32 bits at 12.5 MHz, section 5), the pipeline statistics counters of section 5 (generated table) and the stream-output
// counters GEN7_SO_NUM_PRIMS_WRITTEN(n) / GEN7_SO_PRIM_STORAGE_NEEDED(n) (64-bit registers read with two MI_STORE_REGISTER_MEMs each,
// after a CS stall), and the stream-output overflow test (primitives needed differ from primitives written).
//
// A query owns a slot in memory: the begin values, the end values, then an availability dword that a final PIPE_CONTROL write
// immediate sets to 1 once the end values are written. emit_query_begin / emit_query_end write the commands into the batch (checking
// the room for the whole sequence first, so a failure writes nothing and leaves the PIPE_CONTROL count unchanged); query_result
// turns a slot the GPU wrote into the API value.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

// In the order of doc::kStatisticRegisters.
enum class Statistic : uint8_t {
  HsInvocations, DsInvocations, IaVertices, IaPrimitives, VsInvocations, GsInvocations, GsPrimitives, ClipperInvocations,
  ClipperPrimitives, PsInvocations, PsDepthCount, GpgpuThreads, Count
};
uint32_t statistic_register(Statistic statistic);

inline constexpr uint32_t kSoNumPrimsWritten = 0x5200, kSoPrimStorageNeeded = 0x5240;   // + 8n, n = 0..3
inline constexpr uint32_t kSoStreams = 4;

enum class QueryKind : uint8_t {
  Occlusion,          // samples that passed the depth and stencil tests between begin and end
  Timestamp,          // the time at end (ns of the 32-bit counter; begin writes nothing)
  TimeElapsed,        // ns between begin and end
  PipelineStatistic,  // the change of one counter
  SoPrimitivesWritten,
  SoPrimitivesNeeded,
  SoOverflow,         // 1 when a stream needed more primitives than it wrote
};

struct Query {
  QueryKind kind = QueryKind::Occlusion;
  Statistic statistic = Statistic::IaVertices;   // PipelineStatistic
  uint32_t stream = 0;                           // the stream-output kinds: 0..3
  uint32_t address = 0;                          // the slot, 8-byte aligned
  bool ggtt = false;                             // the slot's address is a GGTT address (a privileged batch); else PPGTT
};

// The slot: values x 8 bytes of begin values, the same of end values, then the availability dword (padded to 8 bytes).
uint32_t query_values(QueryKind kind);
uint32_t query_slot_bytes(QueryKind kind);
uint32_t query_available_offset(QueryKind kind);

[[nodiscard]] intel_mem::MemStatus emit_query_begin(intel_mem::IntelMemCommandWriter& w, IntelGen7PipeControl& stream, const Query& query);
[[nodiscard]] intel_mem::MemStatus emit_query_end(intel_mem::IntelMemCommandWriter& w, IntelGen7PipeControl& stream, const Query& query);

// The API value of a slot the GPU wrote (`slot` holds query_slot_bytes / 4 dwords). NotReady while the availability dword is 0.
[[nodiscard]] intel_mem::MemStatus query_result(const Gen7Variant& variant, const Query& query, ArrayView<const uint32_t> slot, uint64_t* value);

}  // namespace hardware::intel_gen7
