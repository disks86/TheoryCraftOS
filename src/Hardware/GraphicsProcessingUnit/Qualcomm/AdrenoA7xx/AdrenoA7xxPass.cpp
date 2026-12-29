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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxStreams.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

namespace hardware::adreno_a7xx {

using namespace reg::gpu;
namespace ir3 = adreno_ir3;
namespace event = adreno_cs::event;

namespace {

StateStatus writer_status(const adreno_cs::StreamWriter& out) { return out.ok() ? StateStatus::Ok : StateStatus::Writer; }

constexpr uint32_t xy(uint32_t x, uint32_t y) { return (x & 0x3fff) | (y & 0x3fff) << 16; }
constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

// The buffer ids of RB_RESOLVE_OPERATION: colour attachments 0-7, depth 8, separate stencil 9.
constexpr uint32_t kDepthBufferId = 8, kStencilBufferId = 9;
// CP_SET_MARKER USES_GMEM (bit 4) with the RM6 mode in bits 3:0.
constexpr uint32_t kCpSetMarkerUsesGmem = 1u << 4;

bool attachment_valid(const PassAttachment& a) {
  return (a.address & 63) == 0 && a.address >> 49 == 0 && a.tile_mode <= 3 && a.swap <= 3 && !(a.load && a.clear) && a.format != kFmtNone;
}

// One CCU_RESOLVE of `type` between the attachment's bin in GMEM and its system surface.
void resolve(const PassAttachment& a, uint32_t gmem_base, uint32_t buffer_id, bool depth, uint8_t type, adreno_cs::StreamWriter& out) {
  const uint32_t clear_mask = type == hw::kBlitClear ? (depth ? 0x1u : 0xfu) : 0u;
  out.write_register(kRbResolveOperation, kRbResolveOperation_Type.place(type) | kRbResolveOperation_Sample0.place(depth ? 1 : 0) |
                                              kRbResolveOperation_Depth.place(depth ? 1 : 0) | kRbResolveOperation_ClearMask.place(clear_mask) |
                                              kRbResolveOperation_BufferId.place(buffer_id));
  out.write_register(kRbResolveSystemBufferInfo, kRbResolveSystemBufferInfo_TileMode.place(a.tile_mode) |
                                                     kRbResolveSystemBufferInfo_ColorSwap.place(surface_swap(a.tile_mode, a.swap)) |
                                                     kRbResolveSystemBufferInfo_ColorFormat.place(a.format));
  out.write_register64(kRbResolveSystemBufferBase, a.address);
  out.write_register(kRbResolveSystemBufferPitch, a.pitch);
  out.write_register(kRbResolveSystemBufferArrayPitch, a.array_pitch);
  out.write_register(kRbResolveGmemBufferInfo, 0);   // one sample
  out.write_register(kRbResolveGmemBufferBase, gmem_base);
  if (type == hw::kBlitClear) out.write_registers(kRbResolveClearColorDw0, ArrayView<const uint32_t>(a.clear_value, 4));
  out.event_write7_no_data(event::kCcuResolve, 0);
}

template <typename Body>
void for_each_attachment(const PassInput& in, Body&& body) {
  for (uint32_t i = 0; i < in.colors; ++i) body(in.color[i], in.gmem->base[i], i, false);
  uint32_t next = in.colors;
  if (in.depth.present) body(in.depth, in.gmem->base[next++], kDepthBufferId, true);
  if (in.stencil.present) body(in.stencil, in.gmem->base[next], kStencilBufferId, true);
}

}  // namespace

void emit_barrier(adreno_cs::StreamWriter& out) {
  out.event_write7_no_data(event::kCcuCleanColor, 0);
  out.event_write7_no_data(event::kCcuCleanDepth, 0);
  out.event_write7_no_data(event::kCcuInvalidateColor, 0);
  out.event_write7_no_data(event::kCcuInvalidateDepth, 0);
  out.event_write7_no_data(event::kCacheClean, 0);
  out.event_write7_no_data(event::kCacheInvalidate7, 0);
  out.wait_for_idle();
}

StateStatus emit_render_pass(const PassInput& in, adreno_cs::StreamWriter& out) {
  if (!in.chip || !in.gmem || in.colors > kMaxColorTargets || in.width == 0 || in.height == 0 || in.width > 0x4000 || in.height > 0x4000) [[unlikely]]
    return StateStatus::BadArgument;
  const uint32_t buffers = in.colors + (in.depth.present ? 1 : 0) + (in.stencil.present ? 1 : 0);
  if (buffers == 0 || in.gmem->bin_w == 0 || in.gmem->bin_h == 0 || in.gmem->nbins_x == 0 || in.gmem->nbins_y == 0 ||
      (in.gmem->bin_w & 31) != 0 || (in.gmem->bin_h & 15) != 0 || (in.gmem->bin_w >> 5) > 0x3f || (in.gmem->bin_h >> 4) > 0x7f ||
      uint64_t{in.gmem->bin_w} * in.gmem->nbins_x < in.width || uint64_t{in.gmem->bin_h} * in.gmem->nbins_y < in.height) [[unlikely]]
    return StateStatus::BadArgument;
  if ((in.draws & 3) != 0 || in.draw_dwords > adreno_cs::kMaxIbDwords || (in.draws == 0) != (in.draw_dwords == 0)) [[unlikely]]
    return StateStatus::BadArgument;
  for (uint32_t i = 0; i < in.colors; ++i)
    if (!in.color[i].present || !attachment_valid(in.color[i])) [[unlikely]] return StateStatus::BadArgument;
  if ((in.depth.present && !attachment_valid(in.depth)) || (in.stencil.present && !attachment_valid(in.stencil))) [[unlikely]]
    return StateStatus::BadArgument;
  CcuLayout ccu;
  uint32_t ccu_cntl = 0;
  if (!ccu_layout(*in.chip, true, &ccu) || !rb_ccu_cache_cntl(ccu, &ccu_cntl)) [[unlikely]] return StateStatus::Unsupported;

  // A7xx 11.2 step 6: no binning pass, BR alone with concurrent binning off.
  out.thread_control(adreno_cs::kThreadBr | adreno_cs::kThreadConcurrentBinDisable);
  // A6xx 11.5 step 4.
  out.packet(adreno_cs::op::kCpSkipIb2EnableGlobal, {0u});
  out.packet(adreno_cs::op::kCpSkipIb2EnableLocal, {1u});
  // A7xx 11.4: the GMEM CCU placement needs the CCU clean and invalidated first.
  out.event_write7_no_data(event::kCcuCleanColor, 0);
  out.event_write7_no_data(event::kCcuCleanDepth, 0);
  out.event_write7_no_data(event::kCcuInvalidateColor, 0);
  out.event_write7_no_data(event::kCcuInvalidateDepth, 0);
  out.write_register(kRbCcuCacheCntl, ccu_cntl);

  // Attachments: system addresses (for the resolves) and GMEM bases.
  uint32_t srgb = 0;
  for (uint32_t i = 0; i < kMaxColorTargets; ++i) {
    const PassAttachment none;
    const PassAttachment& a = i < in.colors ? in.color[i] : none;
    const uint32_t reg = i * kRbMrtBufInfoStride;
    const uint32_t info = i < in.colors ? (kRbMrtBufInfo_ColorFormat.place(a.format) | kRbMrtBufInfo_ColorTileMode.place(a.tile_mode) |
                                           kRbMrtBufInfo_ColorSwap.place(surface_swap(a.tile_mode, a.swap)))
                                        : 0u;
    const uint32_t values[3] = {info, a.pitch, a.array_pitch};
    out.write_registers(kRbMrtBufInfo + reg, ArrayView<const uint32_t>(values, 3));
    out.write_register64(kRbMrtBase + reg, a.address);
    out.write_register(kRbMrtBaseGmem + reg, i < in.colors ? in.gmem->base[i] : 0u);
    out.write_register(kSpPsMrt + i * kSpPsMrtStride, i < in.colors ? kSpPsMrt_ColorFormat.place(a.format) : 0u);
    srgb |= (i < in.colors && a.srgb) ? 1u << i : 0u;
  }
  out.write_register(kRbSrgbCntl, srgb);
  out.write_register(kSpSrgbCntl, srgb);
  uint32_t next = in.colors;
  const uint32_t depth_info = in.depth.present ? kRbDepthBufferInfo_DepthFormat.place(kDepth6_32) | kRbDepthBufferInfo_Tilemode.place(in.depth.tile_mode) : 0u;
  out.write_register(kRbDepthBufferInfo, depth_info);
  out.write_register(kRbDepthBufferPitch, in.depth.present ? in.depth.pitch : 0u);
  out.write_register(kRbDepthBufferArrayPitch, in.depth.present ? in.depth.array_pitch : 0u);
  out.write_register64(kRbDepthBufferBase, in.depth.present ? in.depth.address : 0u);
  out.write_register(kRbDepthGmemBase, in.depth.present ? in.gmem->base[next++] : 0u);
  out.write_register(kGrasSuDepthBufferInfo, in.depth.present ? kRbDepthBufferInfo_DepthFormat.place(kDepth6_32) : 0u);
  out.write_register(kRbStencilBufferInfo,
                     in.stencil.present ? kRbStencilBufferInfo_SeparateStencil.place(1) | kRbStencilBufferInfo_Tilemode.place(in.stencil.tile_mode) : 0u);
  out.write_register(kRbStencilBufferPitch, in.stencil.present ? in.stencil.pitch : 0u);
  out.write_register(kRbStencilBufferArrayPitch, in.stencil.present ? in.stencil.array_pitch : 0u);
  out.write_register64(kRbStencilBufferBase, in.stencil.present ? in.stencil.address : 0u);
  out.write_register(kRbStencilGmemBase, in.stencil.present ? in.gmem->base[next] : 0u);
  // Every buffer in GMEM.
  out.write_register(kRbBufferCntl, 0);

  // One sample.
  const uint32_t ras = kGrasScRasMsaaCntl_Samples.place(kMsaaOne);
  const uint32_t dest = kGrasScDestMsaaCntl_Samples.place(kMsaaOne) | kGrasScDestMsaaCntl_MsaaDisable.place(1);
  out.write_register(kGrasScRasMsaaCntl, ras);
  out.write_register(kGrasScDestMsaaCntl, dest);
  out.write_register(kGrasScMsaaSamplePosCntl, 0);
  out.write_register(kRbRasMsaaCntl, ras);
  out.write_register(kRbDestMsaaCntl, dest);
  out.write_register(kRbMsaaSamplePosCntl, 0);

  // No LRZ.
  out.write_register(kGrasLrzCntl, 0);
  out.write_register(kRbLrzCntl, 0);

  // A6xx 11.5 "without hardware binning": every draw visible, stream-out not overridden, the bin size with RENDERING_PASS.
  out.packet(adreno_cs::op::kCpSetVisibilityOverride, {1u});
  out.write_register(kVpcSoOverride, 0);
  const uint32_t binw = in.gmem->bin_w >> 5, binh = in.gmem->bin_h >> 4;
  const uint32_t bin_cntl = kGrasScBinCntl_Binw.place(binw) | kGrasScBinCntl_Binh.place(binh) | kGrasScBinCntl_RenderMode.place(hw::kRenderingPass) |
                            kGrasScBinCntl_ForceLrzWriteDis.place(1);
  out.write_register(kGrasScBinCntl, bin_cntl);
  out.write_register(kRbCntl, bin_cntl);
  out.write_register(kRbResolveCntl3, kRbResolveCntl3_Binw.place(binw) | kRbResolveCntl3_Binh.place(binh));
  out.write_register(kVfdRenderMode, kVfdRenderMode_RenderMode.place(hw::kRenderingPass));
  // The blit scissor of A6xx 11.7 over the whole render area.
  out.write_register(kRbResolveCntl1, xy(0, 0));
  out.write_register(kRbResolveCntl2, xy(align_up(in.width, 16) - 1, align_up(in.height, 4) - 1));

  for (uint32_t by = 0; by < in.gmem->nbins_y; ++by) {
    for (uint32_t bx = 0; bx < in.gmem->nbins_x; ++bx) {
      const uint32_t x0 = bx * in.gmem->bin_w, y0 = by * in.gmem->bin_h;
      if (x0 >= in.width || y0 >= in.height) continue;
      const uint32_t x1 = (x0 + in.gmem->bin_w < in.width ? x0 + in.gmem->bin_w : in.width) - 1;
      const uint32_t y1 = (y0 + in.gmem->bin_h < in.height ? y0 + in.gmem->bin_h : in.height) - 1;
      out.set_marker(adreno_cs::enums::a6xx_marker::kRm6BinRenderStart | kCpSetMarkerUsesGmem);
      out.write_register(kGrasScWindowScissorTl, xy(x0, y0));
      out.write_register(kGrasScWindowScissorBr, xy(x1, y1));
      out.write_register(kGrasA2dScissorTl, xy(x0, y0));
      out.write_register(kGrasA2dScissorBr, xy(x1, y1));
      out.write_register(kRbWindowOffset, xy(x0, y0));
      out.write_register(kRbResolveWindowOffset, xy(x0, y0));
      out.write_register(kSpWindowOffset, xy(x0, y0));
      out.write_register(kTpl1WindowOffset, xy(x0, y0));
      // Loads and clears (A6xx 11.7), then the draws.
      for_each_attachment(in, [&](const PassAttachment& a, uint32_t gmem_base, uint32_t id, bool depth) {
        if (a.load) resolve(a, gmem_base, id, depth, hw::kBlitLoad, out);
        else if (a.clear) resolve(a, gmem_base, id, depth, hw::kBlitClear, out);
      });
      if (in.draws != 0) out.indirect_buffer(in.draws, in.draw_dwords);
      out.packet(adreno_cs::op::kCpSkipIb2EnableLocal, {0u});
      out.set_marker(adreno_cs::enums::a6xx_marker::kRm6BinResolve | kCpSetMarkerUsesGmem);
      for_each_attachment(in, [&](const PassAttachment& a, uint32_t gmem_base, uint32_t id, bool depth) {
        if (a.store) resolve(a, gmem_base, id, depth, hw::kBlitStore, out);
      });
      out.set_marker(adreno_cs::enums::a6xx_marker::kRm6BinRenderEnd);
    }
  }
  // A6xx 11.5 step 7 (without LRZ): the blit cache clean, then the barrier, so the stored images are in memory for the CPU and the
  // texture units.
  out.event_write7_no_data(event::kCcuResolveClean, 0);
  emit_barrier(out);
  return writer_status(out);
}

StateStatus emit_dispatch(const DispatchInput& in, adreno_cs::StreamWriter& out) {
  if (!in.isa || !in.chip || !in.shader || in.shader->stage != gpu::ShaderBackendStage::Compute || (in.code & 127) != 0) [[unlikely]]
    return StateStatus::BadArgument;
  uint64_t threads = 1;
  for (uint32_t d = 0; d < 3; ++d) {
    if (in.local_size[d] == 0 || in.local_size[d] > 1024) [[unlikely]] return StateStatus::BadArgument;
    threads *= in.local_size[d];
  }
  if (threads > 1024 || (in.indirect & 3) != 0 || in.indirect >> 49 != 0) [[unlikely]] return StateStatus::BadArgument;
  if (in.indirect == 0 && (in.groups[0] == 0 || in.groups[1] == 0 || in.groups[2] == 0)) return writer_status(out);   // an empty grid runs nothing
  GenerationProperties props;
  if (!generation_properties(*in.chip, &props)) [[unlikely]] return StateStatus::Unsupported;
  // A7xx 11.5: 32 KiB of shared memory per work group, a 40 KiB local buffer.
  if (in.shared_bytes > props.compute_shared_memory_bytes || in.local_buffer_bytes > props.compute_local_buffer_bytes) [[unlikely]]
    return StateStatus::Unsupported;
  const gpu::ShaderMetadata& m = *in.shader;

  out.thread_control(adreno_cs::kThreadBr);
  out.set_marker(adreno_cs::enums::a6xx_marker::kRm6Compute);
  out.write_register(kSpUpdateCntl, kStartSpUpdateCntl);
  Pm4StateSink sink(out);
  ir3::StageProgram p;
  p.stage = ir3::Stage::Compute;
  p.full_footprint = m.target[ir3::kTargetFullFootprint];
  p.half_footprint = m.target[ir3::kTargetHalfFootprint];
  p.branch_depth = m.target[ir3::kTargetBranchStack];
  p.instrlen = m.target[ir3::kTargetInstrlen];
  p.code_address = in.code;
  p.constlen = m.target[ir3::kTargetConstlen];
  p.ntex = p.nsamp = 0;
  const auto refused = [&]() { return out.ok() ? StateStatus::ProgramRefused : StateStatus::Writer; };
  if (ir3::write_stage_program(*in.isa, p, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return refused();
  ir3::ShaderLoad load;
  load.stage = ir3::Stage::Compute;
  load.code_address = in.code;
  load.instrlen = p.instrlen;
  load.constlen = p.constlen;
  if (ir3::write_shader_load(*in.isa, load, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return refused();
  ir3::ComputeRegisters cr;
  cr.shared_bytes = in.shared_bytes;
  cr.constlen = p.constlen;
  cr.work_group_id_regid = in.work_group_id_regid;
  cr.local_id_regid = in.local_id_regid;
  if (ir3::write_compute_registers(*in.isa, cr, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return refused();

  const uint32_t local = kSpCsNdrange0_Localsizex.place(in.local_size[0] - 1) | kSpCsNdrange0_Localsizey.place(in.local_size[1] - 1) |
                         kSpCsNdrange0_Localsizez.place(in.local_size[2] - 1);
  // Global sizes (work items) and zero offsets; with an indirect dispatch the CP fills the sizes from memory.
  const uint64_t gx = uint64_t{in.local_size[0]} * in.groups[0], gy = uint64_t{in.local_size[1]} * in.groups[1],
                 gz = uint64_t{in.local_size[2]} * in.groups[2];
  if (in.indirect == 0 && (gx > 0xffffffffu || gy > 0xffffffffu || gz > 0xffffffffu)) [[unlikely]] return StateStatus::BadArgument;
  const uint32_t ndrange[7] = {local | kSpCsNdrange0_Kerneldim.place(3),
                               in.indirect ? 0u : static_cast<uint32_t>(gx), 0u,
                               in.indirect ? 0u : static_cast<uint32_t>(gy), 0u,
                               in.indirect ? 0u : static_cast<uint32_t>(gz), 0u};
  out.write_registers(kSpCsNdrange0, ArrayView<const uint32_t>(ndrange, 7));
  out.write_register(kSpCsNdrange7, local);
  const uint32_t group[3] = {1u, 1u, 1u};
  out.write_registers(kSpCsKernelGroupX, ArrayView<const uint32_t>(group, 3));
  if (in.indirect != 0) {
    out.packet(adreno_cs::op::kCpExecCsIndirect, {0u, static_cast<uint32_t>(in.indirect), static_cast<uint32_t>(in.indirect >> 32), local});
  } else {
    out.packet(adreno_cs::op::kCpExecCs, {0u, in.groups[0], in.groups[1], in.groups[2]});
  }
  return writer_status(out);
}

}  // namespace hardware::adreno_a7xx
