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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxTiling.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxBinning.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxClear.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

namespace hardware::adreno_a2xx {

namespace {

namespace cx = reg::e::a2xx_colorformatx;
namespace sf = reg::e::a2xx_sq_surfaceformat;
namespace em = reg::e::a2xx_rb_edram_mode;
constexpr uint32_t kMaxFrameSize = 8192;          // RB_COPY_DEST_OFFSET X/Y are 13 bits; the restore texture is at most 8192 wide
constexpr uint32_t kMaxPitchPixels = 511 * 32;    // texture constant PITCH [30:22] holds pitch / 32
constexpr uint32_t kMaxScissor = 0x7FFF;
constexpr uint32_t kMaxSurfacePitch = 0x3FFF;     // RB_SURFACE_INFO.SURFACE_PITCH
constexpr uint32_t kReuseResolve = 0x28F, kReuseDefault = 0x3B;
constexpr uint32_t kTileOffsetConstant = 64;      // A20x PS C64: the tile origin for the fragment position (11 binning step 7)
constexpr uint32_t kSignBit = 0x80000000u;

uint32_t screen_xy(uint32_t x, uint32_t y) { return reg::kPaScScreenScissorBr_X.place(x) | reg::kPaScScreenScissorBr_Y.place(y); }
uint32_t window_xy(uint32_t x, uint32_t y) { return reg::kPaScWindowScissorBr_X.place(x) | reg::kPaScWindowScissorBr_Y.place(y); }

bool surface_fields_ok(uint32_t address, uint32_t pitch_pixels) {
  return address % kLevelAlignBytes == 0 && pitch_pixels >= 32 && pitch_pixels % 32 == 0 && pitch_pixels <= kMaxPitchPixels;
}

// Tile inside the frame's plan area (the values tile() gives).
bool tile_valid(const GmemFrame& frame, const Tile& t) {
  const BinPlan& p = frame.plan;
  bool ok = t.w >= 1 && t.h >= 1 && t.w <= p.bin_w && t.h <= p.bin_h;
  ok &= t.x >= p.origin_x && t.y >= p.origin_y;
  ok &= t.x - p.origin_x <= p.width - t.w && t.y - p.origin_y <= p.height - t.h;   // the plan's area holds at least t.w x t.h from (t.x, t.y)
  return ok;
}

void draw_rect(StreamWriter& out, const ChipInfo& chip) {
  if (chip.a22x()) {
    draw_a22x(out, a22x_initiator(Primitive::RectList, IndexSource::AutoIndex, IndexSize::Bits16), 3);
    return;
  }
  draw_a20x(out, a20x_initiator(Primitive::RectList, IndexSource::AutoIndex, IndexSize::Bits16, 3));
  out.wait_for_idle();   // A20x: after every draw (11 "Draw packets", 16)
}

// The texture constant of a surface's memory copy for the restore: 2D, the frame's size, point filters, no mipmapping, identity swizzle, WRAP.
bool restore_texture(const GmemFrame& frame, const GmemSurface& s, uint32_t (&out)[kTextureConstantDwords]) {
  TextureConstant t;
  t.kind = SurfaceKind::Texture2d;
  t.width = frame.width;
  t.height = frame.height;
  t.pitch_field = s.pitch_pixels / 32;
  t.base_address = s.address;
  t.format = s.fetch;
  t.mag_filter = reg::e::sq_tex_filter::kSqTexFilterPoint;
  t.min_filter = reg::e::sq_tex_filter::kSqTexFilterPoint;
  t.mip_filter = reg::e::sq_tex_filter::kSqTexFilterBasemap;
  return texture_constant(t, ArrayView<uint32_t>(out, kTextureConstantDwords));
}

}  // namespace

Optional<GmemSurface> color_surface(ColorFormat format, uint32_t address, uint32_t pitch_pixels) {
  if (static_cast<uint32_t>(format) >= kColorFormatCount || !surface_fields_ok(address, pitch_pixels)) [[unlikely]] return {};
  const RenderTargetFormat rt = render_target_format(format);
  GmemSurface s;
  s.present = true;
  s.colorx = rt.colorx;
  s.swap = rt.swap;
  s.cpp = rt.cpp;
  s.fetch.format = rt.fetch;
  s.fetch.sign = rt.sign;
  s.fetch.bytes = rt.cpp;
  s.fetch.channels = 4;
  s.address = address;
  s.pitch_pixels = pitch_pixels;
  return s;
}

Optional<GmemSurface> depth_surface(DepthFormat format, uint32_t address, uint32_t pitch_pixels) {
  if (format != DepthFormat::D16 && format != DepthFormat::D24S8) [[unlikely]] return {};
  if (!surface_fields_ok(address, pitch_pixels)) [[unlikely]] return {};
  const DepthTargetFormat df = depth_format(format);
  const bool d16 = format == DepthFormat::D16;
  GmemSurface s;
  s.present = true;
  s.depth = true;
  // The bit-exact colour view of the depth bits: unsigned normalized 8-bit channels survive the texture read and the colour write unchanged.
  s.colorx = static_cast<uint8_t>(d16 ? cx::kColorx8_8 : cx::kColorx8_8_8_8);
  s.depthx = df.depthx;
  s.cpp = df.cpp;
  s.fetch.format = static_cast<uint8_t>(d16 ? sf::kFmt8_8 : sf::kFmt8_8_8_8);
  s.fetch.bytes = df.cpp;
  s.fetch.channels = static_cast<uint8_t>(d16 ? 2 : 4);
  s.address = address;
  s.pitch_pixels = pitch_pixels;
  return s;
}

bool gmem_frame_valid(const GmemFrame& f) {
  const BinPlan& p = f.plan;
  bool ok = f.color.present && !f.color.depth && (!f.depth.present || f.depth.depth);
  ok &= f.width >= 1 && f.height >= 1 && f.width <= kMaxFrameSize && f.height <= kMaxFrameSize;
  ok &= p.bin_w >= kBinAlign && p.bin_w <= kMaxBinWidth && p.bin_w % kBinAlign == 0 && p.bin_h >= kBinAlign && p.bin_h % kBinAlign == 0;
  ok &= p.bin_h <= kMaxScissor;
  ok &= p.nx >= 1 && p.ny >= 1 && p.width >= 1 && p.height >= 1;
  // The area inside the surfaces (and so inside the 13-bit copy offset).
  ok &= p.origin_x < f.width && p.origin_y < f.height && p.width <= f.width - p.origin_x && p.height <= f.height - p.origin_y;
  // The tile grid covers the area exactly: nx whole bins reach past the width, nx - 1 do not.
  ok &= uint64_t{p.nx} * p.bin_w >= p.width && uint64_t{p.nx - 1} * p.bin_w < p.width;
  ok &= uint64_t{p.ny} * p.bin_h >= p.height && uint64_t{p.ny - 1} * p.bin_h < p.height;
  ok &= p.gmem.color_base == 0;
  if (f.depth.present) {
    const uint64_t color_end = uint64_t{p.bin_w} * p.bin_h * f.color.cpp;
    ok &= p.gmem.depth_base % kLevelAlignBytes == 0 && p.gmem.depth_base >= color_end;
    ok &= p.gmem.bytes >= p.gmem.depth_base && p.gmem.bytes - p.gmem.depth_base >= uint64_t{p.bin_w} * p.bin_h * f.depth.cpp;
  }
  ok &= (f.helper_address & 3u) == 0 && f.helper_address <= 0xFFFFFFFFu - kHelperBufferBytes;
  return ok;
}

uint32_t gmem_color_info(const GmemSurface& s, uint32_t gmem_base, bool swap) {
  return reg::kRbColorInfo_Base.place(gmem_base >> 12) | reg::kRbColorInfo_Swap.place(swap ? s.swap : 0u) | reg::kRbColorInfo_Format.place(s.colorx);
}

uint32_t gmem_depth_info(const GmemFrame& f) {
  if (!f.depth.present) return 0;
  return reg::kRbDepthInfo_DepthBase.place(f.plan.gmem.depth_base >> 12) | reg::kRbDepthInfo_DepthFormat.place(f.depth.depthx);
}

uint32_t restore_mode_control() {
  namespace d = reg::e::adreno_pa_su_sc_draw;
  return reg::kPaSuScModeCntl_ProvokingVtxLast.place(1) | reg::kPaSuScModeCntl_FrontPtype.place(d::kPcDrawTriangles) |
         reg::kPaSuScModeCntl_BackPtype.place(d::kPcDrawTriangles);
}

uint32_t restore_blend_control() {
  namespace bf = reg::e::adreno_rb_blend_factor;
  namespace bo = reg::e::a2xx_rb_blend_opcode;
  return reg::kRbBlendControl_ColorSrcblend.place(bf::kFactorOne) | reg::kRbBlendControl_ColorCombFcn.place(bo::kBlend2DstPlusSrc) |
         reg::kRbBlendControl_ColorDestblend.place(bf::kFactorZero) | reg::kRbBlendControl_AlphaSrcblend.place(bf::kFactorOne) |
         reg::kRbBlendControl_AlphaCombFcn.place(bo::kBlend2DstPlusSrc) | reg::kRbBlendControl_AlphaDestblend.place(bf::kFactorZero);
}

uint32_t vte_restore() {
  return reg::kPaClVteCntl_VtxXyFmt.place(1) | reg::kPaClVteCntl_VtxZFmt.place(1) | reg::kPaClVteCntl_VportXScaleEna.place(1) |
         reg::kPaClVteCntl_VportXOffsetEna.place(1) | reg::kPaClVteCntl_VportYScaleEna.place(1) | reg::kPaClVteCntl_VportYOffsetEna.place(1);
}

uint32_t vte_normal() {
  return reg::kPaClVteCntl_VtxW0Fmt.place(1) | reg::kPaClVteCntl_VportXScaleEna.place(1) | reg::kPaClVteCntl_VportXOffsetEna.place(1) |
         reg::kPaClVteCntl_VportYScaleEna.place(1) | reg::kPaClVteCntl_VportYOffsetEna.place(1) | reg::kPaClVteCntl_VportZScaleEna.place(1) |
         reg::kPaClVteCntl_VportZOffsetEna.place(1);
}

uint32_t resolve_dest_info(const GmemSurface& s) {
  return reg::kRbCopyDestInfo_Format.place(s.colorx) | reg::kRbCopyDestInfo_Linear.place(1) | reg::kRbCopyDestInfo_WriteRed.place(1) |
         reg::kRbCopyDestInfo_WriteGreen.place(1) | reg::kRbCopyDestInfo_WriteBlue.place(1) | reg::kRbCopyDestInfo_WriteAlpha.place(1);
}

void emit_gmem_frame_state(StreamWriter& out, const GmemFrame& f) {
  if (!gmem_frame_valid(f)) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  const uint32_t surface[3] = {reg::kRbSurfaceInfo_SurfacePitch.place(f.plan.bin_w), gmem_color_info(f.color, 0, true), gmem_depth_info(f)};
  set_context_registers(out, reg::kRbSurfaceInfo, ArrayView<const uint32_t>(surface, 3));
  // Written 0 at the start of every frame ("the hardware does not like certain values"; 16).
  set_context_register(out, reg::kVgtCurrentBinIdMin, 0);
  set_context_register(out, reg::kVgtCurrentBinIdMax, 0);
}

void emit_tile_begin(StreamWriter& out, const GmemFrame& f, const Tile& t) {
  if (!gmem_frame_valid(f) || !tile_valid(f, t)) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  // SWAP(1) here, as the document gives it for the step before the restore; the restore rewrites RB_COLOR_INFO per surface.
  set_context_register(out, reg::kRbColorInfo, reg::kRbColorInfo_Swap.place(1) | reg::kRbColorInfo_Format.place(f.color.colorx));
  const uint32_t scissor[2] = {screen_xy(0, 0), screen_xy(t.w, t.h)};
  set_context_registers(out, reg::kPaScScreenScissorTl, ArrayView<const uint32_t>(scissor, 2));
}

bool restore_texcoords(const GmemFrame& f, const Tile& t, uint32_t (&out)[6]) {
  if (!gmem_frame_valid(f) || !tile_valid(f, t)) [[unlikely]] return false;
  const uint32_t x0 = float_bits_of_ratio(t.x, f.width), x1 = float_bits_of_ratio(t.x + t.w, f.width);
  const uint32_t y0 = float_bits_of_ratio(t.y, f.height), y1 = float_bits_of_ratio(t.y + t.h, f.height);
  out[0] = x0;
  out[1] = y0;
  out[2] = x1;
  out[3] = y0;
  out[4] = x0;
  out[5] = y1;
  return true;
}

bool frame_needs_restore(const GmemFrame& f) { return f.color.restore || (f.depth.present && f.depth.restore); }

void emit_mem2gmem(StreamWriter& out, const ChipInfo& chip, const GmemFrame& f, const Tile& t, uint32_t texcoord_address,
                   const InternalPrograms& programs) {
  if (!gmem_frame_valid(f) || !tile_valid(f, t)) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  if (!frame_needs_restore(f)) return;
  uint32_t color_tex[kTextureConstantDwords] = {}, depth_tex[kTextureConstantDwords] = {};
  bool ok = programs.built() && (texcoord_address & 3u) == 0 && texcoord_address <= 0xFFFFFFFFu - kHelperTexcoordsBytes;
  ok &= !f.color.restore || restore_texture(f, f.color, color_tex);
  ok &= !(f.depth.present && f.depth.restore) || restore_texture(f, f.depth, depth_tex);
  if (!ok) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  emit_helper_vertices(out, f.helper_address, true, texcoord_address);
  ProgramState state;
  state.ps_inputs = 1;   // the texture coordinate
  emit_program(out, programs.blit_vs, programs.blit_ps, state);
  out.write_register(reg::kTcCntlStatus, reg::kTcCntlStatus_L2Invalidate.place(1));
  // Not in the document's list: the auto-index base and the colour mask are whatever the previous tile's draws left, so the restore sets its own.
  set_context_register(out, reg::kVgtIndxOffset, 0);
  set_context_register(out, reg::kRbColorMask, 0xF);
  set_context_register(out, reg::kRbDepthcontrol, reg::kRbDepthcontrol_EarlyZEnable.place(1));
  set_context_register(out, reg::kPaSuScModeCntl, restore_mode_control());
  set_context_register(out, reg::kPaScAaMask, 0xFFFF);
  set_context_register(out, reg::kRbColorcontrol, clear_color_control());
  set_context_register(out, reg::kRbBlendControl, restore_blend_control());
  const uint32_t window[2] = {reg::kPaScWindowScissorTl_WindowOffsetDisable.place(1) | window_xy(0, 0), window_xy(t.w, t.h)};
  set_context_registers(out, reg::kPaScWindowScissorTl, ArrayView<const uint32_t>(window, 2));
  const uint32_t half_w = float_bits_of_ratio(t.w, 2), half_h = float_bits_of_ratio(t.h, 2);
  const uint32_t viewport[4] = {half_w, half_w, half_h | kSignBit, half_h};   // XSCALE, XOFFSET, YSCALE = -h / 2, YOFFSET
  set_context_registers(out, reg::kPaClVportXscale, ArrayView<const uint32_t>(viewport, 4));
  set_context_register(out, reg::kPaClVteCntl, vte_restore());
  set_context_register(out, reg::kPaClClipCntl, 0);
  const auto restore_one = [&](const GmemSurface& s, uint32_t gmem_base, const uint32_t (&tex)[kTextureConstantDwords]) {
    set_context_register(out, reg::kRbColorInfo, gmem_color_info(s, gmem_base, false));
    set_constant(out, ConstantSpace::Fetch, texture_constant_offset(0), ArrayView<const uint32_t>(tex, kTextureConstantDwords));
    if (chip.a22x()) {
      const uint32_t bounds[2] = {3, 0};   // VGT_MAX_VTX_INDX, VGT_MIN_VTX_INDX
      set_context_registers(out, reg::kVgtMaxVtxIndx, ArrayView<const uint32_t>(bounds, 2));
    }
    draw_rect(out, chip);
  };
  if (f.depth.present && f.depth.restore) restore_one(f.depth, f.plan.gmem.depth_base, depth_tex);
  if (f.color.restore) restore_one(f.color, 0, color_tex);
  set_context_register(out, reg::kPaClVteCntl, vte_normal());
}

void emit_tile_draw_setup(StreamWriter& out, const ChipInfo& chip, const GmemFrame& f, const Tile& t) {
  if (!gmem_frame_valid(f) || !tile_valid(f, t)) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  set_context_register(out, reg::kRbColorInfo, gmem_color_info(f.color, 0, true));
  // Signed 15-bit offsets: the tile origin moves to the GMEM origin (x, y < 8192, so -x fits).
  const uint32_t offset = reg::kPaScWindowOffset_X.place((0u - t.x) & 0x7FFFu) | reg::kPaScWindowOffset_Y.place((0u - t.y) & 0x7FFFu);
  set_context_register(out, reg::kPaScWindowOffset, offset);
  const uint32_t scissor = screen_xy(t.w, t.h);
  out.mem_write(f.helper_address + kHelperScissorOffset, ArrayView<const uint32_t>(&scissor, 1));
  set_context_register(out, reg::kRbCopyDestOffset, reg::kRbCopyDestOffset_X.place(t.x) | reg::kRbCopyDestOffset_Y.place(t.y));
  if (chip.a20x) {
    const uint32_t c64[4] = {float_bits_of_uint(t.x), float_bits_of_uint(t.y), kFloatZero, kFloatZero};
    set_constant(out, ConstantSpace::Alu, alu_constant_offset(kPsConstantBase, kTileOffsetConstant), ArrayView<const uint32_t>(c64, 4));
  }
}

void emit_gmem2mem(StreamWriter& out, const ChipInfo& chip, const GmemFrame& f, const InternalPrograms& programs) {
  if (!gmem_frame_valid(f) || !programs.built()) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  const bool depth = f.depth.present && f.depth.store;
  if (!depth && !f.color.store) return;
  emit_helper_vertices(out, f.helper_address);
  set_context_register(out, reg::kPaScWindowOffset, 0);
  set_context_register(out, reg::kVgtIndxOffset, 0);
  if (chip.a22x()) set_context_register(out, reg::kVgtVertexReuseBlockCntl, kReuseResolve);
  emit_program(out, programs.solid_vs, programs.solid_ps);
  set_context_register(out, reg::kPaScAaMask, 0xFFFF);
  set_context_register(out, reg::kRbDepthcontrol, reg::kRbDepthcontrol_EarlyZEnable.place(1));
  set_context_register(out, reg::kPaSuScModeCntl, restore_mode_control());
  const uint32_t window[2] = {window_xy(0, 0), window_xy(f.width, f.height)};
  set_context_registers(out, reg::kPaScWindowScissorTl, ArrayView<const uint32_t>(window, 2));
  set_context_register(out, reg::kPaClClipCntl, 0);
  const uint32_t half_w = float_bits_of_ratio(f.plan.bin_w, 2), half_h = float_bits_of_ratio(f.plan.bin_h, 2);
  const uint32_t viewport[4] = {half_w, half_w, half_h, half_h};
  set_context_registers(out, reg::kPaClVportXscale, ArrayView<const uint32_t>(viewport, 4));
  // Not in the document's list: the draws may leave the viewport transform off, which would move the rectangle.
  set_context_register(out, reg::kPaClVteCntl, vte_normal());
  const auto resolve_one = [&](const GmemSurface& s, uint32_t gmem_base) {
    set_context_register(out, reg::kRbModecontrol, reg::kRbModecontrol_EdramMode.place(em::kEdramCopy));
    set_context_register(out, reg::kRbColorInfo, gmem_color_info(s, gmem_base, false));
    const uint32_t copy[4] = {0, s.address, s.pitch_pixels / 32, resolve_dest_info(s)};   // RB_COPY_CONTROL, DEST_BASE, DEST_PITCH, DEST_INFO
    set_context_registers(out, reg::kRbCopyControl, ArrayView<const uint32_t>(copy, 4));
    if (chip.a22x()) {
      out.wait_for_idle();
      set_context_register(out, reg::kVgtMaxVtxIndx, 3);
    }
    draw_rect(out, chip);
    set_context_register(out, reg::kRbModecontrol, reg::kRbModecontrol_EdramMode.place(em::kColorDepth));
    if (chip.a22x()) set_context_register(out, reg::kVgtVertexReuseBlockCntl, kReuseDefault);
  };
  if (depth) resolve_one(f.depth, f.plan.gmem.depth_base);
  if (f.color.store) resolve_one(f.color, 0);
}

void emit_tile(StreamWriter& out, const ChipInfo& chip, const GmemFrame& f, const Tile& t, const TileStreams& s, const InternalPrograms& programs) {
  bool ok = gmem_frame_valid(f) && tile_valid(f, t) && programs.built();
  ok &= !frame_needs_restore(f) || ((s.texcoord_address & 3u) == 0 && s.texcoord_address <= 0xFFFFFFFFu - kHelperTexcoordsBytes);
  ok &= (s.draws_address & 3u) == 0 && (s.resolve_address & 3u) == 0;
  ok &= (s.draws_dwords == 0 || s.draws_address != 0) && (s.resolve_dwords == 0 || s.resolve_address != 0);
  ok &= s.bin_stream_address == 0 || (chip.a20x && (s.bin_stream_address & 3u) == 0);
  if (!ok) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  emit_tile_begin(out, f, t);
  emit_mem2gmem(out, chip, f, t, s.texcoord_address, programs);
  emit_tile_draw_setup(out, chip, f, t);
  if (s.bin_stream_address != 0) emit_bin_tile(out, t, s.bin_stream_address);
  if (s.draws_dwords != 0) out.indirect_buffer(s.draws_address, s.draws_dwords);
  if (s.resolve_dwords != 0) out.indirect_buffer(s.resolve_address, s.resolve_dwords);
}

void emit_sysmem_setup(StreamWriter& out, const ChipInfo& chip, const GmemSurface& c, uint32_t width, uint32_t height) {
  bool ok = c.present && !c.depth && c.address % kLevelAlignBytes == 0 && c.pitch_pixels >= 1 && c.pitch_pixels <= kMaxSurfacePitch;
  ok &= width >= 1 && height >= 1 && width <= c.pitch_pixels && height <= kMaxScissor;
  if (!ok) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  const uint32_t surface[2] = {reg::kRbSurfaceInfo_SurfacePitch.place(c.pitch_pixels),
                               reg::kRbColorInfo_Base.place(c.address >> 12) | reg::kRbColorInfo_Linear.place(1) | reg::kRbColorInfo_Swap.place(c.swap) |
                                   reg::kRbColorInfo_Format.place(c.colorx)};
  set_context_registers(out, reg::kRbSurfaceInfo, ArrayView<const uint32_t>(surface, 2));
  const uint32_t scissor[2] = {reg::kPaScScreenScissorTl_WindowOffsetDisable.place(1) | screen_xy(0, 0), screen_xy(width, height)};
  set_context_registers(out, reg::kPaScScreenScissorTl, ArrayView<const uint32_t>(scissor, 2));
  set_context_register(out, reg::kPaScWindowOffset, 0);
  set_context_register(out, reg::kVgtCurrentBinIdMin, 0);
  set_context_register(out, reg::kVgtCurrentBinIdMax, 0);
  if (chip.a20x) {
    const uint32_t c64[4] = {kFloatZero, kFloatZero, kFloatZero, kFloatZero};
    set_constant(out, ConstantSpace::Alu, alu_constant_offset(kPsConstantBase, kTileOffsetConstant), ArrayView<const uint32_t>(c64, 4));
  }
}

}  // namespace hardware::adreno_a2xx
