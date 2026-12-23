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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3State3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Commands.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr uint32_t kMaxBufferPitch = 0x3FFC;   // buffer info bits 13:2 (dwords), so bytes up to 16380
constexpr uint32_t kMaxTiledPitch = 8192;      // 9.3
constexpr uint32_t kMaxIndirectDwords = 256;   // 11.3: Mesa's length mask has 8 bits, the MPEG client's 9: the narrower one
constexpr uint32_t kMaxInlineLength = 0x3FFFF; // 11.11 bits 17:0
constexpr uint32_t kMaxIndirectCount = 0x1FFFF;// bits 16:0
constexpr uint32_t kMaxSequentialStart = 0x1FFFF;

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

Status emit_all(intel_mem::IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) {
  if (!w.room(dwords.size())) [[unlikely]] return Status::NoSpace;
  return w.emit(dwords) ? Status::Ok : Status::NoSpace;
}

bool is_422(ColorFormat f) { return f >= ColorFormat::YcrcbSwapY && f <= ColorFormat::YcrcbSwapUvY; }
bool factor_ok(BlendFactor f) { return static_cast<uint8_t>(f) >= 1 && static_cast<uint8_t>(f) <= 15; }
bool func_ok(BlendFunc f) { return static_cast<uint8_t>(f) <= 4; }

uint32_t stencil_bits(const StencilFace& f) {
  return (uint32_t{static_cast<uint8_t>(f.func)} & 7u) << 13 | (uint32_t{static_cast<uint8_t>(f.fail)} & 7u) << 10 |
         (uint32_t{static_cast<uint8_t>(f.depth_fail)} & 7u) << 7 | (uint32_t{static_cast<uint8_t>(f.pass)} & 7u) << 4;
}

// clamp(x, lo, hi) of a float with NaN giving lo; the result is then safe to convert to an integer.
float clampf(float x, float lo, float hi) {
  if (!(x >= lo)) return lo;   // also NaN
  return x > hi ? hi : x;
}

uint32_t expand10(uint32_t c8) { return (c8 << 2) | (c8 >> 6); }

}  // namespace

uint32_t color_format_bytes(ColorFormat f) {
  switch (f) {
    case ColorFormat::R8: return 1;
    case ColorFormat::Argb8888:
    case ColorFormat::Argb2101010: return 4;
    default: return 2;
  }
}

uint32_t depth_format_bytes(DepthFormat f) { return (f == DepthFormat::Fixed16 || f == DepthFormat::Float16) ? 2 : 4; }

uint32_t float_bits(float value) { return __builtin_bit_cast(uint32_t, value); }

bool address_fits(uint64_t address, uint64_t bytes, uint32_t field_bits) {
  const uint64_t limit = uint64_t{1} << field_bits;
  if ((address & 3u) != 0 || bytes == 0) [[unlikely]] return false;
  return address < limit && bytes <= limit - address;
}

Status check_render_buffer(const Chip& chip, const RenderBuffer& b, uint32_t cpp) {
  if (!chip.gen3()) [[unlikely]] return Status::Unsupported;   // Gen2 has its own buffer packets (Gen3.Gen2Render.md)
  if (cpp != 1 && cpp != 2 && cpp != 4) [[unlikely]] return Status::BadArgument;
  if (b.width == 0 || b.height == 0 || b.width > kCoordinateRange || b.height > kCoordinateRange) [[unlikely]] return Status::BadArgument;
  if (b.pitch == 0 || (b.pitch & 3u) != 0 || b.pitch > kMaxBufferPitch || b.pitch < b.width * cpp) [[unlikely]] return Status::BadArgument;
  if (!address_fits(b.address, b.bytes, kBufferInfoAddressBits)) [[unlikely]] return Status::BadArgument;
  // The last row ends inside the bound bytes: (height - 1) * pitch + width * cpp, at most 2047 * 16380 + 8192, far below 2^64.
  if (uint64_t{b.height - 1} * b.pitch + uint64_t{b.width} * cpp > b.bytes) [[unlikely]] return Status::BadArgument;
  if (b.tiling != Tiling::None) {
    const uint32_t tile_width = tile_shape(chip, b.tiling).width;
    if (!power_of_two(b.pitch) || b.pitch > kMaxTiledPitch || b.pitch % tile_width != 0) [[unlikely]] return Status::BadArgument;
  } else if (b.use_fence) [[unlikely]] {
    return Status::BadArgument;   // a fence describes tiling: an untiled buffer has none to take
  }
  return Status::Ok;
}

// ---- 11.3 ----

Status emit_invariant_state(intel_mem::IntelMemCommandWriter& w) {
  uint32_t bindings = mesa::k3dstateCoordSetBindings;
  for (uint32_t n = 0; n < kTexCoordSets; ++n) bindings |= n << (3 * n);
  const uint32_t dwords[kInvariantDwords] = {
      mesa::k3dstateAaCmd | mesa::kAaLineEcaarWidthEnable | mesa::kAaLineEcaarWidth10 | mesa::kAaLineRegionWidthEnable |
          mesa::kAaLineRegionWidth10,
      mesa::k3dstateDfltDiffuseCmd, 0,
      mesa::k3dstateDfltSpecCmd, 0,
      mesa::k3dstateDfltZCmd, 0,
      bindings,
      mesa::k3dstateRasterRulesCmd | mesa::kEnablePointRasterRule | mesa::kOglPointRasterRule | mesa::kEnableTexkill3d4d |
          mesa::kTexkill4d | mesa::kEnableLineStripProvokeVrtx | (1u << 6) | mesa::kEnableTriFanProvokeVrtx | (2u << 3),
      mesa::k3dstateDepthSubrectDisable,
      mesa::k3dstateLoadIndirect, 0,
  };
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_load_indirect(intel_mem::IntelMemCommandWriter& w, const IndirectState (&blocks)[kIndirectBlocks], bool gtt) {
  uint32_t dwords[1 + 2 * kIndirectBlocks] = {};
  uint32_t count = 1, mask = 0;
  for (uint32_t i = 0; i < kIndirectBlocks; ++i) {
    const IndirectState& b = blocks[i];
    if (!b.present) continue;
    const bool dynamic = i == static_cast<uint32_t>(IndirectBlock::Dynamic);
    if (b.valid) {
      if ((b.address & 3u) != 0 || b.address >= (uint64_t{1} << 32)) [[unlikely]] return Status::BadArgument;
      if (!dynamic && (b.dwords == 0 || b.dwords > kMaxIndirectDwords)) [[unlikely]] return Status::BadArgument;
      if (!dynamic && uint64_t{b.dwords} * 4 > (uint64_t{1} << 32) - b.address) [[unlikely]] return Status::BadArgument;
    } else if (b.address != 0) [[unlikely]] {
      return Status::BadArgument;   // a block that is not valid carries no address (the MPEG client sends 0)
    }
    mask |= 1u << i;
    dwords[count++] = static_cast<uint32_t>(b.address) | (b.force ? 2u : 0u) | (b.valid ? 1u : 0u);
    if (!dynamic) dwords[count++] = b.valid ? b.dwords - 1 : 0;
  }
  if (count == 1) dwords[count++] = 0;   // no blocks: the header and one 0 dword
  dwords[0] = mesa::k3dstateLoadIndirect | (mask << 8) | (gtt ? (1u << 14) : 0u) | (count - 2);
  return emit_all(w, ArrayView<const uint32_t>(dwords, count));
}

// ---- 11.4 ----

Status emit_buffer_info(const Chip& chip, intel_mem::IntelMemCommandWriter& w, BufferId id, const RenderBuffer& b, uint32_t cpp, bool aux_v) {
  const Status checked = check_render_buffer(chip, b, cpp);
  if (checked != Status::Ok) [[unlikely]] return checked;
  if (aux_v && id != BufferId::Auxiliary) [[unlikely]] return Status::BadArgument;
  uint32_t d1 = (uint32_t{static_cast<uint8_t>(id)} << 24) | (aux_v ? (1u << 28) : 0u) | b.pitch;
  if (b.use_fence) d1 |= mesa::kBuf3dUseFence;
  if (b.tiling != Tiling::None) d1 |= mesa::kBuf3dTiledSurface | (b.tiling == Tiling::Y ? mesa::kBuf3dTileWalkY : 0u);
  const uint32_t dwords[kBufferInfoDwords] = {mesa::k3dstateBufInfoCmd, d1, static_cast<uint32_t>(b.address)};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_destination_variables(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const DestinationVariables& v) {
  if (!chip.gen3()) [[unlikely]] return Status::Unsupported;
  if (static_cast<uint8_t>(v.color) > 10 || static_cast<uint8_t>(v.depth) > 3) [[unlikely]] return Status::BadArgument;
  if (is_422(v.color)) [[unlikely]] return Status::Unsupported;   // section 19: 4:2:2 colour buffers are not described
  if (v.classic_early_depth && !chip.class945()) [[unlikely]] return Status::Unsupported;
  if (v.dither > 2 || v.horizontal_bias > 15 || v.vertical_bias > 15) [[unlikely]] return Status::BadArgument;
  if (v.vertical_line_offset && !v.vertical_line_stride) [[unlikely]] return Status::BadArgument;
  const uint32_t d1 = (v.classic_early_depth ? (1u << 31) : 0u) | (v.d3d_default_color ? (1u << 30) : 0u) |
                      (v.zone_early_depth ? (1u << 29) : 0u) | (v.lod_preclamp_gl ? (1u << 28) : 0u) | (uint32_t{v.dither} << 26) |
                      (v.linear_gamma_blend ? (1u << 25) : 0u) | (uint32_t{v.horizontal_bias} << 20) |
                      (uint32_t{v.vertical_bias} << 16) | (uint32_t{static_cast<uint8_t>(v.color)} << 8) |
                      (v.depth_is_w ? (1u << 6) : 0u) | (uint32_t{static_cast<uint8_t>(v.depth)} << 2) |
                      (v.vertical_line_stride ? 2u : 0u) | (v.vertical_line_offset ? 1u : 0u);
  const uint32_t dwords[kDestinationVariablesDwords] = {mesa::k3dstateDstBufVarsCmd, d1};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_drawing_rectangle(intel_mem::IntelMemCommandWriter& w, const DrawingRectangle& r) {
  if (r.xmin > r.xmax || r.ymin > r.ymax || r.xmax >= kCoordinateRange || r.ymax >= kCoordinateRange) [[unlikely]] return Status::BadArgument;
  if (r.origin_x >= kCoordinateRange || r.origin_y >= kCoordinateRange || r.dither_x > 3 || r.dither_y > 3) [[unlikely]] return Status::BadArgument;
  const uint32_t dwords[kDrawingRectangleDwords] = {
      mesa::k3dstateDrawRectCmd,
      (r.disable_depth_offset ? mesa::kDrawRectDisDepthOfs : 0u) | (uint32_t{r.dither_x} << 26) | (uint32_t{r.dither_y} << 24),
      (r.ymin << 16) | r.xmin, (r.ymax << 16) | r.xmax, (r.origin_y << 16) | r.origin_x};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status place_image(const Chip& chip, const RenderBuffer& b, uint32_t cpp, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                   DrawingRectangle* rect, uint64_t* address) {
  // The buffer itself may be taller than 2048 rows here (a mip tree): check it with its rows clamped, then the image against its size.
  RenderBuffer clamped = b;
  if (clamped.height > kCoordinateRange) clamped.height = kCoordinateRange;
  if (clamped.width > kCoordinateRange) clamped.width = kCoordinateRange;
  const Status checked = check_render_buffer(chip, clamped, cpp);
  if (checked != Status::Ok) [[unlikely]] return checked;
  if (width == 0 || height == 0 || x > b.width || width > b.width - x || y > b.height || height > b.height - y) [[unlikely]] return Status::BadArgument;
  if (x + width > kCoordinateRange) [[unlikely]] return Status::BadArgument;
  if (uint64_t{y + height - 1} * b.pitch + uint64_t{x + width} * cpp > b.bytes) [[unlikely]] return Status::BadArgument;
  uint64_t base = b.address;
  if (y + height > kCoordinateRange) {
    // Move the address forward by whole tile rows (a multiple of 8 rows on every tiling, 11.4).
    const uint32_t tile_rows = b.tiling == Tiling::None ? 8u : (tile_shape(chip, b.tiling).height < 8 ? 8u : tile_shape(chip, b.tiling).height);
    const uint32_t rows = y - y % tile_rows;
    if (height > kCoordinateRange - (y - rows)) [[unlikely]] return Status::BadArgument;
    base += uint64_t{rows} * b.pitch;
    y -= rows;
  }
  DrawingRectangle r;
  r.xmin = x;
  r.ymin = y;
  r.xmax = x + width - 1;
  r.ymax = y + height - 1;
  r.origin_x = x;
  r.origin_y = y;
  *rect = r;
  *address = base;
  return Status::Ok;
}

// ---- 11.5 ----

uint32_t position_dwords(PositionFormat f) {
  switch (f) {
    case PositionFormat::Xy: return 2;
    case PositionFormat::Xyzw: return 4;
    default: return 3;   // XYZ, XYW
  }
}

uint32_t texcoord_dwords(TexCoordFormat f) {
  switch (f) {
    case TexCoordFormat::Float1:
    case TexCoordFormat::Half2: return 1;
    case TexCoordFormat::Float2:
    case TexCoordFormat::Half4: return 2;
    case TexCoordFormat::Float3: return 3;
    case TexCoordFormat::Float4: return 4;
    default: return 0;
  }
}

uint32_t vertex_dwords(const VertexFormat& f) {
  uint32_t n = position_dwords(f.position) + f.point_width + f.diffuse + f.specular_fog + f.fog_parameter;
  for (TexCoordFormat t : f.texcoords) n += texcoord_dwords(t);
  return n;
}

uint32_t s2_word(const VertexFormat& f) {
  uint32_t s2 = 0;
  for (uint32_t n = 0; n < kTexCoordSets; ++n) s2 |= (uint32_t{static_cast<uint8_t>(f.texcoords[n])} & 0xFu) << (4 * n);
  return s2;
}

uint32_t s4_vertex_bits(const VertexFormat& f) {
  return (f.point_width ? mesa::kS4VfmtPointWidth : 0u) | (f.specular_fog ? mesa::kS4VfmtSpecFog : 0u) |
         (f.diffuse ? mesa::kS4VfmtColor : 0u) | (uint32_t{static_cast<uint8_t>(f.position)} << 6) |
         (f.fog_parameter ? mesa::kS4VfmtFogParam : 0u);
}

bool s0_word(uint64_t address, bool disable_auto_cache_invalidate, uint32_t* word) {
  if ((address & 3u) != 0 || address >= (uint64_t{1} << kVertexBufferAddressBits)) [[unlikely]] return false;
  *word = static_cast<uint32_t>(address) | (disable_auto_cache_invalidate ? mesa::kS0AutoCacheInvDisable : 0u);
  return true;
}

bool s1_word(uint32_t width, uint32_t pitch, uint32_t max_index, uint32_t* word) {
  if (width == 0 || width > 63 || pitch == 0 || pitch > 63 || max_index > 0xFFFF) [[unlikely]] return false;
  *word = (width << 24) | (pitch << 16) | max_index;
  return true;
}

uint32_t s3_word(const TexCoordFlags (&sets)[kTexCoordSets]) {
  uint32_t s3 = 0;
  for (uint32_t n = 0; n < kTexCoordSets; ++n) {
    const TexCoordFlags& f = sets[n];
    s3 |= ((f.wrap_shortest_s ? 8u : 0u) | (f.wrap_shortest_t ? 4u : 0u) | (f.wrap_shortest_r ? 2u : 0u) | (f.no_perspective ? 1u : 0u))
          << (4 * n);
  }
  return s3;
}

uint32_t point_width_field(float size) {
  const float c = clampf(size, 1.0f, 255.0f);
  return static_cast<uint32_t>(c + 0.5f) > 255 ? 255 : static_cast<uint32_t>(c + 0.5f);   // round half up, then the field limit
}

uint32_t line_width_field(float width) {
  const float c = clampf(width * 2.0f, 1.0f, 15.0f);
  return static_cast<uint32_t>(c);   // truncation of a value in [1, 15]
}

uint32_t s4_word(const RasterState& r, const VertexFormat& f) {
  return (point_width_field(r.point_size) << 23) | (line_width_field(r.line_width) << 19) |
         (r.flat_shade ? (mesa::kS4FlatshadeAlpha | mesa::kS4FlatshadeSpecular | mesa::kS4FlatshadeColor) : 0u) |
         (r.flat_shade_fog ? mesa::kS4FlatshadeFog : 0u) | ((uint32_t{static_cast<uint8_t>(r.cull)} & 3u) << 13) | s4_vertex_bits(f) |
         (r.force_default_diffuse ? mesa::kS4ForceDefaultDiffuse : 0u) | (r.force_default_specular ? mesa::kS4ForceDefaultSpecular : 0u) |
         (r.sprite_points ? mesa::kS4SpritePointEnable : 0u) | (r.line_antialias ? mesa::kS4LineAntialiasEnable : 0u);
}

CullMode cull_mode_for(bool cull_front, bool cull_back, bool front_ccw) {
  if (cull_front && cull_back) return CullMode::Both;
  if (!cull_front && !cull_back) return CullMode::None;
  // The culled winding: the back's when culling back faces, the front's otherwise.
  const bool culled_ccw = cull_back ? !front_ccw : front_ccw;
  return culled_ccw ? CullMode::CounterClockwise : CullMode::Clockwise;
}

uint32_t s5_word(const PixelState& s) {
  return (s.write_disable_alpha ? mesa::kS5WritedisableAlpha : 0u) | (s.write_disable_red ? mesa::kS5WritedisableRed : 0u) |
         (s.write_disable_green ? mesa::kS5WritedisableGreen : 0u) | (s.write_disable_blue ? mesa::kS5WritedisableBlue : 0u) |
         (s.force_default_point_size ? mesa::kS5ForceDefaultPointSize : 0u) | (s.last_pixel ? mesa::kS5LastPixelEnable : 0u) |
         (s.global_depth_offset ? mesa::kS5GlobalDepthOffsetEnable : 0u) | (s.fog ? mesa::kS5FogEnable : 0u) |
         (uint32_t{s.front.reference} << 16) | stencil_bits(s.front) | (s.stencil_write ? mesa::kS5StencilWriteEnable : 0u) |
         (s.stencil_test ? mesa::kS5StencilTestEnable : 0u) | (s.dither ? mesa::kS5ColorDitherEnable : 0u) |
         (s.logic_op_enable ? mesa::kS5LogicopEnable : 0u);
}

bool s6_word(const PixelState& s, uint32_t* word) {
  if (!factor_ok(s.src_factor) || !factor_ok(s.dst_factor) || !func_ok(s.blend_func)) [[unlikely]] return false;
  if (s.provoking_vertex != 0 && s.provoking_vertex != 2) [[unlikely]] return false;
  *word = (s.alpha_test ? mesa::kS6AlphaTestEnable : 0u) | ((uint32_t{static_cast<uint8_t>(s.alpha_func)} & 7u) << 28) |
          (uint32_t{s.alpha_reference} << 20) | (s.depth_test ? mesa::kS6DepthTestEnable : 0u) |
          ((uint32_t{static_cast<uint8_t>(s.depth_func)} & 7u) << 16) | (s.blend ? mesa::kS6CbufBlendEnable : 0u) |
          (uint32_t{static_cast<uint8_t>(s.blend_func)} << 12) | (uint32_t{static_cast<uint8_t>(s.src_factor)} << 8) |
          (uint32_t{static_cast<uint8_t>(s.dst_factor)} << 4) | (s.depth_write ? mesa::kS6DepthWriteEnable : 0u) |
          (s.color_write ? mesa::kS6ColorWriteEnable : 0u) | s.provoking_vertex;
  return true;
}

Status emit_load_state_immediate1(intel_mem::IntelMemCommandWriter& w, uint8_t mask, ArrayView<const uint32_t> words) {
  const uint32_t count = static_cast<uint32_t>(__builtin_popcount(mask));
  if (mask == 0 || words.size() != count) [[unlikely]] return Status::BadArgument;
  if (!w.room(1 + count)) [[unlikely]] return Status::NoSpace;
  if (!w.emit(mesa::k3dstateLoadStateImmediate1 | (uint32_t{mask} << 4) | (count - 1))) [[unlikely]] return Status::NoSpace;
  return w.emit(words) ? Status::Ok : Status::NoSpace;
}

// ---- 11.6 ----

Status emit_modes4(intel_mem::IntelMemCommandWriter& w, LogicOp op, uint8_t test_mask, uint8_t write_mask) {
  if (static_cast<uint8_t>(op) > 15) [[unlikely]] return Status::BadArgument;
  const uint32_t d = mesa::k3dstateModes4Cmd | mesa::kEnableLogicOpFunc | (uint32_t{static_cast<uint8_t>(op)} << 18) |
                     mesa::kEnableStencilTestMask | (uint32_t{test_mask} << 8) | mesa::kEnableStencilWriteMask | write_mask;
  return emit_all(w, ArrayView<const uint32_t>(&d, 1));
}

Status emit_independent_alpha_blend(intel_mem::IntelMemCommandWriter& w, const IndependentAlpha& a) {
  if (!factor_ok(a.src) || !factor_ok(a.dst) || !func_ok(a.func)) [[unlikely]] return Status::BadArgument;
  const uint32_t d = mesa::k3dstateIndependentAlphaBlendCmd | mesa::kIabModifyEnable | (a.enable ? mesa::kIabEnable : 0u) |
                     mesa::kIabModifyFunc | (uint32_t{static_cast<uint8_t>(a.func)} << 16) | mesa::kIabModifySrcFactor |
                     (uint32_t{static_cast<uint8_t>(a.src)} << 6) | mesa::kIabModifyDstFactor | uint32_t{static_cast<uint8_t>(a.dst)};
  return emit_all(w, ArrayView<const uint32_t>(&d, 1));
}

Status emit_constant_blend_color(intel_mem::IntelMemCommandWriter& w, uint32_t argb) {
  const uint32_t dwords[2] = {mesa::k3dstateConstBlendColorCmd, argb};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_back_stencil(intel_mem::IntelMemCommandWriter& w, bool two_sided, const StencilFace& back) {
  if (!two_sided) {
    const uint32_t d = mesa::k3dstateBackfaceStencilOps | mesa::kBfoEnableStencilTwoSide;
    return emit_all(w, ArrayView<const uint32_t>(&d, 1));
  }
  const uint32_t ops = mesa::k3dstateBackfaceStencilOps | mesa::kBfoEnableStencilRef | (uint32_t{back.reference} << 15) |
                       mesa::kBfoEnableStencilFuncs | ((uint32_t{static_cast<uint8_t>(back.func)} & 7u) << 11) |
                       ((uint32_t{static_cast<uint8_t>(back.fail)} & 7u) << 8) |
                       ((uint32_t{static_cast<uint8_t>(back.depth_fail)} & 7u) << 5) |
                       ((uint32_t{static_cast<uint8_t>(back.pass)} & 7u) << 2) | mesa::kBfoEnableStencilTwoSide |
                       mesa::kBfoStencilTwoSide;
  const uint32_t masks = mesa::k3dstateBackfaceStencilMasks | mesa::kBfmEnableStencilTestMask | (uint32_t{back.test_mask} << 8) |
                         mesa::kBfmEnableStencilWriteMask | back.write_mask;
  const uint32_t dwords[2] = {ops, masks};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

void stencil_faces_for(bool front_ccw, const StencilFace& api_front, const StencilFace& api_back, StencilFace* hw_front, StencilFace* hw_back) {
  *hw_front = front_ccw ? api_back : api_front;
  *hw_back = front_ccw ? api_front : api_back;
}

Status emit_stipple(intel_mem::IntelMemCommandWriter& w, bool enable, uint16_t pattern) {
  const uint32_t dwords[2] = {mesa::k3dstateStipple, (enable ? mesa::kSt1Enable : 0u) | pattern};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

uint16_t stipple_reduce(const uint32_t (&rows)[32]) {
  return static_cast<uint16_t>(((rows[0] & 0xFu) << 12) | ((rows[4] & 0xFu) << 8) | ((rows[8] & 0xFu) << 4) | (rows[12] & 0xFu));
}

Status emit_scissor_enable(intel_mem::IntelMemCommandWriter& w, bool enable) {
  const uint32_t d = mesa::k3dstateScissorEnableCmd | (enable ? mesa::kEnableScissorRect : mesa::kDisableScissorRect);
  return emit_all(w, ArrayView<const uint32_t>(&d, 1));
}

Status emit_scissor_rectangle(intel_mem::IntelMemCommandWriter& w, uint32_t xmin, uint32_t ymin, uint32_t xmax, uint32_t ymax) {
  if (xmin > xmax || ymin > ymax || xmax >= kCoordinateRange || ymax >= kCoordinateRange) [[unlikely]] return Status::BadArgument;
  const uint32_t dwords[3] = {mesa::k3dstateScissorRect0Cmd, (ymin << 16) | xmin, (ymax << 16) | xmax};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_depth_offset_scale(intel_mem::IntelMemCommandWriter& w, float slope_scale) {
  if (slope_scale != slope_scale) [[unlikely]] return Status::BadArgument;
  const uint32_t dwords[2] = {mesa::k3dstateDepthOffsetScale, float_bits(slope_scale)};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_fog_color(intel_mem::IntelMemCommandWriter& w, uint8_t red, uint8_t green, uint8_t blue) {
  const uint32_t d = mesa::k3dstateFogColorCmd | (uint32_t{red} << 16) | (uint32_t{green} << 8) | blue;
  return emit_all(w, ArrayView<const uint32_t>(&d, 1));
}

Status emit_fog_mode(intel_mem::IntelMemCommandWriter& w, FogFunction function, bool index_w, uint32_t c1, uint32_t c2, uint32_t density) {
  if (static_cast<uint8_t>(function) > 3 || c1 > 0xFFFF) [[unlikely]] return Status::BadArgument;
  // C2 and the density are whole dwords; only values below 2^31 are taken, as the sign of the fields is not documented.
  if (c2 >= 0x80000000u || density >= 0x80000000u) [[unlikely]] return Status::BadArgument;
  const uint32_t dwords[4] = {mesa::k3dstateFogModeCmd,
                              mesa::kFmc1FogfuncModifyEnable | (uint32_t{static_cast<uint8_t>(function)} << 28) |
                                  mesa::kFmc1FogindexModifyEnable | (index_w ? mesa::kFmc1FogindexW : 0u) | mesa::kFmc1C1C2ModifyEnable |
                                  mesa::kFmc1DensityModifyEnable | (c1 << 4),
                              c2, density};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_modes5(intel_mem::IntelMemCommandWriter& w, bool flush_render_cache, bool flush_texture_cache) {
  const uint32_t d = mesa::k3dstateModes5Cmd | (flush_render_cache ? mesa::kPipelineFlushRenderCache : 0u) |
                     (flush_texture_cache ? mesa::kPipelineFlushTextureCache : 0u);
  return emit_all(w, ArrayView<const uint32_t>(&d, 1));
}

Status emit_default_values(intel_mem::IntelMemCommandWriter& w, uint32_t diffuse, uint32_t specular, float z) {
  if (z != z) [[unlikely]] return Status::BadArgument;
  const uint32_t dwords[6] = {mesa::k3dstateDfltDiffuseCmd, diffuse, mesa::k3dstateDfltSpecCmd, specular, mesa::k3dstateDfltZCmd, float_bits(z)};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

// ---- 11.11 ----

bool vertex_count_valid(PrimitiveType type, uint32_t n) {
  switch (type) {
    case PrimitiveType::TriangleList:
    case PrimitiveType::RectList: return n != 0 && n % 3 == 0;
    case PrimitiveType::TriangleStrip:
    case PrimitiveType::TriangleStripReversed:
    case PrimitiveType::TriangleFan:
    case PrimitiveType::Polygon: return n >= 3;
    case PrimitiveType::LineList: return n != 0 && n % 2 == 0;
    case PrimitiveType::LineStrip: return n >= 2;
    case PrimitiveType::PointList: return n >= 1;
    default: return false;
  }
}

namespace {

// Clear rectangle goes through emit_clear; DIB and zone init are not described well enough to emit (section 19).
Status drawable(PrimitiveType type) {
  if (type == PrimitiveType::Dib || type == PrimitiveType::ZoneInit || type == PrimitiveType::ClearRect) [[unlikely]] return Status::Unsupported;
  if (static_cast<uint8_t>(type) > static_cast<uint8_t>(PrimitiveType::PointList)) [[unlikely]] return Status::BadArgument;
  return Status::Ok;
}

uint32_t prim_header(PrimitiveType type) { return mesa::k3dprimitive | (uint32_t{static_cast<uint8_t>(type)} << 18); }

}  // namespace

Status emit_inline_primitive(intel_mem::IntelMemCommandWriter& w, PrimitiveType type, uint32_t vdw, ArrayView<const uint32_t> vertices) {
  const Status ok = drawable(type);
  if (ok != Status::Ok) [[unlikely]] return ok;
  if (vdw == 0 || vdw > 63 || vertices.size() == 0 || vertices.size() % vdw != 0) [[unlikely]] return Status::BadArgument;
  if (vertices.size() - 1 > kMaxInlineLength) [[unlikely]] return Status::BadArgument;
  if (!vertex_count_valid(type, static_cast<uint32_t>(vertices.size() / vdw))) [[unlikely]] return Status::BadArgument;
  if (!w.room(1 + vertices.size())) [[unlikely]] return Status::NoSpace;
  if (!w.emit(prim_header(type) | mesa::kPrimInline | static_cast<uint32_t>(vertices.size() - 1))) [[unlikely]] return Status::NoSpace;
  return w.emit(vertices) ? Status::Ok : Status::NoSpace;
}

Status emit_indirect_sequential(intel_mem::IntelMemCommandWriter& w, PrimitiveType type, uint32_t first, uint32_t count) {
  const Status ok = drawable(type);
  if (ok != Status::Ok) [[unlikely]] return ok;
  if (count == 0 || count > kMaxIndirectCount || first >= kMaxSequentialStart || !vertex_count_valid(type, count)) [[unlikely]] return Status::BadArgument;
  const uint32_t dwords[2] = {prim_header(type) | mesa::kPrimIndirect | mesa::kPrimIndirectSequential | count, first};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_indirect_indexed(intel_mem::IntelMemCommandWriter& w, PrimitiveType type, ArrayView<const uint16_t> indices, bool variable) {
  const Status ok = drawable(type);
  if (ok != Status::Ok) [[unlikely]] return ok;
  const uint64_t n = indices.size();
  if (n == 0 || n > kMaxIndirectCount || !vertex_count_valid(type, static_cast<uint32_t>(n))) [[unlikely]] return Status::BadArgument;
  if (variable)
    for (uint16_t i : indices)
      if (i == 0xFFFF) [[unlikely]] return Status::BadArgument;   // the terminator
  const uint64_t halves = n + (variable ? 1 : 0);
  const uint64_t dwords = (halves + 1) / 2;
  if (!w.room(1 + dwords)) [[unlikely]] return Status::NoSpace;
  if (!w.emit(prim_header(type) | mesa::kPrimIndirect | mesa::kPrimIndirectElts | (variable ? 0u : static_cast<uint32_t>(n)))) [[unlikely]]
    return Status::NoSpace;
  for (uint64_t d = 0; d < dwords; ++d) {
    const uint64_t lo = 2 * d, hi = lo + 1;
    const uint32_t low = lo < n ? indices[lo] : 0xFFFFu;          // lo == n only in the variable form: the terminator
    const uint32_t high = hi < n ? indices[hi] : (variable && hi == n ? 0xFFFFu : 0u);
    if (!w.emit(low | (high << 16))) [[unlikely]] return Status::NoSpace;
  }
  return Status::Ok;
}

// ---- 11.12 ----

uint32_t pack_native_color(ColorFormat f, uint32_t argb) {
  const uint32_t a = argb >> 24, r = (argb >> 16) & 0xFFu, g = (argb >> 8) & 0xFFu, b = argb & 0xFFu;
  uint32_t v16 = 0;
  switch (f) {
    case ColorFormat::R8: return g * 0x01010101u;   // 11.4: 8-bit targets store the green channel
    case ColorFormat::Argb8888: return argb;
    case ColorFormat::Argb2101010: return ((a >> 6) << 30) | (expand10(r) << 20) | (expand10(g) << 10) | expand10(b);
    case ColorFormat::Rgb555: v16 = ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3); break;
    case ColorFormat::Argb1555: v16 = ((a >> 7) << 15) | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3); break;
    case ColorFormat::Rgb565: v16 = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3); break;
    case ColorFormat::Argb4444: v16 = ((a >> 4) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4); break;
    default: return 0;   // 4:2:2 formats are never render targets here
  }
  return v16 | (v16 << 16);
}

uint32_t pack_native_depth(DepthFormat f, float depth) {
  const double d = clampf(depth, 0.0f, 1.0f);
  switch (f) {
    case DepthFormat::Fixed16: {
      const uint32_t v = static_cast<uint32_t>(d * 65535.0 + 0.5);
      return v | (v << 16);
    }
    case DepthFormat::Fixed24: return static_cast<uint32_t>(d * 16777215.0 + 0.5);
    default: return 0;
  }
}

Status emit_clear(intel_mem::IntelMemCommandWriter& w, const ClearRequest& q) {
  if (!q.color && !q.depth && !q.stencil) [[unlikely]] return Status::BadArgument;
  if (q.x1 >= q.x2 || q.y1 >= q.y2 || q.x2 > kCoordinateRange || q.y2 > kCoordinateRange) [[unlikely]] return Status::BadArgument;
  if (q.color && is_422(q.color_format)) [[unlikely]] return Status::Unsupported;
  if (q.stencil && depth_format_bytes(q.depth_format) != 4) [[unlikely]] return Status::BadArgument;   // no stencil in a 16-bit buffer
  if (q.color && (q.depth || q.stencil) && color_format_bytes(q.color_format) != depth_format_bytes(q.depth_format)) [[unlikely]]
    return Status::BadArgument;   // 11.12: two sequences (clear_plan)
  if (q.depth && !(q.depth_value >= 0.0f && q.depth_value <= 1.0f)) [[unlikely]] return Status::BadArgument;
  const uint32_t scissor = q.scissored ? 0u : 1u;
  uint32_t dwords[15] = {};
  uint32_t n = 0;
  if (scissor) dwords[n++] = mesa::k3dstateScissorEnableCmd | mesa::kDisableScissorRect;
  dwords[n++] = mesa::k3dstateClearParameters;
  dwords[n++] = mesa::kClearparamClearRect | (q.color ? mesa::kClearparamWriteColor : 0u) | (q.depth ? mesa::kClearparamWriteDepth : 0u) |
                (q.stencil ? mesa::kClearparamWriteStencil : 0u);
  dwords[n++] = pack_native_color(q.color_format, q.color_argb);
  dwords[n++] = pack_native_depth(q.depth_format, q.depth_value);
  dwords[n++] = q.color_argb;
  dwords[n++] = float_bits(clampf(q.depth_value, 0.0f, 1.0f));
  dwords[n++] = q.stencil_value;
  dwords[n++] = mesa::k3dprimitive | mesa::kPrim3dClearRect | 5u;
  const float x1 = static_cast<float>(q.x1), y1 = static_cast<float>(q.y1), x2 = static_cast<float>(q.x2), y2 = static_cast<float>(q.y2);
  dwords[n++] = float_bits(x2);
  dwords[n++] = float_bits(y2);
  dwords[n++] = float_bits(x1);
  dwords[n++] = float_bits(y2);
  dwords[n++] = float_bits(x1);
  dwords[n++] = float_bits(y1);
  return emit_all(w, ArrayView<const uint32_t>(dwords, n));
}

uint32_t clear_plan(const ClearRequest& q, bool keep_stencil, ClearRequest (&out)[2]) {
  uint32_t n = 0;
  const bool zs = q.depth || q.stencil;
  if (q.color && zs && color_format_bytes(q.color_format) != depth_format_bytes(q.depth_format)) {
    out[0] = q;
    out[0].depth = out[0].stencil = false;
    out[1] = q;
    out[1].color = false;
    n = 2;
  } else {
    out[0] = q;
    n = (q.color || zs) ? 1 : 0;
  }
  for (uint32_t i = 0; i < n; ++i) {
    ClearRequest& r = out[i];
    // A 32-bit depth clear writes the whole word (no read-modify-write) unless a real stencil plane must be kept.
    if (r.depth && !r.stencil && depth_format_bytes(r.depth_format) == 4 && !keep_stencil) r.stencil = true;
  }
  return n;
}

// ---- 11.2 ----

Status emit_flush_for_buffer_change(intel_mem::IntelMemCommandWriter& w) {
  const uint32_t d = mi::kMiFlush | mi::kMiReadFlush;
  return emit_all(w, ArrayView<const uint32_t>(&d, 1));
}

Status emit_pipeline_flush(intel_mem::IntelMemCommandWriter& w) {
  const uint32_t d = mi::kMiFlush | mi::kMiNoWriteFlush;
  return emit_all(w, ArrayView<const uint32_t>(&d, 1));
}

}  // namespace hardware::intel_gen3
