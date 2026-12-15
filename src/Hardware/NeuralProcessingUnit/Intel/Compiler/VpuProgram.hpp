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

#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Intel/Compiler/VpuMatmul.hpp"
#include "Utility/ArrayView.hpp"

// The parts of the compiler the generations share, for its own files and its test.
namespace hardware::vpu {

// A structure of the firmware's in memory, written little endian field by field. Writes outside it are stopped by the view's check.
class Fields {
 public:
  explicit Fields(ArrayView<uint8_t> bytes) : bytes_(bytes) {}
  void u8(uint64_t at, uint8_t v) { bytes_[at] = v; }
  void u16(uint64_t at, uint16_t v) { put(at, v, 2); }
  void u32(uint64_t at, uint32_t v) { put(at, v, 4); }
  void u64(uint64_t at, uint64_t v) { put(at, v, 8); }
  void word(uint32_t index, uint32_t v) { u32(uint64_t{index} * 4, v); }  // a register
  // A list: where it is and how many it holds.
  void reference(uint64_t at, uint64_t address, uint64_t count) {
    u64(at + 24, count ? address : 0);
    u64(at + 32, count);
  }

 private:
  void put(uint64_t at, uint64_t v, uint32_t bytes) {
    const ArrayView<uint8_t> to = bytes_.subview(at, bytes);
    for (uint32_t i = 0; i < bytes; ++i) to[i] = static_cast<uint8_t>(v >> (8 * i));
  }
  ArrayView<uint8_t> bytes_;
};

// The barriers. Each step has up to three: Loaded (its numbers are in the tile), Computed, and Stored (its sums are out, so the buffer is free), the last only
// when a later step uses the same buffers. They are numbered in the order of the steps; the hardware's few barriers are used in turn, number modulo ring.
struct Schedule {
  static constexpr uint32_t kNone = UINT32_MAX;

  explicit Schedule(const MatmulShape& shape);
  uint32_t steps, distance;  // distance: how many steps later the same buffers are used again
  uint32_t reused;           // the first steps, whose buffers a later one takes
  uint32_t ring;             // the hardware's barriers

  uint32_t tile(uint32_t step) const { return step % tiles_; }
  uint32_t buffer(uint32_t step) const { return step / tiles_ % MatmulShape::kBuffers; }
  bool first_use(uint32_t step) const { return step < distance; }
  uint32_t loaded(uint32_t step) const { return 2 * step + (step < reused ? step : reused); }
  uint32_t computed(uint32_t step) const { return loaded(step) + 1; }
  uint32_t stored(uint32_t step) const { return step < reused ? loaded(step) + 2 : kNone; }
  uint32_t barriers() const { return 2 * steps + reused; }
  uint32_t loads(uint32_t step) const { return 2 + first_use(step); }  // weights, vectors, and the weight table once

 private:
  uint32_t tiles_;
};

// What a task waits for and updates (Schedule::kNone for no barrier), and the two numbers the firmware manages its barriers by.
struct TaskBarriers {
  uint32_t wait[2] = {Schedule::kNone, Schedule::kNone};
  uint32_t update = Schedule::kNone;

  uint64_t wait_mask(uint32_t ring) const { return bit(wait[0], ring) | bit(wait[1], ring); }
  uint64_t update_mask(uint32_t ring) const { return bit(update, ring); }
  // The task may start only after the barriers below this number have been set up.
  uint32_t start_after() const;
  // The barrier after whose end the task's descriptor may be overwritten.
  uint32_t clean_after(uint32_t barriers) const { return update == Schedule::kNone ? barriers - 1 : update; }

 private:
  static uint64_t bit(uint32_t barrier, uint32_t ring) { return barrier == Schedule::kNone ? 0 : uint64_t{1} << (barrier % ring); }
};
TaskBarriers load_barriers(const Schedule& schedule, uint32_t step);
TaskBarriers compute_barriers(const Schedule& schedule, uint32_t step);
TaskBarriers store_barriers(const Schedule& schedule, uint32_t step);

// One copy between memory and a tile. `cmx` is an offset into the tile's workspace.
struct Copy {
  uint64_t memory;
  uint32_t cmx;
  uint32_t bytes;
};
Copy table_copy(const MatmulShape& shape, const MatmulAddresses& at, uint32_t step);
Copy weights_copy(const MatmulShape& shape, const MatmulAddresses& at, uint32_t step);
Copy inputs_copy(const MatmulShape& shape, const MatmulAddresses& at, uint32_t step);
Copy results_copy(const MatmulShape& shape, const MatmulAddresses& at, uint32_t step);

// A tile's buffers, as offsets into its workspace.
struct TileBuffers {
  static constexpr uint32_t kWeightsBytes = MatmulShape::kChunkRows * MatmulShape::kDepth;
  static constexpr uint32_t kResultsBytes = MatmulShape::kChunkRows * MatmulShape::kMostVectors * 4;
  static constexpr uint32_t kInputsBytes = MatmulShape::kMostVectors * MatmulShape::kDepth;
  static constexpr uint32_t kTableBytes = static_cast<uint32_t>(kWeightTableBytes);
  static constexpr uint32_t kSetBytes = kWeightsBytes + kResultsBytes + kInputsBytes + kTableBytes;
  static constexpr uint32_t kBytes = kSetBytes * MatmulShape::kBuffers;

  static constexpr uint32_t weights(uint32_t buffer) { return buffer * kSetBytes; }
  static constexpr uint32_t results(uint32_t buffer) { return weights(buffer) + kWeightsBytes; }
  static constexpr uint32_t inputs(uint32_t buffer) { return results(buffer) + kResultsBytes; }
  static constexpr uint32_t table(uint32_t buffer) { return inputs(buffer) + kInputsBytes; }
};

// How the multipliers are divided: over 16, 8 or 4 positions at a time, each with 16 rows.
struct DpuGrid {
  uint32_t odu, idu;  // the codes of the unit that writes and the one that reads
};
DpuGrid dpu_grid(const MatmulShape& shape);

// Where the parts of a program are, from its start.
struct ProgramLayout {
  static constexpr uint32_t kCommandBytes = 256;     // the command buffer: header, the area for a preempted context, commands
  static constexpr uint32_t kInferenceBytes = 384;   // the host parsed inference, the same for both generations
  static constexpr uint32_t kBarrierBytes = 12;      // a barrier's set-up, likewise
  static constexpr uint32_t kReferenceBytes = 40;

  explicit ProgramLayout(const MatmulShape& shape);
  uint64_t inference = 0, mapped = 0, loads = 0, stores = 0, invariants = 0, variants = 0, barriers = 0, bytes = 0;
  uint32_t mapped_bytes, dma_bytes, invariant_bytes, variant_bytes;
};

// Writes the copies, the convolutions and the structure that lists them. (The first generation's two copy engines serve a tile each, with loads and stores in one
// list: the second engine's list follows the first's, in the space of `loads` and `stores` together.)
void write_tasks_37xx(const MatmulShape& shape, const Schedule& schedule, const ProgramLayout& layout, const MatmulAddresses& at, ArrayView<uint8_t> out);
void write_tasks_40xx(const MatmulShape& shape, const Schedule& schedule, const ProgramLayout& layout, const MatmulAddresses& at, ArrayView<uint8_t> out);

}  // namespace hardware::vpu
