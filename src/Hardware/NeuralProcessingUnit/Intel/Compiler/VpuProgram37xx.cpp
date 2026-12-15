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

#include "Hardware/NeuralProcessingUnit/Intel/Compiler/VpuProgram.hpp"

// Meteor Lake and Arrow Lake: two tiles of one DPU and 2 MB each, and a copy engine for each tile.
namespace hardware::vpu {

namespace {
constexpr uint64_t kTileStride = 0x200000, kTileMemory = 0x2E000000;
constexpr uint64_t kWorkspace = kTileMemory + (80u << 10), kWorkspaceBytes = 1936u << 10;
static_assert(TileBuffers::kBytes <= kWorkspaceBytes);

// Where the firmware keeps the descriptors it has fetched, as rings: tile 0 has the invariants and the first copy engine's, tile 1 the second's.
constexpr uint64_t kMetadata = kTileMemory + (17u << 10);
constexpr uint32_t kDmaSlots = 256, kInvariantSlots = 32, kVariantSlots = 256, kRangeSlots = 32, kInvocationSlots = 64;
constexpr uint32_t kDmaBytes = 128, kInvariantBytes = 304, kVariantBytes = 64;
constexpr uint64_t kInvariantRing = kMetadata + kDmaSlots * kDmaBytes;

// The DPU's registers in an invariant, by position.
enum Register : uint32_t {
  kSeSpAddress = 0, kZConfig = 11, kKernelPad = 12, kWeightStart = 15, kTensorSize0 = 16, kTensorSize1 = 17, kTensorMode = 19, kActOffset = 23, kBaseOffsetA = 27, kBaseOffsetB = 28,
  kWtOffset = 29, kOduCfg = 30, kTeDim0 = 34, kTeDim1 = 35, kBasePtrA = 38, kBasePtrB = 39, kBaseAdr = 40, kPpeScale = 52, kPpePrelu = 54, kPpeScaleHigh = 57, kPpeScaleLow = 58,
  kPpeMisc = 60, kPpeFpCfg = 64,
};

void write_copy(Fields f, const Copy& copy, uint64_t tile_memory, bool load, const TaskBarriers& barriers, const Schedule& s, uint64_t next) {
  // Two-dimensional with one line, bursts as long as they go, critical, up to 63 jobs of others passed, and held by barriers.
  constexpr uint64_t kConfig = 1 | uint64_t{255} << 2 | uint64_t{1} << 10 | uint64_t{63} << 19 | uint64_t{1} << 29;
  const uint64_t local = tile_memory + copy.cmx;
  f.u64(0, next);
  f.u64(8, kConfig);
  f.u64(16, load ? copy.memory : local);
  f.u64(24, load ? local : copy.memory);
  f.u32(32, copy.bytes);
  for (uint32_t at = 48; at < 64; at += 4) f.u32(at, copy.bytes);  // the widths and strides of both sides
  f.u64(64, barriers.update_mask(s.ring));
  f.u64(72, barriers.wait_mask(s.ring));
  f.u32(80, barriers.start_after());
  f.u32(84, barriers.clean_after(s.barriers()));
}

void write_invariant(Fields f, const MatmulShape& shape, const Schedule& s, uint32_t step) {
  const uint32_t tile = s.tile(step), buffer = s.buffer(step), rows = shape.chunk_rows(step % shape.chunks());
  const uint64_t workspace = kWorkspace + tile * kTileStride;
  const auto local = [&](uint32_t offset) { return static_cast<uint32_t>(workspace + offset); };
  for (uint32_t i = 1; i < 4; ++i) f.word(kSeSpAddress + 2 * i, static_cast<uint32_t>(kTileStride >> 4));
  f.word(kZConfig, 1u << 31);                                         // plain addresses
  f.word(kKernelPad, 1u << 5 | 1u << 9 | 3u << 15 | 1u << 21 | 1u << 30);  // 1x1 filters, no zeros left out of either side
  f.word(kWeightStart, local(TileBuffers::table(buffer)));
  f.word(kTensorSize0, shape.width() | shape.height() << 14);
  f.word(kTensorSize1, MatmulShape::kDepth);
  f.word(kTensorMode, 2u | 2u << 4 | 1u << 11);                       // 8-bit integers with a sign on both sides, channels together
  f.word(kActOffset, local(TileBuffers::inputs(buffer))), f.word(kActOffset + 1, local(TileBuffers::inputs(buffer)));
  f.word(kBaseOffsetA, 0x200), f.word(kBaseOffsetB, 0x602);
  f.word(kWtOffset, static_cast<uint32_t>(workspace));
  f.word(kOduCfg, 4u | 1u << 17 | dpu_grid(shape).odu << 25);         // 32-bit integers, channels together
  f.word(kTeDim0, (shape.height() - 1) | (rows - 1) << 13);
  f.word(kTeDim1, shape.width() - 1);
  f.word(kBasePtrA, 1), f.word(kBasePtrB, 0x403);
  f.word(kBaseAdr, local(TileBuffers::results(buffer))), f.word(kBaseAdr + 1, local(TileBuffers::results(buffer)));
  f.word(kPpeScale, 1u << 16), f.word(kPpePrelu, 1u << 16);           // sums as they are: times 1
  f.word(kPpeScaleHigh, 0x7FFFFFFF), f.word(kPpeScaleLow, 0x80000000);
  f.word(kPpeMisc, 1u << 7), f.word(kPpeFpCfg, 1u << 3);              // past the floating-point half
  const TaskBarriers barriers = compute_barriers(s, step);
  const uint64_t wait = barriers.wait_mask(s.ring);
  f.u32(260, UINT32_MAX);  // no profiling
  f.u64(264, wait);
  f.u64(272, barriers.update_mask(s.ring));
  // A wait for barriers of one group of eight may be given as the group and a mask.
  const uint32_t group = static_cast<uint32_t>(__builtin_ctzll(wait)) / 8;
  if (wait >> (8 * group) <= 0xFF) f.u8(280, static_cast<uint8_t>(group + 1)), f.u8(281, static_cast<uint8_t>(wait >> (8 * group)));
  f.u32(288, barriers.start_after());
  f.u32(292, barriers.clean_after(s.barriers()));
  f.u16(296, 1);  // variants
  f.u8(298, static_cast<uint8_t>(tile));
}

void write_variant(Fields f, const MatmulShape& shape, const Schedule& s, uint32_t step) {
  const uint32_t tile = s.tile(step), rows = shape.chunk_rows(step % shape.chunks());
  f.word(0, shape.width() | shape.height() << 14);
  f.word(1, MatmulShape::kDepth);
  f.word(4, dpu_grid(shape).idu | 1u << 4 | 1u << 19 | 1u << 30);
  f.word(5, (shape.height() - 1) | (rows - 1) << 13);
  f.word(6, shape.width() - 1);
  f.word(9, MatmulShape::kDepth);
  f.word(10, rows);
  f.word(11, static_cast<uint32_t>(kInvariantRing + step % kInvariantSlots * kInvariantBytes));
  f.word(12, step);
  f.word(13, static_cast<uint32_t>(kWorkspace + tile * kTileStride + TileBuffers::table(s.buffer(step))));
  f.word(14, UINT32_MAX);  // no profiling
  f.u8(60, static_cast<uint8_t>(tile));
}
}  // namespace

void write_tasks_37xx(const MatmulShape& shape, const Schedule& s, const ProgramLayout& layout, const MatmulAddresses& at, ArrayView<uint8_t> out) {
  const auto field = [&](uint64_t from, uint64_t index, uint32_t bytes) { return Fields(out.subview(from + index * bytes, bytes)); };
  uint64_t list = layout.loads, counts[2] = {};
  uint64_t lists[2] = {};
  for (uint32_t tile = 0; tile < shape.tiles; ++tile) {
    const uint64_t workspace = kWorkspace + tile * kTileStride, ring = kMetadata + tile * kTileStride;
    uint32_t total = 0;
    for (uint32_t step = tile; step < s.steps; step += shape.tiles) total += s.loads(step) + 1;
    lists[tile] = list;
    uint32_t index = 0;
    const auto copy = [&](const Copy& c, bool load, const TaskBarriers& barriers) {
      const uint64_t next = index + 1 < total ? ring + uint64_t{(index + 1) % kDmaSlots} * kDmaBytes : 0;
      write_copy(field(list, index, kDmaBytes), c, workspace, load, barriers, s, next);
      ++index;
    };
    const auto store = [&](uint32_t step) { copy(results_copy(shape, at, step), false, store_barriers(s, step)); };
    // A step's sums go out just before the numbers that take the place of the step's own come in; meanwhile the DPU works on the step between.
    for (uint32_t step = tile; step < s.steps; step += shape.tiles) {
      const TaskBarriers barriers = load_barriers(s, step);
      if (s.first_use(step)) copy(table_copy(shape, at, step), true, barriers);
      else store(step - s.distance);
      copy(weights_copy(shape, at, step), true, barriers);
      copy(inputs_copy(shape, at, step), true, barriers);
    }
    for (uint32_t step = s.reused; step < s.steps; ++step)
      if (s.tile(step) == tile) store(step);
    counts[tile] = total;
    list += uint64_t{total} * kDmaBytes;
  }
  for (uint32_t step = 0; step < s.steps; ++step) {
    write_invariant(field(layout.invariants, step, kInvariantBytes), shape, s, step);
    write_variant(field(layout.variants, step, kVariantBytes), shape, s, step);
  }
  Fields f(out.subview(layout.mapped, layout.mapped_bytes));
  f.u32(0, 7u << 16 | 0);  // the version of these structures
  f.u32(24, kDmaSlots), f.u32(28, kInvariantSlots), f.u32(32, kVariantSlots), f.u32(36, kRangeSlots), f.u32(40, kInvocationSlots);
  for (uint32_t tile = 0; tile < shape.tiles; ++tile) f.reference(48 + tile * ProgramLayout::kReferenceBytes, at.program + lists[tile], counts[tile]);
  f.reference(128, at.program + layout.invariants, s.steps);
  f.reference(168, at.program + layout.variants, s.steps);
  f.reference(288, at.program + layout.barriers, s.barriers());
}

}  // namespace hardware::vpu
