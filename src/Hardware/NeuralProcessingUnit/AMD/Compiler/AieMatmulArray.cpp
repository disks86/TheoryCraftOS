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

#include "Hardware/NeuralProcessingUnit/AMD/Compiler/AieMatmulArray.hpp"
#include "Hardware/NeuralProcessingUnit/AMD/Compiler/AieConfiguration.hpp"

namespace hardware::aie {

namespace {
// Registers of a compute tile.
constexpr uint32_t kCoreControl = 0x32000, kProgramMemory = 0x20000, kLock = 0x1F000, kCoreBd = 0x1D000, kCoreReceive = 0x1DE00, kCoreSend = 0x1DE10;
constexpr uint32_t kChannels[4] = {kCoreSend, kCoreSend + 8, kCoreReceive, kCoreReceive + 8};
constexpr uint32_t kCoreEnable = 1, kCoreReset = 2, kChannelReset = 2;
// The switches: an output port's register names the input port it copies; an input port has to be turned on. The memory tile's are elsewhere.
constexpr uint32_t kSwitch = 0x3F000, kMemorySwitch = 0xB0000, kInputs = 0x100, kSlots = 0x200, kOn = 0x80000000;
// Between the shim's switch and its DMA channels.
constexpr uint32_t kShimMux = 0x1F000, kShimDemux = 0x1F004;

// Port numbers (output ports "to", input ports "from") of each kind of switch.
struct CorePort { static constexpr uint32_t kToDma = 1, kToSouth = 5, kToNorth = 13, kFromDma = 1, kFromSouth = 5, kFromNorth = 15; };
struct MemoryPort { static constexpr uint32_t kToSouth = 7, kToNorth = 11, kFromSouth = 7, kFromNorth = 13; };
struct ShimPort { static constexpr uint32_t kToSouth = 2, kToNorth = 12, kFromControl = 0, kFromSouth = 2, kFromNorth = 14; };

void connect(ConfigurationWriter& out, uint32_t column, uint32_t row, uint32_t from, uint32_t to) {
  const uint32_t base = tile_address(column, row, row == kMemoryRow ? kMemorySwitch : kSwitch);
  out.write(base + 4 * to, kOn | from);
  out.write(base + kInputs + 4 * from, kOn);
}

// A descriptor of a compute tile's DMA: `bytes` at `address`, between waiting for one lock and giving the other.
void core_descriptor(ConfigurationWriter& out, uint32_t tile, uint32_t bd, uint32_t address, uint32_t bytes, uint32_t acquire, uint32_t release, uint32_t next) {
  constexpr uint32_t kAtLeastOne = 0x7F;  // -1: wait until there is one, then take it
  const uint32_t last = next << 27 | 1u << 26 | 1u << 25 | 1u << 18 | release << 13 | 1u << 12 | kAtLeastOne << 5 | acquire;
  const uint32_t words[6] = {(address / 4) << 14 | (bytes / 4), 0, 0, 0, 0, last};
  uint8_t data[24];
  for (uint32_t i = 0; i < 24; ++i) data[i] = static_cast<uint8_t>(words[i / 4] >> (8 * (i % 4)));
  out.write_block(tile + kCoreBd + bd * 0x20, ConstByteView(data, sizeof(data)));
}
}  // namespace

bool build_matmul_array(allocators::IAllocator& allocator, const MatmulKernel& kernel, ByteBuffer& pdi) {
  ByteBuffer program(allocator);
  if (!build_matmul_program(allocator, kernel, program)) [[unlikely]] return false;
  ConfigurationWriter out(allocator);
  const auto each_tile = [](auto&& action) {
    for (uint32_t column = 0; column < kColumns; ++column)
      for (uint32_t lane = 0; lane < kLanesPerColumn; ++lane) action(tile_address(column, kFirstCoreRow + lane, 0));
  };
  // Everything is stopped while the programs are loaded.
  out.mark();
  each_tile([&](uint32_t tile) {
    out.write_masked(tile + kCoreControl, kCoreEnable, 0);
    for (const uint32_t channel : kChannels) out.write_masked(tile + channel, kChannelReset, kChannelReset);
    out.write_block(tile + kProgramMemory, program.view());
    for (const uint32_t channel : kChannels) out.write_masked(tile + channel, kChannelReset, 0);
  });
  out.mark();
  each_tile([&](uint32_t tile) {
    out.write_masked(tile + kCoreControl, kCoreReset, kCoreReset);
    out.write_masked(tile + kCoreControl, kCoreReset, 0);
    constexpr uint32_t kStart[16] = {TileMemory::kInputObjects, 0, TileMemory::kOutputObjects, 0};
    static_assert(TileLocks::kInputFree == 0 && TileLocks::kOutputFree == 2);
    for (uint32_t i = 0; i < 16; ++i) out.write(tile + kLock + 16 * i, kStart[i]);
  });
  for (uint32_t column = 0; column < kColumns; ++column) {
    const uint32_t shim = tile_address(column, kShimRow, 0);
    for (uint32_t lane = 0; lane < kLanesPerColumn; ++lane) {
      // Wire `lane` goes straight up from the shim to the lane's tile, and another straight down. The DMA channels to the array come out of the shim's mux at
      // its south inputs 3 and 7; those from it are behind south outputs 2 and 3.
      connect(out, column, kShimRow, ShimPort::kFromSouth + 3 + 4 * lane, ShimPort::kToNorth + lane);
      connect(out, column, kShimRow, ShimPort::kFromNorth + lane, ShimPort::kToSouth + 2 + lane);
      connect(out, column, kMemoryRow, MemoryPort::kFromSouth + lane, MemoryPort::kToNorth + lane);
      connect(out, column, kMemoryRow, MemoryPort::kFromNorth + lane, MemoryPort::kToSouth + lane);
      for (uint32_t below = 0; below < lane; ++below) {
        connect(out, column, kFirstCoreRow + below, CorePort::kFromSouth + lane, CorePort::kToNorth + lane);
        connect(out, column, kFirstCoreRow + below, CorePort::kFromNorth + lane, CorePort::kToSouth + lane);
      }
      connect(out, column, kFirstCoreRow + lane, CorePort::kFromSouth + lane, CorePort::kToDma);
      connect(out, column, kFirstCoreRow + lane, CorePort::kFromDma, CorePort::kToSouth + lane);
      const uint32_t mux = 10 + 4 * lane, demux = 4 + 2 * lane;
      out.write_masked(shim + kShimMux, 3u << mux, 1u << mux);
      out.write_masked(shim + kShimDemux, 3u << demux, 1u << demux);
    }
    // The "transfer done" tokens of the shim: packets with the id 15 from its control port to south output 0, where the NPU's controller listens.
    out.write(shim + kSwitch + 4 * ShimPort::kToSouth, 0xC0000045);
    out.write(shim + kSwitch + kInputs + 4 * ShimPort::kFromControl, 0xC0000000);
    out.write(shim + kSwitch + kSlots, 0x0F1F0135);
  }
  each_tile([&](uint32_t tile) {
    // The rings: every descriptor is followed by the next, forever; the locks make them wait for the program.
    for (uint32_t i = 0; i < TileMemory::kInputObjects; ++i)
      core_descriptor(out, tile, i, TileMemory::kInput + i * MatmulKernel::kObjectBytes, MatmulKernel::kObjectBytes, TileLocks::kInputFree, TileLocks::kInputFull,
                      (i + 1) % TileMemory::kInputObjects);
    for (uint32_t i = 0; i < TileMemory::kOutputObjects; ++i)
      core_descriptor(out, tile, TileMemory::kInputObjects + i, TileMemory::kOutput + i * MatmulKernel::kObjectBytes, kernel.c_bytes(), TileLocks::kOutputFull,
                      TileLocks::kOutputFree, TileMemory::kInputObjects + (i + 1) % TileMemory::kOutputObjects);
    out.write(tile + kCoreReceive + 4, 0);
    out.write(tile + kCoreSend + 4, TileMemory::kInputObjects);
  });
  out.mark();
  each_tile([&](uint32_t tile) { out.write_masked(tile + kCoreControl, kCoreEnable, kCoreEnable); });
  return out.finish(pdi);
}

bool build_matmul_instructions(allocators::IAllocator& allocator, const MatmulRun& run, ByteBuffer& out) {
  if (!run.valid()) [[unlikely]] return false;
  TransactionWriter writer(allocator, kColumns);
  constexpr uint32_t kObject = MatmulKernel::kObjectBytes;
  const uint32_t lanes = run.tiles < kLanes ? run.tiles : kLanes;  // a lane without rows does nothing
  for (uint32_t lane = 0; lane < lanes; ++lane) {
    const uint32_t column = lane / kLanesPerColumn, channel = lane % kLanesPerColumn, tiles = run.lane_tiles(lane), first = run.lane_first(lane);
    const uint32_t header = 3 * channel, b = header + 1, a = header + 2, c = 6 + channel;  // descriptors
    const uint32_t b_bytes = static_cast<uint32_t>(run.b_stride()), a_bytes = tiles * kObject;
    writer.describe(column, c, {MatmulRun::kArgumentC, run.c_offset(0, first), tiles * run.strips * run.kernel.c_bytes()});
    writer.receive(column, channel, c);
    writer.describe(column, header, {MatmulRun::kArgumentB, uint64_t{lane} * kObject, kObject});
    writer.describe(column, b, {MatmulRun::kArgumentB, run.b_offset(0), b_bytes, b_bytes, run.strips}, a);
    writer.describe(column, a, {MatmulRun::kArgumentA, run.a_offset(0, first), a_bytes, a_bytes, run.strips});
    writer.send(column, channel, header, 1);
    writer.send(column, channel, b, run.strips);
  }
  for (uint32_t lane = 0; lane < lanes; ++lane) writer.wait(lane / kLanesPerColumn, lane % kLanesPerColumn);
  return writer.finish(out);
}

bool pack_a_tile(ArrayView<const int8_t> rows, uint32_t row_count, uint32_t depth, uint64_t stride, ByteView out) {
  constexpr uint32_t b = MatmulKernel::kBlock;
  if (row_count == 0 || row_count > MatmulKernel::kRows || depth == 0 || depth > MatmulKernel::kDepth || depth > rows.size() ||
      (row_count > 1 && stride > (rows.size() - depth) / (row_count - 1)) || out.size() < MatmulKernel::kObjectBytes) [[unlikely]]
    return false;
  if (row_count < MatmulKernel::kRows || depth < MatmulKernel::kDepth) out.first(MatmulKernel::kObjectBytes).fill(0);
  for (uint32_t row = 0; row < row_count; ++row) {
    const ArrayView<const int8_t> from = rows.subview(row * stride, depth);
    for (uint32_t k = 0; k < depth; ++k) out[(k / b * (MatmulKernel::kRows / b) + row / b) * b * b + row % b * b + k % b] = static_cast<uint8_t>(from[k]);
  }
  return true;
}

bool pack_b(const MatmulKernel& kernel, ArrayView<const int8_t> columns_data, uint32_t columns, uint32_t depth, uint64_t stride, ByteView out) {
  constexpr uint32_t b = MatmulKernel::kBlock;
  if (!kernel.valid() || columns == 0 || columns > kernel.columns || depth == 0 || depth > MatmulKernel::kDepth || depth > columns_data.size() ||
      (columns > 1 && stride > (columns_data.size() - depth) / (columns - 1)) || out.size() < kernel.b_bytes()) [[unlikely]]
    return false;
  out.first(kernel.b_bytes()).fill(0);
  const uint32_t pair = kernel.columns == b ? 1 : 2, pair_bytes = MatmulKernel::kDepth * b * pair;
  for (uint32_t column = 0; column < columns; ++column) {
    const ArrayView<const int8_t> from = columns_data.subview(column * stride, depth);
    const uint64_t base = uint64_t{column / b / pair} * pair_bytes + column / b % pair * b * b + column % b;
    for (uint32_t k = 0; k < depth; ++k) out[base + k / b * pair * b * b + k % b * b] = static_cast<uint8_t>(from[k]);
  }
  return true;
}

bool pack_headers(const MatmulRun& run, ByteView out) {
  if (!run.valid() || out.size() < run.b_offset(0)) [[unlikely]] return false;
  for (uint32_t lane = 0; lane < kLanes; ++lane) {
    const uint32_t words[2] = {run.lane_tiles(lane), run.strips};
    for (uint32_t i = 0; i < 8; ++i) out[uint64_t{lane} * MatmulKernel::kObjectBytes + i] = static_cast<uint8_t>(words[i / 4] >> (8 * (i % 4)));
  }
  return true;
}

}  // namespace hardware::aie
