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

#include "Hardware/NeuralProcessingUnit/Intel/Compiler/VpuMatmul.hpp"
#include "Hardware/NeuralProcessingUnit/Intel/Compiler/VpuProgram.hpp"

namespace hardware::vpu {

namespace {
constexpr uint64_t align64(uint64_t v) { return (v + 63) & ~uint64_t{63}; }

// The program's loads (weights and vectors for every step, a table for every buffer used) and the list each goes to.
uint64_t load_count(const Schedule& s) { return uint64_t{2} * s.steps + (s.steps < s.distance ? s.steps : s.distance); }
}  // namespace

bool MatmulShape::valid() const {
  const uint32_t most_tiles = generation == Generation::V37xx ? 2 : kMostTiles;
  return tiles - 1 < most_tiles && vectors - 1 < kMostVectors && rows - 1 < kMostSteps * kChunkRows && rows % kRowUnit == 0 && strips - 1 < kMostSteps && strips <= kMostSteps / chunks();
}

Schedule::Schedule(const MatmulShape& shape)
    : steps(shape.steps()), distance(shape.tiles * MatmulShape::kBuffers), reused(steps > distance ? steps - distance : 0),
      ring(shape.generation == Generation::V37xx ? 32 : (shape.tiles < 4 ? 16 * shape.tiles : 64)), tiles_(shape.tiles) {}

uint32_t TaskBarriers::start_after() const {
  uint32_t after = update == Schedule::kNone ? 0 : update + 1;
  for (const uint32_t w : wait) after = w != Schedule::kNone && w + 1 > after ? w + 1 : after;
  return after;
}

TaskBarriers load_barriers(const Schedule& s, uint32_t step) {
  TaskBarriers b;
  if (!s.first_use(step)) b.wait[0] = s.computed(step - s.distance);
  b.update = s.loaded(step);
  return b;
}

TaskBarriers compute_barriers(const Schedule& s, uint32_t step) {
  TaskBarriers b;
  b.wait[0] = s.loaded(step);
  if (!s.first_use(step)) b.wait[1] = s.stored(step - s.distance);
  b.update = s.computed(step);
  return b;
}

TaskBarriers store_barriers(const Schedule& s, uint32_t step) {
  TaskBarriers b;
  b.wait[0] = s.computed(step);
  b.update = s.stored(step);
  return b;
}

Copy table_copy(const MatmulShape& shape, const MatmulAddresses& at, uint32_t step) {
  const uint32_t buffer = Schedule(shape).buffer(step);
  return {at.tables + buffer * kWeightTableBytes, TileBuffers::table(buffer), TileBuffers::kTableBytes};
}

Copy weights_copy(const MatmulShape& shape, const MatmulAddresses& at, uint32_t step) {
  const uint32_t strip = step / shape.chunks(), chunk = step % shape.chunks();
  return {at.weights + shape.weights_offset(strip, chunk * MatmulShape::kChunkRows), TileBuffers::weights(Schedule(shape).buffer(step)), shape.chunk_rows(chunk) * MatmulShape::kDepth};
}

Copy inputs_copy(const MatmulShape& shape, const MatmulAddresses& at, uint32_t step) {
  return {at.inputs + shape.inputs_offset(step / shape.chunks(), 0), TileBuffers::inputs(Schedule(shape).buffer(step)), shape.positions() * MatmulShape::kDepth};
}

Copy results_copy(const MatmulShape& shape, const MatmulAddresses& at, uint32_t step) {
  const uint32_t strip = step / shape.chunks(), chunk = step % shape.chunks();
  return {at.results + shape.results_offset(strip, chunk, 0), TileBuffers::results(Schedule(shape).buffer(step)), shape.positions() * shape.chunk_rows(chunk) * 4};
}

DpuGrid dpu_grid(const MatmulShape& shape) {
  if (shape.positions() >= 16) return {3, 3};
  if (shape.positions() >= 8) return {2, 0};
  return {1, 1};
}

ProgramLayout::ProgramLayout(const MatmulShape& shape) {
  const bool first = shape.generation == Generation::V37xx;
  mapped_bytes = first ? 448 : 1728, dma_bytes = first ? 128 : 224, invariant_bytes = first ? 304 : 352, variant_bytes = first ? 64 : 224;
  const Schedule s(shape);
  inference = kCommandBytes;
  mapped = align64(inference + kInferenceBytes);
  loads = align64(mapped + mapped_bytes);
  stores = align64(loads + load_count(s) * dma_bytes);
  invariants = align64(stores + uint64_t{s.steps} * dma_bytes);
  variants = align64(invariants + uint64_t{s.steps} * invariant_bytes);
  barriers = align64(variants + uint64_t{s.steps} * variant_bytes);
  bytes = align64(barriers + uint64_t{s.barriers()} * kBarrierBytes);
}

uint64_t MatmulShape::program_bytes() const { return ProgramLayout(*this).bytes; }

bool write_weight_tables(ArrayView<uint8_t> out) {
  if (out.size() < kTablesBytes) [[unlikely]] return false;
  Fields f(out);
  for (uint32_t buffer = 0; buffer < MatmulShape::kBuffers; ++buffer)
    for (uint32_t row = 0; row < MatmulShape::kChunkRows; ++row) {
      const uint64_t at = buffer * kWeightTableBytes + row * 16;
      f.u32(at, TileBuffers::weights(buffer) + row * MatmulShape::kDepth);
      f.u32(at + 4, 0xFFFFFF);  // no map of zero weights
      f.u32(at + 8, 1u << 16);  // scale: times 1, shifted by 0
      f.u32(at + 12, 0);        // bias
    }
  return true;
}

namespace {
// The command buffer: one inference, then the empty command Intel's driver ends with.
void write_commands(ArrayView<uint8_t> out, uint64_t at, uint64_t inference, uint64_t inference_bytes) {
  constexpr uint32_t kSaveArea = 64, kCommands = 128, kExecuteBytes = 32, kNopBytes = 24;
  constexpr uint16_t kExecute = 0x0306, kNop = 0x0001;
  constexpr uint32_t kApiVersion = 4u << 16 | 17;
  static_assert(kCommands + kExecuteBytes + kNopBytes <= ProgramLayout::kCommandBytes);
  Fields f(out);
  f.u32(0, kCommands + kExecuteBytes + kNopBytes);
  f.u32(4, kCommands);
  f.u32(8, kApiVersion);
  f.u64(40, at + kSaveArea);
  f.u16(kCommands, kExecute);
  f.u16(kCommands + 2, kExecuteBytes);
  f.u64(kCommands + 8, 1);  // the inference's number
  f.u64(kCommands + 16, inference);
  f.u32(kCommands + 24, static_cast<uint32_t>(inference_bytes));
  f.u16(kCommands + kExecuteBytes, kNop);
  f.u16(kCommands + kExecuteBytes + 2, kNopBytes);
}

void write_inference(const MatmulShape& shape, const Schedule& schedule, ArrayView<uint8_t> out, uint64_t mapped) {
  constexpr uint32_t kMetrics = 24, kTicks = kMetrics + 16, kScalability = kTicks + 200, kActivity = kScalability + 100, kMapped = 344;
  constexpr uint64_t kTickRow[5] = {10, 12, 14, 16, 18};
  constexpr uint32_t kScaleRow[5] = {0, 0x3E4CCCCD, 0x3ECCCCCD, 0x3F19999A, 0x3F4CCCCD};  // 0, 0.2, 0.4, 0.6 and 0.8 as floats
  Fields f(out);
  f.u32(8, shape.generation == Generation::V37xx ? 1936u << 10 : 1440u << 10);  // what is used of a tile's memory
  f.u8(18, static_cast<uint8_t>(shape.tiles));
  f.u8(19, static_cast<uint8_t>(schedule.ring));
  // Hints for the firmware's choice of clock: the values Intel's compiler gives for a network it has not measured.
  f.u32(kMetrics, 700), f.u32(kMetrics + 4, 100), f.u32(kMetrics + 8, 2000), f.u32(kMetrics + 12, 100);
  for (uint32_t i = 0; i < 25; ++i) f.u64(kTicks + i * 8, kTickRow[i % 5]), f.u32(kScalability + i * 4, kScaleRow[i % 5]);
  f.u32(kActivity, 0);
  f.reference(kMapped, mapped, 1);
}

void write_barriers(const Schedule& s, ArrayView<uint8_t> out) {
  const auto write = [&](uint32_t barrier, uint32_t producers, uint32_t consumers) {
    Fields f(out.subview(uint64_t{barrier} * ProgramLayout::kBarrierBytes, ProgramLayout::kBarrierBytes));
    f.u32(0, barrier + s.ring < s.barriers() ? barrier + s.ring : Schedule::kNone);  // the next one that takes the same barrier of the hardware
    f.u16(4, static_cast<uint16_t>(producers));
    f.u16(6, static_cast<uint16_t>(consumers));
    f.u8(8, static_cast<uint8_t>(barrier % s.ring));
  };
  for (uint32_t step = 0; step < s.steps; ++step) {
    const bool reused = step < s.reused;
    write(s.loaded(step), s.loads(step), 1);
    write(s.computed(step), 1, 1 + (reused ? s.loads(step + s.distance) : 0));
    if (reused) write(s.stored(step), 1, 1);
  }
}
}  // namespace

bool build_matmul_program(const MatmulShape& shape, const MatmulAddresses& at, ArrayView<uint8_t> out) {
  if (!shape.valid()) [[unlikely]] return false;
  const ProgramLayout layout(shape);
  const Schedule schedule(shape);
  const bool first = shape.generation == Generation::V37xx;
  // What the copy engines' descriptors hold of an address: 40 bits, then 48.
  const uint64_t limit = uint64_t{1} << (first ? 40 : 48), program_limit = first ? uint64_t{1} << 32 : limit;
  const auto fits = [](uint64_t address, uint64_t bytes, uint64_t end, uint64_t alignment) { return address != 0 && address % alignment == 0 && bytes <= end && address <= end - bytes; };
  if (out.size() < layout.bytes || !fits(at.program, layout.bytes, program_limit, 64) || !fits(at.tables, kTablesBytes, limit, MatmulAddresses::kDataAlignment) ||
      !fits(at.weights, shape.weights_bytes(), limit, MatmulAddresses::kDataAlignment) || !fits(at.inputs, shape.inputs_bytes(), limit, MatmulAddresses::kDataAlignment) ||
      !fits(at.results, shape.results_bytes(), limit, MatmulAddresses::kDataAlignment)) [[unlikely]]
    return false;
  out = out.first(layout.bytes);
  out.fill(0);
  write_commands(out.first(ProgramLayout::kCommandBytes), at.program, at.program + layout.inference, ProgramLayout::kInferenceBytes);
  write_inference(shape, schedule, out.subview(layout.inference, ProgramLayout::kInferenceBytes), at.program + layout.mapped);
  write_barriers(schedule, out.subview(layout.barriers));
  if (first) write_tasks_37xx(shape, schedule, layout, at, out);
  else write_tasks_40xx(shape, schedule, layout, at, out);
  return true;
}

}  // namespace hardware::vpu
