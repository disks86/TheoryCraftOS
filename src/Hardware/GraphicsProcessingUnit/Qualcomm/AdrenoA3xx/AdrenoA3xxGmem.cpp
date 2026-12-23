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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxGmem.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRaster.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxTexture.hpp"
#include "Utility/ByteStream.hpp"
#include <initializer_list>

namespace hardware::adreno_a3xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;
namespace sf = emulation::softfloat;
namespace pe = pkt_enums;

namespace {

constexpr uint32_t kInvalidateAll = 0x7fff;
constexpr uint32_t kUcheInvalidateAll = 0x90000000;   // OPCODE INVALIDATE | ENTIRE_CACHE (9.4)
constexpr uint32_t kStencilTop = 0xffu << 24;         // RB_STENCILREFMASK bits 31:24 (required, 11.7)
constexpr uint32_t kFsPreserveRange = 0x00200020;     // HLSQ_CONST_FSPRESV_RANGE_REG of the A320 workaround (16)
constexpr uint32_t kFloatMinusOne = 0xbf800000, kFloatHalf = 0x3f000000;
constexpr uint32_t kNoBuffer = 0xffffffff;

void write_regs(StreamWriter& out, uint32_t reg, std::initializer_list<uint32_t> values) {
  out.write_registers(reg, ArrayView<const uint32_t>(values.begin(), values.size()));
}

bool check(StreamWriter& out, bool condition) {
  if (!condition) [[unlikely]] out.reject(WriterError::BadArgument);
  return condition;
}

// --- float bit patterns (no FP registers in the AArch64 kernel) ---
uint32_t f_from(uint32_t value) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_int(sf::Format::F32, value, env));
}
uint32_t f_div(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::div(sf::Format::F32, a, b, env));
}
uint32_t f_half_of(uint32_t value) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, f_from(value), kFloatHalf, env));
}

// The viewport mapping clip space onto a w x h window (XOFFSET = w / 2 - 0.5 is applied by emit_viewport).
Viewport window_viewport(uint32_t w, uint32_t h) {
  Viewport v;
  v.scale[0] = f_half_of(w);
  v.scale[1] = static_cast<uint32_t>(sf::negate(sf::Format::F32, f_half_of(h)));
  v.scale[2] = kFloatOne;
  v.translate[0] = f_half_of(w);
  v.translate[1] = f_half_of(h);
  v.translate[2] = 0;
  return v;
}

uint32_t scissor_tl(uint32_t x, uint32_t y) { return reg::kGrasScWindowScissorTl_X.place(x) | reg::kGrasScWindowScissorTl_Y.place(y); }
uint32_t scissor_br(uint32_t x, uint32_t y) { return reg::kGrasScWindowScissorBr_X.place(x) | reg::kGrasScWindowScissorBr_Y.place(y); }

uint32_t mode_control(uint32_t render_mode, uint32_t mrt_count, bool bypass = false) {
  return reg::kRbModeControl_RenderMode.place(render_mode) | reg::kRbModeControl_MarbCacheSplitMode.place(1) |
         reg::kRbModeControl_Mrt.place(mrt_count ? mrt_count - 1 : 0) | reg::kRbModeControl_GmemBypass.place(bypass);
}

uint32_t bin_width_bits(uint32_t bin_width) { return reg::kRbRenderControl_BinWidth.place(bin_width >> reg::kRbRenderControl_BinWidthShift); }

// GMEM bytes per pixel of each kind of buffer.
uint32_t colour_cpp(Format f) {
  const fmt::FormatRow* r = format_row(f);
  return r ? r->bytes : 0;
}

bool aligned_surface(const GmemSurface& s, uint32_t width, uint32_t cpp) {
  return s.address != 0 && (s.address & (kCopyAlignment - 1)) == 0 && s.pitch != 0 && (s.pitch & (kCopyAlignment - 1)) == 0 &&
         uint64_t{width} * cpp <= s.pitch && uint64_t{s.address} + uint64_t{s.pitch} * 1 <= (uint64_t{1} << 32);
}

bool packed_stencil(Format depth) {
  const fmt::FormatRow* r = format_row(depth);
  return r && r->stencil && separate_stencil_cpp(depth) == 0;
}

bool any_load(const GmemFramebuffer& fb, const GmemLoadStore& ops) {
  bool load = (ops.load_depth && fb.depth.bound()) || (ops.load_stencil && fb.stencil.bound());
  for (uint32_t n = 0; n < fb.colour_count; ++n) load |= ops.load_colour[n] && fb.colour[n].bound();
  return load;
}
bool any_store(const GmemFramebuffer& fb, const GmemLoadStore& ops) {
  bool store = (ops.store_depth && fb.depth.bound()) || (ops.store_stencil && fb.stencil.bound());
  for (uint32_t n = 0; n < fb.colour_count; ++n) store |= ops.store_colour[n] && fb.colour[n].bound();
  return store;
}
bool depth_needs_shader(const GmemFramebuffer& fb) { return fb.depth.bound() && restore_view(fb.depth.format) == Format::Count; }

// The two programs of the blits, linked for the buffer they write.
ProgramError link_solid(const GmemShaders& s, ProgramState* out) {
  if (!s.solid_vs || !s.solid_fs) [[unlikely]] return ProgramError::BadShader;
  ProgramOptions o;
  o.targets[0].format = Format::R8g8b8a8Unorm;   // the colour pipe is disabled in both uses
  o.target_count = 1;
  return link_program(*s.solid_vs, *s.solid_fs, o, out);
}
ProgramError link_blit(const GmemShaders& s, Format view, ProgramState* out) {
  if (!s.blit_vs || !s.blit_fs) [[unlikely]] return ProgramError::BadShader;
  ProgramOptions o;
  o.targets[0].format = view;
  o.target_count = 1;
  return link_program(*s.blit_vs, *s.blit_fs, o, out);
}
ProgramError link_depth_blit(const GmemShaders& s, ProgramState* out) {
  if (!s.blit_vs || !s.depth_fs) [[unlikely]] return ProgramError::BadShader;
  return link_program(*s.blit_vs, *s.depth_fs, ProgramOptions(), out);
}

// The texture of a restore: one level, one layer of the surface, seen through `view`.
TextureError restore_texture(const GmemFramebuffer& fb, const GmemSurface& surface, Format view, uint32_t (&descriptor)[kDescriptorDwords],
                             uint32_t (&mips)[kMipAddressesPerTexture]) {
  const fmt::FormatRow* row = format_row(view);
  if (!row || row->block != 1 || row->bytes == 0 || (row->bytes & (row->bytes - 1)) != 0) [[unlikely]] return TextureError::BadFormat;
  const uint64_t size0 = uint64_t{surface.pitch} * fb.height;
  if (size0 > 0xffffffffull || uint64_t{fb.width} * row->bytes > surface.pitch) [[unlikely]] return TextureError::TooLarge;
  SurfaceLayout layout;
  LevelLayout& level = layout.levels[0];
  level.pitch = surface.pitch;
  level.size0 = static_cast<uint32_t>(size0);
  level.width = fb.width;
  level.height = fb.height;
  level.depth = 1;
  level.height_blocks = fb.height;
  level.layer_count = 1;
  layout.level_count = 1;
  layout.total_bytes = size0;
  layout.pitch_align = static_cast<uint32_t>(31 - __builtin_clz(32u * row->bytes)) - 4;
  TextureView v;
  v.format = view;
  v.type = SurfaceType::Tex2D;
  v.layout = &layout;
  v.width = fb.width;
  v.height = fb.height;
  v.address = surface.address;
  v.tiled = surface.tiled;
  return encode_texture(v, 0, descriptor, mips);
}

// A RECTLIST of two auto-indexed vertices that ignores the visibility stream, with the patch-level-0 dummy draw before it (16).
void rect_draw(StreamWriter& out, const ChipConfig& chip) {
  if (chip.p0()) {
    emit_dummy_draw(out, true);
    out.write_register(reg::kHlsqConstVspresvRangeReg, 0);
  }
  const uint32_t initiator = pkt::kDrawIndx_1_PrimType.place(pe::pc_di_primtype::kDiPtRectlist) |
                             pkt::kDrawIndx_1_SourceSelect.place(pe::pc_di_src_sel::kDiSrcSelAutoIndex) |
                             pkt::kDrawIndx_1_VisCull.place(pe::pc_di_vis_cull_mode::kIgnoreVisibility) |
                             pkt::kDrawIndx_1_PreDrawInitiatorEnable.place(1);
  out.packet(pkt::kOpDrawIndx, {0, initiator, 2});
}

VertexAttribute float_attribute(uint32_t address, uint32_t components, uint8_t regid) {
  VertexAttribute a;
  a.address = address;
  a.stride = 4 * components;
  a.element_bytes = 4 * components;
  a.format = components == 3 ? enums::a3xx_vtx_fmt::kVfmt323232Float : enums::a3xx_vtx_fmt::kVfmt3232Float;
  a.swap = 0;
  // All four components: the blit shaders read a vec4, and CONSTFILL supplies the ones the format lacks (0, 0, 1 for w; the status file
  // records this reading of CONSTFILL, which the document does not spell out).
  a.write_mask = 0xf;
  a.regid = regid;
  return a;
}

// The program of a blit with no private memory, and its vertex fetch.
void emit_blit_program(StreamWriter& out, const ProgramState& program, ArrayView<const VertexAttribute> attributes) {
  emit_program(out, program, false);
  emit_private_memory(out, ShaderStage::Vertex, PrivateMemoryPlan(), 0);
  emit_private_memory(out, ShaderStage::Fragment, PrivateMemoryPlan(), 0);
  VertexInputs inputs;
  inputs.attributes = attributes;
  emit_vertex_fetch(out, inputs);
}

// RB_COPY_CONTROL, RB_COPY_DEST_BASE / PITCH / INFO for one buffer, then the copy draw.
void emit_copy(StreamWriter& out, const ChipConfig& chip, const GmemSurface& dest, uint32_t mode, uint32_t gmem_offset, bool depth32) {
  const fmt::FormatRow* row = format_row(dest.format);
  const uint32_t control = reg::kRbCopyControl_MsaaResolve.place(enums::a3xx_msaa_samples::kMsaaOne) | reg::kRbCopyControl_Mode.place(mode) |
                           reg::kRbCopyControl_GmemBase.place(gmem_offset >> reg::kRbCopyControl_GmemBaseShift) |
                           reg::kRbCopyControl_Depth32Resolve.place(depth32);
  const uint32_t info = reg::kRbCopyDestInfo_Tile.place(dest.tiled ? enums::a3xx_tile_mode::kTile4x4 : enums::a3xx_tile_mode::kLinear) |
                        reg::kRbCopyDestInfo_Format.place(row->color) | reg::kRbCopyDestInfo_ComponentEnable.place(0xf) |
                        reg::kRbCopyDestInfo_Endian.place(enums::adreno_rb_surface_endian::kEndianNone) |
                        reg::kRbCopyDestInfo_Swap.place(render_swap(dest.format, dest.tiled));
  write_regs(out, reg::kRbCopyControl, {control, reg::kRbCopyDestBase_Base.place(dest.address >> reg::kRbCopyDestBase_BaseShift),
                                        reg::kRbCopyDestPitch_Pitch.place(dest.pitch >> reg::kRbCopyDestPitch_PitchShift), info});
  rect_draw(out, chip);
}

uint32_t mrt_buf_info(Format f, uint32_t pitch_bytes, uint32_t tile_mode, bool tiled_swap) {
  const fmt::FormatRow* row = format_row(f);
  return reg::kRbMrtBufInfo_ColorFormat.place(row->color) | reg::kRbMrtBufInfo_ColorTileMode.place(tile_mode) |
         reg::kRbMrtBufInfo_ColorBufPitch.place(pitch_bytes >> reg::kRbMrtBufInfo_ColorBufPitchShift) |
         reg::kRbMrtBufInfo_ColorSwap.place(render_swap(f, tiled_swap)) | reg::kRbMrtBufInfo_ColorSrgb.place(is_srgb(f));
}

}  // namespace

const char* gmem_error_name(GmemError error) {
  switch (error) {
    case GmemError::None: return "none";
    case GmemError::BadArgument: return "bad argument";
    case GmemError::BadFramebuffer: return "bad framebuffer";
    case GmemError::DoesNotFit: return "does not fit GMEM";
    case GmemError::BadProgram: return "blit program does not link";
    case GmemError::BadTexture: return "restore source cannot be sampled";
  }
  return "unknown";
}

bool fill_blit_vertices(ByteView memory) {
  if (memory.size() < kBlitVertexBytes) [[unlikely]] return false;
  const uint32_t words[kBlitVertexBytes / 4] = {kFloatMinusOne, kFloatOne, 0, kFloatOne, kFloatMinusOne, 0, kFloatMinusOne, kFloatMinusOne, 0,
                                                0, 0, 0, 0};
  ByteWriter w(memory.first(kBlitVertexBytes));
  for (const uint32_t v : words) w.le32(v);
  return w.ok();
}

// --- plan ---

GmemError check_framebuffer(const GmemFramebuffer& fb) {
  if (fb.width == 0 || fb.height == 0 || fb.width > kMaxDimension || fb.height > kMaxDimension || fb.colour_count > kMaxColourTargets)
      [[unlikely]]
    return GmemError::BadFramebuffer;
  bool any = false;
  for (uint32_t n = 0; n < kMaxColourTargets; ++n) {
    const GmemSurface& c = fb.colour[n];
    if (!c.bound()) continue;
    if (n >= fb.colour_count || !render_format_supported(c.format)) [[unlikely]] return GmemError::BadFramebuffer;
    if (!aligned_surface(c, fb.width, colour_cpp(c.format))) [[unlikely]] return GmemError::BadArgument;
    any = true;
  }
  if (fb.depth.bound()) {
    if (!depth_format_supported(fb.depth.format)) [[unlikely]] return GmemError::BadFramebuffer;
    if (!aligned_surface(fb.depth, fb.width, depth_gmem_cpp(fb.depth.format))) [[unlikely]] return GmemError::BadArgument;
    any = true;
  }
  const bool needs_stencil_plane = fb.depth.bound() && separate_stencil_cpp(fb.depth.format) != 0;
  if (fb.stencil.bound()) {
    if (fb.stencil.format != Format::S8Uint || (fb.depth.bound() && packed_stencil(fb.depth.format))) [[unlikely]] return GmemError::BadFramebuffer;
    if (!aligned_surface(fb.stencil, fb.width, 1)) [[unlikely]] return GmemError::BadArgument;
    any = true;
  } else if (needs_stencil_plane) [[unlikely]] {
    return GmemError::BadFramebuffer;   // Z32_FLOAT_S8X24_UINT without its S8 plane
  }
  if (!any) [[unlikely]] return GmemError::BadFramebuffer;
  return GmemError::None;
}

GmemError plan_gmem(const GmemFramebuffer& fb, uint32_t gmem_bytes, bool allow_binning, GmemPlan* out) {
  const GmemError e = check_framebuffer(fb);
  if (e != GmemError::None) [[unlikely]] return e;
  BinRequest request;
  request.width = fb.width;
  request.height = fb.height;
  request.gmem_bytes = gmem_bytes;
  for (uint32_t n = 0; n < fb.colour_count; ++n) request.colour_cpp[n] = fb.colour[n].bound() ? colour_cpp(fb.colour[n].format) : 0;
  request.depth_cpp = fb.depth.bound() ? depth_gmem_cpp(fb.depth.format) : 0;
  request.stencil_cpp = fb.stencil.bound() ? 1 : 0;
  GmemPlan plan;
  const BinError b = compute_bins(request, &plan.layout);
  if (b == BinError::DoesNotFit) [[unlikely]] return GmemError::DoesNotFit;
  if (b != BinError::None) [[unlikely]] return GmemError::BadFramebuffer;
  // Without a pipe assignment (more bins than 8 pipes of 15 x 15 cover) every draw is replayed for every bin.
  plan.binning = allow_binning && assign_pipes(plan.layout, &plan.pipes) && hardware_binning_possible(plan.layout, plan.pipes);
  if (!plan.binning) plan.pipes = PipePlan();
  plan.mrt_count = fb.colour_count ? fb.colour_count : 1;
  *out = plan;
  return GmemError::None;
}

GmemError check_batch(const ChipConfig& chip, const GmemBatch& batch) {
  if (!chip.valid() || !batch.plan || !batch.fb || !batch.shaders) [[unlikely]] return GmemError::BadArgument;
  const GmemPlan& plan = *batch.plan;
  const GmemFramebuffer& fb = *batch.fb;
  const GmemShaders& s = *batch.shaders;
  const GmemError e = check_framebuffer(fb);
  if (e != GmemError::None) [[unlikely]] return e;
  const BinLayout& l = plan.layout;
  if (l.bin_width == 0 || l.bin_height == 0 || l.bin_width > kMaxBinSize || l.bin_height > kMaxBinSize || l.columns == 0 || l.rows == 0 ||
      uint64_t{l.x} + l.width < fb.width || uint64_t{l.y} + l.height < fb.height || plan.mrt_count == 0 || plan.mrt_count > kMaxColourTargets)
      [[unlikely]]
    return GmemError::BadArgument;
  // Every bound buffer has its place in GMEM.
  for (uint32_t n = 0; n < fb.colour_count; ++n)
    if (fb.colour[n].bound() && l.colour_base[n] == kNoBuffer) [[unlikely]] return GmemError::BadArgument;
  if ((fb.depth.bound() && l.depth_base == kNoBuffer) || (fb.stencil.bound() && l.stencil_base == kNoBuffer)) [[unlikely]] return GmemError::BadArgument;
  if (batch.streams.rendering == 0 || batch.streams.rendering_dwords == 0) [[unlikely]] return GmemError::BadArgument;
  if (plan.binning) {
    const GmemVisibility& v = batch.visibility;
    if (batch.streams.binning == 0 || batch.streams.binning_dwords == 0 || v.size_address == 0 || (v.size_address & 3) != 0 ||
        v.pipe_data.size() < plan.pipes.pipe_count || v.pipe_data_bytes <= 32 || plan.pipes.pipe_count == 0) [[unlikely]]
      return GmemError::BadArgument;
  }
  const bool loads = any_load(fb, batch.ops), stores = any_store(fb, batch.ops), workaround = chip.a320() && plan.binning;
  if ((loads || stores || workaround) && (s.vertices == 0 || (s.vertices & 3) != 0)) [[unlikely]] return GmemError::BadArgument;
  if (workaround && (s.scratch == 0 || (s.scratch & (kCopyAlignment - 1)) != 0)) [[unlikely]] return GmemError::BadArgument;
  ProgramState p;
  if ((stores || workaround) && link_solid(s, &p) != ProgramError::None) [[unlikely]] return GmemError::BadProgram;
  // The restores: each loaded buffer's program and texture.
  uint32_t d[kDescriptorDwords], m[kMipAddressesPerTexture];
  for (uint32_t n = 0; n < fb.colour_count; ++n) {
    if (!batch.ops.load_colour[n] || !fb.colour[n].bound()) continue;
    if (link_blit(s, fb.colour[n].format, &p) != ProgramError::None) [[unlikely]] return GmemError::BadProgram;
    if (restore_texture(fb, fb.colour[n], fb.colour[n].format, d, m) != TextureError::None) [[unlikely]] return GmemError::BadTexture;
  }
  if (batch.ops.load_depth && fb.depth.bound()) {
    const Format view = depth_needs_shader(fb) ? Format::Z32Float : restore_view(fb.depth.format);
    const ProgramError pe2 = depth_needs_shader(fb) ? link_depth_blit(s, &p) : link_blit(s, view, &p);
    if (pe2 != ProgramError::None) [[unlikely]] return GmemError::BadProgram;
    if (restore_texture(fb, fb.depth, view, d, m) != TextureError::None) [[unlikely]] return GmemError::BadTexture;
  }
  if (batch.ops.load_stencil && fb.stencil.bound()) {
    if (link_blit(s, restore_view(Format::S8Uint), &p) != ProgramError::None) [[unlikely]] return GmemError::BadProgram;
    if (restore_texture(fb, fb.stencil, restore_view(Format::S8Uint), d, m) != TextureError::None) [[unlikely]] return GmemError::BadTexture;
  }
  return GmemError::None;
}

// --- 16: A320 ---

void emit_a320_binning_workaround(StreamWriter& out, const ChipConfig& chip, const GmemPlan& plan, const GmemShaders& shaders) {
  ProgramState solid;
  if (!check(out, chip.valid() && shaders.scratch != 0 && (shaders.scratch & (kCopyAlignment - 1)) == 0 && shaders.vertices != 0 &&
                      link_solid(shaders, &solid) == ProgramError::None)) [[unlikely]]
    return;
  out.write_register(reg::kRbModeControl, reg::kRbModeControl_RenderMode.place(enums::a3xx_render_mode::kRbResolvePass) |
                                              reg::kRbModeControl_MarbCacheSplitMode.place(1));
  out.write_register(reg::kRbRenderControl, bin_width_bits(32) | reg::kRbRenderControl_DisableColorPipe.place(1) |
                                                reg::kRbRenderControl_AlphaTestFunc.place(enums::adreno_compare_func::kFuncNever));
  const uint32_t dest_info = reg::kRbCopyDestInfo_Tile.place(enums::a3xx_tile_mode::kLinear) |
                             reg::kRbCopyDestInfo_Format.place(enums::a3xx_color_fmt::kRbR8g8b8a8Unorm) |
                             reg::kRbCopyDestInfo_ComponentEnable.place(0xf) |
                             reg::kRbCopyDestInfo_Endian.place(enums::adreno_rb_surface_endian::kEndianNone) |
                             reg::kRbCopyDestInfo_Swap.place(enums::a3xx_color_swap::kWzyx);
  write_regs(out, reg::kRbCopyControl, {reg::kRbCopyControl_Mode.place(0) | reg::kRbCopyControl_GmemBase.place(0),
                                        reg::kRbCopyDestBase_Base.place(shaders.scratch >> reg::kRbCopyDestBase_BaseShift),
                                        reg::kRbCopyDestPitch_Pitch.place(kA320ScratchPitch >> reg::kRbCopyDestPitch_PitchShift), dest_info});
  out.write_register(reg::kGrasScControl, reg::kGrasScControl_RenderMode.place(enums::a3xx_render_mode::kRbResolvePass) |
                                              reg::kGrasScControl_MsaaSamples.place(enums::a3xx_msaa_samples::kMsaaOne) |
                                              reg::kGrasScControl_RasterMode.place(1));
  const VertexAttribute position = float_attribute(shaders.vertices, 3, shaders.solid_position_regid);
  emit_blit_program(out, solid, ArrayView<const VertexAttribute>(&position, 1));
  write_regs(out, reg::kHlsqControl0Reg,
             {reg::kHlsqControl0Reg_Fsthreadsize.place(enums::a3xx_threadsize::kFourQuads) | reg::kHlsqControl0Reg_Fssuperthreadenable.place(1) |
                  reg::kHlsqControl0Reg_Reserved2.place(1) | reg::kHlsqControl0Reg_Spconstfullupdate.place(1),
              reg::kHlsqControl1Reg_Vsthreadsize.place(enums::a3xx_threadsize::kTwoQuads) | reg::kHlsqControl1Reg_Vssuperthreadenable.place(1),
              reg::kHlsqControl2Reg_Primallocthreshold.place(31), 0});
  out.write_register(reg::kHlsqConstFspresvRangeReg, kFsPreserveRange);
  out.write_register(reg::kRbMsaaControl, reg::kRbMsaaControl_Disable.place(1) | reg::kRbMsaaControl_Samples.place(enums::a3xx_msaa_samples::kMsaaOne) |
                                              reg::kRbMsaaControl_SampleMask.place(0xffff));
  out.write_register(reg::kRbDepthControl, reg::kRbDepthControl_Zfunc.place(enums::adreno_compare_func::kFuncNever));
  out.write_register(reg::kRbStencilControl, reg::kRbStencilControl_Func.place(enums::adreno_compare_func::kFuncNever) |
                                                 reg::kRbStencilControl_FuncBf.place(enums::adreno_compare_func::kFuncNever));
  write_regs(out, reg::kGrasScWindowScissorTl, {scissor_tl(0, 1), scissor_br(0, 1)});
  emit_screen_scissor(out, Rect{0, 0, 31, 0});
  // The identity viewport (offsets 0, scales 1): written directly, emit_viewport would subtract 0.5 from the offsets.
  out.wait_for_idle();
  write_regs(out, reg::kGrasClVportXoffset, {0, kFloatOne, 0, kFloatOne, 0, kFloatOne});
  out.write_register(reg::kGrasClClipCntl, reg::kGrasClClipCntl_ClipDisable.place(1) | reg::kGrasClClipCntl_ZfarClipDisable.place(1) |
                                               reg::kGrasClClipCntl_VpClipCodeIgnore.place(1) | reg::kGrasClClipCntl_VpXformDisable.place(1) |
                                               reg::kGrasClClipCntl_PerspDivisionDisable.place(1));
  out.write_register(reg::kGrasClGbClipAdj, 0);
  // CP_DRAW_INDX_2: RECTLIST, immediate 32-bit indices 2 and 1.
  const uint32_t initiator = pkt::kDrawIndx2_1_PrimType.place(pe::pc_di_primtype::kDiPtRectlist) |
                             pkt::kDrawIndx2_1_SourceSelect.place(pe::pc_di_src_sel::kDiSrcSelImmediate) |
                             pkt::kDrawIndx2_1_VisCull.place(pe::pc_di_vis_cull_mode::kIgnoreVisibility) |
                             pkt::kDrawIndx2_1_IndexSize.place(pe::pc_di_index_size::kIndexSize32Bit) |
                             pkt::kDrawIndx2_1_PreDrawInitiatorEnable.place(1);
  out.packet(pkt::kOpDrawIndx2, {0, initiator, 2, 2, 1});
  out.write_register(reg::kHlsqControl0Reg, reg::kHlsqControl0Reg_Fsthreadsize.place(enums::a3xx_threadsize::kTwoQuads));
  out.write_register(reg::kVfdPerfcounter0Select, 0);
  out.wait_for_idle();
  out.write_register(reg::kVscBinSize, reg::kVscBinSize_Width.place(plan.layout.bin_width >> reg::kVscBinSize_WidthShift) |
                                           reg::kVscBinSize_Height.place(plan.layout.bin_height >> reg::kVscBinSize_HeightShift));
  out.write_register(reg::kGrasScControl, reg::kGrasScControl_RenderMode.place(enums::a3xx_render_mode::kRbRenderingPass));
  out.write_register(reg::kGrasClClipCntl, 0);
}

// --- binning pass ---

void emit_binning_pass(StreamWriter& out, const ChipConfig& chip, const GmemBatch& batch) {
  if (!check(out, chip.valid() && batch.plan && batch.fb && batch.shaders && batch.plan->binning && batch.streams.binning != 0 &&
                      batch.streams.binning_dwords != 0)) [[unlikely]]
    return;
  const GmemPlan& plan = *batch.plan;
  const BinLayout& l = plan.layout;
  const uint32_t bin_width = bin_width_bits(l.bin_width);
  // 1.
  if (chip.a320()) {
    emit_a320_binning_workaround(out, chip, plan, *batch.shaders);
    out.wait_for_idle();
    out.invalidate_state(kInvalidateAll);
  }
  // 2-9.
  out.write_register(reg::kVscBinControl, reg::kVscBinControl_BinningEnable.place(1));
  out.write_register(reg::kGrasScControl, reg::kGrasScControl_RenderMode.place(enums::a3xx_render_mode::kRbTilingPass) |
                                              reg::kGrasScControl_MsaaSamples.place(enums::a3xx_msaa_samples::kMsaaOne));
  out.write_register(reg::kRbFrameBufferDimension, reg::kRbFrameBufferDimension_Width.place(batch.fb->width) |
                                                       reg::kRbFrameBufferDimension_Height.place(batch.fb->height));
  out.write_register(reg::kRbRenderControl, reg::kRbRenderControl_AlphaTestFunc.place(enums::adreno_compare_func::kFuncNever) |
                                                reg::kRbRenderControl_DisableColorPipe.place(1) | bin_width);
  out.write_register(reg::kRbWindowOffset, reg::kRbWindowOffset_X.place(l.x) | reg::kRbWindowOffset_Y.place(l.y));
  out.write_register(reg::kRbLrzVscControl, reg::kRbLrzVscControl_BinningEnable.place(1));
  emit_screen_scissor(out, Rect{l.x, l.y, l.x + l.width - 1, l.y + l.height - 1});
  out.write_register(reg::kRbModeControl, mode_control(enums::a3xx_render_mode::kRbTilingPass, 1));
  for (uint32_t n = 0; n < kMaxColourTargets; ++n)
    out.write_register(reg::kRbMrtControl.at(n), reg::kRbMrtControl_RopCode.place(enums::a3xx_rop_code::kRopClear) |
                                                     reg::kRbMrtControl_DitherMode.place(0) | reg::kRbMrtControl_ComponentEnable.place(0));
  out.write_register(reg::kPcVstreamControl, reg::kPcVstreamControl_Size.place(1) | reg::kPcVstreamControl_N.place(0));
  // 10.
  out.indirect_buffer(batch.streams.binning, batch.streams.binning_dwords);
  // 11.
  out.wait_for_idle();
  out.write_register(reg::kVscBinControl, 0);
  out.write_register(reg::kSpSpCtrlReg, reg::kSpSpCtrlReg_Resolve.place(1) | reg::kSpSpCtrlReg_Constmode.place(1) | reg::kSpSpCtrlReg_Sleepmode.place(1));
  out.write_register(reg::kRbLrzVscControl, 0);
  out.write_register(reg::kGrasScControl, reg::kGrasScControl_RenderMode.place(enums::a3xx_render_mode::kRbRenderingPass));
  out.write_register(reg::kRbModeControl, mode_control(enums::a3xx_render_mode::kRbRenderingPass, plan.mrt_count));
  out.write_register(reg::kRbRenderControl, reg::kRbRenderControl_EnableGmem.place(1) |
                                                reg::kRbRenderControl_AlphaTestFunc.place(enums::adreno_compare_func::kFuncNever) | bin_width);
  // 12.
  out.event_write(pkt::kEventCacheFlush);
  out.wait_for_idle();
  if (chip.a320()) emit_dummy_draw(out, false);
  out.nop(4);
  out.wait_for_idle();
  if (chip.a320()) emit_a320_binning_workaround(out, chip, plan, *batch.shaders);
}

// --- per bin ---

void emit_bin_depth_stencil(StreamWriter& out, const GmemPlan& plan, const GmemFramebuffer& fb) {
  const BinLayout& l = plan.layout;
  uint32_t depth_info = 0, depth_pitch = 0, stencil_info = 0, stencil_pitch = 0;
  if (fb.depth.bound()) {
    depth_info = reg::kRbDepthInfo_DepthBase.place(l.depth_base >> reg::kRbDepthInfo_DepthBaseShift) |
                 reg::kRbDepthInfo_DepthFormat.place(depth_format(fb.depth.format));
    depth_pitch = (l.bin_width * depth_gmem_cpp(fb.depth.format)) >> 3;
  }
  if (fb.stencil.bound()) {
    stencil_info = reg::kRbStencilInfo_StencilBase.place(l.stencil_base >> reg::kRbStencilInfo_StencilBaseShift);
    stencil_pitch = l.bin_width >> 3;
  }
  write_regs(out, reg::kRbDepthInfo, {depth_info, depth_pitch});
  write_regs(out, reg::kRbStencilInfo, {stencil_info, stencil_pitch});
}

void emit_bin_colour_targets(StreamWriter& out, const GmemPlan& plan, const GmemFramebuffer& fb) {
  const BinLayout& l = plan.layout;
  uint32_t image[kMaxColourTargets] = {};
  for (uint32_t n = 0; n < kMaxColourTargets; ++n) {
    uint32_t info = 0, base = 0;
    const GmemSurface& c = fb.colour[n];
    if (n < fb.colour_count && c.bound()) {
      info = mrt_buf_info(c.format, l.bin_width * colour_cpp(c.format), enums::a3xx_tile_mode::kTile32x32, true);
      base = reg::kRbMrtBufBase_ColorBufBase.place(l.colour_base[n] >> reg::kRbMrtBufBase_ColorBufBaseShift);
      image[n] = reg::kSpFsImageOutput_Mrtformat.place(fs_output_format(c.format));
    }
    write_regs(out, reg::kRbMrtBufInfo.at(n), {info, base});
  }
  out.write_registers(reg::kSpFsImageOutput.at(0), ArrayView<const uint32_t>(image, kMaxColourTargets));
}

void emit_restore(StreamWriter& out, const ChipConfig& chip, const GmemBatch& batch, uint32_t column, uint32_t row) {
  if (!check(out, chip.valid() && batch.plan && batch.fb && batch.shaders)) [[unlikely]] return;
  const GmemFramebuffer& fb = *batch.fb;
  const GmemShaders& s = *batch.shaders;
  const BinLayout& l = batch.plan->layout;
  if (!any_load(fb, batch.ops)) return;
  if (!check(out, column < l.columns && row < l.rows && s.vertices != 0)) [[unlikely]] return;
  const BinRect r = bin_rect(l, column, row);
  const uint32_t w = r.width(), h = r.height();
  // The bin's texture coordinates, then UCHE flushed and invalidated so that the vertex fetch reads them.
  const uint32_t fw = f_from(fb.width), fh = f_from(fb.height);
  const uint32_t texcoords[4] = {f_div(f_from(r.x1), fw), f_div(f_from(r.y1), fh), f_div(f_from(r.x1 + w), fw), f_div(f_from(r.y1 + h), fh)};
  out.mem_write(s.vertices + kBlitTexcoordOffset, ArrayView<const uint32_t>(texcoords, 4));
  out.event_write(pkt::kEventCacheFlush);
  out.wait_for_idle();
  write_regs(out, reg::kUcheCacheInvalidate0Reg, {0, kUcheInvalidateAll});
  // The state every restore draw shares.
  out.write_register(reg::kRbModeControl, mode_control(enums::a3xx_render_mode::kRbRenderingPass, 1));
  out.write_register(reg::kRbRenderControl, reg::kRbRenderControl_AlphaTestFunc.place(enums::adreno_compare_func::kFuncAlways) | bin_width_bits(l.bin_width));
  out.write_register(reg::kRbDepthControl, reg::kRbDepthControl_Zfunc.place(enums::adreno_compare_func::kFuncLess));
  write_regs(out, reg::kRbDepthInfo, {0, 0});
  out.write_register(reg::kRbStencilControl, reg::kRbStencilControl_Func.place(enums::adreno_compare_func::kFuncAlways) |
                                                 reg::kRbStencilControl_FuncBf.place(enums::adreno_compare_func::kFuncAlways));
  out.write_register(reg::kGrasSuModeControl, 0);
  out.write_register(reg::kGrasClClipCntl, reg::kGrasClClipCntl_IjPerspCenter.place(1));
  emit_viewport(out, window_viewport(w, h));
  out.write_register(reg::kRbWindowOffset, 0);
  write_regs(out, reg::kGrasScWindowScissorTl, {scissor_tl(0, 0), scissor_br(w - 1, h - 1)});
  emit_screen_scissor(out, Rect{0, 0, w - 1, h - 1});
  out.write_register(reg::kGrasScControl, reg::kGrasScControl_RenderMode.place(enums::a3xx_render_mode::kRbRenderingPass) |
                                              reg::kGrasScControl_MsaaSamples.place(enums::a3xx_msaa_samples::kMsaaOne) |
                                              reg::kGrasScControl_RasterMode.place(1));
  write_regs(out, reg::kVfdIndexMin, {0, 2, 0, 0});
  SamplerDesc nearest;
  nearest.wrap_s = nearest.wrap_t = nearest.wrap_r = Wrap::ClampToEdge;
  uint32_t sampler[kSamplerDwords];
  if (!check(out, encode_sampler(nearest, true, sampler) == TextureError::None)) [[unlikely]] return;
  const VertexAttribute attributes[2] = {float_attribute(s.vertices, 3, s.blit_position_regid),
                                         float_attribute(s.vertices + kBlitTexcoordOffset, 2, s.blit_texcoord_regid)};

  // One colour-path restore: sample `surface` through `view` and write it as colour at `gmem_offset`.
  auto colour_restore = [&](const GmemSurface& surface, Format view, uint32_t gmem_offset) {
    ProgramState program;
    uint32_t descriptor[kDescriptorDwords], mips[kMipAddressesPerTexture];
    if (!check(out, link_blit(s, view, &program) == ProgramError::None && restore_texture(fb, surface, view, descriptor, mips) == TextureError::None))
        [[unlikely]]
      return;
    emit_blit_program(out, program, ArrayView<const VertexAttribute>(attributes, 2));
    out.write_register(reg::kPcPrimVtxCntl, reg::kPcPrimVtxCntl_StrideInVpc.place(program.stride_in_vpc));
    const uint32_t control = reg::kRbMrtControl_RopCode.place(enums::a3xx_rop_code::kRopCopy) | reg::kRbMrtControl_ComponentEnable.place(0xf);
    const uint32_t blend = reg::kRbMrtBlendControl_RgbSrcFactor.place(enums::adreno_rb_blend_factor::kFactorOne) |
                           reg::kRbMrtBlendControl_RgbDestFactor.place(enums::adreno_rb_blend_factor::kFactorZero) |
                           reg::kRbMrtBlendControl_RgbBlendOpcode.place(enums::a3xx_rb_blend_opcode::kBlendDstPlusSrc) |
                           reg::kRbMrtBlendControl_AlphaSrcFactor.place(enums::adreno_rb_blend_factor::kFactorOne) |
                           reg::kRbMrtBlendControl_AlphaDestFactor.place(enums::adreno_rb_blend_factor::kFactorZero) |
                           reg::kRbMrtBlendControl_AlphaBlendOpcode.place(enums::a3xx_rb_blend_opcode::kBlendDstPlusSrc);
    write_regs(out, reg::kRbMrtControl.at(0),
               {control, mrt_buf_info(view, l.bin_width * colour_cpp(view), enums::a3xx_tile_mode::kTile32x32, true),
                reg::kRbMrtBufBase_ColorBufBase.place(gmem_offset >> reg::kRbMrtBufBase_ColorBufBaseShift), blend});
    const StageTextures t{ArrayView<const uint32_t>(sampler, kSamplerDwords), ArrayView<const uint32_t>(descriptor, kDescriptorDwords),
                          ArrayView<const uint32_t>(mips, kMipAddressesPerTexture)};
    emit_textures(out, ShaderStage::Fragment, t, true);
    rect_draw(out, chip);
  };

  for (uint32_t n = 0; n < fb.colour_count; ++n)
    if (batch.ops.load_colour[n] && fb.colour[n].bound()) colour_restore(fb.colour[n], fb.colour[n].format, l.colour_base[n]);
  if (batch.ops.load_stencil && fb.stencil.bound()) colour_restore(fb.stencil, restore_view(Format::S8Uint), l.stencil_base);
  if (batch.ops.load_depth && fb.depth.bound() && !depth_needs_shader(fb)) colour_restore(fb.depth, restore_view(fb.depth.format), l.depth_base);
  if (batch.ops.load_depth && depth_needs_shader(fb)) {
    // 32-bit float depth: a shader writes gl_FragDepth from the sample; no colour is written.
    ProgramState program;
    uint32_t descriptor[kDescriptorDwords], mips[kMipAddressesPerTexture];
    if (!check(out, link_depth_blit(s, &program) == ProgramError::None &&
                        restore_texture(fb, fb.depth, Format::Z32Float, descriptor, mips) == TextureError::None)) [[unlikely]]
      return;
    emit_blit_program(out, program, ArrayView<const VertexAttribute>(attributes, 2));
    out.write_register(reg::kPcPrimVtxCntl, reg::kPcPrimVtxCntl_StrideInVpc.place(program.stride_in_vpc));
    out.write_register(reg::kRbMrtControl.at(0), 0);
    out.write_register(reg::kRbDepthControl, reg::kRbDepthControl_FragWritesZ.place(1) | reg::kRbDepthControl_ZWriteEnable.place(1) |
                                                 reg::kRbDepthControl_ZTestEnable.place(1) | reg::kRbDepthControl_EarlyZDisable.place(1) |
                                                 reg::kRbDepthControl_Zfunc.place(enums::adreno_compare_func::kFuncAlways));
    write_regs(out, reg::kRbDepthInfo, {reg::kRbDepthInfo_DepthBase.place(l.depth_base >> reg::kRbDepthInfo_DepthBaseShift) |
                                            reg::kRbDepthInfo_DepthFormat.place(enums::adreno_rb_depth_format::kDepthx32),
                                        (4 * l.bin_width) >> 3});
    const StageTextures t{ArrayView<const uint32_t>(sampler, kSamplerDwords), ArrayView<const uint32_t>(descriptor, kDescriptorDwords),
                          ArrayView<const uint32_t>(mips, kMipAddressesPerTexture)};
    emit_textures(out, ShaderStage::Fragment, t, true);
    rect_draw(out, chip);
  }
}

void emit_resolve(StreamWriter& out, const ChipConfig& chip, const GmemBatch& batch) {
  if (!check(out, chip.valid() && batch.plan && batch.fb && batch.shaders)) [[unlikely]] return;
  const GmemFramebuffer& fb = *batch.fb;
  const GmemShaders& s = *batch.shaders;
  const BinLayout& l = batch.plan->layout;
  if (!any_store(fb, batch.ops)) return;
  ProgramState solid;
  if (!check(out, s.vertices != 0 && link_solid(s, &solid) == ProgramError::None)) [[unlikely]] return;
  out.write_register(reg::kRbDepthControl, reg::kRbDepthControl_Zfunc.place(enums::adreno_compare_func::kFuncNever));
  out.write_register(reg::kRbStencilControl, reg::kRbStencilControl_Func.place(enums::adreno_compare_func::kFuncNever) |
                                                 reg::kRbStencilControl_FuncBf.place(enums::adreno_compare_func::kFuncNever));
  const uint32_t refmask = kStencilTop | reg::kRbStencilrefmask_Stencilwritemask.place(0xff);
  write_regs(out, reg::kRbStencilrefmask, {refmask, refmask});
  out.write_register(reg::kGrasSuModeControl, 0);
  out.write_register(reg::kGrasClClipCntl, 0);
  emit_viewport(out, window_viewport(fb.width, fb.height));
  out.write_register(reg::kRbModeControl, mode_control(enums::a3xx_render_mode::kRbResolvePass, 1));
  out.write_register(reg::kRbRenderControl, reg::kRbRenderControl_DisableColorPipe.place(1) | reg::kRbRenderControl_EnableGmem.place(1) |
                                                reg::kRbRenderControl_AlphaTestFunc.place(enums::adreno_compare_func::kFuncNever) |
                                                bin_width_bits(l.bin_width));
  out.write_register(reg::kGrasScControl, reg::kGrasScControl_RenderMode.place(enums::a3xx_render_mode::kRbResolvePass) |
                                              reg::kGrasScControl_MsaaSamples.place(enums::a3xx_msaa_samples::kMsaaOne) |
                                              reg::kGrasScControl_RasterMode.place(1));
  out.write_register(reg::kPcPrimVtxCntl, reg::kPcPrimVtxCntl_PolymodeFrontPtype.place(enums::adreno_pa_su_sc_draw::kPcDrawTriangles) |
                                              reg::kPcPrimVtxCntl_PolymodeBackPtype.place(enums::adreno_pa_su_sc_draw::kPcDrawTriangles) |
                                              reg::kPcPrimVtxCntl_ProvokingVtxLast.place(1));
  write_regs(out, reg::kGrasScWindowScissorTl, {scissor_tl(0, 0), scissor_br(fb.width - 1, fb.height - 1)});
  write_regs(out, reg::kVfdIndexMin, {0, 2, 0, 0});
  const VertexAttribute position = float_attribute(s.vertices, 3, s.solid_position_regid);
  emit_blit_program(out, solid, ArrayView<const VertexAttribute>(&position, 1));
  for (uint32_t n = 0; n < fb.colour_count; ++n)
    if (batch.ops.store_colour[n] && fb.colour[n].bound())
      emit_copy(out, chip, fb.colour[n], enums::adreno_rb_copy_control_mode::kRbCopyResolve, l.colour_base[n], false);
  if (batch.ops.store_depth && fb.depth.bound())
    emit_copy(out, chip, fb.depth, enums::adreno_rb_copy_control_mode::kRbCopyDepthStencil, l.depth_base,
              depth_format(fb.depth.format) == enums::adreno_rb_depth_format::kDepthx32);
  if (batch.ops.store_stencil && fb.stencil.bound())
    emit_copy(out, chip, fb.stencil, enums::adreno_rb_copy_control_mode::kRbCopyDepthStencil, l.stencil_base, false);
}

void emit_bin(StreamWriter& out, const ChipConfig& chip, const GmemBatch& batch, uint32_t column, uint32_t row) {
  if (!check(out, chip.valid() && batch.plan && batch.fb && batch.shaders && batch.streams.rendering != 0 && batch.streams.rendering_dwords != 0))
      [[unlikely]]
    return;
  const GmemPlan& plan = *batch.plan;
  const BinLayout& l = plan.layout;
  if (!check(out, column < l.columns && row < l.rows)) [[unlikely]] return;
  if (batch.query_base != 0) emit_query_base(out, batch.query_base);
  // 1-2.
  const uint32_t mode = mode_control(enums::a3xx_render_mode::kRbRenderingPass, plan.mrt_count);
  out.write_register(reg::kRbModeControl, mode);
  if (any_load(*batch.fb, batch.ops)) {
    emit_restore(out, chip, batch, column, row);
    out.write_register(reg::kRbModeControl, mode);   // the restore draws with MRT 0
  }
  // 3-5.
  emit_bin_depth_stencil(out, plan, *batch.fb);
  emit_bin_select(out, l, plan.binning ? &plan.pipes : nullptr, column, row, batch.visibility.size_address, batch.visibility.pipe_data);
  // 6-7.
  emit_bin_colour_targets(out, plan, *batch.fb);
  const BinRect r = bin_rect(l, column, row);
  out.write_register(reg::kRbWindowOffset, reg::kRbWindowOffset_X.place(r.x1) | reg::kRbWindowOffset_Y.place(r.y1));
  emit_screen_scissor(out, Rect{r.x1, r.y1, r.x2, r.y2});
  // The resolve of the previous bin (and the restore) left GRAS_SC_CONTROL in another mode.
  out.write_register(reg::kGrasScControl, reg::kGrasScControl_RenderMode.place(enums::a3xx_render_mode::kRbRenderingPass) |
                                              reg::kGrasScControl_MsaaSamples.place(enums::a3xx_msaa_samples::kMsaaOne));
  // 8-9.
  out.indirect_buffer(batch.streams.rendering, batch.streams.rendering_dwords);
  emit_resolve(out, chip, batch);
}

void emit_gmem_batch(StreamWriter& out, const ChipConfig& chip, const GmemBatch& batch) {
  if (!check(out, check_batch(chip, batch) == GmemError::None)) [[unlikely]] return;
  const GmemPlan& plan = *batch.plan;
  if (plan.binning) {
    emit_vsc_setup(out, plan.layout, plan.pipes, batch.visibility.size_address, batch.visibility.pipe_data, batch.visibility.pipe_data_bytes);
    emit_binning_pass(out, chip, batch);
  }
  for (uint32_t row = 0; row < plan.layout.rows; ++row) {
    const bool reverse = batch.serpentine && (row & 1) != 0;
    for (uint32_t i = 0; i < plan.layout.columns; ++i) {
      const uint32_t column = reverse ? plan.layout.columns - 1 - i : i;
      emit_bin(out, chip, batch, column, row);
    }
  }
}

// --- bypass ---

Optional<uint32_t> bypass_bin_width(const GmemFramebuffer& fb) {
  const GmemSurface& c = fb.colour[0];
  const uint32_t cpp = c.bound() ? colour_cpp(c.format) : 0;
  if (fb.colour_count == 0 || cpp == 0 || c.pitch % cpp != 0) [[unlikely]] return {};
  const uint32_t pixels = c.pitch / cpp;
  if (pixels == 0 || pixels % kBinAlignment != 0 || pixels > kMaxBinWidthField) [[unlikely]] return {};
  return pixels;
}

GmemError check_bypass(const GmemFramebuffer& fb, const GmemStreams& streams) {
  const GmemError e = check_framebuffer(fb);
  if (e != GmemError::None) [[unlikely]] return e;
  if (fb.depth.bound() || fb.stencil.bound() || fb.colour_count == 0 || !bypass_bin_width(fb).has_value()) [[unlikely]] return GmemError::BadFramebuffer;
  for (uint32_t n = 0; n < fb.colour_count; ++n)
    if (fb.colour[n].bound() && ((fb.colour[n].pitch >> reg::kRbMrtBufInfo_ColorBufPitchShift) >> reg::kRbMrtBufInfo_ColorBufPitch.bits) != 0) [[unlikely]]
      return GmemError::BadFramebuffer;
  if (streams.rendering == 0 || streams.rendering_dwords == 0) [[unlikely]] return GmemError::BadArgument;
  return GmemError::None;
}

void emit_bypass_batch(StreamWriter& out, const GmemFramebuffer& fb, const GmemStreams& streams) {
  if (!check(out, check_bypass(fb, streams) == GmemError::None)) [[unlikely]] return;
  out.write_register(reg::kRbFrameBufferDimension, reg::kRbFrameBufferDimension_Width.place(fb.width) |
                                                       reg::kRbFrameBufferDimension_Height.place(fb.height));
  uint32_t image[kMaxColourTargets] = {};
  for (uint32_t n = 0; n < kMaxColourTargets; ++n) {
    uint32_t info = 0, base = 0;
    const GmemSurface& c = fb.colour[n];
    if (n < fb.colour_count && c.bound()) {
      info = mrt_buf_info(c.format, c.pitch, c.tiled ? enums::a3xx_tile_mode::kTile4x4 : enums::a3xx_tile_mode::kLinear, c.tiled);
      base = reg::kRbMrtBufBase_ColorBufBase.place(c.address >> reg::kRbMrtBufBase_ColorBufBaseShift);
      image[n] = reg::kSpFsImageOutput_Mrtformat.place(fs_output_format(c.format));
    }
    write_regs(out, reg::kRbMrtBufInfo.at(n), {info, base});
  }
  out.write_registers(reg::kSpFsImageOutput.at(0), ArrayView<const uint32_t>(image, kMaxColourTargets));
  out.write_register(reg::kRbWindowOffset, 0);
  emit_screen_scissor(out, Rect{0, 0, fb.width - 1, fb.height - 1});
  out.write_register(reg::kRbModeControl, mode_control(enums::a3xx_render_mode::kRbRenderingPass, fb.colour_count, true));
  out.write_register(reg::kPcVstreamControl, 0);
  out.indirect_buffer(streams.rendering, streams.rendering_dwords);
}

}  // namespace hardware::adreno_a3xx
