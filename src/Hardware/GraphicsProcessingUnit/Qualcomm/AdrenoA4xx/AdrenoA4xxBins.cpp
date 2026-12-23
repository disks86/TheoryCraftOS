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

// Bin layout and the GMEM / system-memory passes of the A4xx; see AdrenoA4xxBins.hpp and docs/Hardware/Qualcomm/AdrenoA4xx.md 11.
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxBins.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_a4xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;
using formats::ApiFormat;
namespace sf = emulation::softfloat;
namespace cmp = enums::adreno_compare_func;
namespace pass = enums::a3xx_render_mode;

namespace {

constexpr uint32_t kRenderControlBase = 0x8;   // bit 3, set in every mode (meaning unknown)
constexpr uint32_t kFloatOne = 0x3f800000u;

constexpr uint32_t div_round_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }
constexpr uint32_t align_up(uint32_t a, uint32_t b) { return (a + b - 1) & ~(b - 1); }

void reject(StreamWriter& out) { out.reject(WriterError::BadArgument); }

bool valid_framebuffer(uint32_t w, uint32_t h) { return w - 1 < kMaxFramebufferDimension && h - 1 < kMaxFramebufferDimension; }

// Step 4: places the buffers in GMEM for a bin size, storing the bases in `layout` when it fits.
bool gmem_fits(const BinRequest& r, uint32_t bin_w, uint32_t bin_h, BinLayout* layout) {
  uint64_t offset = 0;
  const uint64_t pixels = uint64_t{bin_w} * bin_h;
  uint32_t bases[kMaxRenderTargets + 2] = {};
  uint32_t cpp[kMaxRenderTargets + 2];
  for (uint32_t i = 0; i < kMaxRenderTargets; ++i) cpp[i] = r.color_cpp[i];
  cpp[kMaxRenderTargets] = r.depth_cpp;
  cpp[kMaxRenderTargets + 1] = r.stencil_cpp;
  for (uint32_t i = 0; i < kMaxRenderTargets + 2; ++i) {
    if (cpp[i] == 0) continue;
    const uint64_t base = (offset + kGmemPageAlignment - 1) & ~uint64_t{kGmemPageAlignment - 1};
    bases[i] = static_cast<uint32_t>(base);
    offset = base + cpp[i] * pixels;
    if (offset > r.gmem_bytes) return false;
  }
  if (layout != nullptr) {
    for (uint32_t i = 0; i < kMaxRenderTargets; ++i) layout->color_base[i] = bases[i];
    layout->depth_base = bases[kMaxRenderTargets];
    layout->stencil_base = bases[kMaxRenderTargets + 1];
  }
  return true;
}

struct Size {
  uint32_t w, h;
};
Size bin_size(uint32_t width, uint32_t height, uint32_t nx, uint32_t ny) {
  return {align_up(div_round_up(width, nx), kBinAlignment), align_up(div_round_up(height, ny), kBinAlignment)};
}

bool candidate_fits(const BinRequest& r, uint32_t width, uint32_t height, uint32_t nx, uint32_t ny) {
  if (nx == 0 || ny == 0) return false;
  const Size s = bin_size(width, height, nx, ny);
  return s.w <= kMaxBinWidth && s.h <= kMaxBinHeight && gmem_fits(r, s.w, s.h, nullptr);
}

}  // namespace

uint32_t half_of(int32_t n) {
  if (n == 0) return 0;
  const uint32_t sign = n < 0 ? 0x80000000u : 0u;
  const uint32_t magnitude = n < 0 ? 0u - static_cast<uint32_t>(n) : static_cast<uint32_t>(n);
  const uint32_t e = 31 - static_cast<uint32_t>(__builtin_clz(magnitude));   // magnitude below 2^24: exact
  const uint32_t mantissa = (magnitude << (23 - e)) & 0x7fffffu;
  return sign | ((127 + e - 1) << 23) | mantissa;
}

bool layout_bins(const BinRequest& r, BinLayout& layout, List<Bin>& bins) {
  layout = BinLayout{};
  bins.clear();
  const uint64_t maxx = uint64_t{r.area.x} + r.area.width, maxy = uint64_t{r.area.y} + r.area.height;
  if (r.area.width == 0 || r.area.height == 0 || maxx > kMaxFramebufferDimension + 1 || maxy > kMaxFramebufferDimension + 1) [[unlikely]] return false;
  for (uint32_t cpp : r.color_cpp) {
    if (cpp > 16) [[unlikely]] return false;
  }
  if (r.depth_cpp > 16 || r.stencil_cpp > 16) [[unlikely]] return false;
  // Step 1.
  const uint32_t minx = r.area.x & ~(kBinAlignment - 1), miny = r.area.y & ~(kBinAlignment - 1);
  const uint32_t width = static_cast<uint32_t>(maxx) - minx, height = static_cast<uint32_t>(maxy) - miny;
  // Steps 2 and 3.
  uint32_t nx = 1, ny = 1;
  while (bin_size(width, height, nx, ny).w > kMaxBinWidth) ++nx;
  while (bin_size(width, height, nx, ny).h > kMaxBinHeight) ++ny;
  // Step 4: grow the count along the shorter side until the buffers fit.
  for (;;) {
    const Size s = bin_size(width, height, nx, ny);
    if (gmem_fits(r, s.w, s.h, nullptr)) break;
    if (s.w <= kBinAlignment && s.h <= kBinAlignment) [[unlikely]] return false;   // not even a 32 x 32 bin fits
    // Once one side is down to one alignment unit, only the other can shrink.
    const bool grow_x = s.h <= kBinAlignment || (s.w > kBinAlignment && ny > nx);
    nx += grow_x;
    ny += !grow_x;
  }
  // Step 5: a layout with fewer bins.
  if (nx > 1 && (nx - 1) * (ny + 1) < nx * ny && candidate_fits(r, width, height, nx - 1, ny + 1)) {
    --nx;
    ++ny;
  } else if (ny > 1 && (nx + 1) * (ny - 1) < nx * ny && candidate_fits(r, width, height, nx + 1, ny - 1)) {
    ++nx;
    --ny;
  }
  const Size s = bin_size(width, height, nx, ny);
  // Step 6.
  nx = div_round_up(width, s.w);
  ny = div_round_up(height, s.h);
  (void)gmem_fits(r, s.w, s.h, &layout);
  // Step 7.
  uint32_t tpp_x = 1, tpp_y = 1;
  while (div_round_up(ny, tpp_y) > kVscPipes) tpp_y += 2;
  while (div_round_up(ny, tpp_y) * div_round_up(nx, tpp_x) > kVscPipes) tpp_x += 1;
  const uint32_t pipe_columns = div_round_up(nx, tpp_x);
  const uint32_t pipes_used = pipe_columns * div_round_up(ny, tpp_y);
  for (uint32_t p = 0; p < pipes_used; ++p) {
    const uint32_t x = (p % pipe_columns) * tpp_x, y = (p / pipe_columns) * tpp_y;
    VscPipe& pipe = layout.pipes[p];
    pipe.x = static_cast<uint16_t>(x);
    pipe.y = static_cast<uint16_t>(y);
    pipe.w = static_cast<uint16_t>(tpp_x < nx - x ? tpp_x : nx - x);
    pipe.h = static_cast<uint16_t>(tpp_y < ny - y ? tpp_y : ny - y);
  }
  layout.minx = minx;
  layout.miny = miny;
  layout.width = width;
  layout.height = height;
  layout.bin_width = s.w;
  layout.bin_height = s.h;
  layout.nx = nx;
  layout.ny = ny;
  layout.tpp_x = tpp_x;
  layout.tpp_y = tpp_y;
  layout.binning = minx == 0 && miny == 0 && tpp_x * tpp_y <= 32 && tpp_x <= 15 && tpp_y <= 15 && nx * ny > 2;
  // Steps 8 and 9.
  if (!bins.reserve(uint64_t{nx} * ny)) [[unlikely]] return false;
  for (uint32_t row = 0; row < ny; ++row) {
    const uint32_t y = miny + row * s.h;
    const uint32_t h = s.h < miny + height - y ? s.h : miny + height - y;
    for (uint32_t i = 0; i < nx; ++i) {
      const uint32_t column = (row & 1) == 0 ? nx - 1 - i : i;   // even rows walk right to left
      const uint32_t x = minx + column * s.w;
      Bin bin;
      bin.x = static_cast<uint16_t>(x);
      bin.y = static_cast<uint16_t>(y);
      bin.width = static_cast<uint16_t>(s.w < minx + width - x ? s.w : minx + width - x);
      bin.height = static_cast<uint16_t>(h);
      const uint32_t pipe = (row / tpp_y) * pipe_columns + column / tpp_x;
      bin.pipe = static_cast<uint16_t>(pipe);
      bin.index = static_cast<uint16_t>((row % tpp_y) * layout.pipes[pipe].w + column % tpp_x);
      if (!bins.push_back(bin)) [[unlikely]] return false;
    }
  }
  return true;
}

uint32_t sc_control(uint32_t render_mode, bool msaa_disable, uint32_t raster_mode) {
  return reg::kGrasScControl_RenderMode.place(render_mode) | reg::kGrasScControl_MsaaDisable.place(msaa_disable ? 1 : 0) |
         reg::kGrasScControl_MsaaSamples.place(enums::a3xx_msaa_samples::kMsaaOne) | reg::kGrasScControl_RasterMode.place(raster_mode);
}

uint32_t mode_control(const BinLayout& layout, bool gmem) {
  return reg::kRbModeControl_Width.place(layout.bin_width >> reg::kRbModeControl_WidthShift) |
         reg::kRbModeControl_Height.place(layout.bin_height >> reg::kRbModeControl_HeightShift) | reg::kRbModeControl_EnableGmem.place(gmem ? 1 : 0);
}

namespace {

uint32_t framebuffer_dimension(uint32_t w, uint32_t h) {
  return reg::kRbFrameBufferDimension_Width.place(w) | reg::kRbFrameBufferDimension_Height.place(h);
}

}  // namespace

void emit_tile_setup(StreamWriter& out, const BinLayout& layout, const TileSetup& setup) {
  if (!out.ok()) [[unlikely]] return;
  if (!valid_framebuffer(setup.framebuffer_width, setup.framebuffer_height) || setup.size_address == 0 || (setup.size_address & 3) != 0 ||
      layout.bin_width == 0 || layout.bin_height == 0) [[unlikely]]
    return reject(out);
  if (layout.binning) {
    for (uint32_t address : setup.pipe_data) {
      if (address == 0 || (address & 31) != 0) [[unlikely]] return reject(out);
    }
    if (setup.binning_ib == 0 || setup.binning_ib_dwords == 0) [[unlikely]] return reject(out);
  }
  // Step 2.
  out.write_register(reg::kVscBinSize, reg::kVscBinSize_Width.place(layout.bin_width >> reg::kVscBinSize_WidthShift) |
                                           reg::kVscBinSize_Height.place(layout.bin_height >> reg::kVscBinSize_HeightShift));
  // Step 3.
  out.write_register(reg::kVscSizeAddress, setup.size_address);
  uint32_t config[kVscPipes], lengths[kVscPipes];
  for (uint32_t p = 0; p < kVscPipes; ++p) {
    const VscPipe& pipe = layout.pipes[p];
    config[p] = reg::kVscPipeConfig_X.place(pipe.x) | reg::kVscPipeConfig_Y.place(pipe.y) | reg::kVscPipeConfig_W.place(pipe.w) |
                reg::kVscPipeConfig_H.place(pipe.h);
    lengths[p] = kVscPipeDataBytes - 32;
  }
  out.write_registers(reg::kVscPipeConfig(0), ArrayView<const uint32_t>(config, kVscPipes));
  out.write_registers(reg::kVscPipeDataAddress(0), ArrayView<const uint32_t>(setup.pipe_data, kVscPipes));
  out.write_registers(reg::kVscPipeDataLength(0), ArrayView<const uint32_t>(lengths, kVscPipes));
  // Step 4.
  out.wait_for_idle();
  const uint32_t dimension = framebuffer_dimension(setup.framebuffer_width, setup.framebuffer_height);
  out.write_register(reg::kRbFrameBufferDimension, dimension);
  // Step 5: the binning pass.
  if (layout.binning) {
    out.write_register(reg::kRbModeControl, mode_control(layout, false));
    out.write_register(reg::kRbRenderControl,
                       reg::kRbRenderControl_BinningPass.place(1) | reg::kRbRenderControl_DisableColorPipe.place(1) | kRenderControlBase);
    out.write_register(reg::kPcBinningCommand, reg::kPcBinningCommand_BinningEnable.place(1));
    out.write_register(reg::kGrasScControl, sc_control(pass::kRbTilingPass, true, 0));
    out.write_register(reg::kRbFrameBufferDimension, dimension);
    out.write_register(reg::kRbBinOffset, reg::kRbBinOffset_X.place(layout.minx) | reg::kRbBinOffset_Y.place(layout.miny));
    emit_screen_scissor(out, Rect{layout.minx, layout.miny, layout.width, layout.height});
    for (uint32_t i = 0; i < kMaxRenderTargets; ++i) {
      out.write_register(reg::kRbMrtControl(i), reg::kRbMrtControl_RopCode.place(enums::a3xx_rop_code::kRopClear) |
                                                     reg::kRbMrtControl_ComponentEnable.place(0xf));
    }
    out.indirect_buffer(setup.binning_ib, setup.binning_ib_dwords);
    out.wait_for_idle();
    out.write_register(reg::kPcBinningCommand, 0);
    out.write_register(reg::kGrasScControl, sc_control(pass::kRbRenderingPass, true, 0));
    out.event_write(adreno_cs::event::kCacheFlush);
    out.wait_for_idle();
  }
  // Step 7.
  out.write_register(reg::kRbModeControl, mode_control(layout, true));
}

void emit_sysmem_setup(StreamWriter& out, uint32_t framebuffer_width, uint32_t framebuffer_height, const MrtState& mrt) {
  if (!out.ok()) [[unlikely]] return;
  if (!valid_framebuffer(framebuffer_width, framebuffer_height) || mrt.gmem) [[unlikely]] return reject(out);
  out.write_register(reg::kRbFrameBufferDimension, framebuffer_dimension(framebuffer_width, framebuffer_height));
  emit_mrt(out, mrt);
  out.write_register(reg::kRbBinOffset, 0);
  emit_screen_scissor(out, Rect{0, 0, framebuffer_width, framebuffer_height});
  // Bits 22 and 23 are not named in the register database (meaning unknown).
  out.write_register(reg::kRbModeControl, 0x00c00000u);
  out.write_register(reg::kRbRenderControl, kRenderControlBase);
}

void emit_tile_prep(StreamWriter& out, const BinLayout& layout, Optional<ApiFormat> depth_format) {
  DepthBuffer buffer;
  buffer.format = depth_format;
  buffer.gmem_base = layout.depth_base;
  buffer.stencil_gmem_base = layout.stencil_base;
  buffer.bin_width = layout.bin_width;
  emit_depth_buffer(out, buffer);
}

void emit_render_prep(StreamWriter& out, const BinLayout& layout, const Bin& bin, const TileSetup& setup, const MrtState& mrt) {
  if (!out.ok()) [[unlikely]] return;
  if (!mrt.gmem || bin.width == 0 || bin.height == 0 || bin.pipe >= kVscPipes) [[unlikely]] return reject(out);
  if (layout.binning) {
    const VscPipe& pipe = layout.pipes[bin.pipe];
    out.event_write(adreno_cs::event::kHlsqFlush);
    out.wait_for_idle();
    out.write_register(reg::kPcVstreamControl, reg::kPcVstreamControl_Size.place(uint32_t{pipe.w} * pipe.h) | reg::kPcVstreamControl_N.place(bin.index));
    out.packet(adreno_cs::op::kCpSetBinData, {setup.pipe_data[bin.pipe], setup.size_address + uint32_t{bin.pipe} * 4});
  } else {
    out.write_register(reg::kPcVstreamControl, 0);
  }
  const uint32_t x2 = uint32_t{bin.x} + bin.width - 1, y2 = uint32_t{bin.y} + bin.height - 1;
  out.packet(adreno_cs::op::kCpSetBin, {0, uint32_t{bin.x} | (uint32_t{bin.y} << 16), x2 | (y2 << 16)});
  emit_mrt(out, mrt);
  out.write_register(reg::kRbBinOffset, reg::kRbBinOffset_X.place(bin.x) | reg::kRbBinOffset_Y.place(bin.y));
  emit_screen_scissor(out, Rect{bin.x, bin.y, bin.width, bin.height});
  out.write_register(reg::kRbRenderControl, kRenderControlBase);
}

void emit_restore_coordinates(StreamWriter& out, uint32_t address, const Bin& bin, uint32_t framebuffer_width, uint32_t framebuffer_height) {
  if (!out.ok()) [[unlikely]] return;
  if (!valid_framebuffer(framebuffer_width, framebuffer_height) || address == 0 || (address & 3) != 0) [[unlikely]] return reject(out);
  sf::Env env;
  const uint64_t fw = sf::from_int(sf::Format::F32, framebuffer_width, env), fh = sf::from_int(sf::Format::F32, framebuffer_height, env);
  const auto ratio = [&](uint32_t n, uint64_t d) {
    return static_cast<uint32_t>(sf::div(sf::Format::F32, sf::from_int(sf::Format::F32, n, env), d, env));
  };
  const uint32_t coords[4] = {ratio(bin.x, fw), ratio(bin.y, fh), ratio(uint32_t{bin.x} + bin.width, fw), ratio(uint32_t{bin.y} + bin.height, fh)};
  out.mem_write(address, ArrayView<const uint32_t>(coords, 4));
}

namespace {

void viewport_for(StreamWriter& out, uint32_t w, uint32_t h) {
  const int32_t iw = static_cast<int32_t>(w), ih = static_cast<int32_t>(h);
  const uint32_t regs[6] = {half_of(iw), half_of(iw), half_of(ih), half_of(-ih), 0, kFloatOne};
  out.write_registers(reg::kGrasClVportXoffset0, ArrayView<const uint32_t>(regs, 6));
}

}  // namespace

void emit_restore_state(StreamWriter& out, const BinLayout& layout, const Bin& bin, uint32_t bound_targets) {
  if (!out.ok()) [[unlikely]] return;
  if (bin.width == 0 || bin.height == 0 || bound_targets > kMaxRenderTargets) [[unlikely]] return reject(out);
  namespace bf = enums::adreno_rb_blend_factor;
  const uint32_t control = reg::kRbMrtControl_RopCode.place(enums::a3xx_rop_code::kRopCopy) | reg::kRbMrtControl_ComponentEnable.place(0xf);
  const uint32_t blend = reg::kRbMrtBlendControl_RgbSrcFactor.place(bf::kFactorOne) | reg::kRbMrtBlendControl_RgbDestFactor.place(bf::kFactorZero) |
                         reg::kRbMrtBlendControl_AlphaSrcFactor.place(bf::kFactorOne) |
                         reg::kRbMrtBlendControl_AlphaDestFactor.place(bf::kFactorZero);   // the opcodes 0: add
  for (uint32_t i = 0; i < kMaxRenderTargets; ++i) {
    out.write_register(reg::kRbMrtControl(i), control);
    out.write_register(reg::kRbMrtBlendControl(i), blend);
  }
  out.write_register(reg::kRbRenderComponents, render_components(bound_targets));
  out.write_register(reg::kRbRenderControl, kRenderControlBase);
  out.write_register(reg::kRbDepthControl, reg::kRbDepthControl_Zfunc.place(cmp::kFuncLess));
  out.write_register(reg::kGrasClClipCntl, 0x280000u);   // meaning of the value unknown
  out.write_register(reg::kGrasSuModeControl, reg::kGrasSuModeControl_RenderingPass.place(1));
  viewport_for(out, bin.width, bin.height);
  const Rect local{0, 0, bin.width, bin.height};
  emit_scissor(out, local);
  emit_screen_scissor(out, local);
  out.write_register(reg::kRbModeControl, mode_control(layout, false));
  out.write_register(reg::kRbStencilControl, reg::kRbStencilControl_Func.place(cmp::kFuncAlways) | reg::kRbStencilControl_FuncBf.place(cmp::kFuncAlways));
  out.write_register(reg::kRbStencilControl2, 0);
  out.write_register(reg::kGrasScControl, sc_control(pass::kRbRenderingPass, true, 1));
  out.write_register(reg::kPcPrimVtxCntl, reg::kPcPrimVtxCntl_ProvokingVtxLast.place(1) | reg::kPcPrimVtxCntl_Varout.place(1));
  const uint32_t zero[2] = {0, 0};
  out.write_registers(reg::kVfdIndexOffset, ArrayView<const uint32_t>(zero, 2));
}

void emit_restore_depth_state(StreamWriter& out) {
  out.write_register(reg::kRbDepthControl, reg::kRbDepthControl_ZTestEnable.place(1) | reg::kRbDepthControl_ZWriteEnable.place(1) |
                                               reg::kRbDepthControl_Zfunc.place(cmp::kFuncAlways) | reg::kRbDepthControl_EarlyZDisable.place(1));
  out.write_register(reg::kGrasAlphaControl, reg::kGrasAlphaControl_AlphaTestEnable.place(1));
  out.write_register(reg::kGrasClClipCntl, 0x80000u);
}

void emit_restore_end(StreamWriter& out, const BinLayout& layout) {
  out.write_register(reg::kGrasScControl, sc_control(pass::kRbRenderingPass, false, 0));
  out.write_register(reg::kRbModeControl, mode_control(layout, true));
}

void emit_resolve_state(StreamWriter& out, uint32_t framebuffer_width, uint32_t framebuffer_height) {
  if (!out.ok()) [[unlikely]] return;
  if (!valid_framebuffer(framebuffer_width, framebuffer_height)) [[unlikely]] return reject(out);
  out.write_register(reg::kRbDepthControl, reg::kRbDepthControl_Zfunc.place(cmp::kFuncNever));
  out.write_register(reg::kRbStencilControl, 0);   // NEVER, KEEP, front and back
  out.write_register(reg::kRbStencilControl2, 0);
  const uint32_t refmask = 0xff000000u | reg::kRbStencilrefmask_Stencilwritemask.place(0xff);
  out.write_register(reg::kRbStencilrefmask, refmask);
  out.write_register(reg::kRbStencilrefmaskBf, refmask);
  out.write_register(reg::kGrasSuModeControl, 0);
  out.wait_for_idle();
  out.write_register(reg::kGrasClClipCntl, 0x80000u);
  viewport_for(out, framebuffer_width, framebuffer_height);
  out.write_register(reg::kRbRenderControl, reg::kRbRenderControl_DisableColorPipe.place(1) | kRenderControlBase | 0x2u);
  out.write_register(reg::kGrasScControl, sc_control(pass::kRbResolvePass, true, 1));
  out.write_register(reg::kPcPrimVtxCntl, reg::kPcPrimVtxCntl_ProvokingVtxLast.place(1));
  out.write_register(reg::kGrasAlphaControl, 2);
  emit_scissor(out, Rect{0, 0, framebuffer_width, framebuffer_height});
  const uint32_t zero[2] = {0, 0};
  out.write_registers(reg::kVfdIndexOffset, ArrayView<const uint32_t>(zero, 2));
}

void emit_resolve_target(StreamWriter& out, const ResolveTarget& t) {
  if (!out.ok()) [[unlikely]] return;
  const Optional<ColorFormat> color = color_format(t.stencil_plane ? ApiFormat::S8_UINT : t.format);
  if (!color || (t.gmem_base & (kGmemPageAlignment - 1)) != 0 || t.address == 0 || (t.address & 31) != 0 || t.pitch == 0 || (t.pitch & 31) != 0)
      [[unlikely]]
    return reject(out);
  const uint32_t regs[4] = {
      reg::kRbCopyControl_MsaaResolve.place(enums::a3xx_msaa_samples::kMsaaOne) |
          reg::kRbCopyControl_Mode.place(enums::adreno_rb_copy_control_mode::kRbCopyResolve) | (t.gmem_base & reg::kRbCopyControl_GmemBase.mask()),
      t.address,
      t.pitch >> reg::kRbCopyDestPitch_PitchShift,
      reg::kRbCopyDestInfo_Tile.place(enums::a4xx_tile_mode::kTile4Linear) | reg::kRbCopyDestInfo_Format.place(color->format) |
          reg::kRbCopyDestInfo_ComponentEnable.place(0xf) | reg::kRbCopyDestInfo_Endian.place(enums::adreno_rb_surface_endian::kEndianNone) |
          reg::kRbCopyDestInfo_Swap.place(color->swap),
  };
  out.write_registers(reg::kRbCopyControl, ArrayView<const uint32_t>(regs, 4));
  emit_rect_draw(out);
}

void emit_resolve_end(StreamWriter& out) { out.write_register(reg::kGrasScControl, sc_control(pass::kRbRenderingPass, true, 0)); }

}  // namespace hardware::adreno_a4xx
