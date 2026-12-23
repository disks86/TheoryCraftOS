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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxBinning.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxInternal.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_a2xx {

namespace op = adreno_cs::op;

namespace {

constexpr uint32_t kFloatHalf = 0x3F000000u;
constexpr uint32_t kFloatSign = 0x80000000u;
constexpr uint32_t ceil_div(uint32_t a, uint32_t b) { return a / b + (a % b != 0); }

// 32 x (bin x (1 - pipe origin) - area origin) / (255 x bin): the offset of the mapping, Mesa's (-origin / 8 + 0.125 - mul x area origin) x 256/255
// as one exact ratio rounded once.
uint32_t pipe_offset(uint32_t bin, uint32_t pipe_origin_tiles, uint32_t area_origin) {
  const int64_t numerator = 32 * (int64_t{bin} * (1 - int64_t{pipe_origin_tiles}) - int64_t{area_origin});
  const uint64_t magnitude = static_cast<uint64_t>(numerator < 0 ? -numerator : numerator);
  const uint32_t value = float_bits_of_ratio(static_cast<uint32_t>(magnitude), 255 * bin);
  return numerator < 0 ? value | kFloatSign : value;
}

void refuse(StreamWriter& out) { out.reject(adreno_cs::WriterError::BadArgument); }

}  // namespace

bool plan_pipes(const BinPlan& plan, PipePlan& out) {
  out = PipePlan();
  if (plan.tiles() < kBinMinTiles || plan.bin_w == 0 || plan.bin_h == 0) return false;
  PipePlan p;
  p.columns = ceil_div(plan.nx, kBinPipeTiles);
  p.rows = ceil_div(plan.ny, kBinPipeTiles);
  if (p.pipes() > kBinMaxPipes) return false;
  out = p;
  return true;
}

uint32_t tile_pipe(const PipePlan& pipes, const Tile& tile) { return (tile.row / kBinPipeTiles) * pipes.columns + tile.column / kBinPipeTiles; }

uint32_t tile_bin_code(const Tile& tile) {
  return reg::kVgtCurrentBinIdMin_Row.place(tile.row % kBinPipeTiles + 1) | reg::kVgtCurrentBinIdMin_Column.place(tile.column % kBinPipeTiles + 1);
}

uint32_t bin_stream_bytes(uint32_t vertices) {
  if (vertices == 0 || vertices >= kBinStreamMaxBytes) return 0;
  const uint32_t bytes = (vertices + kBinStreamAlignBytes - 1) & ~(kBinStreamAlignBytes - 1);
  return bytes < kBinStreamMaxBytes ? bytes : 0;
}

bool bin_stream_constant(uint32_t address, uint32_t size, uint32_t (&out)[4]) {
  if ((address & 3u) != 0 || size == 0 || size >= kBinStreamMaxBytes) [[unlikely]] return false;
  out[0] = (address >> 2) | kBinStreamX;
  out[1] = kBinStreamY;
  out[2] = kBinStreamZ;
  out[3] = kBinStreamW | size;
  return true;
}

bool bin_pipe_constants(const BinPlan& plan, const PipePlan& pipes, uint32_t pipe, uint32_t (&out)[8]) {
  if (pipes.columns == 0 || pipe >= pipes.pipes() || plan.bin_w == 0 || plan.bin_h == 0) [[unlikely]] return false;
  const uint32_t origin_x = kBinPipeTiles * (pipe % pipes.columns), origin_y = kBinPipeTiles * (pipe / pipes.columns);
  out[0] = pipe_offset(plan.bin_w, origin_x, plan.origin_x);
  out[1] = pipe_offset(plan.bin_h, origin_y, plan.origin_y);
  out[2] = kFloatHalf;
  out[3] = kFloatZero;
  out[4] = float_bits_of_ratio(32, 255 * plan.bin_w);   // 1 / (bin x 8) x 256/255
  out[5] = float_bits_of_ratio(32, 255 * plan.bin_h);
  out[6] = kFloatZero;
  out[7] = kFloatZero;
  return true;
}

void emit_bin_frame_constants(StreamWriter& out, const BinPlan& plan, const PipePlan& pipes, ArrayView<const uint32_t> addresses, uint32_t stream_bytes) {
  const uint32_t n = pipes.pipes();
  if (n == 0 || n > kBinMaxPipes || addresses.size() != n) [[unlikely]] return refuse(out);
  uint32_t streams[kBinMaxPipes * 4] = {};
  uint32_t mapping[kBinMaxPipes * 8] = {};
  for (uint32_t i = 0; i < n; ++i) {
    uint32_t s[4], m[8];
    if (!bin_stream_constant(addresses[i], stream_bytes, s) || !bin_pipe_constants(plan, pipes, i, m)) [[unlikely]] return refuse(out);
    const bool copied = ArrayView<uint32_t>(streams).subview(i * 4, 4).copy_from(ArrayView<const uint32_t>(s)) &&
                        ArrayView<uint32_t>(mapping).subview(i * 8, 8).copy_from(ArrayView<const uint32_t>(m));
    if (!copied) [[unlikely]] return refuse(out);
  }
  set_constant(out, ConstantSpace::Alu, kBinStreamConstantHeader, ArrayView<const uint32_t>(streams).first(n * 4));
  set_constant(out, ConstantSpace::Alu, kBinPipeConstantHeader, ArrayView<const uint32_t>(mapping).first(n * 8));
}

void emit_bin_vertex_offset(StreamWriter& out, uint32_t vertices) {
  const uint32_t c64[4] = {float_bits_of_uint(vertices), kFloatZero, kFloatZero, kFloatZero};
  set_constant(out, ConstantSpace::Alu, kBinVertexOffsetHeader, ArrayView<const uint32_t>(c64));
}

uint32_t bin_program_cntl(uint32_t vs_regs_field) {
  return reg::kSqProgramCntl_VsRegs.place(vs_regs_field) | reg::kSqProgramCntl_PsRegs.place(0x80) | reg::kSqProgramCntl_VsResource.place(1) |
         reg::kSqProgramCntl_PsResource.place(1) | reg::kSqProgramCntl_VsExportCount.place(0) | reg::kSqProgramCntl_VsExportMode.place(0) |
         reg::kSqProgramCntl_PsExportMode.place(2) | reg::kSqProgramCntl_GenIndexVtx.place(1);
}

uint32_t bin_mode_control() { return reg::kPaSuScModeCntl_FaceKillEnable.place(1); }

void emit_bin_pass(StreamWriter& out, uint32_t ib_address, uint32_t ib_dwords) {
  if (ib_address == 0 || (ib_address & 3u) != 0 || ib_dwords == 0) [[unlikely]] return refuse(out);
  set_context_register(out, reg::kVgtVertexReuseBlockCntl, kBinReuseBinning);
  out.indirect_buffer(ib_address, ib_dwords);
  set_context_register(out, reg::kVgtVertexReuseBlockCntl, kBinReuseNormal);
}

void emit_bin_tile(StreamWriter& out, const Tile& tile, uint32_t stream_address) {
  if (stream_address == 0 || (stream_address & 3u) != 0) [[unlikely]] return refuse(out);
  const uint32_t code = tile_bin_code(tile);
  set_context_register(out, reg::kVgtCurrentBinIdMin, code);
  set_context_register(out, reg::kVgtCurrentBinIdMax, code);
  set_draw_init_flags(out, stream_address);
}

bool draw_bins(const ChipInfo& chip, const DrawCall& draw) {
  const bool point = draw.prim == Primitive::PointList || draw.prim == Primitive::PointListPsize;
  return chip.a20x && draw.source == IndexSource::AutoIndex && !point && draw.count <= kMaxDrawVertices && draw_call_valid(chip, draw) &&
         draw.dummy_indices_address != 0;
}

uint32_t emit_bin_draw(StreamWriter& out, const ChipInfo& chip, const DrawCall& draw, uint32_t bin_vertex_offset) {
  if (!draw_bins(chip, draw)) [[unlikely]] {
    refuse(out);
    return 0;
  }
  set_context_register(out, reg::kVgtIndxOffset, draw.first);
  out.write_register(reg::kTcCntlStatus, reg::kTcCntlStatus_L2Invalidate.place(1));
  a20x_dma_workaround(out, draw.dummy_indices_address);
  const uint32_t at = out.dwords();
  draw_bin_a20x(out, a20x_initiator(draw.prim, draw.source, draw.index_size, draw.count, draw.face_cull), bin_vertex_offset, draw.count);
  out.wait_for_idle();
  return at;
}

bool rewrite_bin_draw(ArrayView<uint32_t> ib, uint64_t at) {
  if (at >= ib.size()) [[unlikely]] return false;
  const uint32_t header = ib[at];
  const uint32_t payload = ((header >> 16) & 0x3FFFu) + 1;
  const bool bin = (header >> 30) == 3 && ((header >> 8) & 0x7Fu) == op::kCpDrawIndxBin && (payload == 4 || payload == 6);
  if (!bin || payload > ib.size() - at - 1) [[unlikely]] return false;
  const uint32_t initiator = ib[at + 2] & ~(kA20xPreFetchCullEnable | kA20xGrpCullEnable);
  const uint32_t address = payload == 6 ? ib[at + 5] : 0, bytes = payload == 6 ? ib[at + 6] : 0;
  ib[at] = adreno_cs::pkt3(op::kCpNop, 1);
  ib[at + 1] = 0;
  ib[at + 2] = adreno_cs::pkt3(op::kCpDrawIndx, payload - 2);
  ib[at + 3] = 0;
  ib[at + 4] = initiator;
  if (payload == 6) {
    ib[at + 5] = address;
    ib[at + 6] = bytes;
  }
  return true;
}

}  // namespace hardware::adreno_a2xx
