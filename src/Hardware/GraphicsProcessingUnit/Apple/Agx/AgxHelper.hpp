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

// The helper program, scratch memory and stacks of Agx.md 10.7.
//
// A shader that spills (or uses a stack) asks the hardware for per-subgroup scratch, and the hardware runs the command's helper program
// to answer. The helper is a one-thread program: it rings doorbell 32 for the next request, reads it from the special registers
// helper_op (144) and helper_arg_l (146), and answers with doorbell 48 (accept) or 49 (refuse):
// - op 0, stack allocate: refused when the core's current allocation counter is at the subgroup count (its failure count goes up), else
//   the counter (and the maximum) goes up, the per-size counter of the bucket the argument names goes up, and the four block words of
//   the next free block list are mapped into stack slots 0 to 3;
// - op 1, stack free: refused when the counter is 0, else the counter goes down and slots 0 to 3 are unmapped into that block list
//   (allocation and free are LIFO per core);
// - ops 4 and 5 (threadgroup allocation and free): refused;
// - op 15: the helper-exit fence, then stop;
// - any other op: a zero word stored to 0xdead0000 | (op << 8) (a deliberate fault naming the op), the fence, stop.
// At entry helper_arg_l/h hold the command's 64-bit `data`: the address of the scratch header.
//
// The scratch memory: a header (the subgroup count per core, a pad word, then 128 per-core records of 88 bytes: block-list address, current
// allocation, maximum, failure count, pad, sixteen per-size counters; record n belongs to hardware core id n = cluster x
// next_pow2(cores per cluster) + core), then per core one 16-byte block list record per subgroup, then the blocks. A block holds
// 32 x 4 x (8 << 2 log4) bytes and is aligned to its size; a subgroup has up to four.
//
// Facts taken from Mesa where 10.7 is silent (listed in the status file): a doorbell is the pair jmp_if_skipping_doorbell (offset 6) and
// doorbell; the helper-exit fence is memory_barrier, unknown_barrier_1, memory_barrier_2, unknown_barrier_2, memory_barrier_3; map and
// unmap name the stack slot in their `v` field with `target` 0; the special registers are read as 32-bit values. The bucket argument is
// masked to 0..15 so a request outside the hardware's range cannot write past the record. The block size is the smallest that serves the
// stage with at most four blocks (any choice works: the helper maps what the block lists hold).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxJob.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::agx {

inline constexpr uint32_t kAgxHelperDoorbellNext = 32;
inline constexpr uint32_t kAgxHelperDoorbellAccept = 48;
inline constexpr uint32_t kAgxHelperDoorbellRefuse = 49;

enum class AgxHelperOp : uint32_t { StackAllocate = 0, StackFree = 1, ThreadgroupAllocate = 4, ThreadgroupFree = 5, End = 15 };
inline constexpr uint32_t kAgxHelperFaultBase = 0xdead0000u;

inline constexpr uint32_t kAgxScratchCores = 128;            // records in the header
inline constexpr uint32_t kAgxScratchCoreRecordBytes = 88;
inline constexpr uint32_t kAgxScratchHeaderBytes = 8 + kAgxScratchCores * kAgxScratchCoreRecordBytes;
inline constexpr uint32_t kAgxScratchMaxSubgroups = 128;     // per core
inline constexpr uint32_t kAgxScratchBlockListBytes = 16;    // one per subgroup: four block words
inline constexpr uint32_t kAgxScratchSizeBuckets = 16;
inline constexpr uint32_t kAgxScratchMaxLog4 = 6;
inline constexpr uint32_t kAgxScratchMaxBlocks = 4;
inline constexpr uint32_t kAgxScratchThreads = 32;
inline constexpr uint32_t kAgxScratchUnitDwords = 8;         // dwords per thread of a log4 = 0 block

// Offsets inside a per-core record.
inline constexpr uint32_t kAgxScratchRecordBlockList = 0;
inline constexpr uint32_t kAgxScratchRecordCurrent = 8;
inline constexpr uint32_t kAgxScratchRecordMaximum = 12;
inline constexpr uint32_t kAgxScratchRecordFailures = 16;
inline constexpr uint32_t kAgxScratchRecordCounters = 24;

// The `cfg` bit of a command's helper fields saying that the preamble (preshader) uses scratch too.
inline constexpr uint32_t kAgxHelperPreambleScratch = 1u << 16;

// The USC Registers record's Spill size for `dwords` of scratch per thread: 0 for none, else 1 + ceil(log2(ceil(dwords / 8))), at most 15.
uint32_t agx_spill_size_bucket(uint32_t dwords);

// Builds the helper program into `code` (replacing its contents); `*general_halves` is its register count in halves (a multiple of 8).
[[nodiscard]] gpu::ShaderError agx_helper_program(ByteBuffer& code, uint32_t* general_halves, const char** message);

// The cores of the GPU and what one stage's shaders need.
struct AgxScratchConfig {
  uint32_t clusters = 0;                 // 1..kMaxClusters
  uint32_t cores_per_cluster = 0;        // the chip's maximum per cluster (sets the core id stride)
  ArrayView<const uint32_t> core_masks;  // one per cluster: the cores that exist
  uint32_t subgroups = 0;                // per core, 1..128
  uint32_t dwords = 0;                   // scratch per thread, >= 1
};

struct AgxScratchLayout {
  uint32_t log4 = 0;
  uint32_t blocks = 0;                   // per subgroup, 1..4
  uint64_t block_bytes = 0;
  uint32_t dwords = 0;                   // what a subgroup's blocks hold per thread (>= the config's)
  uint32_t bucket = 0;                   // the Spill size of the config's dwords
  uint32_t cores = 0;                    // cores that exist
  uint32_t subgroups = 0;
  uint64_t lists_offset = 0;             // the block lists: cores x subgroups x 16 bytes, core by ascending core id
  uint64_t blocks_offset = 0;            // aligned to block_bytes
  uint64_t total_bytes = 0;
  uint64_t alignment = 0;                // the GPU address of the memory must be aligned to this (block_bytes, at least 16 KiB)
};

// Plans the scratch memory. Invalid for a bad configuration (no cores, a core id past 127, more than 128 subgroups, a mask bit past the
// cores per cluster); Range when one subgroup would need more than four blocks of the largest size.
[[nodiscard]] Status agx_scratch_plan(const AgxScratchConfig& config, AgxScratchLayout& layout);

// Writes the header and block lists into `memory` (the CPU view of the memory at GPU address `gpu_base`, `layout.total_bytes` long) and
// clears every counter. The blocks are not cleared (scratch needs no initial value). Invalid when the view is too small or the address
// misaligned.
[[nodiscard]] Status agx_scratch_write(const AgxScratchConfig& config, const AgxScratchLayout& layout, uint64_t gpu_base, ByteView memory);
// The same for a view of only the header and block lists (`layout.blocks_offset` bytes at gpu_base): what a CPU writes when the blocks are
// in GPU memory it does not copy.
[[nodiscard]] Status agx_scratch_write_lists(const AgxScratchConfig& config, const AgxScratchLayout& layout, uint64_t gpu_base, ByteView memory);

// The counters of one core's record, read back (for statistics and tests). False when `core_id` is past the header or the view too small.
struct AgxScratchCoreState {
  uint64_t block_list = 0;
  uint32_t current = 0, maximum = 0, failures = 0;
  uint32_t counters[kAgxScratchSizeBuckets] = {};
};
[[nodiscard]] bool agx_scratch_core_state(ConstByteView memory, uint32_t core_id, AgxScratchCoreState& out);

// A command's helper fields: `binary` the helper's code address with bit 0 (present), `cfg` the preamble bit, `data` the scratch
// header. False when the code address is 0, odd, or above 32 bits.
[[nodiscard]] bool agx_helper_fields(uint64_t helper_code, bool preamble_scratch, uint64_t scratch_header, AgxHelperProgram& out);

}  // namespace hardware::agx
