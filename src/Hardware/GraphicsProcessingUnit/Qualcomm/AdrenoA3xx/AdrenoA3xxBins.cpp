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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxBins.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include <initializer_list>

namespace hardware::adreno_a3xx {

using adreno_cs::StreamWriter;

namespace {

// write_registers of a short literal list.
void write_regs(StreamWriter& out, uint32_t reg, std::initializer_list<uint32_t> values) {
  out.write_registers(reg, ArrayView<const uint32_t>(values.begin(), values.size()));
}

constexpr uint32_t div_up(uint32_t value, uint32_t by) { return (value + by - 1) / by; }
constexpr uint32_t align32(uint32_t value) { return (value + kBinAlignment - 1) & ~(kBinAlignment - 1); }
constexpr uint32_t bin_side(uint32_t size, uint32_t count) { return align32(div_up(size, count)); }
constexpr uint64_t align_placement(uint64_t value) { return (value + kGmemPlacementAlignment - 1) & ~uint64_t{kGmemPlacementAlignment - 1}; }

}  // namespace

uint64_t gmem_bytes_for(const BinRequest& request, uint32_t bin_width, uint32_t bin_height, BinLayout* layout) {
  const uint64_t pixels = uint64_t{bin_width} * bin_height;
  uint64_t offset = 0;
  auto place = [&](uint32_t cpp, uint32_t* base) {
    if (cpp == 0) return;
    offset = align_placement(offset);
    if (layout) *base = static_cast<uint32_t>(offset);
    offset += pixels * cpp;
  };
  uint32_t ignored = 0;
  for (uint32_t i = 0; i < kMaxColourTargets; ++i) place(request.colour_cpp[i], layout ? &layout->colour_base[i] : &ignored);
  place(request.depth_cpp, layout ? &layout->depth_base : &ignored);
  place(request.stencil_cpp, layout ? &layout->stencil_base : &ignored);
  return offset;
}

BinError compute_bins(const BinRequest& request, BinLayout* out) {
  for (const uint32_t cpp : request.colour_cpp)
    if (cpp > 16) [[unlikely]] return BinError::BadArgument;
  if (request.depth_cpp > 16 || request.stencil_cpp > 16) [[unlikely]] return BinError::BadArgument;
  // Step 1: the origin rounded down to 32; the area grows by what the rounding took.
  const uint32_t x = request.x & ~(kBinAlignment - 1), y = request.y & ~(kBinAlignment - 1);
  const uint64_t width64 = uint64_t{request.width} + (request.x - x), height64 = uint64_t{request.height} + (request.y - y);
  if (request.width == 0 || request.height == 0 || width64 > 0x4000 || height64 > 0x4000) [[unlikely]] return BinError::BadArgument;
  const uint32_t width = static_cast<uint32_t>(width64), height = static_cast<uint32_t>(height64);
  // Step 2.
  uint32_t nx = 1, ny = 1;
  while (bin_side(width, nx) > kMaxBinSize) ++nx;
  while (bin_side(height, ny) > kMaxBinSize) ++ny;
  auto fits = [&](uint32_t cx, uint32_t cy) { return gmem_bytes_for(request, bin_side(width, cx), bin_side(height, cy)) <= request.gmem_bytes; };
  while (!fits(nx, ny)) {
    // At 32 x 32 nothing smaller exists.
    if (bin_side(width, nx) == kBinAlignment && bin_side(height, ny) == kBinAlignment) [[unlikely]] return BinError::DoesNotFit;
    if ((ny > nx && bin_side(width, nx) > kBinAlignment) || bin_side(height, ny) == kBinAlignment) ++nx;
    else ++ny;
  }
  // The neighbours with fewer bins: (nx - 1, ny + 1), then (nx + 1, ny - 1); the first that fits.
  if (nx > 1 && uint64_t{nx - 1} * (ny + 1) < uint64_t{nx} * ny && bin_side(width, nx - 1) <= kMaxBinSize && fits(nx - 1, ny + 1)) {
    --nx;
    ++ny;
  } else if (ny > 1 && uint64_t{nx + 1} * (ny - 1) < uint64_t{nx} * ny && bin_side(height, ny - 1) <= kMaxBinSize && fits(nx + 1, ny - 1)) {
    ++nx;
    --ny;
  }
  BinLayout layout;
  layout.x = x;
  layout.y = y;
  layout.width = width;
  layout.height = height;
  layout.bin_width = bin_side(width, nx);
  layout.bin_height = bin_side(height, ny);
  layout.gmem_used = static_cast<uint32_t>(gmem_bytes_for(request, layout.bin_width, layout.bin_height, &layout));
  // Step 4.
  layout.columns = div_up(width, layout.bin_width);
  layout.rows = div_up(height, layout.bin_height);
  *out = layout;
  return BinError::None;
}

bool assign_pipes(const BinLayout& layout, PipePlan* out) {
  PipePlan plan;
  if (layout.columns == 0 || layout.rows == 0) [[unlikely]] return false;
  uint32_t tx = 1, ty = 1;
  while (div_up(layout.rows, ty) > kVscPipes) ty += 2;
  while (div_up(layout.columns, tx) * div_up(layout.rows, ty) > kVscPipes) ++tx;
  if (tx > kVscPipeMaxSide || ty > kVscPipeMaxSide) [[unlikely]] return false;
  plan.tiles_x = tx;
  plan.tiles_y = ty;
  plan.pipes_per_row = div_up(layout.columns, tx);
  for (uint32_t row = 0; row < layout.rows; row += ty) {
    for (uint32_t column = 0; column < layout.columns; column += tx) {
      VscPipe& p = plan.pipes[plan.pipe_count++];
      p.x = column;
      p.y = row;
      p.w = tx < layout.columns - column ? tx : layout.columns - column;
      p.h = ty < layout.rows - row ? ty : layout.rows - row;
    }
  }
  *out = plan;
  return true;
}

bool hardware_binning_possible(const BinLayout& layout, const PipePlan& pipes) {
  if (layout.bins() <= 2 || layout.x != 0 || layout.y != 0) return false;
  for (uint32_t i = 0; i < pipes.pipe_count; ++i)
    if (pipes.pipes[i].w * pipes.pipes[i].h > kVscPipeMaxBins) return false;
  return true;
}

BinRect bin_rect(const BinLayout& layout, uint32_t column, uint32_t row) {
  BinRect r;
  r.x1 = layout.x + column * layout.bin_width;
  r.y1 = layout.y + row * layout.bin_height;
  const uint32_t right = layout.x + layout.width, bottom = layout.y + layout.height;
  const uint32_t x_end = r.x1 + layout.bin_width < right ? r.x1 + layout.bin_width : right;
  const uint32_t y_end = r.y1 + layout.bin_height < bottom ? r.y1 + layout.bin_height : bottom;
  r.x2 = x_end - 1;
  r.y2 = y_end - 1;
  return r;
}

void emit_vsc_setup(adreno_cs::StreamWriter& out, const BinLayout& layout, const PipePlan& pipes, uint32_t size_address,
                    ArrayView<const uint32_t> pipe_data, uint32_t pipe_data_bytes) {
  if (pipe_data.size() < pipes.pipe_count || pipe_data_bytes <= 32 || size_address == 0 || (size_address & 3) != 0 || layout.bin_width == 0 ||
      layout.bin_width > kMaxBinSize || layout.bin_height > kMaxBinSize) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  write_regs(out, reg::kVscBinSize, {reg::kVscBinSize_Width.place(layout.bin_width >> reg::kVscBinSize_WidthShift) |
                                             reg::kVscBinSize_Height.place(layout.bin_height >> reg::kVscBinSize_HeightShift),
                                         size_address});
  for (uint32_t p = 0; p < kVscPipes; ++p) {
    uint32_t config = 0, address = 0, length = 0;
    if (p < pipes.pipe_count) {
      const VscPipe& pipe = pipes.pipes[p];
      config = reg::kVscPipeConfig_X.place(pipe.x) | reg::kVscPipeConfig_Y.place(pipe.y) | reg::kVscPipeConfig_W.place(pipe.w) |
               reg::kVscPipeConfig_H.place(pipe.h);
      address = pipe_data[p];
      length = pipe_data_bytes - 32;
    }
    write_regs(out, reg::kVscPipeConfig.at(p), {config, address, length});
  }
}

void emit_bin_select(adreno_cs::StreamWriter& out, const BinLayout& layout, const PipePlan* pipes, uint32_t column, uint32_t row, uint32_t size_address,
                     ArrayView<const uint32_t> pipe_data) {
  if (column >= layout.columns || row >= layout.rows) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  if (pipes) {
    const uint32_t p = pipes->pipe_of(column, row);
    if (p >= pipes->pipe_count || p >= pipe_data.size()) [[unlikely]] {
      out.reject(adreno_cs::WriterError::BadArgument);
      return;
    }
    const VscPipe& pipe = pipes->pipes[p];
    out.event_write(pkt::kEventHlsqFlush);
    out.wait_for_idle();
    out.write_register(reg::kPcVstreamControl,
                       reg::kPcVstreamControl_Size.place(pipe.w * pipe.h) | reg::kPcVstreamControl_N.place(pipes->index_in_pipe(column, row)));
    out.packet(pkt::kOpSetBinData, {pipe_data[p], size_address + 4 * p});
  } else {
    out.write_register(reg::kPcVstreamControl, 0);
  }
  const BinRect r = bin_rect(layout, column, row);
  // CP_SET_BIN is tagged A2xx in the database; the A3xx drivers emit it (AdrenoA3xx.Commands.md "CP_SET_BIN").
  out.packet(adreno_cs::op::kCpSetBin, {0, pkt::kSetBin_1_X1.place(r.x1) | pkt::kSetBin_1_Y1.place(r.y1), pkt::kSetBin_2_X2.place(r.x2) | pkt::kSetBin_2_Y2.place(r.y2)});
}

}  // namespace hardware::adreno_a3xx
