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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_a8xx {

using namespace reg::gpu;
using reg::kBinCntl_Binh;
using reg::kBinCntl_Binw;
using reg::kBinCntl_ForceLrzWriteDis;
using reg::kBinCntl_RenderMode;
namespace event = adreno_cs::event;
namespace marker = adreno_cs::enums::a6xx_marker;

namespace {

StateStatus writer_status(const adreno_cs::StreamWriter& out) { return out.ok() ? StateStatus::Ok : StateStatus::Writer; }

constexpr uint32_t xy(uint32_t x, uint32_t y) { return (x & 0x3fff) | (y & 0x3fff) << 16; }
constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

// The A8xx CP_SET_MARKER of a render mode (section 10: MODE 6:0, USES_GMEM bit 7). Every mode used here fits seven bits.
uint32_t render_marker(uint32_t mode, bool uses_gmem) { return set_marker_render_mode(mode, uses_gmem).value_or(0); }

bool attachment_valid(const PassAttachment& a) {
  return (a.address & 63) == 0 && a.address != 0 && a.address >> 49 == 0 && a.tile_mode <= hw::a6xx_tile_mode::kTile6_3 && a.swap <= 3 &&
         !(a.load && a.clear) && a.format != hw::a6xx_format::kFmt6None && a.pitch != 0;
}

// One CCU_RESOLVE of `type` between the attachment's bin in GMEM and its system surface (A6xx 11.7).
void resolve(const PassAttachment& a, uint32_t gmem_base, uint32_t buffer_id, bool depth, uint32_t type, adreno_cs::StreamWriter& out) {
  const bool clear = type == hw::a6xx_blit_event_type::kBlitEventClear;
  const uint32_t clear_mask = clear ? (depth ? 0x1u : 0xfu) : 0u;
  out.write_register(kRbResolveOperation, kRbResolveOperation_Type.place(type) | kRbResolveOperation_Sample0.place(depth ? 1 : 0) |
                                              kRbResolveOperation_Depth.place(depth ? 1 : 0) | kRbResolveOperation_ClearMask.place(clear_mask) |
                                              kRbResolveOperation_BufferId.place(buffer_id));
  out.write_register(kRbResolveCntl0, 0);   // not a YUV plane
  out.write_register(kRbResolveSystemBufferInfo, kRbResolveSystemBufferInfo_TileMode.place(a.tile_mode) |
                                                     kRbResolveSystemBufferInfo_Samples.place(hw::a3xx_msaa_samples::kMsaaOne) |
                                                     kRbResolveSystemBufferInfo_ColorSwap.place(a.swap) |
                                                     kRbResolveSystemBufferInfo_ColorFormat.place(a.format));
  out.write_register64(kRbResolveSystemBufferBase, a.address);
  out.write_register(kRbResolveSystemBufferPitch, a.pitch);
  out.write_register(kRbResolveSystemBufferArrayPitch, a.array_pitch);
  out.write_register(kRbResolveGmemBufferInfo, kRbResolveGmemBufferInfo_Samples.place(hw::a3xx_msaa_samples::kMsaaOne));
  out.write_register(kRbResolveGmemBufferBase, gmem_base);
  if (clear) out.write_registers(kRbResolveClearColorDw0, ArrayView<const uint32_t>(a.clear_value, 4));
  out.event_write7_no_data(event::kCcuResolve, 0);
}

template <typename Body>
void for_each_attachment(const PassInput& in, Body&& body) {
  for (uint32_t i = 0; i < in.colors; ++i) body(in.color[i], in.gmem->base[i], i, false);
  uint32_t next = in.colors;
  if (in.depth.present) body(in.depth, in.gmem->base[next++], kDepthBufferId, true);
  if (in.stencil.present) body(in.stencil, in.gmem->base[next], kStencilBufferId, true);
}

void ccu_clean_invalidate(adreno_cs::StreamWriter& out) {
  out.event_write7_no_data(event::kCcuCleanColor, 0);
  out.event_write7_no_data(event::kCcuCleanDepth, 0);
  out.event_write7_no_data(event::kCcuInvalidateColor, 0);
  out.event_write7_no_data(event::kCcuInvalidateDepth, 0);
}

}  // namespace

void emit_stream_start(adreno_cs::StreamWriter& out) {
  out.thread_control(kStreamThreads);
  for (const RegisterValue& r : stream_preamble()) out.write_register(r.reg, r.value);
  out.write_register(kSpModeCntl, start_sp_mode_cntl());
}

StateStatus emit_cache_placement(const GmemCacheLayout& c, adreno_cs::StreamWriter& out) {
  uint32_t ccu_cntl = 0;
  if (!rb_ccu_cache_cntl(c, &ccu_cntl)) [[unlikely]] return StateStatus::BadArgument;
  // A6xx 11.8: a CCU that still holds data cannot be invalidated, and the placement changes only on an empty CCU.
  ccu_clean_invalidate(out);
  out.write_register(kRbCcuCacheCntl, ccu_cntl);
  // Section 11: the VPC and PC buffers get their GMEM base and (per-CCU) size from the VPC cache class.
  out.write_register(kVpcAttrBufGmemSize, c.attr_size);
  out.write_register(kVpcAttrBufGmemBase, c.attr_offset);
  out.write_register(kVpcPosBufGmemSize, c.pos_size);
  out.write_register(kVpcPosBufGmemBase, c.pos_offset);
  out.write_register(kVpcBvPosBufGmemSize, c.bv_pos_size);
  out.write_register(kVpcBvPosBufGmemBase, c.bv_pos_offset);
  out.write_register(kPcAttrBufGmemSize, c.attr_size);
  out.write_register(kPcPosBufGmemSize, c.pos_size);
  out.write_register(kPcBvPosBufGmemSize, c.bv_pos_size);
  return writer_status(out);
}

StateStatus emit_bin_size(uint32_t bin_w, uint32_t bin_h, uint32_t render_mode, bool force_lrz_write_disable, adreno_cs::StreamWriter& out) {
  const uint32_t binw = bin_w >> 5, binh = bin_h >> 4;
  if (bin_w == 0 || bin_h == 0 || (bin_w & 31) != 0 || (bin_h & 15) != 0 || binw > kBinCntl_Binw.take(0xffffffffu) ||
      binh > kBinCntl_Binh.take(0xffffffffu) || bin_w > kRbMrtGmemDimension_Width.take(0xffffffffu) ||
      bin_h > kRbMrtGmemDimension_Height.take(0xffffffffu) || render_mode > hw::a6xx_render_mode::kBinningPass) [[unlikely]]
    return StateStatus::BadArgument;
  const uint32_t bin_cntl = kBinCntl_Binw.place(binw) | kBinCntl_Binh.place(binh) | kBinCntl_RenderMode.place(render_mode) |
                            kBinCntl_ForceLrzWriteDis.place(force_lrz_write_disable ? 1 : 0);
  // Section 11 "Binning and GMEM": every unit that uses the bin size.
  out.write_register(kGrasScBinCntl, bin_cntl);
  out.write_register(kRbCntl, bin_cntl);
  out.write_register(kTpl1BinSize, kTpl1BinSize_Binw.place(binw) | kTpl1BinSize_Binh.place(binh));
  out.write_register(kTpl1A2dBinSize, kTpl1A2dBinSize_Binw.place(binw) | kTpl1A2dBinSize_Binh.place(binh));
  out.write_register(kSpBinSize, kSpBinSize_Binw.place(binw) | kSpBinSize_Binh.place(binh));
  const uint32_t dimension = kRbMrtGmemDimension_Width.place(bin_w) | kRbMrtGmemDimension_Height.place(bin_h);
  static_assert(kRbMrtGmemDimension.stride == 1 && kRbMrtGmemDimension.count == kMaxColorTargets);
  const uint32_t dimensions[kMaxColorTargets] = {dimension, dimension, dimension, dimension, dimension, dimension, dimension, dimension};
  out.write_registers(kRbMrtGmemDimension.at(0), ArrayView<const uint32_t>(dimensions, kMaxColorTargets));
  out.write_register(kRbDepthGmemDimension, kRbDepthGmemDimension_Width.place(bin_w) | kRbDepthGmemDimension_Height.place(bin_h));
  out.write_register(kRbStencilGmemDimension, kRbStencilGmemDimension_Width.place(bin_w) | kRbStencilGmemDimension_Height.place(bin_h));
  // A6xx 11.5: the resolve engine's bin size and the vertex fetch's render mode.
  out.write_register(kRbResolveCntl3, kRbResolveCntl3_Binw.place(binw) | kRbResolveCntl3_Binh.place(binh));
  out.write_register(kVfdRenderMode, kVfdRenderMode_RenderMode.place(render_mode));
  return writer_status(out);
}

void emit_barrier(adreno_cs::StreamWriter& out) {
  ccu_clean_invalidate(out);
  out.event_write7_no_data(event::kCacheClean, 0);
  out.event_write7_no_data(event::kCacheInvalidate7, 0);
  out.wait_for_idle();
}

StateStatus emit_render_pass(const PassInput& in, adreno_cs::StreamWriter& out) {
  if (!in.device || !in.gmem || in.colors > kMaxColorTargets || in.width == 0 || in.height == 0 || in.width > 0x4000 || in.height > 0x4000)
      [[unlikely]]
    return StateStatus::BadArgument;
  const GmemLayout& g = *in.gmem;
  const uint32_t buffers = in.colors + (in.depth.present ? 1 : 0) + (in.stencil.present ? 1 : 0);
  if (buffers == 0 || g.nbins_x == 0 || g.nbins_y == 0 || g.bin_w == 0 || g.bin_h == 0 || uint64_t{g.bin_w} * g.nbins_x < in.width ||
      uint64_t{g.bin_h} * g.nbins_y < in.height || (g.bin_w % in.device->tile_align_w) != 0 || (g.bin_h % in.device->tile_align_h) != 0)
      [[unlikely]]
    return StateStatus::BadArgument;
  if ((in.draws & 3) != 0 || in.draw_dwords > adreno_cs::kMaxIbDwords || (in.draws == 0) != (in.draw_dwords == 0)) [[unlikely]]
    return StateStatus::BadArgument;
  for (uint32_t i = 0; i < in.colors; ++i)
    if (!in.color[i].present || !attachment_valid(in.color[i])) [[unlikely]] return StateStatus::BadArgument;
  if ((in.depth.present && !attachment_valid(in.depth)) || (in.stencil.present && !attachment_valid(in.stencil))) [[unlikely]]
    return StateStatus::BadArgument;
  GmemCacheLayout caches;
  if (gmem_cache_layout(*in.device, in.gmem_bytes, true, &caches) != LayoutStatus::Ok) [[unlikely]] return StateStatus::Unsupported;
  // The bins live below the lowest cache (the depth CCU cache); a layout made for more GMEM would overwrite the caches.
  if (g.end > caches.free_bytes) [[unlikely]] return StateStatus::BadArgument;
  for (uint32_t i = 0; i < buffers; ++i)
    if (g.base[i] >= g.end || (g.page_align != 0 && g.base[i] % g.page_align != 0)) [[unlikely]] return StateStatus::BadArgument;

  // Section 3 and hw_init step 26: no binning pass, BR alone with concurrent binning off.
  out.thread_control(kStreamThreads);
  // A6xx 11.5 step 4.
  out.packet(adreno_cs::op::kCpSkipIb2EnableGlobal, {0u});
  out.packet(adreno_cs::op::kCpSkipIb2EnableLocal, {1u});
  const StateStatus placed = emit_cache_placement(caches, out);
  if (placed != StateStatus::Ok) [[unlikely]] return placed;

  // Attachments: system addresses (for the resolves) and GMEM bases.
  uint32_t srgb = 0;
  for (uint32_t i = 0; i < kMaxColorTargets; ++i) {
    const PassAttachment none;
    const bool used = i < in.colors;
    const PassAttachment& a = used ? in.color[i] : none;
    const uint32_t info = used ? (kRbMrtBufInfo_ColorFormat.place(a.format) | kRbMrtBufInfo_ColorTileMode.place(a.tile_mode) |
                                  kRbMrtBufInfo_ColorSwap.place(a.swap))
                               : 0u;
    static_assert(kRbMrtPitch.first == kRbMrtBufInfo.first + 1 && kRbMrtArrayPitch.first == kRbMrtBufInfo.first + 2);
    const uint32_t values[3] = {info, a.pitch, a.array_pitch};
    out.write_registers(kRbMrtBufInfo.at(i), ArrayView<const uint32_t>(values, 3));
    out.write_register64(kRbMrtBase.at(i), a.address);
    out.write_register(kRbMrtBaseGmem.at(i), used ? g.base[i] : 0u);
    out.write_register(kSpPsMrt.at(i), used ? kSpPsMrt_ColorFormat.place(a.format) : 0u);
    srgb |= (used && a.srgb) ? 1u << i : 0u;
  }
  out.write_register(kRbSrgbCntl, srgb);
  out.write_register(kSpSrgbCntl, srgb);
  uint32_t next = in.colors;
  const PassAttachment& d = in.depth;
  const uint32_t depth_format = d.present ? hw::a6xx_depth_format::kDepth6_32 : hw::a6xx_depth_format::kDepth6None;
  out.write_register(kRbDepthBufferInfo, kRbDepthBufferInfo_DepthFormat.place(depth_format) | kRbDepthBufferInfo_Tilemode.place(d.present ? d.tile_mode : 0));
  out.write_register(kRbDepthBufferPitch, d.present ? d.pitch : 0u);
  out.write_register(kRbDepthBufferArrayPitch, d.present ? d.array_pitch : 0u);
  out.write_register64(kRbDepthBufferBase, d.present ? d.address : 0u);
  out.write_register(kRbDepthGmemBase, d.present ? g.base[next++] : 0u);
  out.write_register(kGrasSuDepthBufferInfo, kGrasSuDepthBufferInfo_DepthFormat.place(depth_format));
  const PassAttachment& s = in.stencil;
  out.write_register(kRbStencilBufferInfo,
                     s.present ? kRbStencilBufferInfo_SeparateStencil.place(1) | kRbStencilBufferInfo_Tilemode.place(s.tile_mode) : 0u);
  out.write_register(kRbStencilBufferPitch, s.present ? s.pitch : 0u);
  out.write_register(kRbStencilBufferArrayPitch, s.present ? s.array_pitch : 0u);
  out.write_register64(kRbStencilBufferBase, s.present ? s.address : 0u);
  out.write_register(kRbStencilGmemBase, s.present ? g.base[next] : 0u);
  // Every buffer in GMEM (no *_SYSMEM bit).
  out.write_register(kRbBufferCntl, 0);

  // One sample.
  const uint32_t ras = kGrasScRasMsaaCntl_Samples.place(hw::a3xx_msaa_samples::kMsaaOne);
  const uint32_t dest = kGrasScDestMsaaCntl_Samples.place(hw::a3xx_msaa_samples::kMsaaOne) | kGrasScDestMsaaCntl_MsaaDisable.place(1);
  out.write_register(kGrasScRasMsaaCntl, ras);
  out.write_register(kGrasScDestMsaaCntl, dest);
  out.write_register(kGrasScMsaaSamplePosCntl, 0);
  out.write_register(kRbRasMsaaCntl, ras);
  out.write_register(kRbDestMsaaCntl, dest);
  out.write_register(kRbMsaaSamplePosCntl, 0);

  // No LRZ in this pass.
  out.write_register(kGrasLrzCntl, 0);
  out.write_register(kRbLrzCntl, 0);

  // A6xx 11.5 "without hardware binning": every draw visible, stream-out not overridden, the bin size with RENDERING_PASS.
  out.packet(adreno_cs::op::kCpSetVisibilityOverride, {1u});
  out.write_register(kVpcSoOverride, 0);
  const StateStatus sized = emit_bin_size(g.bin_w, g.bin_h, hw::a6xx_render_mode::kRenderingPass, true, out);
  if (sized != StateStatus::Ok) [[unlikely]] return sized;
  // The blit scissor of A6xx 11.7 over the whole render area.
  out.write_register(kRbResolveCntl1, xy(0, 0));
  out.write_register(kRbResolveCntl2, xy(align_up(in.width, 16) - 1, align_up(in.height, 4) - 1));

  for (uint32_t by = 0; by < g.nbins_y; ++by) {
    for (uint32_t bx = 0; bx < g.nbins_x; ++bx) {
      const uint32_t x0 = bx * g.bin_w, y0 = by * g.bin_h;
      if (x0 >= in.width || y0 >= in.height) continue;
      const uint32_t x1 = (in.width - x0 > g.bin_w ? x0 + g.bin_w : in.width) - 1;
      const uint32_t y1 = (in.height - y0 > g.bin_h ? y0 + g.bin_h : in.height) - 1;
      out.set_marker(render_marker(marker::kRm6BinRenderStart, true));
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
        if (a.load) resolve(a, gmem_base, id, depth, hw::a6xx_blit_event_type::kBlitEventLoad, out);
        else if (a.clear) resolve(a, gmem_base, id, depth, hw::a6xx_blit_event_type::kBlitEventClear, out);
      });
      if (in.draws != 0) out.indirect_buffer(in.draws, in.draw_dwords);
      out.packet(adreno_cs::op::kCpSkipIb2EnableLocal, {0u});
      out.set_marker(render_marker(marker::kRm6BinResolve, true));
      for_each_attachment(in, [&](const PassAttachment& a, uint32_t gmem_base, uint32_t id, bool depth) {
        if (a.store) resolve(a, gmem_base, id, depth, hw::a6xx_blit_event_type::kBlitEventStore, out);
      });
      out.set_marker(render_marker(marker::kRm6BinRenderEnd, false));
    }
  }
  // A6xx 11.5 step 7 (without LRZ): the blit cache clean, then the barrier, so the stored images are in memory for the CPU and the texture
  // units.
  out.event_write7_no_data(event::kCcuResolveClean, 0);
  emit_barrier(out);
  return writer_status(out);
}

}  // namespace hardware::adreno_a8xx
