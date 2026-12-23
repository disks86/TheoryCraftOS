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

// The golden render state of docs/Hardware/Intel/Gen9Skylake.md section 7.4: the "null" batch that emits every piece of
// non-pipelined 3D state once with harmless values, run once in a fresh render context before it is copied as the template of every
// later one (7.1 step 10), and the MEDIA_POOL_STATE batch for parts with pooled EUs.
//
// Layout of the buffer (one GGTT object, page aligned, run as a privileged batch):
//
//   0                 the golden batch: the commands of 7.4 steps 1 to 10, then MI_BATCH_BUFFER_END
//   pool_offset       (pooled EU only) MI_NOOP to a 64-byte boundary, MEDIA_POOL_STATE, MI_BATCH_BUFFER_END, MI_NOOP to 8 bytes
//   state_offset      the indirect state the pointers of step 9 name, 64-byte aligned: the CC viewport (depth range 0 to 1), then a
//                     zeroed block that every other state pointer shares
//
// Every packet is built from the generated tables (IntelSklPackets.hpp), so its header and length follow the Commands companion.
// The general, surface, dynamic and instruction state bases of STATE_BASE_ADDRESS are the buffer itself, so the state pointers are
// offsets into it. 3DSTATE_DX9_CONSTANT_BUFFER_POOL_ALLOC of step 4 has no encoding in any companion and is left out (status file).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_skl {

struct GoldenBatchLayout {
  uint32_t batch_bytes = 0;    // the golden batch, up to and including its MI_BATCH_BUFFER_END
  uint32_t pool_offset = 0;    // the MEDIA_POOL_STATE batch (0: none)
  uint32_t pool_bytes = 0;     // its length, rounded up to 8 bytes
  uint32_t state_offset = 0;   // the indirect state
  uint32_t cc_viewport_offset = 0;
  uint32_t zero_state_offset = 0;
  uint32_t total_bytes = 0;    // everything the buffer must hold
};

// Values the batch carries (7.4).
inline constexpr uint32_t kPipelineSelect3d = 0x69040300u;    // mask bits 9:8 set, selection 0
inline constexpr uint32_t kGoldenUrbVs = 0x08010040u;         // starting address 4, entry size 1, 64 entries
inline constexpr uint32_t kGoldenUrbOther = 0x1E000000u;      // starting address 15, no entries
inline constexpr uint32_t kGoldenVertexBuffers = 33;
inline constexpr uint32_t kGoldenVertexElements = 34;
inline constexpr uint32_t kGoldenZeroStateBytes = 128;        // covers the largest state read through a shared pointer (BLEND_STATE)
inline constexpr uint32_t kOneFloat = 0x3F800000u;            // 1.0f, the CC viewport's maximum depth

// Builds the golden batch (and the pool batch when `pooled_eu`) into `buffer`, whose GPU address is `gpu_address` (page aligned: the
// state bases take address bits 63:12). The whole buffer is cleared first. BadArgument for an unaligned address or a null layout;
// NoSpace when the buffer is too small (layout->total_bytes is then still the size it needs when the commands fit).
[[nodiscard]] intel_mem::MemStatus build_golden_batch(const intel_mem::IntelMemCommands& commands, ArrayView<uint32_t> buffer,
                                                      uint64_t gpu_address, bool pooled_eu, GoldenBatchLayout* layout);

// The ring commands that run the batch (7.4): an MI_BATCH_BUFFER_START (privileged, GGTT) of the golden batch and, with a pool batch,
// a second one of it right after.
[[nodiscard]] intel_mem::MemStatus emit_golden_start(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                     uint64_t gpu_address, const GoldenBatchLayout& layout);

}  // namespace hardware::intel_skl
