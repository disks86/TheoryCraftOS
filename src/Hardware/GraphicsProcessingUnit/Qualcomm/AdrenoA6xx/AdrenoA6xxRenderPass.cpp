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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRenderPass.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_a6xx {

using adreno_cs::WriterError;
namespace op = adreno_cs::op;
namespace marker = adreno_cs::enums::a6xx_marker;
using namespace reg::gpu;

namespace {

constexpr uint32_t kMaxBins = kMaxVscPipes * adreno_cs::kVscMaxTilesPerPipe;   // 1024: every bin has a pipe and a visibility bit
constexpr uint32_t kIbPacketDwords = 4;                                         // CP_INDIRECT_BUFFER: header, address low, high, size

bool ib_valid(const IbRef& ib) { return (ib.address == 0) == (ib.dwords == 0) && (ib.address & 3) == 0; }

bool ibs_valid(ArrayView<const IbRef> ibs) {
  for (const IbRef& ib : ibs) {
    if (!ib_valid(ib)) [[unlikely]] return false;
  }
  return true;
}

uint32_t present_count(ArrayView<const IbRef> ibs) {
  uint32_t n = 0;
  for (const IbRef& ib : ibs) n += ib.present();
  return n;
}

void call(StreamWriter& out, const IbRef& ib) {
  if (ib.present()) out.indirect_buffer(ib.address, ib.dwords);
}

bool area_valid(const RenderArea& area) {
  return area.width != 0 && area.height != 0 && area.x < kMaxRenderCoordinate && area.y < kMaxRenderCoordinate &&
         area.width <= kMaxRenderCoordinate - area.x && area.height <= kMaxRenderCoordinate - area.y;
}

uint32_t xy(uint32_t x, uint32_t y) { return kRbWindowOffset_X.place(x) | kRbWindowOffset_Y.place(y); }

// GRAS_SC_WINDOW_SCISSOR_TL/BR and GRAS_A2D_SCISSOR_TL/BR (inclusive maxima). The four fields share the X [13:0], Y [29:16] layout.
void emit_scissor(StreamWriter& out, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
  const uint32_t window[2] = {kGrasScWindowScissorTl_X.place(x0) | kGrasScWindowScissorTl_Y.place(y0),
                              kGrasScWindowScissorBr_X.place(x1) | kGrasScWindowScissorBr_Y.place(y1)};
  out.write_registers(kGrasScWindowScissorTl, ArrayView<const uint32_t>(window, 2));
  const uint32_t blit[2] = {kGrasA2dScissorTl_X.place(x0) | kGrasA2dScissorTl_Y.place(y0),
                            kGrasA2dScissorBr_X.place(x1) | kGrasA2dScissorBr_Y.place(y1)};
  out.write_registers(kGrasA2dScissorTl, ArrayView<const uint32_t>(blit, 2));
}

void emit_area_scissor(StreamWriter& out, const RenderArea& area) {
  emit_scissor(out, area.x, area.y, area.x + area.width - 1, area.y + area.height - 1);
}

// RB_WINDOW_OFFSET, RB_RESOLVE_WINDOW_OFFSET, SP_WINDOW_OFFSET, TPL1_WINDOW_OFFSET (step 6.1; 0 in step 5.6 and in sysmem mode).
void emit_window_offset(StreamWriter& out, uint32_t x, uint32_t y, bool with_resolve_and_sp) {
  const uint32_t value = xy(x, y);
  out.write_register(kRbWindowOffset, value);
  if (with_resolve_and_sp) {
    out.write_register(kRbResolveWindowOffset, value);
    out.write_register(kSpWindowOffset, value);
  }
  out.write_register(kTpl1WindowOffset, value);
}

// The bin size of a pass: GRAS_SC_BIN_CNTL and RB_CNTL with the same value, VFD_RENDER_MODE with the render mode, RB_RESOLVE_CNTL_3 with the
// bin size. `cntl` comes from bin_cntl (already checked).
void emit_bin_size(StreamWriter& out, uint32_t cntl, uint32_t bin_w, uint32_t bin_h, uint32_t render_mode) {
  out.write_register(kGrasScBinCntl, cntl);
  out.write_register(kRbCntl, cntl);
  out.write_register(kVfdRenderMode, kVfdRenderMode_RenderMode.place(render_mode));
  out.write_register(kRbResolveCntl3, kRbResolveCntl3_Binw.place(bin_w >> kRbResolveCntl3_BinwShr) |
                                          kRbResolveCntl3_Binh.place(bin_h >> kRbResolveCntl3_BinhShr));
}

void emit_so_override(StreamWriter& out, bool disable) { out.write_register(kVpcSoOverride, kVpcSoOverride_Disable.place(disable)); }

// The bins of `layout` in visiting order, after checking that they tile the area exactly: every pipe inside the grid with at most 32 bins, no bin
// in two pipes, every bin in one. `visit` gets each BinVisit; returns false (having visited nothing) for an inconsistent layout.
template <typename Visit>
bool for_each_bin(const BinLayout& layout, const RenderArea& area, Visit&& visit) {
  const uint32_t bw = layout.bin_w, bh = layout.bin_h, nx = layout.nbins_x, ny = layout.nbins_y;
  if (!area_valid(area) || bw == 0 || bh == 0 || nx == 0 || ny == 0 || layout.pipes == 0 || layout.pipes > kMaxVscPipes) [[unlikely]] {
    return false;
  }
  // The grid covers the area and has no empty column or row.
  if (uint64_t{nx} * bw < area.width || uint64_t{nx - 1} * bw >= area.width || uint64_t{ny} * bh < area.height ||
      uint64_t{ny - 1} * bh >= area.height || uint64_t{nx} * ny > kMaxBins) [[unlikely]] {
    return false;
  }
  uint64_t seen[kMaxBins / 64] = {};
  uint32_t total = 0;
  for (uint32_t p = 0; p < layout.pipes; ++p) {
    const VscPipe& pipe = layout.pipe[p];
    if (pipe.w == 0 || pipe.h == 0 || pipe.x >= nx || pipe.y >= ny || pipe.w > nx - pipe.x || pipe.h > ny - pipe.y ||
        pipe.w * pipe.h > adreno_cs::kVscMaxTilesPerPipe) [[unlikely]] {
      return false;
    }
    for (uint32_t by = 0; by < pipe.h; ++by) {
      for (uint32_t bx = 0; bx < pipe.w; ++bx) {
        const uint32_t bin = (pipe.y + by) * nx + pipe.x + bx;
        const uint64_t bit = uint64_t{1} << (bin & 63);
        if ((seen[bin >> 6] & bit) != 0) [[unlikely]] return false;
        seen[bin >> 6] |= bit;
        ++total;
      }
    }
  }
  if (total != nx * ny) [[unlikely]] return false;
  for (uint32_t p = 0; p < layout.pipes; ++p) {
    const VscPipe& pipe = layout.pipe[p];
    for (uint32_t by = 0; by < pipe.h; ++by) {
      for (uint32_t bx = 0; bx < pipe.w; ++bx) {
        BinVisit v;
        v.x = area.x + (pipe.x + bx) * bw;
        v.y = area.y + (pipe.y + by) * bh;
        const uint32_t right = area.x + area.width, bottom = area.y + area.height;
        v.x1 = (v.x + bw < right ? v.x + bw : right) - 1;
        v.y1 = (v.y + bh < bottom ? v.y + bh : bottom) - 1;
        v.pipe = p;
        v.index_in_pipe = by * pipe.w + bx;
        v.bins_in_pipe = pipe.w * pipe.h;
        visit(v);
      }
    }
  }
  return true;
}

bool binning_memory_valid(const BinLayout& layout, const BinningMemory& m) {
  const adreno_cs::VscLayout& v = m.vsc;
  bool ok = v.pipes == layout.pipes && v.draw_pitch > adreno_cs::kVscLimitSlack && v.prim_pitch > adreno_cs::kVscLimitSlack;
  // 11.5 step 5.4 says the pitches are multiples of 0x4000, but adreno_cs::vsc_layout's initial pitches (0x440, 0x1040) are not: only dword
  // alignment is required here (status file, open gaps "Render-pass points").
  ok &= ((v.draw_pitch | v.prim_pitch) & 3) == 0;
  ok &= m.draw_base != 0 && m.prim_base != 0 && m.overflow_word != 0 && m.visibility != 0;
  ok &= ((m.draw_base | m.prim_base | m.overflow_word | m.visibility) & 3) == 0;
  // The streams must not wrap the address space.
  ok &= m.draw_base <= ~uint64_t{0} - v.draw_bytes() && m.prim_base <= ~uint64_t{0} - v.prim_bytes();
  return ok;
}

// CP_REG_TEST of VSC_CHANNEL_VISIBILITY[pipe] bit `bit` with SKIP_WAIT_FOR_ME, then CP_COND_REG_EXEC PRED_TEST over the IB calls.
void emit_conditional_ibs(StreamWriter& out, uint32_t pipe, uint32_t bit, ArrayView<const IbRef> ibs) {
  const uint32_t n = present_count(ibs);
  if (n == 0) return;
  namespace rt = adreno_cs::pkt::cp_reg_test;
  out.packet(op::kCpRegTest, {rt::kReg.place(kVscChannelVisibility + pipe) | rt::kBit.place(bit) | rt::kSkipWaitForMe.place(1)});
  adreno_cs::cond_reg_exec_predicate(out, 0, kIbPacketDwords * n);
  for (const IbRef& ib : ibs) call(out, ib);
}

void emit_plain_ibs(StreamWriter& out, ArrayView<const IbRef> ibs) {
  for (const IbRef& ib : ibs) call(out, ib);
}

// 11.5 step 5.4.
void emit_vsc_setup(StreamWriter& out, const BinLayout& layout, const BinningMemory& m) {
  out.write_register(kVscBinSize, kVscBinSize_Binw.place(layout.bin_w >> kVscBinSize_BinwShr) |
                                      kVscBinSize_Binh.place(layout.bin_h >> kVscBinSize_BinhShr));
  out.write_register(kVscExpandedBinCntl, kVscExpandedBinCntl_Nx.place(layout.nbins_x) | kVscExpandedBinCntl_Ny.place(layout.nbins_y));
  uint32_t configs[kVscPipeConfigCount] = {};
  for (uint32_t p = 0; p < layout.pipes; ++p) {
    const VscPipe& pipe = layout.pipe[p];
    configs[p] = kVscPipeConfig_X.place(pipe.x) | kVscPipeConfig_Y.place(pipe.y) | kVscPipeConfig_W.place(pipe.w) |
                 kVscPipeConfig_H.place(pipe.h);
  }
  out.write_registers(kVscPipeConfig, ArrayView<const uint32_t>(configs, kVscPipeConfigCount));
  out.write_register64(kVscPipeDataPrimBase, m.prim_base);
  out.write_register(kVscPipeDataPrimStride, m.vsc.prim_pitch);
  out.write_register(kVscPipeDataPrimLength, m.vsc.prim_limit());
  out.write_register64(kVscPipeDataDrawBase, m.draw_base);
  out.write_register(kVscPipeDataDrawStride, m.vsc.draw_pitch);
  out.write_register(kVscPipeDataDrawLength, m.vsc.draw_limit());
  out.write_register64(kVscSizeBase, m.draw_base + m.vsc.size_area_offset());
}

bool event_target_valid(const EventTarget& t) { return t.address != 0 && (t.address & 3) == 0; }

}  // namespace

Optional<uint32_t> bin_cntl(const tables::DeviceProperties& properties, uint32_t bin_w, uint32_t bin_h, uint32_t render_mode,
                            uint32_t buffers_location) {
  const uint32_t w = bin_w >> kGrasScBinCntl_BinwShr, h = bin_h >> kGrasScBinCntl_BinhShr;
  const bool aligned = (bin_w & ((1u << kGrasScBinCntl_BinwShr) - 1)) == 0 && (bin_h & ((1u << kGrasScBinCntl_BinhShr) - 1)) == 0;
  const bool fits = w == kGrasScBinCntl_Binw.take(kGrasScBinCntl_Binw.place(w)) && h == kGrasScBinCntl_Binh.take(kGrasScBinCntl_Binh.place(h));
  if (!aligned || !fits || render_mode > kBinningPass || (buffers_location != kBuffersInGmem && buffers_location != kBuffersInSysmem))
      [[unlikely]] {
    return {};
  }
  uint32_t value = kGrasScBinCntl_Binw.place(w) | kGrasScBinCntl_Binh.place(h) | kGrasScBinCntl_RenderMode.place(render_mode) |
                   kGrasScBinCntl_BuffersLocation.place(buffers_location);
  if (render_mode == kRenderingPass) {
    value |= properties.has_lrz_feedback ? kGrasScBinCntl_LrzFeedbackZmodeMask.place(kLrzFeedbackEarlyZLateZ)
                                         : kGrasScBinCntl_ForceLrzWriteDis.place(1);
  }
  return value;
}

void emit_bin_preamble(StreamWriter& out, const StreamDevice& device, bool concurrent_resolve, const IbRef& static_registers,
                       uint64_t visibility) {
  if (!out.ok()) [[unlikely]] return;
  CcuPlacement placement;
  if (!ib_valid(static_registers) || (visibility & 3) != 0 || !ccu_placement(device.gmem, CcuMode::Gmem, concurrent_resolve, &placement))
      [[unlikely]] {
    return out.reject(WriterError::BadArgument);
  }
  call(out, static_registers);
  emit_ccu_placement(out, device.gmem, CcuMode::Gmem, concurrent_resolve);
  if (visibility != 0) out.mem_to_reg(kVscChannelVisibility, kVisibilityDwords, visibility);
}

uint32_t bin_visits(const BinLayout& layout, const RenderArea& area, ArrayView<BinVisit> out) {
  if (uint64_t{layout.nbins_x} * layout.nbins_y > out.size()) [[unlikely]] return 0;
  uint32_t n = 0;
  const bool ok = for_each_bin(layout, area, [&](const BinVisit& v) { out[n++] = v; });
  return ok ? n : 0;
}

void emit_gmem_pass(StreamWriter& out, const StreamDevice& device, const GmemPass& pass) {
  if (!out.ok()) [[unlikely]] return;
  const BinLayout* layout = pass.layout;
  CcuPlacement gmem_ccu;
  bool ok = layout != nullptr && device.properties != nullptr && pass.draws.present() && event_target_valid(pass.scratch);
  ok = ok && ib_valid(pass.bin_preamble) && ib_valid(pass.prologue) && ib_valid(pass.buffers) && ib_valid(pass.draws) &&
       ib_valid(pass.clears) && ibs_valid(pass.loads) && ibs_valid(pass.stores);
  ok = ok && ccu_placement(device.gmem, CcuMode::Gmem, pass.concurrent_resolve, &gmem_ccu);
  ok = ok && for_each_bin(*layout, pass.area, [](const BinVisit&) {});
  ok = ok && (!layout->binning || binning_memory_valid(*layout, pass.binning));
  if (!ok) [[unlikely]] return out.reject(WriterError::BadArgument);
  const Optional<uint32_t> binning_cntl = bin_cntl(*device.properties, layout->bin_w, layout->bin_h, kBinningPass, kBuffersInGmem);
  const Optional<uint32_t> render_cntl = bin_cntl(*device.properties, layout->bin_w, layout->bin_h, kRenderingPass, kBuffersInGmem);
  // VSC_BIN_SIZE has wider fields than GRAS_SC_BIN_CNTL, so the bin-control check covers it.
  if (!binning_cntl || !render_cntl) [[unlikely]] return out.reject(WriterError::BadArgument);

  // Step 2: state restore and the bin preamble.
  emit_state_restore(out, device, pass.border_colors);
  if (pass.bin_preamble.present()) {
    adreno_cs::set_amble(out, pass.bin_preamble.address, pass.bin_preamble.dwords, adreno_cs::enums::amble_type::kBinPreambleAmbleType);
  }
  // Step 3.
  emit_event(out, Event::LrzFlush);
  call(out, pass.prologue);
  emit_event(out, Event::PcCcuInvalidateColor);
  emit_event(out, Event::PcCcuInvalidateDepth);
  emit_event(out, Event::CacheInvalidate);
  // Step 4.
  adreno_cs::skip_ib2_enable(out, true, false);
  adreno_cs::skip_ib2_enable(out, false, true);
  emit_ccu_placement(out, device.gmem, CcuMode::Gmem, pass.concurrent_resolve);
  call(out, pass.buffers);

  // Step 5.
  const bool binning = layout->binning;
  if (binning) {
    const BinningMemory& m = pass.binning;
    emit_so_override(out, false);
    emit_bin_size(out, *binning_cntl, layout->bin_w, layout->bin_h, kBinningPass);
    out.write_register(kRbRenderCntl, kRbRenderCntl_FsDisable.place(1));
    emit_area_scissor(out, pass.area);
    adreno_cs::set_render_mode(out, marker::kRm6BinVisibility, false);
    adreno_cs::set_visibility_override(out, true);
    adreno_cs::set_mode(out, 1);
    out.wait_for_idle();
    out.write_register(kVfdRenderMode, kVfdRenderMode_RenderMode.place(kBinningPass));
    emit_vsc_setup(out, *layout, m);
    emit_event(out, Event::VscBinningStart);
    emit_window_offset(out, 0, 0, false);
    call(out, pass.draws);
    adreno_cs::disable_all_draw_state_groups(out);
    emit_event(out, Event::VscBinningEnd);
    emit_event(out, Event::CacheFlushTs, pass.scratch);
    out.wait_for_idle();
    out.wait_for_me();
    // Steps 5.9 and 5.10.
    adreno_cs::emit_vsc_overflow_check(out, m.vsc, kVscPipeDataDrawSize, kVscPipeDataPrimSize, m.overflow_word);
    // Step 5.11.
    emit_so_override(out, true);
    emit_bin_size(out, *render_cntl, layout->bin_w, layout->bin_h, kRenderingPass);
    out.write_register(kRbRenderCntl, pass.rb_render_cntl);
    adreno_cs::skip_ib2_enable(out, true, true);
    out.reg_to_mem(kVscChannelVisibility, kVisibilityDwords, m.visibility);
  } else {
    adreno_cs::set_visibility_override(out, true);
    emit_so_override(out, false);
    emit_bin_size(out, *render_cntl, layout->bin_w, layout->bin_h, kRenderingPass);
  }

  // Step 6.
  for_each_bin(*layout, pass.area, [&](const BinVisit& v) {
    adreno_cs::set_render_mode(out, marker::kRm6BinRenderStart, true);
    emit_scissor(out, v.x, v.y, v.x1, v.y1);
    emit_window_offset(out, v.x, v.y, true);
    if (binning) {
      out.wait_for_me();
      adreno_cs::set_mode(out, 0);
      adreno_cs::BinData5 bin;
      bin.tiles_in_pipe = v.bins_in_pipe;
      bin.tile = v.index_in_pipe;
      bin.draw_stream = pass.binning.vsc.draw_stream(pass.binning.draw_base, v.pipe);
      bin.size_dword = pass.binning.vsc.size_dword(pass.binning.draw_base, v.pipe);
      bin.prim_stream = pass.binning.vsc.prim_stream(pass.binning.prim_base, v.pipe);
      adreno_cs::set_bin_data5(out, bin);
      adreno_cs::set_visibility_override(out, false);
      emit_conditional_ibs(out, v.pipe, v.index_in_pipe, pass.loads);
    } else {
      emit_plain_ibs(out, pass.loads);
    }
    call(out, pass.clears);
    call(out, pass.draws);
    if (binning) adreno_cs::set_render_mode(out, marker::kRm6BinEndOfDraws, true);
    adreno_cs::disable_all_draw_state_groups(out);
    adreno_cs::skip_ib2_enable(out, false, false);
    adreno_cs::set_render_mode(out, marker::kRm6BinResolve, true);
    if (binning) {
      emit_conditional_ibs(out, v.pipe, v.index_in_pipe, pass.stores);
    } else {
      emit_plain_ibs(out, pass.stores);
    }
    adreno_cs::set_render_mode(out, marker::kRm6BinRenderEnd, true);
  });

  // Step 7.
  out.write_register(kGrasLrzCntl, kGrasLrzCntl_Enable.place(1));
  emit_event(out, Event::LrzFlush);
  emit_event(out, Event::PcCcuResolveTs, pass.scratch);
}

void emit_sysmem_pass(StreamWriter& out, const StreamDevice& device, const SysmemPass& pass) {
  if (!out.ok()) [[unlikely]] return;
  CcuPlacement sysmem_ccu;
  bool ok = device.properties != nullptr && pass.draws.present() && area_valid(pass.area) && event_target_valid(pass.scratch);
  ok = ok && ib_valid(pass.prologue) && ib_valid(pass.buffers) && ib_valid(pass.clears) && ib_valid(pass.draws) && (pass.tess_base & 3) == 0;
  ok = ok && ccu_placement(device.gmem, CcuMode::Sysmem, false, &sysmem_ccu);
  if (!ok) [[unlikely]] return out.reject(WriterError::BadArgument);
  const Optional<uint32_t> cntl = bin_cntl(*device.properties, 0, 0, kRenderingPass, kBuffersInSysmem);
  if (!cntl) [[unlikely]] return out.reject(WriterError::BadArgument);

  emit_state_restore(out, device, pass.border_colors);
  emit_event(out, Event::LrzFlush);
  call(out, pass.prologue);
  adreno_cs::set_render_mode(out, marker::kRm6DirectRender, false);
  emit_area_scissor(out, pass.area);
  if (pass.tess_base != 0) {
    out.write_register64(kPcTessBase, pass.tess_base);
    out.wait_for_idle();
  }
  emit_window_offset(out, 0, 0, true);
  emit_bin_size(out, *cntl, 0, 0, kRenderingPass);
  emit_so_override(out, false);
  adreno_cs::skip_ib2_enable(out, true, false);
  adreno_cs::skip_ib2_enable(out, false, true);
  adreno_cs::set_visibility_override(out, true);
  call(out, pass.buffers);
  emit_ccu_placement(out, device.gmem, CcuMode::Sysmem, false);
  if (pass.clears.present()) {
    emit_event(out, Event::PcCcuFlushColorTs, pass.scratch);
    emit_event(out, Event::PcCcuFlushDepthTs, pass.scratch);
    call(out, pass.clears);
    emit_event(out, Event::PcCcuFlushColorTs, pass.scratch);
    emit_event(out, Event::PcCcuFlushDepthTs, pass.scratch);
    // A 2D clear leaves the CP in RM6_BLIT2DSCALE (11.9 step 1); the draws' SYSMEM draw-state groups are chosen by the render mode, so it
    // goes back to direct rendering.
    adreno_cs::set_render_mode(out, marker::kRm6DirectRender, false);
  }
  call(out, pass.draws);
  // End: CCU colour and depth flushed and invalidated, UCHE invalidated, caches flushed, idle, IB2 skipping off, LRZ flushed.
  emit_event(out, Event::PcCcuFlushColorTs, pass.scratch);
  emit_event(out, Event::PcCcuFlushDepthTs, pass.scratch);
  emit_event(out, Event::PcCcuInvalidateColor);
  emit_event(out, Event::PcCcuInvalidateDepth);
  emit_event(out, Event::CacheInvalidate);
  emit_event(out, Event::CacheFlushTs, pass.scratch);
  out.wait_for_idle();
  adreno_cs::skip_ib2_enable(out, true, false);
  emit_event(out, Event::LrzFlush);
}

Optional<adreno_cs::VscLayout> vsc_layout_after_job(uint32_t overflow_word, const adreno_cs::VscLayout& current) {
  const adreno_cs::VscOverflowResult r = adreno_cs::decode_vsc_overflow(overflow_word, current);
  if (r.kind == adreno_cs::VscOverflow::Corrupt) [[unlikely]] return {};
  return adreno_cs::grow_vsc_layout(current, r);
}

}  // namespace hardware::adreno_a6xx
