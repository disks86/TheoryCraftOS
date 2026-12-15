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

// Lunar Lake: up to six tiles of one DPU and 1.5 MB each, and a copy engine with one list for what comes from memory and one for what comes from the tiles.
namespace hardware::vpu {

namespace {
// A tile is chosen by a bit for each (so that a copy can go to several), not by its place: the rest of the address is the same for all.
constexpr uint64_t kTileMemory = 0x40000000;
constexpr uint64_t tile_bit(uint32_t tile) { return uint64_t{1} << (21 + tile); }
constexpr uint32_t kMetadata = 15u << 10, kMetadataBytes = 81u << 10;                                   // from the start of the tile's memory
constexpr uint32_t kWorkspace = kMetadata + kMetadataBytes, kWorkspaceBytes = 1440u << 10;
static_assert(TileBuffers::kBytes <= kWorkspaceBytes);

// Where the firmware keeps the descriptors it has fetched, as rings, on the tile they are for. The copies' are on tile 0.
constexpr uint32_t kInvariantSlots = 64, kVariantSlots = 128, kRangeSlots = 64, kInvocationSlots = 64, kLoadSlots = 64, kStoreSlots = 16;
constexpr uint32_t kInvariantBytes = 352, kVariantBytes = 224, kRangeBytes = 40, kInvocationBytes = 96, kDmaBytes = 224;
constexpr uint32_t kInvariantRing = kMetadata, kVariantRing = kInvariantRing + kInvariantSlots * kInvariantBytes, kRangeRing = kVariantRing + kVariantSlots * kVariantBytes,
                   kInvocationRing = (kRangeRing + kRangeSlots * kRangeBytes + 31) & ~31u, kLoadRing = kInvocationRing + kInvocationSlots * kInvocationBytes,
                   kStoreRing = kLoadRing + kLoadSlots * kDmaBytes;
static_assert(kStoreRing + kStoreSlots * kDmaBytes <= kMetadata + kMetadataBytes);
static_assert(kInvariantRing % 32 == 0 && kVariantRing % 32 == 0 && kLoadRing % 32 == 0);

// The DPU's registers, by position: an invariant's, then a variant's (whose first few are bytes from its start instead, some being 64 bits wide).
enum Register : uint32_t {
  kSliceAddress = 0, kSliceSize = 4, kZConfig = 8, kKernelPad = 9, kTensorSize0 = 10, kTensorSize1 = 11, kTensorMode = 13, kActOffset = 17, kBaseOffsetA = 21, kWtOffset = 23, kOduCfg = 24,
  kTeDim0 = 28, kTeDim1 = 29, kPpePrelu = 39, kPpeScaleHigh = 40, kPpeScaleLow = 41, kPpeFpCfg = 46, kOduAcBase = 47, kInvariantTag = 55,
};
enum VariantField : uint32_t {
  kInvariantPointer = 0, kWorkloadSize0 = 4, kWorkloadSize1 = 8, kOffsetAddress = 20, kVariantCfg = 28, kWaitBarriers = 32, kUpdateBarriers = 48, kDpuCfg = 160, kTeEnd0 = 172,
  kTeEnd1 = 176, kWeightSize = 180, kWeightNumber = 184, kWeightStart = 188, kInvariantAddress = 192, kInvariantIndex = 200,
};

void write_copy(Fields f, const Copy& copy, uint32_t tile, bool load, const TaskBarriers& barriers, const Schedule& s, uint64_t next) {
  // One piece, bursts as long as they go, in order, held by barriers, watched by the profiler under number 0.
  constexpr uint64_t kConfig = uint64_t{15} << 12 | uint64_t{15} << 16 | uint64_t{255} << 20 | uint64_t{1} << 28 | uint64_t{1} << 29 | uint64_t{1} << 31 | uint64_t{1} << 48;
  const uint64_t local = kTileMemory | tile_bit(tile) | (kWorkspace + copy.cmx);
  f.u64(0, next);
  f.u64(16, kConfig);
  f.u32(24, copy.bytes), f.u32(28, copy.bytes);
  f.u64(40, load ? copy.memory : local);
  f.u64(48, load ? local : copy.memory);
  f.u64(64, barriers.update_mask(s.ring));
  f.u64(72, barriers.wait_mask(s.ring));
  f.u32(192, barriers.start_after());
  f.u32(196, barriers.clean_after(s.barriers()));
}

void write_invariant(Fields f, const MatmulShape& shape, const Schedule& s, uint32_t step, uint32_t index) {
  const uint32_t buffer = s.buffer(step), rows = shape.chunk_rows(step % shape.chunks());
  const uint32_t slot = kInvariantRing + index % kInvariantSlots * kInvariantBytes;
  for (uint32_t i = 0; i < 4; ++i) f.word(kSliceAddress + i, 0x4000000);
  f.word(kSliceSize, 0x18000);
  f.word(kZConfig, 1u << 31);                                              // plain addresses
  f.word(kKernelPad, 1u << 5 | 1u << 9 | 3u << 15 | 1u << 21 | 1u << 30);  // 1x1 filters, no zeros left out of either side
  f.word(kTensorSize0, shape.width() | shape.height() << 14);
  f.word(kTensorSize1, MatmulShape::kDepth);
  f.word(kTensorMode, 2u | 2u << 4 | 1u << 11 | (slot >> 5) << 16);        // 8-bit integers with a sign on both sides, channels together
  for (uint32_t i = 0; i < 4; ++i) f.word(kActOffset + i, kWorkspace + TileBuffers::inputs(buffer));
  f.word(kBaseOffsetA, 0x200);
  f.word(kWtOffset, kWorkspace);
  f.word(kOduCfg, 5u | 1u << 17 | dpu_grid(shape).odu << 25);              // 32 bits, channels together
  f.word(kTeDim0, (shape.height() - 1) | (rows - 1) << 13);
  f.word(kTeDim1, shape.width() - 1);
  f.word(kPpePrelu, 1u << 16);                                             // sums as they are: the scale is the table's 1
  f.word(kPpeScaleHigh, 0x7FFFFFFF), f.word(kPpeScaleLow, 0x80000000);
  f.word(kPpeFpCfg, 1u << 3);                                              // past the floating-point half
  f.word(kOduAcBase, kWorkspace + TileBuffers::results(buffer));
  f.word(kInvariantTag, index % 65535 + 1);
  const TaskBarriers barriers = compute_barriers(s, step);
  f.u64(296, barriers.wait_mask(s.ring));  // the low halves; the high ones are for barriers from 64
  f.u64(312, barriers.update_mask(s.ring));
  f.u32(328, barriers.start_after());
  f.u32(332, barriers.clean_after(s.barriers()));
  f.u16(344, 1);  // variants
  f.u8(346, static_cast<uint8_t>(s.tile(step)));
}

void write_variant(Fields f, const MatmulShape& shape, const Schedule& s, uint32_t step, uint32_t index) {
  const uint32_t rows = shape.chunk_rows(step % shape.chunks());
  const uint32_t invariant = kInvariantRing + index % kInvariantSlots * kInvariantBytes, slot = (kVariantRing + index % kVariantSlots * kVariantBytes) >> 5;
  const TaskBarriers barriers = compute_barriers(s, step);
  f.u32(kInvariantPointer, invariant >> 5 | (index % 65535 + 1) << 16);
  f.u32(kWorkloadSize0, shape.width() | shape.height() << 14);
  f.u32(kWorkloadSize1, MatmulShape::kDepth);
  f.u32(kOffsetAddress, dpu_grid(shape).idu | 1u << 4 | 1u << 30);
  f.u32(kVariantCfg, 1u << 14);  // an invariant's first variant has it loaded
  f.u64(kWaitBarriers, barriers.wait_mask(s.ring));
  f.u64(kUpdateBarriers, barriers.update_mask(s.ring));
  // Starts the units that read and write, the barriers moving on when the last variant ends; and where the variant itself is.
  f.u32(kDpuCfg, 1u | 1u << 1 | 1u << 6 | 1u << 8 | (slot & 1) << 14 | (slot & ~1u) << 16);
  f.u32(kTeEnd0, (shape.height() - 1) | (rows - 1) << 13);
  f.u32(kTeEnd1, shape.width() - 1);
  f.u32(kWeightSize, MatmulShape::kDepth);
  f.u32(kWeightNumber, rows);
  f.u32(kWeightStart, kWorkspace + TileBuffers::table(s.buffer(step)));
  f.u64(kInvariantAddress, kTileMemory | tile_bit(s.tile(step)) | invariant);
  f.u32(kInvariantIndex, index);
}
}  // namespace

void write_tasks_40xx(const MatmulShape& shape, const Schedule& s, const ProgramLayout& layout, const MatmulAddresses& at, ArrayView<uint8_t> out) {
  const auto field = [&](uint64_t from, uint64_t index, uint32_t bytes) { return Fields(out.subview(from + index * bytes, bytes)); };
  const uint32_t loads = static_cast<uint32_t>((layout.stores - layout.loads) / kDmaBytes);  // (what the layout's rounding adds is less than one)
  uint32_t load = 0;
  for (uint32_t step = 0; step < s.steps; ++step) {
    const TaskBarriers barriers = load_barriers(s, step);
    const auto copy = [&](const Copy& c) {
      const uint64_t next = load + 1 < loads ? kTileMemory | tile_bit(0) | (kLoadRing + (load + 1) % kLoadSlots * kDmaBytes) : 0;
      write_copy(field(layout.loads, load, kDmaBytes), c, s.tile(step), true, barriers, s, next);
      ++load;
    };
    if (s.first_use(step)) copy(table_copy(shape, at, step));
    copy(weights_copy(shape, at, step));
    copy(inputs_copy(shape, at, step));
    const uint64_t next = step + 1 < s.steps ? kTileMemory | tile_bit(0) | (kStoreRing + (step + 1) % kStoreSlots * kDmaBytes) : 0;
    write_copy(field(layout.stores, step, kDmaBytes), results_copy(shape, at, step), s.tile(step), false, store_barriers(s, step), s, next);
  }
  Fields f(out.subview(layout.mapped, layout.mapped_bytes));
  f.u32(0, 11u << 16 | 15);  // the version of these structures
  f.u32(32, kLoadSlots), f.u32(36, kStoreSlots), f.u32(40, kInvariantSlots), f.u32(44, kVariantSlots), f.u32(48, kRangeSlots), f.u32(52, kInvocationSlots);
  f.reference(64, at.program + layout.loads, loads);
  f.reference(304, at.program + layout.stores, s.steps);
  // Each tile has its own lists of convolutions.
  uint32_t done = 0;
  for (uint32_t tile = 0; tile < shape.tiles; ++tile) {
    const uint32_t first = done;
    for (uint32_t step = tile; step < s.steps; step += shape.tiles, ++done) {
      write_invariant(field(layout.invariants, done, kInvariantBytes), shape, s, step, done - first);
      write_variant(field(layout.variants, done, kVariantBytes), shape, s, step, done - first);
    }
    f.reference(544 + tile * ProgramLayout::kReferenceBytes, at.program + layout.invariants + uint64_t{first} * kInvariantBytes, done - first);
    f.reference(784 + tile * ProgramLayout::kReferenceBytes, at.program + layout.variants + uint64_t{first} * kVariantBytes, done - first);
  }
  f.reference(1544, at.program + layout.barriers, s.barriers());
}

}  // namespace hardware::vpu
