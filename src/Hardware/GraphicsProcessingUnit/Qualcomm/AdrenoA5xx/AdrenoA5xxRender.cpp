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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRender.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsState.hpp"

namespace hardware::adreno_a5xx {

using adreno_cs::StreamWriter;
namespace e = enums;

const char* render_error_name(RenderError error) {
  switch (error) {
    case RenderError::None: return "none";
    case RenderError::BadArgument: return "bad argument";
    case RenderError::GmemTooSmall: return "GMEM too small";
    case RenderError::Unsupported: return "unsupported";
    case RenderError::Stream: return "command stream";
  }
  return "?";
}

namespace {

// 0x0cde is written 0 with VSC_RESOLVE_CNTL in the LRZ clear (11); the register database has no name for it (19).
constexpr uint32_t kUnknown0cde = 0x0cde;

constexpr uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
constexpr uint32_t div_round_up(uint32_t value, uint32_t divisor) { return (value + divisor - 1) / divisor; }

RenderError finish(const StreamWriter& out) { return out.ok() ? RenderError::None : RenderError::Stream; }

uint32_t xy(uint32_t x, uint32_t y) { return reg::kRbWindowOffset_X.place(x) | reg::kRbWindowOffset_Y.place(y); }

bool pitch_ok(uint32_t bytes) { return (bytes & 63) == 0; }

uint32_t samples_field(uint8_t samples) {
  return samples == 4 ? e::a3xx_msaa_samples::kMsaaFour : samples == 2 ? e::a3xx_msaa_samples::kMsaaTwo : e::a3xx_msaa_samples::kMsaaOne;
}

uint32_t depth_format_field(DepthFormat format) {
  return format == DepthFormat::Z16 ? e::a5xx_depth_format::kDepth516
         : format == DepthFormat::Z24S8 ? e::a5xx_depth_format::kDepth5248
                                        : e::a5xx_depth_format::kDepth532;
}

// The GMEM bytes a buffer of `cpp` bytes per pixel takes in one bin, rounded to the 16 KiB base alignment. 64-bit: 1024 x 1024 x 16 fits.
uint64_t gmem_bytes_for(uint32_t bin_w, uint32_t bin_h, uint32_t cpp) {
  const uint64_t bytes = uint64_t{bin_w} * bin_h * cpp;
  return (bytes + kGmemAlignment - 1) & ~uint64_t{kGmemAlignment - 1};
}

bool framebuffer_valid(const Framebuffer& fb) {
  if (fb.color_count > kMaxRenderTargets || fb.width == 0 || fb.height == 0 || fb.width > kMaxSurfaceExtent || fb.height > kMaxSurfaceExtent)
      [[unlikely]]
    return false;
  if (fb.samples != 1 && fb.samples != 2 && fb.samples != 4) [[unlikely]] return false;
  for (uint32_t i = 0; i < fb.color_count; ++i) {
    const ColorTarget& c = fb.color[i];
    if (c.address == 0 || (c.address & 63) != 0 || !pitch_ok(c.pitch) || !pitch_ok(c.array_pitch) || c.cpp == 0 || c.cpp > 16) [[unlikely]]
      return false;
  }
  const DepthTarget& d = fb.depth;
  if (d.present) {
    if (d.address == 0 || (d.address & 63) != 0 || !pitch_ok(d.pitch) || !pitch_ok(d.array_pitch)) [[unlikely]] return false;
    // Only Z32F has a separate stencil (Z32F_S8); Z24S8 keeps it in the depth buffer.
    if (d.separate_stencil && (d.format != DepthFormat::Z32F || d.stencil_address == 0 || (d.stencil_address & 63) != 0 ||
                               !pitch_ok(d.stencil_pitch) || !pitch_ok(d.stencil_array_pitch))) [[unlikely]]
      return false;
  }
  return true;
}

void emit_blit_flag_dst_zero(StreamWriter& out) {
  out.write_register64(reg::kRbBlitFlagDst, 0);
  out.write_register(reg::kRbBlitFlagDstPitch, 0);
  out.write_register(reg::kRbBlitFlagDstArrayPitch, 0);
}

// RB_MRT[n] for one colour target: in memory (sysmem, and the source of a restore) or at a GMEM offset with TILE5_2 and 0x800.
void emit_mrt(StreamWriter& out, uint32_t n, const ColorTarget& c, bool gmem, uint32_t gmem_offset, uint32_t bin_w, uint32_t bin_h) {
  const uint32_t base_reg = reg::at(reg::kRbMrtControl, reg::kRbMrtArrayStride, n);
  const uint32_t tile = gmem ? e::a5xx_tile_mode::kTile52 : (c.tiled ? e::a5xx_tile_mode::kTile53 : e::a5xx_tile_mode::kTile5Linear);
  const uint32_t info = reg::kRbMrtBufInfo_ColorFormat.place(c.color_format) | reg::kRbMrtBufInfo_ColorTileMode.place(tile) |
                        reg::kRbMrtBufInfo_ColorSwap.place(c.swap) | reg::kRbMrtBufInfo_ColorSrgb.place(c.srgb ? 1 : 0) | (gmem ? 0x800u : 0u);
  const uint32_t pitch = gmem ? bin_w * c.cpp : c.pitch;
  const uint32_t array_pitch = gmem ? pitch * bin_h : c.array_pitch;
  const uint64_t base = gmem ? gmem_offset : c.address;
  const uint32_t values[5] = {info, pitch >> 6, array_pitch >> 6, static_cast<uint32_t>(base), static_cast<uint32_t>(base >> 32)};
  out.write_registers(base_reg + (reg::kRbMrtBufInfo - reg::kRbMrtControl), ArrayView<const uint32_t>(values, 5));
  const uint32_t flag_reg = reg::at(reg::kRbMrtFlagBufferAddr, reg::kRbMrtFlagBufferArrayStride, n);
  const uint32_t zero[4] = {0, 0, 0, 0};
  out.write_registers(flag_reg, ArrayView<const uint32_t>(zero, 4));
}

void emit_depth(StreamWriter& out, const DepthTarget& d, bool gmem, const BinLayout* layout) {
  if (!d.present) {
    out.write_register(reg::kRbDepthBufferInfo, e::a5xx_depth_format::kDepth5None);
    out.write_register(reg::kGrasSuDepthBufferInfo, e::a5xx_depth_format::kDepth5None);
    out.write_register(reg::kRbStencilInfo, 0);
    return;
  }
  const uint32_t format = depth_format_field(d.format);
  const uint32_t cpp = depth_cpp(d.format);
  const uint32_t pitch = gmem ? layout->bin_width * cpp : d.pitch;
  const uint32_t array_pitch = gmem ? pitch * layout->bin_height : d.array_pitch;
  const uint64_t base = gmem ? layout->depth_offset : d.address;
  const uint32_t depth[5] = {format, static_cast<uint32_t>(base), static_cast<uint32_t>(base >> 32), pitch >> 6, array_pitch >> 6};
  out.write_registers(reg::kRbDepthBufferInfo, ArrayView<const uint32_t>(depth, 5));
  out.write_register(reg::kGrasSuDepthBufferInfo, format);
  const uint32_t zero[3] = {0, 0, 0};
  out.write_registers(reg::kRbDepthFlagBufferBase, ArrayView<const uint32_t>(zero, 3));
  if (!d.separate_stencil) {
    out.write_register(reg::kRbStencilInfo, 0);
    return;
  }
  const uint32_t s_pitch = gmem ? layout->bin_width : d.stencil_pitch;
  const uint32_t s_array = gmem ? s_pitch * layout->bin_height : d.stencil_array_pitch;
  const uint64_t s_base = gmem ? layout->stencil_offset : d.stencil_address;
  const uint32_t stencil[5] = {reg::kRbStencilInfo_SeparateStencil.place(1), static_cast<uint32_t>(s_base), static_cast<uint32_t>(s_base >> 32),
                               s_pitch >> 6, s_array >> 6};
  out.write_registers(reg::kRbStencilInfo, ArrayView<const uint32_t>(stencil, 5));
}

void emit_targets(StreamWriter& out, const Framebuffer& fb, bool gmem, const BinLayout* layout) {
  for (uint32_t i = 0; i < fb.color_count; ++i) {
    emit_mrt(out, i, fb.color[i], gmem, gmem ? layout->color_offset[i] : 0, gmem ? layout->bin_width : 0, gmem ? layout->bin_height : 0);
  }
  emit_depth(out, fb.depth, gmem, layout);
}

void emit_scissor_and_resolve(StreamWriter& out, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
  const uint32_t scissor[2] = {xy(x0, y0), xy(x1, y1)};
  out.write_registers(reg::kGrasScWindowScissorTl, ArrayView<const uint32_t>(scissor, 2));
  out.write_registers(reg::kRbResolveCntl1, ArrayView<const uint32_t>(scissor, 2));
}

uint32_t rb_cntl(uint32_t bin_w, uint32_t bin_h, bool bypass) {
  return reg::kRbCntl_Width.place(bin_w >> 5) | reg::kRbCntl_Height.place(bin_h >> 5) | reg::kRbCntl_Bypass.place(bypass ? 1 : 0);
}

void emit_power_cntl(StreamWriter& out, const ChipInfo& chip) {
  out.write_register(reg::kPcPowerCntl, chip.sp_cores - 1u);
  out.write_register(reg::kVfdPowerCntl, chip.sp_cores - 1u);
}

uint32_t ccu_bypass(const ChipInfo& chip) { return reg::kRbCcuCntl_ColorOffset.place(32u * chip.sp_cores); }

uint32_t ccu_gmem(const ChipInfo& chip) {
  const uint32_t size = chip.has(quirk::kCcuCacheFull) ? e::a5xx_ccu_cache_size::kCcuCacheSizeFull : e::a5xx_ccu_cache_size::kCcuCacheSizeQuarter;
  return reg::kRbCcuCntl_DepthCacheSize.place(size) | reg::kRbCcuCntl_ColorCacheSize.place(size) |
         reg::kRbCcuCntl_DepthOffset.place(1024u - 16u * chip.sp_cores) | reg::kRbCcuCntl_ColorOffset.place(1024u - 8u * chip.sp_cores);
}

// One mem2gmem or gmem2mem blit. `buf` is a5xx_blit_buf.
struct BlitBuffer {
  uint32_t buf;
  uint32_t gmem_offset;
  uint32_t cpp;
  uint64_t address;
  uint32_t pitch, array_pitch;
  uint32_t color_format, swap;
  bool srgb, tiled;
};

void emit_restore_one(StreamWriter& out, RenderContext& ctx, const BlitBuffer& b, const BinLayout& layout) {
  ColorTarget source;
  source.address = b.address;
  source.pitch = b.pitch;
  source.array_pitch = b.array_pitch;
  source.color_format = static_cast<uint8_t>(b.color_format);
  source.swap = static_cast<uint8_t>(b.swap);
  source.srgb = b.srgb;
  source.tiled = b.tiled;
  source.cpp = static_cast<uint8_t>(b.cpp);
  emit_mrt(out, 0, source, false, 0, 0, 0);
  emit_blit_flag_dst_zero(out);
  out.write_register(reg::kRbResolveCntl3, 0);
  const uint32_t pitch = layout.bin_width * b.cpp;
  out.write_register64(reg::kRbBlitDst, b.gmem_offset);
  out.write_register(reg::kRbBlitDstPitch, pitch >> 6);
  out.write_register(reg::kRbBlitDstArrayPitch, (pitch * layout.bin_height) >> 6);
  out.write_register(reg::kRbBlitCntl, reg::kRbBlitCntl_Buf.place(b.buf));
  emit_timestamped_event(out, ctx, event::kCcuResolve);
}

void emit_resolve_one(StreamWriter& out, RenderContext& ctx, const BlitBuffer& b, bool msaa_resolve) {
  emit_blit_flag_dst_zero(out);
  out.write_register(reg::kRbResolveCntl3, 0x4u | reg::kRbResolveCntl3_Tiled.place(b.tiled ? 1 : 0));
  out.write_register64(reg::kRbBlitDst, b.address);
  out.write_register(reg::kRbBlitDstPitch, b.pitch >> 6);
  out.write_register(reg::kRbBlitDstArrayPitch, b.array_pitch >> 6);
  out.write_register(reg::kRbBlitCntl, reg::kRbBlitCntl_Buf.place(b.buf));
  out.write_register(reg::kRbClearCntl, msaa_resolve ? reg::kRbClearCntl_MsaaResolve.place(1) : 0u);
  emit_timestamped_event(out, ctx, event::kCcuResolve);
}

void emit_fast_clear(StreamWriter& out, RenderContext& ctx, uint32_t buf, uint8_t mask, const uint32_t (&value)[4]) {
  out.write_register(reg::kRbBlitCntl, reg::kRbBlitCntl_Buf.place(buf));
  out.write_register(reg::kRbClearCntl, reg::kRbClearCntl_FastClear.place(1) | reg::kRbClearCntl_Mask.place(mask));
  out.write_registers(reg::kRbClearColorDw0, ArrayView<const uint32_t>(value, 4));
  emit_timestamped_event(out, ctx, event::kCcuResolve);
}

BlitBuffer color_blit(const Framebuffer& fb, const BinLayout& layout, uint32_t i) {
  const ColorTarget& c = fb.color[i];
  return {e::a5xx_blit_buf::kBlitMrt0 + i, layout.color_offset[i], c.cpp, c.address, c.pitch, c.array_pitch, c.color_format, c.swap, c.srgb, c.tiled};
}

BlitBuffer depth_blit(const Framebuffer& fb, const BinLayout& layout) {
  const DepthTarget& d = fb.depth;
  return {e::a5xx_blit_buf::kBlitZs, layout.depth_offset, depth_cpp(d.format), d.address, d.pitch, d.array_pitch, depth_resolve_format(d.format),
          e::a3xx_color_swap::kWzyx, false, false};
}

BlitBuffer stencil_blit(const Framebuffer& fb, const BinLayout& layout) {
  const DepthTarget& d = fb.depth;
  return {e::a5xx_blit_buf::kBlitS, layout.stencil_offset, 1, d.stencil_address, d.stencil_pitch, d.stencil_array_pitch, kStencilResolveFormat,
          e::a3xx_color_swap::kWzyx, false, false};
}

bool any_clear(const Framebuffer& fb) {
  bool clear = fb.depth.present && (fb.depth.clear || (fb.depth.separate_stencil && fb.depth.stencil_clear));
  for (uint32_t i = 0; i < fb.color_count; ++i) clear |= fb.color[i].clear;
  return clear;
}

void emit_binning_pass(StreamWriter& out, RenderContext& ctx, const Framebuffer& fb, const BinLayout& layout, const BinningBuffers& bins) {
  const GpuRect& a = layout.area;
  emit_render_mode(out, penum::render_mode_cmd::kBinning);
  out.write_register(reg::kRbCntl, rb_cntl(layout.bin_width, layout.bin_height, false));
  emit_scissor_and_resolve(out, a.x, a.y, a.x + a.width - 1, a.y + a.height - 1);
  out.write_register(reg::kVscBinSize, reg::kVscBinSize_Width.place(layout.bin_width >> 5) | reg::kVscBinSize_Height.place(layout.bin_height >> 5));
  out.write_register64(reg::kVscSizeAddress, bins.size_buffer);
  out.write_register(reg::kUnknown0bc5, 0);
  out.write_register(reg::kUnknown0bc6, 0);
  uint32_t config[kMaxVscPipes] = {};
  uint32_t data[kMaxVscPipes * 2] = {};
  uint32_t length[kMaxVscPipes] = {};
  for (uint32_t p = 0; p < layout.pipe_count; ++p) {
    const VscPipe& pipe = layout.pipe[p];
    config[p] = reg::kVscPipeConfigReg_X.place(pipe.x) | reg::kVscPipeConfigReg_Y.place(pipe.y) | reg::kVscPipeConfigReg_W.place(pipe.w) |
                reg::kVscPipeConfigReg_H.place(pipe.h);
    data[2 * p] = static_cast<uint32_t>(bins.pipe_data[p]);
    data[2 * p + 1] = static_cast<uint32_t>(bins.pipe_data[p] >> 32);
    length[p] = bins.pipe_data_bytes - kVscPipeDataSlack;
  }
  out.write_registers(reg::kVscPipeConfigReg, ArrayView<const uint32_t>(config, kMaxVscPipes));
  out.write_registers(reg::kVscPipeDataAddressLo, ArrayView<const uint32_t>(data, kMaxVscPipes * 2));
  out.write_registers(reg::kVscPipeDataLengthReg, ArrayView<const uint32_t>(length, kMaxVscPipes));
  (void)emit_msaa_state(out, fb.samples);
  out.write_register(reg::kVpcModeCntl, reg::kVpcModeCntl_BinningPass.place(1));
  out.write_register(reg::kRbRenderCntl, render_cntl(true, false));
  out.write_register(reg::kGrasScCntl, sc_cntl(true, false));
  out.event_write(event::kVscBinningStart);
  out.write_register(reg::kRbWindowOffset, 0);
  out.indirect_buffer(bins.binning_ib.address, bins.binning_ib.dwords);
  out.event_write(event::kVscBinningEnd);
  emit_timestamped_event(out, ctx, event::kCacheFlushTs);
  out.wait_for_idle();
  out.write_register(reg::kVpcModeCntl, 0);
}

bool binning_buffers_valid(const BinLayout& layout, const BinningBuffers& bins) {
  if (!bins.binning_ib.valid() || bins.size_buffer == 0 || (bins.size_buffer & 3) != 0) [[unlikely]] return false;
  if (bins.pipe_data_bytes <= kVscPipeDataSlack) [[unlikely]] return false;
  for (uint32_t p = 0; p < layout.pipe_count; ++p) {
    if (bins.pipe_data[p] == 0 || (bins.pipe_data[p] & 3) != 0) [[unlikely]] return false;
  }
  return true;
}

}  // namespace

// --- Bin layout ---

bool BinLayout::pipe_of(uint32_t bx, uint32_t by, uint32_t* pipe_index, uint32_t* index_in_pipe) const {
  for (uint32_t p = 0; p < pipe_count; ++p) {
    const VscPipe& pipe = this->pipe[p];
    if (bx >= pipe.x && bx < pipe.x + pipe.w && by >= pipe.y && by < pipe.y + pipe.h) {
      *pipe_index = p;
      *index_in_pipe = (by - pipe.y) * pipe.w + (bx - pipe.x);
      return true;
    }
  }
  return false;
}

RenderError compute_bin_layout(const ChipInfo& chip, const Framebuffer& fb, GpuRect area, BinLayout* out) {
  if (!framebuffer_valid(fb) || area.width == 0 || area.height == 0) [[unlikely]] return RenderError::BadArgument;
  if (area.x > fb.width || area.width > fb.width - area.x || area.y > fb.height || area.height > fb.height - area.y) [[unlikely]]
    return RenderError::BadArgument;
  BinLayout layout;
  layout.area = area;
  // The buffers held in GMEM, in placement order: colour targets, depth, separate stencil.
  uint32_t cpps[kMaxRenderTargets + 2];
  uint32_t buffers = 0;
  for (uint32_t i = 0; i < fb.color_count; ++i) cpps[buffers++] = fb.color[i].cpp;
  if (fb.depth.present) {
    cpps[buffers++] = depth_cpp(fb.depth.format) * fb.samples;
    if (fb.depth.separate_stencil) cpps[buffers++] = fb.samples;
  }
  // Split the area into more columns or rows until every bin is at most 1024 x 1024 and the buffers fit: the wider side is split first.
  const uint32_t max_x = div_round_up(area.width, kBinWidthAlign), max_y = div_round_up(area.height, kBinHeightAlign);
  uint32_t nx = 1, ny = 1;
  for (;;) {
    const uint32_t bin_w = align_up(div_round_up(area.width, nx), kBinWidthAlign);
    const uint32_t bin_h = align_up(div_round_up(area.height, ny), kBinHeightAlign);
    if (bin_w > kMaxBinExtent) {
      ++nx;
      continue;
    }
    if (bin_h > kMaxBinExtent) {
      ++ny;
      continue;
    }
    uint64_t used = 0;
    for (uint32_t b = 0; b < buffers; ++b) used += gmem_bytes_for(bin_w, bin_h, cpps[b]);
    if (used <= chip.gmem_bytes) {
      layout.bin_width = bin_w;
      layout.bin_height = bin_h;
      layout.gmem_used = static_cast<uint32_t>(used);
      break;
    }
    const bool can_x = nx < max_x, can_y = ny < max_y;
    if (!can_x && !can_y) [[unlikely]] return RenderError::GmemTooSmall;
    if (can_x && (bin_w >= bin_h || !can_y)) {
      ++nx;
    } else {
      ++ny;
    }
  }
  layout.bins_x = div_round_up(area.width, layout.bin_width);
  layout.bins_y = div_round_up(area.height, layout.bin_height);
  // GMEM offsets in the same order.
  uint32_t offset = 0;
  uint32_t b = 0;
  for (uint32_t i = 0; i < fb.color_count; ++i, ++b) {
    layout.color_offset[i] = offset;
    offset += static_cast<uint32_t>(gmem_bytes_for(layout.bin_width, layout.bin_height, cpps[b]));
  }
  if (fb.depth.present) {
    layout.depth_offset = offset;
    offset += static_cast<uint32_t>(gmem_bytes_for(layout.bin_width, layout.bin_height, cpps[b++]));
    if (fb.depth.separate_stencil) layout.stencil_offset = offset;
  }
  // VSC pipes: the smallest pipe rectangle (growing the narrower side) for which 16 pipes cover the bins; none when 15 x 15 is not enough.
  uint32_t pw = 1, ph = 1;
  while (div_round_up(layout.bins_x, pw) * div_round_up(layout.bins_y, ph) > kMaxVscPipes) {
    if (pw <= ph && pw < kMaxPipeExtent) {
      ++pw;
    } else if (ph < kMaxPipeExtent) {
      ++ph;
    } else {
      pw = 0;
      break;
    }
  }
  if (pw != 0) {
    const uint32_t px = div_round_up(layout.bins_x, pw), py = div_round_up(layout.bins_y, ph);
    for (uint32_t y = 0; y < py; ++y) {
      for (uint32_t x = 0; x < px; ++x) {
        VscPipe& pipe = layout.pipe[layout.pipe_count++];
        pipe.x = x * pw;
        pipe.y = y * ph;
        pipe.w = static_cast<uint8_t>(pw < layout.bins_x - pipe.x ? pw : layout.bins_x - pipe.x);
        pipe.h = static_cast<uint8_t>(ph < layout.bins_y - pipe.y ? ph : layout.bins_y - pipe.y);
      }
    }
  }
  *out = layout;
  return RenderError::None;
}

bool use_hardware_binning(const BinLayout& layout, uint32_t draw_count) {
  if (layout.area.x != 0 || layout.area.y != 0 || layout.pipe_count == 0) return false;
  for (uint32_t p = 0; p < layout.pipe_count; ++p) {
    const VscPipe& pipe = layout.pipe[p];
    if (pipe.w > kMaxPipeExtent || pipe.h > kMaxPipeExtent || uint32_t{pipe.w} * pipe.h > kMaxBinsPerPipe) return false;
  }
  return layout.bin_count() > 2 && draw_count >= 1;
}

// --- Small sequences ---

void emit_render_mode(StreamWriter& out, uint32_t mode) {
  using namespace packet::cp_set_render_mode;
  const uint32_t dword3 = mode == penum::render_mode_cmd::kGmem      ? kDword3_GmemEnable.place(1)
                          : mode == penum::render_mode_cmd::kBinning ? kDword3_VscEnable.place(1)
                                                                     : 0u;
  out.packet(op::kCpSetRenderMode, {kDword0_Mode.place(mode), 0, 0, dword3, 0});
}

void emit_uche_flush(StreamWriter& out) {
  const uint32_t values[5] = {0, 0, 0, 0, 0x12};
  out.write_registers(reg::kUcheCacheInvalidateMin, ArrayView<const uint32_t>(values, 5));
  out.wait_for_idle();
}

void emit_lrz_flush(StreamWriter& out) {
  out.write_register(reg::kGrasLrzCntl, reg::kGrasLrzCntl_Enable.place(1));
  out.event_write(event::kLrzFlushInvalidate);
  out.write_register(reg::kGrasLrzCntl, 0);
}

void emit_timestamped_event(StreamWriter& out, RenderContext& ctx, uint8_t event) {
  out.event_write(event, false, ctx.timestamp_address, ++ctx.timestamp);
}

RenderError emit_msaa_state(StreamWriter& out, uint8_t samples) {
  if (samples != 1 && samples != 2 && samples != 4) [[unlikely]] return RenderError::BadArgument;
  const uint32_t ras = samples_field(samples);
  const uint32_t dest = ras | (samples == 1 ? reg::kRbDestMsaaCntl_MsaaDisable.place(1) : 0u);
  const uint32_t pair[2] = {ras, dest};
  out.write_registers(reg::kTpl1TpRasMsaaCntl, ArrayView<const uint32_t>(pair, 2));
  out.write_registers(reg::kRbRasMsaaCntl, ArrayView<const uint32_t>(pair, 2));
  out.write_registers(reg::kGrasScRasMsaaCntl, ArrayView<const uint32_t>(pair, 2));
  return finish(out);
}

RenderError emit_restore_state(StreamWriter& out, const RenderContext& ctx) {
  if (!ctx.valid()) [[unlikely]] return RenderError::BadArgument;
  const ChipInfo& chip = *ctx.chip;
  const uint32_t hbb = ctx.hbb - 13u;
  emit_render_mode(out, penum::render_mode_cmd::kBypass);
  emit_uche_flush(out);
  out.write_register(reg::kHlsqUpdateCntl, 0xfffff);
  out.write_register(reg::kPcRestartIndex, 0xffffffffu);
  out.write_register(reg::kPcRasterCntl, 0x12);
  // Point size limits in unsigned 12.4 fixed point: min 1.0, max 4092.0; size 0.5.
  out.write_register(reg::kGrasSuPointMinmax, reg::kGrasSuPointMinmax_Min.place(1u << 4) | reg::kGrasSuPointMinmax_Max.place(4092u << 4));
  out.write_register(reg::kGrasSuPointSize, 1u << 3);
  out.write_register(reg::kGrasSuConservativeRasCntl, 0);
  out.write_register(reg::kGrasScScreenScissorCntl, 0);
  out.write_register(reg::kSpVsConfigMaxConst, 0);
  out.write_register(reg::kSpFsConfigMaxConst, 0);
  out.write_register(reg::kUnknownE292, 0);
  out.write_register(reg::kUnknownE293, 0);
  out.write_register(reg::kRbModeCntl, 0x40u | reg::kRbModeCntl_Highestbankbit.place(hbb));
  out.write_register(reg::kRbDbgEcoCntl, 0x00100000u | (chip.has(quirk::kRbSamplerDp2) ? 1u << 9 : 0u));
  out.write_register(reg::kVfdModeCntl, 0);
  out.write_register(reg::kPcModeCntl, 0x1f);
  out.write_register(reg::kSpModeCntl, reg::kSpModeCntl_SsboConstsEnable.place(1) | reg::kSpModeCntl_ConstantDemotionEnable.place(1) | 0x8u);
  out.write_register(reg::kSpDbgEcoCntl, chip.has(quirk::kSpDbgEcoHigh) ? 0x40000800u : 0x800u);
  if (chip.has(quirk::kHlsqDbgEcoZero)) out.write_register(reg::kHlsqDbgEcoCntl, 0);
  out.write_register(reg::kTpl1ModeCntl, 0x444u | reg::kTpl1ModeCntl_Highestbankbit.place(hbb));
  out.write_register(reg::kHlsqTimeoutThreshold0, 0x80);
  out.write_register(reg::kHlsqTimeoutThreshold1, 0);
  out.write_register(reg::kVpcDbgEcoCntl, reg::kVpcDbgEcoCntl_Allflatoptdis.place(1) | (chip.has(quirk::kLmLoadKillDisable) ? 1u << 23 : 0u));
  out.write_register(reg::kHlsqModeCntl, reg::kHlsqModeCntl_SsboConstsEnable.place(1));
  out.write_register(reg::kVpcModeCntl, 0);
  adreno_cs::disable_all_draw_state_groups(out);
  out.write_register(reg::kGrasScBinCntl, 0);
  out.write_register(reg::kVpcFsPrimitiveidCntl, 0xff);
  out.write_register(reg::kVpcSoOverride, reg::kVpcSoOverride_SoDisable.place(1));
  for (uint32_t n = 0; n < reg::kVpcSoArrayCount; ++n) {
    out.write_register64(reg::at(reg::kVpcSoBufferBase, reg::kVpcSoArrayStride, n), 0);
    out.write_register(reg::at(reg::kVpcSoBufferOffset, reg::kVpcSoArrayStride, n), 0);
  }
  out.write_register64(reg::kVpcSoFlushBase, 0);
  static constexpr uint32_t kZeroed[] = {reg::kPcGsParam,        reg::kPcHsParam,     reg::kTpl1TpFsRotationCntl, reg::kGrasClArraySize,
                                         reg::kGrasSuLayered,    reg::kVpcSoBufCntl,  reg::kPcGsLayered,          reg::kSpHsCtrlReg0,
                                         reg::kSpGsCtrlReg0,     reg::kTpl1VsTexCount, reg::kTpl1FsTexCount,      reg::kUnknownE5ab,
                                         reg::kUnknownE5c2,      reg::kUnknownE5db,   reg::kUnknownE7c0,          reg::kUnknownE7c5,
                                         reg::kUnknownE7ca,      reg::kUnknownE7cf,   reg::kUnknownE7d4,          reg::kUnknownE7d9,
                                         reg::kRbClearCntl};
  for (const uint32_t r : kZeroed) out.write_register(r, 0);
  return finish(out);
}

// --- Passes ---

RenderError emit_sysmem_pass(StreamWriter& out, RenderContext& ctx, const Framebuffer& fb, const IbRef& draws, const PassOptions& options) {
  if (!ctx.valid() || !framebuffer_valid(fb) || !draws.valid()) [[unlikely]] return RenderError::BadArgument;
  if (fb.width - 1 > kMaxRegisterCoordinate || fb.height - 1 > kMaxRegisterCoordinate) [[unlikely]] return RenderError::BadArgument;
  // Fast clears are a GMEM operation (11 "Clears and blits"); a bypass pass clears with draws.
  if (any_clear(fb)) [[unlikely]] return RenderError::Unsupported;
  const ChipInfo& chip = *ctx.chip;
  RenderError error = emit_restore_state(out, ctx);
  if (error != RenderError::None) [[unlikely]] return error;
  emit_lrz_flush(out);
  out.packet(op::kCpSkipIb2EnableGlobal, {0});
  out.event_write(event::kPcCcuInvalidateColor);
  emit_power_cntl(out, chip);
  out.wait_for_idle();
  out.write_register(reg::kRbCcuCntl, ccu_bypass(chip));
  out.write_register(reg::kRbCntl, reg::kRbCntl_Bypass.place(1));
  emit_scissor_and_resolve(out, 0, 0, fb.width - 1, fb.height - 1);
  out.write_register(reg::kRbWindowOffset, 0);
  out.write_register(reg::kVpcSoOverride, 0);
  out.packet(op::kCpSetVisibilityOverride, {1});
  emit_targets(out, fb, false, nullptr);
  error = emit_msaa_state(out, fb.samples);
  if (error != RenderError::None) [[unlikely]] return error;
  out.write_register(reg::kRbRenderCntl, render_cntl(false, false));
  out.write_register(reg::kGrasScCntl, sc_cntl(false, options.fragment_reads_framebuffer));
  out.indirect_buffer(draws.address, draws.dwords);
  out.packet(op::kCpSkipIb2EnableGlobal, {0});
  emit_lrz_flush(out);
  emit_timestamped_event(out, ctx, event::kPcCcuFlushColorTs);
  emit_timestamped_event(out, ctx, event::kPcCcuFlushDepthTs);
  return finish(out);
}

bool gmem_pass_uses_binning(const BinLayout& layout, const PassOptions& options) {
  return options.binning != nullptr && use_hardware_binning(layout, options.draw_count);
}

RenderError emit_gmem_pass(StreamWriter& out, RenderContext& ctx, const Framebuffer& fb, const BinLayout& layout, const IbRef& draws,
                           const PassOptions& options) {
  if (!ctx.valid() || !framebuffer_valid(fb) || !draws.valid() || layout.bin_count() == 0) [[unlikely]] return RenderError::BadArgument;
  const GpuRect& a = layout.area;
  if (a.x + a.width - 1 > kMaxRegisterCoordinate || a.y + a.height - 1 > kMaxRegisterCoordinate) [[unlikely]] return RenderError::BadArgument;
  if (fb.depth.present && fb.depth.clear && fb.depth.format == DepthFormat::Z32F) [[unlikely]] return RenderError::Unsupported;   // 11: not Z32F
  const bool binning = gmem_pass_uses_binning(layout, options);
  if (binning && !binning_buffers_valid(layout, *options.binning)) [[unlikely]] return RenderError::BadArgument;
  const ChipInfo& chip = *ctx.chip;
  // 1-4
  RenderError error = emit_restore_state(out, ctx);
  if (error != RenderError::None) [[unlikely]] return error;
  emit_lrz_flush(out);
  out.write_register(reg::kGrasClCntl, 0x80);
  out.packet(op::kCpSkipIb2EnableGlobal, {0});
  emit_power_cntl(out, chip);
  out.wait_for_idle();
  out.write_register(reg::kRbCcuCntl, ccu_gmem(chip));
  emit_targets(out, fb, true, &layout);
  error = emit_msaa_state(out, fb.samples);
  if (error != RenderError::None) [[unlikely]] return error;
  out.write_register(reg::kVpcSoOverride, 0);
  // 5
  if (binning) {
    emit_binning_pass(out, ctx, fb, layout, *options.binning);
    out.write_register(reg::kVpcSoOverride, reg::kVpcSoOverride_SoDisable.place(1));
    emit_lrz_flush(out);
  }
  // 6
  emit_render_mode(out, penum::render_mode_cmd::kGmem);
  // 7-8, every bin
  const bool msaa_resolve = fb.samples > 1;
  for (uint32_t by = 0; by < layout.bins_y; ++by) {
    for (uint32_t bx = 0; bx < layout.bins_x; ++bx) {
      const uint32_t x0 = a.x + bx * layout.bin_width, y0 = a.y + by * layout.bin_height;
      const uint32_t x1 = (bx + 1 == layout.bins_x ? a.x + a.width : x0 + layout.bin_width) - 1;
      const uint32_t y1 = (by + 1 == layout.bins_y ? a.y + a.height : y0 + layout.bin_height) - 1;
      emit_scissor_and_resolve(out, x0, y0, x1, y1);
      if (binning) {
        uint32_t pipe = 0, index = 0;
        if (!layout.pipe_of(bx, by, &pipe, &index)) [[unlikely]] return RenderError::BadArgument;
        const BinningBuffers& bins = *options.binning;
        const VscPipe& p = layout.pipe[pipe];
        const uint64_t size_word = bins.size_buffer + 4u * pipe;
        out.wait_for_me();
        out.packet(op::kCpSetVisibilityOverride, {0});
        out.packet(op::kCpSetBinData5, {packet::cp_set_bin_data5::kDword0_VscSize.place(uint32_t{p.w} * p.h) |
                                            packet::cp_set_bin_data5::kDword0_VscN.place(index),
                                        static_cast<uint32_t>(bins.pipe_data[pipe]), static_cast<uint32_t>(bins.pipe_data[pipe] >> 32),
                                        static_cast<uint32_t>(size_word), static_cast<uint32_t>(size_word >> 32)});
      } else {
        out.packet(op::kCpSetVisibilityOverride, {1});
      }
      out.write_register(reg::kRbWindowOffset, xy(x0, y0));
      // Restore (mem2gmem), with RB_CNTL in bypass; RB_MRT[0] is borrowed for the source, so the GMEM targets are written again after.
      bool restored = false;
      for (uint32_t i = 0; i < fb.color_count; ++i) {
        if (!fb.color[i].load || fb.color[i].clear) continue;
        if (!restored) out.write_register(reg::kRbCntl, rb_cntl(layout.bin_width, layout.bin_height, true));
        restored = true;
        emit_restore_one(out, ctx, color_blit(fb, layout, i), layout);
      }
      if (fb.depth.present && fb.depth.load && !fb.depth.clear) {
        if (!restored) out.write_register(reg::kRbCntl, rb_cntl(layout.bin_width, layout.bin_height, true));
        restored = true;
        emit_restore_one(out, ctx, depth_blit(fb, layout), layout);
      }
      if (fb.depth.present && fb.depth.separate_stencil && fb.depth.stencil_load && !fb.depth.stencil_clear) {
        if (!restored) out.write_register(reg::kRbCntl, rb_cntl(layout.bin_width, layout.bin_height, true));
        restored = true;
        emit_restore_one(out, ctx, stencil_blit(fb, layout), layout);
      }
      if (restored) emit_targets(out, fb, true, &layout);
      // Fast clears in GMEM.
      bool cleared = false;
      for (uint32_t i = 0; i < fb.color_count; ++i) {
        if (!fb.color[i].clear) continue;
        cleared = true;
        emit_fast_clear(out, ctx, e::a5xx_blit_buf::kBlitMrt0 + i, fb.color[i].clear_mask, fb.color[i].clear_value);
      }
      if (fb.depth.present && fb.depth.clear) {
        cleared = true;
        const uint32_t value[4] = {fb.depth.clear_value, 0, 0, 0};
        emit_fast_clear(out, ctx, e::a5xx_blit_buf::kBlitZs, fb.depth.clear_mask, value);
      }
      if (fb.depth.present && fb.depth.separate_stencil && fb.depth.stencil_clear) {
        cleared = true;
        const uint32_t value[4] = {fb.depth.stencil_clear_value, 0, 0, 0};
        emit_fast_clear(out, ctx, e::a5xx_blit_buf::kBlitS, 0xF, value);
      }
      if (cleared) out.write_register(reg::kRbClearCntl, 0);
      // Render.
      out.write_register(reg::kRbCntl, rb_cntl(layout.bin_width, layout.bin_height, false));
      out.write_register(reg::kRbRenderCntl, render_cntl(false, false));
      out.write_register(reg::kGrasScCntl, sc_cntl(false, options.fragment_reads_framebuffer));
      out.indirect_buffer(draws.address, draws.dwords);
      // Resolve (gmem2mem).
      for (uint32_t i = 0; i < fb.color_count; ++i) {
        if (fb.color[i].store) emit_resolve_one(out, ctx, color_blit(fb, layout, i), msaa_resolve);
      }
      if (fb.depth.present && fb.depth.store) emit_resolve_one(out, ctx, depth_blit(fb, layout), false);
      if (fb.depth.present && fb.depth.separate_stencil && fb.depth.stencil_store) emit_resolve_one(out, ctx, stencil_blit(fb, layout), false);
      if (!out.ok()) [[unlikely]] return RenderError::Stream;
    }
  }
  // 9
  out.packet(op::kCpSkipIb2EnableGlobal, {0});
  emit_lrz_flush(out);
  emit_uche_flush(out);
  emit_render_mode(out, penum::render_mode_cmd::kBypass);
  return finish(out);
}

// --- LRZ clear ---

RenderError emit_lrz_clear(StreamWriter& out, RenderContext& ctx, const LrzClear& clear) {
  if (!ctx.valid() || clear.buffer == 0 || (clear.buffer & 63) != 0 || clear.pitch == 0 || clear.height == 0) [[unlikely]]
    return RenderError::BadArgument;
  const uint64_t pitch_bytes = uint64_t{clear.pitch} * 2;
  if ((pitch_bytes & 63) != 0 || (clear.bytes & 63) != 0 || clear.bytes > 0xFFFFFFFFull) [[unlikely]]
    return RenderError::BadArgument;
  if (clear.pitch - 1 > kMaxRegisterCoordinate || clear.height - 1 > kMaxRegisterCoordinate || clear.bytes < kLrzFastClearBytes) [[unlikely]]
    return RenderError::BadArgument;
  const ChipInfo& chip = *ctx.chip;
  out.wait_for_idle();
  out.write_register(reg::kRbCcuCntl, ccu_bypass(chip));
  out.write_register(reg::kHlsqUpdateCntl, 0x20fffff);
  out.write_register(reg::kGrasSuCntl, reg::kGrasSuCntl_LineMode.place(e::a5xx_line_mode::kBresenham));
  out.write_register(reg::kGrasCntl, 0);
  out.write_register(reg::kGrasClCntl, 0x181);
  out.write_register(reg::kGrasLrzCntl, 0);
  ColorTarget lrz;
  lrz.address = clear.buffer + kLrzFastClearBytes;
  lrz.pitch = static_cast<uint32_t>(pitch_bytes);
  lrz.array_pitch = static_cast<uint32_t>(clear.bytes);   // the whole buffer (11)
  lrz.color_format = e::a5xx_color_fmt::kRb5R16Unorm;
  lrz.cpp = 2;
  emit_mrt(out, 0, lrz, false, 0, 0, 0);
  out.write_register(reg::kRbRenderCntl, render_cntl(false, true));
  out.write_register(reg::kRbDestMsaaCntl, reg::kRbDestMsaaCntl_Samples.place(e::a3xx_msaa_samples::kMsaaOne) | reg::kRbDestMsaaCntl_MsaaDisable.place(1));
  out.write_register(reg::kRbBlitCntl, reg::kRbBlitCntl_Buf.place(e::a5xx_blit_buf::kBlitMrt0));
  out.write_register(reg::kRbClearCntl, reg::kRbClearCntl_FastClear.place(1) | reg::kRbClearCntl_Mask.place(0xF));
  out.write_register(reg::kRbClearColorDw0, clear.depth_z16);
  out.write_register(reg::kVscResolveCntl, reg::kVscResolveCntl_X.place(clear.pitch) | reg::kVscResolveCntl_Y.place(clear.height));
  out.write_register(kUnknown0cde, 0);
  out.write_register(reg::kRbCntl, reg::kRbCntl_Bypass.place(1));
  const uint32_t rect[2] = {xy(0, 0), xy(clear.pitch - 1, clear.height - 1)};
  out.write_registers(reg::kRbResolveCntl1, ArrayView<const uint32_t>(rect, 2));
  emit_timestamped_event(out, ctx, event::kCcuResolve);
  return finish(out);
}

// --- 2D engine ---

Optional<TwoDFormat> two_d_format(uint32_t color_format, bool srgb) {
  namespace f = e::a5xx_color_fmt;
  namespace i = e::adreno_2d_ifmt;
  namespace t = e::adreno_2d_output_ifmt_type;
  switch (color_format) {
    case f::kRb5A8Unorm: case f::kRb5R8Unorm: case f::kRb5R8g8Unorm: case f::kRb5R8g8b8Unorm: case f::kRb5R8g8b8a8Unorm:
      return TwoDFormat{static_cast<uint8_t>(srgb ? i::kR2dUnorm8Srgb : i::kR2dUnorm8), t::kOutputIfmt2dFloat, true};
    case f::kRb5R8Snorm: case f::kRb5R8g8Snorm: case f::kRb5R8g8b8a8Snorm:
      return TwoDFormat{i::kR2dSnorm8, t::kOutputIfmt2dFloat, true};
    case f::kRb5R8Uint: case f::kRb5R8g8Uint: case f::kRb5R8g8b8a8Uint:
      return TwoDFormat{i::kR2dInt8, t::kOutputIfmt2dUint, false};
    case f::kRb5R8Sint: case f::kRb5R8g8Sint: case f::kRb5R8g8b8a8Sint:
      return TwoDFormat{i::kR2dInt8, t::kOutputIfmt2dSint, false};
    case f::kRb5R16Float: case f::kRb5R16g16Float: case f::kRb5R16g16b16a16Float:
      return TwoDFormat{i::kR2dFloat16, t::kOutputIfmt2dFloat, true};
    case f::kRb5R16Uint: case f::kRb5R16g16Uint: case f::kRb5R16g16b16a16Uint:
      return TwoDFormat{i::kR2dInt16, t::kOutputIfmt2dUint, false};
    case f::kRb5R16Sint: case f::kRb5R16g16Sint: case f::kRb5R16g16b16a16Sint:
      return TwoDFormat{i::kR2dInt16, t::kOutputIfmt2dSint, false};
    case f::kRb5R32Float: case f::kRb5R32g32Float: case f::kRb5R32g32b32a32Float:
      return TwoDFormat{i::kR2dFloat32, t::kOutputIfmt2dFloat, false};
    case f::kRb5R32Uint: case f::kRb5R32g32Uint: case f::kRb5R32g32b32a32Uint:
      return TwoDFormat{i::kR2dInt32, t::kOutputIfmt2dUint, false};
    case f::kRb5R32Sint: case f::kRb5R32g32Sint: case f::kRb5R32g32b32a32Sint:
      return TwoDFormat{i::kR2dInt32, t::kOutputIfmt2dSint, false};
    default:
      return {};
  }
}

namespace {

uint32_t surface_info(uint32_t format, uint32_t swap, bool tiled, bool srgb) {
  return reg::kRb2dSrcInfo_ColorFormat.place(format) |
         reg::kRb2dSrcInfo_TileMode.place(tiled ? e::a5xx_tile_mode::kTile53 : e::a5xx_tile_mode::kTile5Linear) |
         reg::kRb2dSrcInfo_ColorSwap.place(swap) | reg::kRb2dSrcInfo_Srgb.place(srgb ? 1 : 0);
}

uint32_t surface_size(uint32_t pitch, uint32_t array_pitch) {
  return reg::kRb2dSrcSize_Pitch.place(pitch >> 6) | reg::kRb2dSrcSize_ArrayPitch.place(array_pitch >> 6);
}

void emit_2d_modes(StreamWriter& out, const RenderContext& ctx, const TwoDFormat& fmt) {
  out.write_register(reg::kRbCntl, reg::kRbCntl_Bypass.place(1));
  out.write_register(reg::kGrasClCntl, 0x181);
  out.write_register(reg::kHlsqModeCntl, 2);
  out.write_register(reg::kTpl1ModeCntl, 0x244u | reg::kTpl1ModeCntl_Highestbankbit.place(ctx.hbb - 13u));
  out.write_register(reg::kSpModeCntl, reg::kSpModeCntl_ConstantDemotionEnable.place(1) | 0x8u);
  out.write_register(reg::kUnknown2184, 9);
  const uint32_t blit = reg::kRb2dBlitCntl_Rop.place(e::a3xx_rop_code::kRopCopy) | reg::kRb2dBlitCntl_Ifmt.place(fmt.ifmt) |
                        reg::kRb2dBlitCntl_Unk31.place(1);
  out.write_register(reg::kRb2dBlitCntl, blit);
  out.write_register(reg::kGras2dBlitCntl, blit);
}

// The source and destination registers of one 2D copy.
void emit_2d_surfaces(StreamWriter& out, const TwoDFormat& fmt, uint32_t format, uint32_t swap, uint64_t src, uint32_t src_pitch,
                      uint32_t src_array, bool src_tiled, uint32_t src_w, uint32_t src_h, uint64_t dst, uint32_t dst_pitch, uint32_t dst_array,
                      bool dst_tiled, bool srgb) {
  const uint32_t src_info = surface_info(format, swap, src_tiled, srgb);
  const uint32_t dst_info = surface_info(format, swap, dst_tiled, srgb);
  out.write_register(reg::kRb2dSrcInfo, src_info);
  out.write_register64(reg::kRb2dSrc, src);
  out.write_register(reg::kRb2dSrcSize, surface_size(src_pitch, src_array));
  out.write_register(reg::kRb2dDstInfo, dst_info);
  out.write_register64(reg::kRb2dDst, dst);
  out.write_register(reg::kRb2dDstSize, surface_size(dst_pitch, dst_array));
  out.write_register64(reg::kRb2dSrcFlags, 0);
  out.write_register(reg::kRb2dSrcFlagsPitch, 0);
  out.write_register64(reg::kRb2dDstFlags, 0);
  out.write_register(reg::kRb2dDstFlagsPitch, 0);
  out.write_register(reg::kGras2dSrcInfo, src_info);
  out.write_register(reg::kGras2dDstInfo, dst_info);
  out.write_register(reg::kTpl1A2dSrcTextureInfo, src_info);
  out.write_register(reg::kTpl1A2dSrcTextureSize, reg::kTpl1A2dSrcTextureSize_Width.place(src_w) | reg::kTpl1A2dSrcTextureSize_Height.place(src_h));
  out.write_register64(reg::kTpl1A2dSrcTextureBase, src);
  out.write_register(reg::kTpl1A2dSrcTexturePitch, reg::kTpl1A2dSrcTexturePitch_Pitch.place(src_pitch >> 6));
  out.write_register(reg::kSpA2dOutputInfo, reg::kSpA2dOutputInfo_ColorFormat.place(format) | reg::kSpA2dOutputInfo_IfmtType.place(fmt.output_type) |
                                                reg::kSpA2dOutputInfo_HalfPrecision.place(fmt.half ? 1 : 0) |
                                                reg::kSpA2dOutputInfo_Srgb.place(srgb ? 1 : 0));
}

void emit_cp_blit(StreamWriter& out, uint32_t sx, uint32_t sy, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h) {
  using namespace packet::cp_blit;
  out.packet(op::kCpBlit, {kDword0_Op.place(penum::cp_blit_cmd::kBlitOpScale), kDword1_SrcX1.place(sx) | kDword1_SrcY1.place(sy),
                           kDword2_SrcX2.place(sx + w - 1) | kDword2_SrcY2.place(sy + h - 1), kDword3_DstX1.place(dx) | kDword3_DstY1.place(dy),
                           kDword4_DstX2.place(dx + w - 1) | kDword4_DstY2.place(dy + h - 1)});
}

constexpr uint32_t kBlitCoordinateMax = 0x3FFF;   // CP_BLIT coordinates are 14 bits

}  // namespace

RenderError emit_buffer_copy(StreamWriter& out, const RenderContext& ctx, uint64_t dst, uint64_t src, uint64_t bytes) {
  if (!ctx.valid() || dst == 0 || src == 0 || bytes == 0) [[unlikely]] return RenderError::BadArgument;
  if (src > ~uint64_t{0} - bytes || dst > ~uint64_t{0} - bytes) [[unlikely]] return RenderError::BadArgument;
  const TwoDFormat fmt{e::adreno_2d_ifmt::kR2dUnorm8, e::adreno_2d_output_ifmt_type::kOutputIfmt2dFloat, true};
  emit_render_mode(out, penum::render_mode_cmd::kBlit2d);
  emit_2d_modes(out, ctx, fmt);
  for (uint64_t done = 0; done < bytes;) {
    // Each row starts at a 64-byte aligned base with the low bits as the X offset; a row ends inside 0x4000 - 0x40 bytes.
    const uint64_t s = src + done, d = dst + done;
    const uint32_t sx = static_cast<uint32_t>(s & 63), dx = static_cast<uint32_t>(d & 63);
    const uint64_t left = bytes - done;
    const uint32_t w = static_cast<uint32_t>(left < kBlitRowMaxBytes ? left : kBlitRowMaxBytes);
    const uint32_t s_pitch = align_up(sx + w, 64), d_pitch = align_up(dx + w, 64);
    emit_2d_surfaces(out, fmt, e::a5xx_color_fmt::kRb5R8Unorm, e::a3xx_color_swap::kWzyx, s - sx, s_pitch, kBlitBufferArrayPitch, false, sx + w, 1,
                     d - dx, d_pitch, kBlitBufferArrayPitch, false, false);
    emit_cp_blit(out, sx, 0, dx, 0, w, 1);
    done += w;
    if (!out.ok()) [[unlikely]] return RenderError::Stream;
  }
  emit_render_mode(out, penum::render_mode_cmd::kEnd2d);
  out.wait_for_idle();
  return finish(out);
}

RenderError emit_image_copy(StreamWriter& out, const RenderContext& ctx, const BlitSurface& dst, uint32_t dst_x, uint32_t dst_y, const BlitSurface& src,
                            GpuRect src_rect) {
  if (!ctx.valid() || dst.address == 0 || src.address == 0 || src_rect.width == 0 || src_rect.height == 0) [[unlikely]] return RenderError::BadArgument;
  if ((dst.address & 63) != 0 || (src.address & 63) != 0 || !pitch_ok(dst.pitch) || !pitch_ok(src.pitch) || !pitch_ok(dst.array_pitch) ||
      !pitch_ok(src.array_pitch)) [[unlikely]]
    return RenderError::BadArgument;
  if (src_rect.x > src.width || src_rect.width > src.width - src_rect.x || src_rect.y > src.height || src_rect.height > src.height - src_rect.y ||
      dst_x > dst.width || src_rect.width > dst.width - dst_x || dst_y > dst.height || src_rect.height > dst.height - dst_y) [[unlikely]]
    return RenderError::BadArgument;
  if (src.width > kBlitCoordinateMax + 1 || src.height > kBlitCoordinateMax + 1 || dst.width > kBlitCoordinateMax + 1 ||
      dst.height > kBlitCoordinateMax + 1) [[unlikely]]
    return RenderError::BadArgument;
  // The 2D engine copies without conversion only between identical formats (11: "same-format copies").
  if (src.color_format != dst.color_format || src.swap != dst.swap || src.srgb != dst.srgb) [[unlikely]] return RenderError::Unsupported;
  const Optional<TwoDFormat> fmt = two_d_format(src.color_format, src.srgb);
  if (!fmt) [[unlikely]] return RenderError::Unsupported;
  emit_render_mode(out, penum::render_mode_cmd::kBlit2d);
  emit_2d_modes(out, ctx, *fmt);
  emit_2d_surfaces(out, *fmt, src.color_format, src.swap, src.address, src.pitch, src.array_pitch, src.tiled, src.width, src.height, dst.address,
                   dst.pitch, dst.array_pitch, dst.tiled, src.srgb);
  emit_cp_blit(out, src_rect.x, src_rect.y, dst_x, dst_y, src_rect.width, src_rect.height);
  emit_render_mode(out, penum::render_mode_cmd::kEnd2d);
  out.wait_for_idle();
  return finish(out);
}

}  // namespace hardware::adreno_a5xx
