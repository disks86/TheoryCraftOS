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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RenderState.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr uint32_t kResourceBarrierHeader = 0xAC000003;   // 11.1: DW0, 5 dwords

// 11.5, rows in UrbStage order: Xe2 minimum, Xe2 maximum, Xe3 maximum, Xe3P minimum, Xe3P maximum (Xe3 minimums are Xe2's).
struct UrbRow {
  uint16_t xe2_min, xe2_max, xe3_max, xe3p_min, xe3p_max;
};
constexpr UrbRow kUrb[] = {
    {64, 4800, 5888, 128, 5888},   // vertex
    {0, 1548, 1548, 2, 1548},      // hull
    {50, 4480, 4480, 128, 4480},   // domain
    {2, 1952, 1952, 4, 1952},      // geometry
    {0, 1548, 1548, 2, 1548},      // task
    {1, 1952, 1952, 4, 1952},      // mesh
};
static_assert(sizeof(kUrb) / sizeof(kUrb[0]) == static_cast<uint32_t>(UrbStage::Count), "one URB row per stage");

constexpr uint32_t kStageThreads[] = {546, 336, 546, 336, 0, 0};   // 11.5: vertex, hull, domain, geometry
static_assert(sizeof(kStageThreads) / sizeof(kStageThreads[0]) == static_cast<uint32_t>(UrbStage::Count), "one limit per stage");

// 11.6 (genxml xe3.xml), in ShaderState order.
constexpr StateField kRegisterBlocks[] = {
    {2, 26, 5},   // INTERFACE_DESCRIPTOR_DATA DW2 30:26
    {3, 0, 6},    // 3DSTATE_VS DW3 5:0
    {1, 4, 6},    // 3DSTATE_HS DW1 9:4
    {3, 0, 6},    // 3DSTATE_DS DW3 5:0
    {7, 26, 6},   // 3DSTATE_GS DW7 31:26
    {3, 0, 6},    // 3DSTATE_PS DW3 5:0
    {3, 20, 6},   // 3DSTATE_MESH_SHADER DW3 25:20
    {3, 20, 6},   // 3DSTATE_TASK_SHADER DW3 25:20
    {10, 0, 6},   // 3DSTATE_PS DW10 5:0, kernel start pointer 1 (Xe3P only)
};
static_assert(sizeof(kRegisterBlocks) / sizeof(kRegisterBlocks[0]) == static_cast<uint32_t>(ShaderState::Count), "one field per state");

constexpr uint8_t kBlocksBeforeXe3 = 3;   // 128 registers
constexpr uint8_t kBlocksLargest = 7;     // 256 registers
constexpr bool blocks_allowed(uint8_t value) { return value <= kBlocksLargest && value != 6; }

}  // namespace

Optional<RenderGeneration> render_generation(uint16_t graphics_version) {
  switch (graphics_version / 100) {
    case 20: return RenderGeneration::Xe2;
    case 30: return RenderGeneration::Xe3;
    case 35: return RenderGeneration::Xe3P;
    default: return {};
  }
}

bool resource_barrier(Xe2CommandWriter& w, const ResourceBarrier& b) {
  const bool bad = (b.wait_stages & ~barrier_stage::kAll) != 0 || (b.signal_stages & ~barrier_stage::kAll) != 0 ||
                   (b.caches & ~barrier_cache::kAll) != 0 || (b.barrier_id & 7u) != 0 || static_cast<uint32_t>(b.type) > 3;
  if (bad) [[unlikely]] return w.refuse();
  ArrayView<uint32_t> out = w.take(kResourceBarrierDwords);
  if (out.size() != kResourceBarrierDwords) [[unlikely]] return false;
  out[0] = kResourceBarrierHeader;
  out[1] = b.wait_stages | (b.signal_stages << 12) | (static_cast<uint32_t>(b.type) << 30);
  out[2] = b.caches;
  out[3] = static_cast<uint32_t>(b.barrier_id);
  out[4] = static_cast<uint32_t>(b.barrier_id >> 32);
  return true;
}

BarrierDecision choose_barrier(const BarrierRequest& r) {
  BarrierDecision d;
  const bool needs_pipe_control = r.post_sync_write | r.tile_cache_flush | r.data_cache_flush | r.command_streamer_stall |
                                  r.l3_fabric_flush;
  const bool bad = ((r.signal_stages | r.wait_stages) & ~barrier_stage::kAll) != 0 || (r.caches & ~barrier_cache::kAll) != 0;
  // A signal stage of none or top only is not useful.
  if (needs_pipe_control || bad || (r.signal_stages & ~barrier_stage::kTop) == 0) return d;
  uint32_t signal = r.signal_stages;
  // Colour is later than geometry; with GPGPU, pixel becomes colour.
  if ((signal & barrier_stage::kGeometry) != 0 && (signal & barrier_stage::kColor) != 0) signal &= ~barrier_stage::kGeometry;
  if ((signal & barrier_stage::kGpgpu) != 0 && (signal & barrier_stage::kPixel) != 0) {
    signal = (signal & ~barrier_stage::kPixel) | barrier_stage::kColor;
  }
  // Workaround 18037648410 (every platform of the document).
  if ((r.caches & barrier_cache::kVertexFetchInvalidate) != 0 && signal == barrier_stage::kGpgpu) signal |= barrier_stage::kGeometry;
  d.choice = BarrierChoice::ResourceBarrier;
  d.barrier.signal_stages = signal;
  d.barrier.wait_stages = r.wait_stages != 0 ? r.wait_stages : barrier_stage::kTop;
  d.barrier.type = BarrierType::Immediate;
  d.barrier.caches = r.caches;
  return d;
}

UrbLimits urb_limits(RenderGeneration generation, UrbStage stage) {
  const UrbRow& row = kUrb[static_cast<uint32_t>(stage) % static_cast<uint32_t>(UrbStage::Count)];
  switch (generation) {
    case RenderGeneration::Xe2: return {row.xe2_min, row.xe2_max};
    case RenderGeneration::Xe3: return {row.xe2_min, row.xe3_max};
    case RenderGeneration::Xe3P: return {row.xe3p_min, row.xe3p_max};
  }
  return {row.xe2_min, row.xe2_max};
}

uint32_t urb_default_kib(RenderGeneration generation) { return generation == RenderGeneration::Xe2 ? 768 : 600; }

uint32_t stage_max_threads(UrbStage stage) { return kStageThreads[static_cast<uint32_t>(stage) % static_cast<uint32_t>(UrbStage::Count)]; }

uint32_t prefetch_padding(EngineClass engine_class) {
  switch (engine_class) {
    case EngineClass::Render: return 4096;
    case EngineClass::Compute: return 1024;
    default: return 512;
  }
}

StateField register_blocks_field(ShaderState state) {
  return kRegisterBlocks[static_cast<uint32_t>(state) % static_cast<uint32_t>(ShaderState::Count)];
}

uint8_t register_blocks(RenderGeneration generation, uint32_t registers) {
  if (generation == RenderGeneration::Xe2) return kBlocksBeforeXe3;
  const uint32_t rounded = registers > 256 ? 257 : (registers + 31) / 32 * 32;
  for (uint8_t value = 0; value <= kBlocksLargest; ++value) {
    if (blocks_allowed(value) && register_count(value) >= rounded) return value;
  }
  return kBlocksLargest;   // more than 256 registers: the largest
}

uint32_t register_count(uint8_t value) { return blocks_allowed(value) ? (uint32_t{value} + 1) * 32 : 0; }

uint32_t threads_per_eu_estimate(uint8_t value) {
  const uint32_t blocks = uint32_t{value} + 1;
  return 32 / (blocks > 3 ? blocks : 3);
}

bool set_register_blocks(ArrayView<uint32_t> state, ShaderState which, RenderGeneration generation, uint8_t value) {
  const StateField f = register_blocks_field(which);
  const uint32_t mask = (1u << f.width) - 1;
  const bool missing = generation == RenderGeneration::Xe2 || (which == ShaderState::PsKsp1 && generation != RenderGeneration::Xe3P);
  if (missing || !blocks_allowed(value) || value > mask || state.size() <= f.dword) [[unlikely]] {
    return false;
  }
  state[f.dword] = (state[f.dword] & ~(mask << f.shift)) | (uint32_t{value} << f.shift);
  return true;
}

}  // namespace hardware::intel_xe2
