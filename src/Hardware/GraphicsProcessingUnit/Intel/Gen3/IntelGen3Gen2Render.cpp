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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gen2Render.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gen2Commands.hpp"

// Calls between the functions of this file are qualified with gen2:: where the parent namespace has a function of the same name and
// parameters (argument-dependent lookup would otherwise find both).

namespace hardware::intel_gen3::gen2 {

namespace {

using intel_mem::IntelMemCommandWriter;

constexpr uint32_t kMaxLod = 11;              // 4.3: levels 0 to 11
constexpr uint32_t kMaxLod16 = kMaxLod * 16;  // 4.4 fixed point
constexpr uint32_t kMaxLod4 = 47;             // 11.75 in 4.2
constexpr int32_t kMinBias = -64, kMaxBias = 63;   // 4.3: Mesa's clamp of the LOD bias, 1/16 units

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

// A sequence is built in a local buffer first, so that a failure anywhere leaves the caller's batch untouched.
template <uint32_t N>
struct Scratch {
  uint32_t dwords[N] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(dwords, N)};
};

Status emit_all(IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) {
  if (!w.room(dwords.size())) [[unlikely]] return Status::NoSpace;
  return w.emit(dwords) ? Status::Ok : Status::NoSpace;
}
Status emit_one(IntelMemCommandWriter& w, uint32_t d) { return emit_all(w, ArrayView<const uint32_t>(&d, 1)); }

template <uint32_t N>
Status commit(IntelMemCommandWriter& w, const Scratch<N>& s) {
  if (!s.w.ok()) [[unlikely]] return Status::NoSpace;   // the scratch is sized for the longest sequence: not reached
  return emit_all(w, ArrayView<const uint32_t>(s.dwords, static_cast<uint32_t>(s.w.count())));
}

bool factor_ok(BlendFactor f) { return static_cast<uint8_t>(f) >= 1 && static_cast<uint8_t>(f) <= 15; }
bool func_ok(BlendFunc f) { return static_cast<uint8_t>(f) <= 4; }
bool compare_ok(CompareFunc f) { return static_cast<uint8_t>(f) <= 7; }
bool stencil_op_ok(StencilOp o) { return static_cast<uint8_t>(o) <= 7; }
bool cull_ok(CullMode c) { return static_cast<uint8_t>(c) <= 3; }
bool position_ok(PositionFormat p) { return static_cast<uint8_t>(p) >= 1 && static_cast<uint8_t>(p) <= 4; }
bool color_format_ok(ColorFormat f) { return gen2::color_format_bytes(f) != 0; }
bool coord_mode_ok(CoordMode m) { return static_cast<uint8_t>(m) <= 4; }
bool source_ok(BlendSource s) { return static_cast<uint8_t>(s) <= 9 || s == BlendSource::StageFactor; }
bool compact_source_ok(BlendSource s) {
  switch (s) {
    case BlendSource::One:
    case BlendSource::Factor:
    case BlendSource::Diffuse:
    case BlendSource::Specular:
    case BlendSource::Texel0:
    case BlendSource::Texel1:
    case BlendSource::Texel2:
    case BlendSource::Texel3: return true;
    default: return false;
  }
}

uint32_t shade_bits(const ShadeModes& s) {
  return uxa::kEnableAlphaShadeMode | (s.flat_alpha ? 1u << 10 : 0u) | uxa::kEnableFogShadeMode | (s.flat_fog ? 1u << 8 : 0u) |
         uxa::kEnableSpecShadeMode | (s.flat_specular ? 1u << 6 : 0u) | uxa::kEnableColorShadeMode | (s.flat_color ? 1u << 4 : 0u);
}

// A pair of 4.1: the modify enable and the value.
uint32_t pair(bool on, uint32_t enable_bits, uint32_t disable_bits) { return on ? enable_bits : disable_bits; }

// clamp(x, lo, hi) of a float with NaN giving lo.
float clampf(float x, float lo, float hi) {
  if (!(x >= lo)) return lo;
  return x > hi ? hi : x;
}

uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }
uint32_t minify(uint32_t v, uint32_t level) { return (v >> level) == 0 ? 1u : (v >> level); }

// How many of ARG0, ARG1, ARG2 an operation reads (4.4 result column): bit 0 ARG0, bit 1 ARG1, bit 2 ARG2.
uint32_t args_read(BlendOp op) {
  switch (op) {
    case BlendOp::Arg1: return 2;
    case BlendOp::Arg2: return 4;
    case BlendOp::Blend: return 7;
    default: return 6;
  }
}

uint32_t arg_word(uint32_t stage, Pipe pipe, uint32_t slot, const BlendArg& a) {
  return uxa::kCmd3d | (0x0eu << 24) | (stage << 20) | (uint32_t{static_cast<uint8_t>(pipe)} << 18) | (slot << 15) |
         uxa::kTexblendargModifyParms | (a.replicate_alpha ? uxa::kTexblendargReplicateAlpha : 0u) |
         (a.invert ? uxa::kTexblendargInvArg : 0u) | uint32_t{static_cast<uint8_t>(a.source)};
}

uint32_t op_word(uint32_t stage, Pipe pipe, const BlendPipe& p, bool last) {
  return uxa::kCmd3d | (0x0du << 24) | (stage << 20) | (uint32_t{static_cast<uint8_t>(pipe)} << 18) | uxa::kEnableTexoutputWrtSel |
         (p.accumulate ? uxa::kTexopOutputAccum : uxa::kTexopOutputCurrent) | uxa::kDisableTexCntrlStage |
         (uint32_t{p.scale} << uxa::kTexopScaleShift) | uxa::kTexopModifyParms | (last ? uxa::kTexopLastStage : 0u) |
         uint32_t{static_cast<uint8_t>(p.op)};
}

// The buffer info packet into `w`, whose first dword sits at batch offset `base`.
Status buffer_info_into(const Chip& chip, IntelMemCommandWriter& w, uint64_t base, BufferId id, const RenderBuffer& b, uint32_t cpp) {
  const Status checked = gen2::check_render_buffer(chip, b, cpp);
  if (checked != Status::Ok) [[unlikely]] return checked;
  if (id != BufferId::Color && id != BufferId::Depth) [[unlikely]] return Status::BadArgument;
  const uint32_t pad = buffer_info_padding(chip, base + w.count());
  if (!w.room(uint64_t{pad} + kBufferInfoDwords)) [[unlikely]] return Status::NoSpace;
  for (uint32_t i = 0; i < pad; ++i)
    if (!w.emit(uxa::kMiNoop)) [[unlikely]] return Status::NoSpace;
  uint32_t d1 = (id == BufferId::Color ? uxa::kBuf3dIdColorBack : uxa::kBuf3dIdDepth) | b.pitch;
  if (b.use_fence) d1 |= uxa::kBuf3dUseFence;
  if (b.tiling != Tiling::None) d1 |= uxa::kBuf3dTiledSurface | (b.tiling == Tiling::Y ? uxa::kBuf3dTileWalkY : uxa::kBuf3dTileWalkX);
  const uint32_t dwords[kBufferInfoDwords] = {uxa::k3dstateBufInfoCmd, d1, static_cast<uint32_t>(b.address)};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status check_destination(const DestinationVariables& v) {
  if (!color_format_ok(v.color) || gen2::depth_format_bytes(v.depth) == 0) [[unlikely]] return Status::BadArgument;
  if (v.horizontal_bias > 15 || v.vertical_bias > 15) [[unlikely]] return Status::BadArgument;
  if (v.vertical_line_offset && !v.vertical_line_stride) [[unlikely]] return Status::BadArgument;
  return Status::Ok;
}

uint32_t destination_word(const DestinationVariables& v) {
  return (uint32_t{v.horizontal_bias} << 20) | (uint32_t{v.vertical_bias} << 16) | (uint32_t{static_cast<uint8_t>(v.color)} << 8) |
         (v.depth_is_w ? uxa::kDepthIsW : uxa::kDepthIsZ) | (uint32_t{static_cast<uint8_t>(v.depth)} << 2) |
         (v.vertical_line_stride ? uxa::kVertLineStride1 : 0u) | (v.vertical_line_offset ? uxa::kVertLineStrideOfs1 : 0u);
}

// The independent alpha blend word of the invariant state and the copy: disabled, function add, factors untouched (Mesa).
constexpr uint32_t kIndependentAlphaOff = uxa::k3dstateIndptAlphaBlendCmd | uxa::kDisableIndptAlphaBlend | uxa::kEnableAlphaBlendfunc |
                                          uxa::kAblendfuncAdd;

bool rect_ok(const RenderBuffer& b, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  return w != 0 && h != 0 && x <= b.width && w <= b.width - x && y <= b.height && h <= b.height - y;
}

DrawingRectangle whole(const RenderBuffer& b) {
  DrawingRectangle r;
  r.xmax = b.width - 1;
  r.ymax = b.height - 1;
  return r;
}

}  // namespace

// ---- 4.7 ----

uint32_t color_format_bytes(ColorFormat f) {
  switch (f) {
    case ColorFormat::R8: return 1;
    case ColorFormat::Rgb555:
    case ColorFormat::Rgb565:
    case ColorFormat::Argb4444:
    case ColorFormat::Argb1555: return 2;
    case ColorFormat::Argb8888: return 4;
  }
  return 0;
}

uint32_t depth_format_bytes(DepthFormat f) {
  switch (f) {
    case DepthFormat::Fixed16: return 2;
    case DepthFormat::Fixed24Stencil8: return 4;
  }
  return 0;
}

Status check_render_buffer(const Chip& chip, const RenderBuffer& b, uint32_t cpp) {
  if (!chip.gen2()) [[unlikely]] return Status::Unsupported;
  if (cpp != 1 && cpp != 2 && cpp != 4) [[unlikely]] return Status::BadArgument;
  if (b.width == 0 || b.height == 0 || b.width > kMaxSize || b.height > kMaxSize) [[unlikely]] return Status::BadArgument;
  if (b.pitch == 0 || (b.pitch & 3u) != 0 || b.pitch > kMaxPitch || b.pitch < b.width * cpp) [[unlikely]] return Status::BadArgument;
  if (!address_fits(b.address, b.bytes, kBufferInfoAddressBits)) [[unlikely]] return Status::BadArgument;
  if (uint64_t{b.height - 1} * b.pitch + uint64_t{b.width} * cpp > b.bytes) [[unlikely]] return Status::BadArgument;
  if (b.tiling != Tiling::None) {
    if (b.tiling == Tiling::Y && chip.cannot_render_y()) [[unlikely]] return Status::Unsupported;   // 8: the 85x class
    const uint32_t tile_width = tile_shape(chip, b.tiling).width;
    if (!power_of_two(b.pitch) || tile_width == 0 || b.pitch % tile_width != 0) [[unlikely]] return Status::BadArgument;
  } else if (b.use_fence) [[unlikely]] {
    return Status::BadArgument;
  }
  return Status::Ok;
}

uint32_t buffer_info_padding(const Chip& chip, uint64_t offset) {
  if (!chip.is(ChipClass::I830)) return 0;
  return static_cast<uint32_t>((8 - (offset & 7u)) & 7u);
}

Status emit_buffer_info(const Chip& chip, IntelMemCommandWriter& w, BufferId id, const RenderBuffer& b, uint32_t cpp) {
  Scratch<16> s;
  const Status st = buffer_info_into(chip, s.w, w.count(), id, b, cpp);
  if (st != Status::Ok) [[unlikely]] return st;
  return commit(w, s);
}

Status emit_destination_variables(IntelMemCommandWriter& w, const DestinationVariables& v) {
  const Status st = check_destination(v);
  if (st != Status::Ok) [[unlikely]] return st;
  const uint32_t dwords[2] = {uxa::k3dstateDstBufVarsCmd, destination_word(v)};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_drawing_rectangle_change(IntelMemCommandWriter& w, const DrawingRectangle& rect, bool origin_changed) {
  Scratch<8> s;
  if (origin_changed && !s.w.emit(uxa::kMiFlush | uxa::kMiInhibitRenderCacheFlush)) [[unlikely]] return Status::NoSpace;
  const Status st = emit_drawing_rectangle(s.w, rect);
  if (st != Status::Ok) [[unlikely]] return st;
  return commit(w, s);
}

// ---- 4.1 ----

Status emit_modes1(IntelMemCommandWriter& w, BlendFunc func, BlendFactor src, BlendFactor dst) {
  if (!func_ok(func) || !factor_ok(src) || !factor_ok(dst)) [[unlikely]] return Status::BadArgument;
  return emit_one(w, uxa::k3dstateModes1Cmd | uxa::kEnableColrBlndFunc | (uint32_t{static_cast<uint8_t>(func)} << 16) |
                         uxa::kEnableSrcBlndFactor | (uint32_t{static_cast<uint8_t>(src)} << 6) | uxa::kEnableDstBlndFactor |
                         uint32_t{static_cast<uint8_t>(dst)});
}

Status emit_modes2(IntelMemCommandWriter& w, uint8_t bias, CompareFunc alpha_func, uint8_t alpha_ref) {
  if (!compare_ok(alpha_func)) [[unlikely]] return Status::BadArgument;
  return emit_one(w, uxa::k3dstateModes2Cmd | uxa::kEnableGlobalDepthBias | (uint32_t{bias} << 14) | uxa::kEnableAlphaTestFunc |
                         (uint32_t{static_cast<uint8_t>(alpha_func)} << 9) | uxa::kEnableAlphaRefValue | alpha_ref);
}

Status emit_modes3(IntelMemCommandWriter& w, CompareFunc depth_func, const ShadeModes& shade, CullMode cull) {
  if (!compare_ok(depth_func) || !cull_ok(cull)) [[unlikely]] return Status::BadArgument;
  return emit_one(w, uxa::k3dstateModes3Cmd | uxa::kEnableDepthTestFunc | (uint32_t{static_cast<uint8_t>(depth_func)} << 16) |
                         shade_bits(shade) | uxa::kEnableCullMode | uint32_t{static_cast<uint8_t>(cull)});
}

Status emit_modes4(IntelMemCommandWriter& w, LogicOp op, uint8_t test_mask, uint8_t write_mask) {
  if (static_cast<uint8_t>(op) > 15) [[unlikely]] return Status::BadArgument;
  return emit_one(w, uxa::k3dstateModes4Cmd | uxa::kEnableLogicOpFunc | (uint32_t{static_cast<uint8_t>(op)} << 18) |
                         uxa::kEnableStencilTestMask | (uint32_t{test_mask} << 8) | uxa::kEnableStencilWriteMask | write_mask);
}

Status emit_modes5(IntelMemCommandWriter& w, const Modes5& m) {
  return emit_one(w, uxa::k3dstateModes5Cmd | (m.set_sprite_point ? uxa::kEnableSpritePointTex : 0u) |
                         (m.set_sprite_point && m.sprite_point ? uxa::kSpritePointTexOn : 0u) |
                         (m.flush_render_cache ? uxa::kFlushRenderCache : 0u) | (m.flush_texture_cache ? uxa::kFlushTextureCache : 0u));
}

Status emit_enables1(IntelMemCommandWriter& w, const Enables1& e) {
  return emit_one(w, uxa::k3dstateEnables1Cmd | pair(e.logic_op, uxa::kEnableLogicOp, uxa::kDisableLogicOp) |
                         pair(e.stencil_test, uxa::kEnableStencilTest, uxa::kDisableStencilTest) |
                         pair(e.depth_bias, uxa::kEnableDepthBias, uxa::kDisableDepthBias) |
                         pair(e.specular_add, uxa::kEnableSpecAdd, uxa::kDisableSpecAdd) | pair(e.fog, uxa::kEnableFog, uxa::kDisableFog) |
                         pair(e.alpha_test, uxa::kEnableAlphaTest, uxa::kDisableAlphaTest) |
                         pair(e.color_blend, uxa::kEnableColorBlend, uxa::kDisableColorBlend) |
                         pair(e.depth_test, uxa::kEnableDepthTest, uxa::kDisableDepthTest));
}

Status emit_enables2(IntelMemCommandWriter& w, const Enables2& e) {
  return emit_one(w, uxa::k3dstateEnables2Cmd | pair(e.stencil_write, uxa::kEnableStencilWrite, uxa::kDisableStencilWrite) |
                         pair(e.texture_cache, uxa::kEnableTexCache, uxa::kDisableTexCache) | uxa::kEnableColorMask |
                         (e.write_disable_alpha ? uxa::kWritemaskAlpha : 0u) | (e.write_disable_red ? uxa::kWritemaskRed : 0u) |
                         (e.write_disable_green ? uxa::kWritemaskGreen : 0u) | (e.write_disable_blue ? uxa::kWritemaskBlue : 0u) |
                         pair(e.dither, uxa::kEnableDither, uxa::kDisableDither) |
                         pair(e.color_write, uxa::kEnableColorWrite, uxa::kDisableColorWrite) |
                         pair(e.depth_write, uxa::kEnableDepthWrite, uxa::kDisableDepthWrite));
}

Status emit_stencil_test(IntelMemCommandWriter& w, const StencilTest& s) {
  if (!stencil_op_ok(s.fail) || !stencil_op_ok(s.depth_fail) || !stencil_op_ok(s.pass) || !compare_ok(s.func)) [[unlikely]]
    return Status::BadArgument;
  return emit_one(w, uxa::k3dstateStencilTestCmd | uxa::kEnableStencilParms | (uint32_t{static_cast<uint8_t>(s.fail)} << 20) |
                         (uint32_t{static_cast<uint8_t>(s.depth_fail)} << 17) | (uint32_t{static_cast<uint8_t>(s.pass)} << 14) |
                         uxa::kEnableStencilTestFunc | (uint32_t{static_cast<uint8_t>(s.func)} << 9) | uxa::kEnableStencilRefValue |
                         s.reference);
}

Status emit_independent_alpha_blend(IntelMemCommandWriter& w, const IndependentAlpha& a) {
  if (!func_ok(a.func) || !factor_ok(a.src) || !factor_ok(a.dst)) [[unlikely]] return Status::BadArgument;
  return emit_one(w, uxa::k3dstateIndptAlphaBlendCmd | (a.enable ? uxa::kEnableIndptAlphaBlend : uxa::kDisableIndptAlphaBlend) |
                         uxa::kEnableAlphaBlendfunc | (uint32_t{static_cast<uint8_t>(a.func)} << 16) | uxa::kEnableSrcAblendFactor |
                         (uint32_t{static_cast<uint8_t>(a.src)} << 6) | uxa::kEnableDstAblendFactor | uint32_t{static_cast<uint8_t>(a.dst)});
}

Status emit_raster_rules(IntelMemCommandWriter& w, const RasterRules& r) {
  if (r.line_strip > 2 || r.triangle_fan > 2 || r.triangle_strip > 2) [[unlikely]] return Status::BadArgument;
  return emit_one(w, uxa::k3dstateRasterRulesCmd | uxa::kEnablePointRasterRule | uxa::kOglPointRasterRule |
                         uxa::kEnableLineStripProvokeVrtx | (uint32_t{r.line_strip} << 6) | uxa::kEnableTriFanProvokeVrtx |
                         (uint32_t{r.triangle_fan} << 3) | uxa::kEnableTriStripProvokeVrtx | r.triangle_strip);
}

Status emit_antialiasing(IntelMemCommandWriter& w, uint8_t end_cap, uint8_t region, bool enable) {
  if (end_cap > 3 || region > 3) [[unlikely]] return Status::BadArgument;
  return emit_one(w, uxa::k3dstateAaCmd | uxa::kAaLineEcaarWidthEnable | (uint32_t{end_cap} << 14) | uxa::kAaLineRegionWidthEnable |
                         (uint32_t{region} << 6) | (enable ? uxa::kAaLineEnable : uxa::kAaLineDisable));
}

// ---- 4.6 ----

uint32_t coord_dwords(CoordFormat f) {
  switch (f) {
    case CoordFormat::Float1: return 1;
    case CoordFormat::Float2: return 2;
    case CoordFormat::Float3: return 3;
    case CoordFormat::Float4: return 4;
  }
  return 0;
}

bool vertex_format_valid(const VertexFormat& f) {
  if (!position_ok(f.position) || f.coord_sets > kUnits) return false;
  for (uint32_t k = 0; k < f.coord_sets; ++k)
    if (coord_dwords(f.coords[k]) == 0) return false;
  return true;
}

uint32_t vertex_dwords(const VertexFormat& f) {
  if (!vertex_format_valid(f)) return 0;
  uint32_t n = position_dwords(f.position) + f.point_width + f.diffuse + f.specular_fog;
  for (uint32_t k = 0; k < f.coord_sets; ++k) n += coord_dwords(f.coords[k]);
  return n;
}

uint32_t vft0_word(const VertexFormat& f) {
  return uxa::k3dstateVft0Cmd | (f.point_width ? uxa::kVft0PointWidth : 0u) | (f.coord_sets << uxa::kVft0TexCountShift) |
         (f.specular_fog ? uxa::kVft0Spec : 0u) | (f.diffuse ? uxa::kVft0Diffuse : 0u) |
         (uint32_t{static_cast<uint8_t>(f.position)} << 1);
}

uint32_t vft1_word(const VertexFormat& f) {
  uint32_t d = uxa::k3dstateVertexFormat2Cmd;
  for (uint32_t k = 0; k < f.coord_sets && k < kUnits; ++k) d |= (uint32_t{static_cast<uint8_t>(f.coords[k])} & 3u) << (2 * k);
  return d;
}

Status emit_vertex_format(IntelMemCommandWriter& w, const VertexFormat& f) {
  if (!vertex_format_valid(f)) [[unlikely]] return Status::BadArgument;
  const uint32_t dwords[2] = {vft0_word(f), vft1_word(f)};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

bool pack_vertex(const VertexFormat& f, const Vertex& v, ArrayView<uint32_t> out) {
  const uint32_t n = gen2::vertex_dwords(f);
  if (n == 0 || out.size() < n) [[unlikely]] return false;
  uint32_t i = 0;
  out[i++] = float_bits(v.x);
  out[i++] = float_bits(v.y);
  switch (f.position) {
    case PositionFormat::Xyz: out[i++] = float_bits(v.z); break;
    case PositionFormat::Xyzw:
      out[i++] = float_bits(v.z);
      out[i++] = float_bits(v.w);
      break;
    case PositionFormat::Xyw: out[i++] = float_bits(v.w); break;
    case PositionFormat::Xy: break;
  }
  if (f.point_width) out[i++] = float_bits(v.point_width);
  if (f.diffuse) out[i++] = v.diffuse;
  if (f.specular_fog) out[i++] = (v.specular & 0x00FFFFFFu) | (uint32_t{v.fog} << 24);
  for (uint32_t k = 0; k < f.coord_sets; ++k)
    for (uint32_t c = 0; c < coord_dwords(f.coords[k]); ++c) out[i++] = float_bits(v.coords[k][c]);
  return true;
}

// ---- 4.2 ----

uint32_t s2_word(uint32_t coord_sets) { return (coord_sets > kUnits ? kUnits : coord_sets) << 12; }

uint32_t s3_word(const S3State& s, const VertexFormat& f) {
  return (point_width_field(s.point_width) << uxa::kS3PointWidthShift) | (line_width_field(s.line_width) << uxa::kS3LineWidthShift) |
         (s.shade.flat_alpha ? 1u << uxa::kS3AlphaShadeModeShift : 0u) | (s.shade.flat_fog ? 1u << uxa::kS3FogShadeModeShift : 0u) |
         (s.shade.flat_specular ? 1u << uxa::kS3SpecShadeModeShift : 0u) |
         (s.shade.flat_color ? 1u << uxa::kS3ColorShadeModeShift : 0u) |
         ((uint32_t{static_cast<uint8_t>(s.cull)} & 3u) << uxa::kS3CullModeShift) | (f.point_width ? uxa::kS3PointWidthPresent : 0u) |
         (f.specular_fog ? uxa::kS3SpecFogPresent : 0u) | (f.diffuse ? uxa::kS3DiffusePresent : 0u) |
         ((uint32_t{static_cast<uint8_t>(f.position)} & 7u) << uxa::kS3PositionShift) | (s.specular_add ? uxa::kS3EnableSpecAdd : 0u) |
         (s.fog ? uxa::kS3EnableFog : 0u) | (s.local_depth_bias ? uxa::kS3EnableLocalDepthBias : 0u) |
         (s.sprite_points ? uxa::kS3EnableSpritePoint : 0u) | (s.antialiasing ? uxa::kS3EnableAntialiasing : 0u);
}

bool s8_word(const S8State& s, uint32_t* word) {
  if (!compare_ok(s.alpha_func) || !compare_ok(s.depth_func) || !func_ok(s.blend_func) || !factor_ok(s.src) || !factor_ok(s.dst)) [[unlikely]]
    return false;
  *word = (s.alpha_test ? uxa::kS8EnableAlphaTest : 0u) | (uint32_t{static_cast<uint8_t>(s.alpha_func)} << uxa::kS8AlphaTestFuncShift) |
          (uint32_t{s.alpha_reference} << uxa::kS8AlphaRefvalueShift) | (s.depth_test ? uxa::kS8EnableDepthTest : 0u) |
          (uint32_t{static_cast<uint8_t>(s.depth_func)} << uxa::kS8DepthTestFuncShift) | (s.blend ? uxa::kS8EnableColorBlend : 0u) |
          (uint32_t{static_cast<uint8_t>(s.blend_func)} << uxa::kS8ColorBlendFuncShift) |
          (uint32_t{static_cast<uint8_t>(s.src)} << uxa::kS8SrcBlendFactorShift) |
          (uint32_t{static_cast<uint8_t>(s.dst)} << uxa::kS8DstBlendFactorShift) | (s.depth_write ? uxa::kS8EnableDepthBufferWrite : 0u) |
          (s.color_write ? uxa::kS8EnableColorBufferWrite : 0u);
  return true;
}

Status emit_load_state_immediate1(IntelMemCommandWriter& w, const Immediate1& s) {
  uint32_t dwords[5] = {};
  uint32_t n = 1, mask = 0;
  const bool present[4] = {s.has_s2, s.has_s3, s.has_s7, s.has_s8};
  const uint32_t index[4] = {2, 3, 7, 8};
  const uint32_t value[4] = {s.s2, s.s3, s.s7, s.s8};
  for (uint32_t i = 0; i < 4; ++i) {
    if (!present[i]) continue;
    mask |= 1u << (4 + index[i]);
    dwords[n++] = value[i];
  }
  if (n == 1) [[unlikely]] return Status::BadArgument;
  if (s.has_s7 && (s.s7 & ~1u) != 0) [[unlikely]] return Status::BadArgument;   // S7 has only the logic op bit (4.2)
  dwords[0] = uxa::k3dstateLoadStateImmediate1 | mask | (n - 2);
  return emit_all(w, ArrayView<const uint32_t>(dwords, n));
}

// ---- 4.4 ----

bool blend_op_defined(BlendOp op) {
  switch (op) {
    case BlendOp::Arg1:
    case BlendOp::Arg2:
    case BlendOp::Modulate:
    case BlendOp::Add:
    case BlendOp::AddSigned:
    case BlendOp::Blend:
    case BlendOp::Subtract:
    case BlendOp::Dot3:
    case BlendOp::Dot4: return true;
    default: return false;   // BLEND_AND_ADD and the MODULATE_AND_ADD forms are named only (10)
  }
}

Status emit_blend_pipe(IntelMemCommandWriter& w, uint32_t stage, Pipe pipe, const BlendPipe& p, bool last) {
  if (stage >= kUnits || static_cast<uint8_t>(pipe) > 2) [[unlikely]] return Status::BadArgument;
  if (p.scale > 2 || !source_ok(p.arg0.source) || !source_ok(p.arg1.source) || !source_ok(p.arg2.source)) [[unlikely]]
    return Status::BadArgument;
  if (!blend_op_defined(p.op)) [[unlikely]] return Status::Unsupported;
  // The kill pipe has one operation, ARG2 = kill the pixel (4.4).
  if (pipe == Pipe::Kill && p.op != BlendOp::Arg2) [[unlikely]] return Status::BadArgument;
  uint32_t dwords[4] = {op_word(stage, pipe, p, last)};
  uint32_t n = 1;
  const uint32_t reads = args_read(p.op);
  if (reads & 1u) dwords[n++] = arg_word(stage, pipe, 0, p.arg0);
  if (reads & 2u) dwords[n++] = arg_word(stage, pipe, 1, p.arg1);
  if (reads & 4u) dwords[n++] = arg_word(stage, pipe, 2, p.arg2);
  return emit_all(w, ArrayView<const uint32_t>(dwords, n));
}

Status emit_blend_stage(IntelMemCommandWriter& w, uint32_t index, const BlendStage& s) {
  Scratch<8> sc;
  Status st = emit_blend_pipe(sc.w, index, Pipe::Color, s.color, s.last);
  if (st == Status::Ok) st = emit_blend_pipe(sc.w, index, Pipe::Alpha, s.alpha, s.last);
  if (st != Status::Ok) [[unlikely]] return st;
  return commit(w, sc);
}

Status emit_stage_color_factor(IntelMemCommandWriter& w, uint32_t stage, uint32_t argb) {
  if (stage >= kUnits) [[unlikely]] return Status::BadArgument;
  const uint32_t dwords[2] = {uxa::kCmd3d | (0x1du << 24) | ((0x90u + stage) << 16), argb};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_color_factor(IntelMemCommandWriter& w, uint32_t argb) {
  const uint32_t dwords[2] = {uxa::k3dstateColorFactorCmd, argb};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status blend_stage_words(const BlendStage& s, uint32_t* tbc, uint32_t* tba) {
  if (s.color.scale > 2 || s.alpha.scale > 2) [[unlikely]] return Status::BadArgument;
  const BlendPipe* pipes[2] = {&s.color, &s.alpha};
  for (const BlendPipe* p : pipes) {
    if (!blend_op_defined(p->op) || p->op == BlendOp::Blend) [[unlikely]] return Status::Unsupported;   // no argument 3/0 select
    const uint32_t reads = args_read(p->op);
    if ((reads & 2u) && !compact_source_ok(p->arg1.source)) [[unlikely]] return Status::Unsupported;
    if ((reads & 4u) && !compact_source_ok(p->arg2.source)) [[unlikely]] return Status::Unsupported;
  }
  // TBnA has no replicate-alpha bits (an alpha argument is its own alpha).
  const uint32_t ra = args_read(s.alpha.op);
  if (((ra & 2u) && s.alpha.arg1.replicate_alpha) || ((ra & 4u) && s.alpha.arg2.replicate_alpha)) [[unlikely]] return Status::Unsupported;
  auto arg_bits = [](const BlendArg& a, uint32_t select_shift, bool replicate) {
    return (uint32_t{static_cast<uint8_t>(a.source)} << select_shift) | (a.invert ? 1u << (select_shift + 4) : 0u) |
           (replicate && a.replicate_alpha ? 1u << (select_shift + 5) : 0u);
  };
  auto pipe_bits = [&](const BlendPipe& p, bool replicate) {
    uint32_t d = (uint32_t{p.scale} << 29) | (uint32_t{static_cast<uint8_t>(p.op)} << 25) | (p.accumulate ? 1u << 24 : 0u);
    const uint32_t reads = args_read(p.op);
    if (reads & 2u) d |= arg_bits(p.arg1, 6, replicate);
    if (reads & 4u) d |= arg_bits(p.arg2, 12, replicate);
    return d;
  };
  *tbc = (s.last ? 1u << 31 : 0u) | pipe_bits(s.color, true);
  *tba = pipe_bits(s.alpha, false);   // bit 31 (counter stage) stays 0: its select bits have no position (10)
  return Status::Ok;
}

BlendStage diffuse_stage() {
  BlendStage s;
  s.color.op = BlendOp::Arg1;
  s.color.arg1.source = BlendSource::Diffuse;
  s.alpha.op = BlendOp::Arg1;
  s.alpha.arg1.source = BlendSource::Diffuse;
  s.last = true;
  return s;
}

namespace {

bool texenv_scale(uint32_t scale, uint8_t* code) {
  switch (scale) {
    case 1: *code = 0; return true;
    case 2: *code = 1; return true;
    case 4: *code = 2; return true;
    default: return false;
  }
}

BlendOp texenv_op(TexEnvMode m) {
  switch (m) {
    case TexEnvMode::Replace: return BlendOp::Arg1;
    case TexEnvMode::Modulate: return BlendOp::Modulate;
    case TexEnvMode::Add: return BlendOp::Add;
    case TexEnvMode::AddSigned: return BlendOp::AddSigned;
    case TexEnvMode::Interpolate: return BlendOp::Blend;
    case TexEnvMode::Subtract: return BlendOp::Subtract;
    case TexEnvMode::Dot3Rgb: return BlendOp::Dot3;
    case TexEnvMode::Dot3Rgba: return BlendOp::Dot4;
  }
  return BlendOp::Arg1;
}

// One OpenGL source and operand as a hardware argument. False for a value outside the enumerations.
bool texenv_arg(TexEnvSource src, TexEnvOperand operand, bool alpha_pipe, uint32_t unit, bool first, uint8_t alpha_one_units,
                BlendArg* out, bool* stage_factor) {
  BlendArg a;
  uint32_t texel_unit = kUnits;
  switch (src) {
    case TexEnvSource::Texture: texel_unit = unit; break;
    case TexEnvSource::Texture0: texel_unit = 0; break;
    case TexEnvSource::Texture1: texel_unit = 1; break;
    case TexEnvSource::Texture2: texel_unit = 2; break;
    case TexEnvSource::Texture3: texel_unit = 3; break;
    case TexEnvSource::Constant:
      a.source = BlendSource::StageFactor;
      *stage_factor = true;
      break;
    case TexEnvSource::PrimaryColor: a.source = BlendSource::Diffuse; break;
    case TexEnvSource::Previous: a.source = first ? BlendSource::Diffuse : BlendSource::Current; break;
    default: return false;
  }
  if (texel_unit < kUnits) a.source = static_cast<BlendSource>(static_cast<uint8_t>(BlendSource::Texel0) + texel_unit);
  bool use_alpha = false;
  switch (operand) {
    case TexEnvOperand::SrcColor: break;
    case TexEnvOperand::OneMinusSrcColor: a.invert = true; break;
    case TexEnvOperand::SrcAlpha: use_alpha = true; break;
    case TexEnvOperand::OneMinusSrcAlpha:
      use_alpha = true;
      a.invert = true;
      break;
    default: return false;
  }
  if (alpha_pipe && !use_alpha) return false;   // the alpha side takes only alpha operands
  if (use_alpha && !alpha_pipe) a.replicate_alpha = true;
  // An alpha-less surface sampled through its alpha twin: its alpha is one (5).
  if (use_alpha && texel_unit < kUnits && (alpha_one_units & (1u << texel_unit)) != 0) {
    a.source = BlendSource::One;
    a.replicate_alpha = false;
  }
  *out = a;
  return true;
}

uint32_t texenv_args(TexEnvMode m) {
  switch (m) {
    case TexEnvMode::Replace: return 1;
    case TexEnvMode::Interpolate: return 3;
    default: return 2;
  }
}

bool texenv_pipe(TexEnvMode mode, const TexEnvSource (&src)[3], const TexEnvOperand (&opnd)[3], uint32_t scale, bool alpha_pipe,
                 uint32_t unit, bool first, uint8_t alpha_one_units, BlendPipe* out, bool* stage_factor) {
  BlendPipe p;
  p.op = texenv_op(mode);
  if (!texenv_scale(scale, &p.scale)) return false;
  BlendArg* hw[3] = {&p.arg1, &p.arg2, &p.arg0};   // source 0 -> ARG1, 1 -> ARG2, 2 -> ARG0 (4.4)
  for (uint32_t i = 0; i < texenv_args(mode); ++i)
    if (!texenv_arg(src[i], opnd[i], alpha_pipe, unit, first, alpha_one_units, hw[i], stage_factor)) return false;
  *out = p;
  return true;
}

// DOT4 (DOT3_RGBA) also multiplies the arguments' alpha channels (4.4). A colour operand of a map whose alpha is forced to one (an
// XRGB or RGB-only DXT1 surface sampled through its alpha twin) would feed the twin's undefined alpha into the sum: the ONE substitute
// exists only for alpha operands.
bool dot4_reads_forced_alpha(const TexEnvCombine& env, uint32_t unit, uint8_t alpha_one_units) {
  for (uint32_t i = 0; i < 2; ++i) {
    const TexEnvOperand o = env.rgb_operand[i];
    if (o != TexEnvOperand::SrcColor && o != TexEnvOperand::OneMinusSrcColor) continue;
    uint32_t t = kUnits;
    switch (env.rgb_source[i]) {
      case TexEnvSource::Texture: t = unit; break;
      case TexEnvSource::Texture0: t = 0; break;
      case TexEnvSource::Texture1: t = 1; break;
      case TexEnvSource::Texture2: t = 2; break;
      case TexEnvSource::Texture3: t = 3; break;
      default: break;
    }
    if (t < kUnits && (alpha_one_units & (1u << t)) != 0) return true;
  }
  return false;
}

}  // namespace

Status texenv_stage(const TexEnvCombine& env, uint32_t unit, bool first, bool last, uint8_t alpha_one_units, TexEnvStage* out) {
  if (unit >= kUnits || static_cast<uint8_t>(env.rgb) > static_cast<uint8_t>(TexEnvMode::Dot3Rgba)) [[unlikely]] return Status::BadArgument;
  if (env.alpha == TexEnvMode::Dot3Rgb || env.alpha == TexEnvMode::Dot3Rgba ||
      static_cast<uint8_t>(env.alpha) > static_cast<uint8_t>(TexEnvMode::Dot3Rgba)) [[unlikely]]
    return Status::BadArgument;
  if (env.rgb == TexEnvMode::Dot3Rgba && dot4_reads_forced_alpha(env, unit, alpha_one_units)) [[unlikely]] return Status::Unsupported;
  TexEnvStage r;
  if (!texenv_pipe(env.rgb, env.rgb_source, env.rgb_operand, env.rgb_scale, false, unit, first, alpha_one_units, &r.stage.color,
                   &r.uses_stage_factor)) [[unlikely]]
    return Status::BadArgument;
  if (env.rgb == TexEnvMode::Dot3Rgba) {
    // 4.4: DOT4 of three factor arguments with the factor at 0.5 gives 0 on the alpha pipe; the alpha mode is not used.
    uint8_t unused = 0;
    if (!texenv_scale(env.alpha_scale, &unused)) [[unlikely]] return Status::BadArgument;
    r.stage.alpha.op = BlendOp::Dot4;
    r.stage.alpha.arg0.source = r.stage.alpha.arg1.source = r.stage.alpha.arg2.source = BlendSource::Factor;
    r.needs_half_factor = true;
  } else if (!texenv_pipe(env.alpha, env.alpha_source, env.alpha_operand, env.alpha_scale, true, unit, first, alpha_one_units,
                          &r.stage.alpha, &r.uses_stage_factor)) [[unlikely]] {
    return Status::BadArgument;
  }
  r.stage.last = last;
  *out = r;
  return Status::Ok;
}

// ---- 5, 4.3 ----

Status texel_code(const Chip& chip, TextureFormat f, TexelCode* out) {
  TexelCode c;
  switch (f) {
    case TextureFormat::I8: c = {1, 0, false}; break;
    case TextureFormat::L8: c = {1, 1, false}; break;
    case TextureFormat::A8: c = {1, 4, false}; break;
    case TextureFormat::Rgb565: c = {2, 0, false}; break;
    case TextureFormat::Argb1555: c = {2, 1, false}; break;
    case TextureFormat::Argb4444: c = {2, 2, false}; break;
    case TextureFormat::Ay88: c = {2, 3, false}; break;
    case TextureFormat::Argb8888: c = {3, 0, false}; break;
    case TextureFormat::Abgr8888: c = {3, 1, false}; break;
    // 5: native only on the 865G; elsewhere the alpha twin with alpha forced to one.
    case TextureFormat::Xrgb8888: c = chip.is(ChipClass::I865) ? TexelCode{3, 2, false} : TexelCode{3, 0, true}; break;
    case TextureFormat::Xbgr8888: c = chip.is(ChipClass::I865) ? TexelCode{3, 3, false} : TexelCode{3, 1, true}; break;
    case TextureFormat::YcrcbSwapY: c = {5, 0, false}; break;
    case TextureFormat::YcrcbNormal: c = {5, 1, false}; break;
    case TextureFormat::YcrcbSwapUv: c = {5, 2, false}; break;
    case TextureFormat::YcrcbSwapUvY: c = {5, 3, false}; break;
    case TextureFormat::Dxt1: c = {6, 0, false}; break;
    case TextureFormat::Dxt1Rgb: c = {6, 0, true}; break;
    case TextureFormat::Dxt23: c = {6, 1, false}; break;
    case TextureFormat::Dxt45: c = {6, 2, false}; break;
    default: return Status::Unsupported;   // no Gen2 surface format (5)
  }
  *out = c;
  return Status::Ok;
}

Status map_words(const Chip& chip, const MapDesc& m, MapWords* out) {
  if (!chip.gen2()) [[unlikely]] return Status::Unsupported;
  if (m.layout == nullptr) [[unlikely]] return Status::BadArgument;
  const TextureLayout& l = *m.layout;
  TexelCode code;
  const Status cs = texel_code(chip, l.desc.format, &code);
  if (cs != Status::Ok) [[unlikely]] return cs;
  const TextureFormatInfo fi = texture_format_info(l.desc.format);
  const bool cube = l.desc.kind == TextureKind::Cube;
  if (l.desc.kind == TextureKind::Volume || l.desc.kind == TextureKind::Tex1D) [[unlikely]] return Status::Unsupported;
  if (l.desc.levels == 0 || m.base_level >= l.desc.levels) [[unlikely]] return Status::BadArgument;
  if (cube && m.base_level != 0 && m.mip != MipFilter::None) [[unlikely]] return Status::BadArgument;
  if ((m.min != TexFilter::Nearest && m.min != TexFilter::Linear) || (m.mag != TexFilter::Nearest && m.mag != TexFilter::Linear)) [[unlikely]]
    return Status::BadArgument;
  if (m.mip != MipFilter::None && m.mip != MipFilter::Nearest && m.mip != MipFilter::Linear) [[unlikely]] return Status::BadArgument;
  if (m.max_anisotropy == 0 || m.lod_bias != m.lod_bias || m.min_lod != m.min_lod || m.max_lod != m.max_lod) [[unlikely]]
    return Status::BadArgument;
  if (m.vertical_line_offset && !m.vertical_line_stride) [[unlikely]] return Status::BadArgument;
  // Pitch: dwords - 1 in TMnS2 31:21, at least the layout's.
  if (m.pitch < l.pitch || (m.pitch & 3u) != 0 || m.pitch > kMaxPitch) [[unlikely]] return Status::BadArgument;
  if (m.tiling != Tiling::None) {
    const uint32_t tw = tile_shape(chip, m.tiling).width;
    if (!power_of_two(m.pitch) || tw == 0 || m.pitch % tw != 0) [[unlikely]] return Status::BadArgument;
  } else if (m.use_fence) [[unlikely]] {
    return Status::BadArgument;
  }
  // The whole tree with this pitch inside the bound bytes, below 4 GiB.
  const uint64_t tree = uint64_t{l.rows} * m.pitch;
  if (!address_fits(m.address, m.bytes, kBufferInfoAddressBits) || tree > m.bytes) [[unlikely]] return Status::BadArgument;
  uint64_t offset = 0;
  if (!image_offset(l, m.pitch, m.base_level, 0, &offset)) [[unlikely]] return Status::BadArgument;
  if (m.base_level != 0 && m.tiling != Tiling::None) {
    // A tiled tree's base image must start a tile row for the address to name it.
    ImagePosition p;
    if (!image_position(l, m.base_level, 0, &p)) [[unlikely]] return Status::BadArgument;
    const uint32_t rows = fi.compressed ? p.y * 4 : p.y;
    if (p.x != 0 || rows % tile_shape(chip, m.tiling).height != 0) [[unlikely]] return Status::BadArgument;
  }
  const uint64_t base = m.address + offset;
  if ((base & 3u) != 0) [[unlikely]] return Status::BadArgument;
  const uint32_t width = minify(l.desc.width, m.base_level), height = minify(l.desc.height, m.base_level);

  // LOD (4.3), in the levels that exist above the base.
  const uint32_t top = l.desc.levels - 1 - m.base_level;
  const float min_lod = clampf(m.min_lod, 0.0f, static_cast<float>(kMaxLod));
  const uint32_t min16 = min_u32(static_cast<uint32_t>(min_lod * 16.0f), min_u32(kMaxLod16, top * 16));
  uint32_t min_ceil = static_cast<uint32_t>(min_lod);
  if (static_cast<float>(min_ceil) < min_lod) ++min_ceil;
  min_ceil = min_u32(min_ceil, top);
  const bool new_lod = !chip.i830_class();   // 855GM and 865G (the 85x class follows them)
  uint32_t s3_lod = 0;
  bool preclamp = false;
  if (new_lod) {
    const uint32_t max4 = max_u32(min_u32(static_cast<uint32_t>(clampf(m.max_lod, 0.0f, 11.75f) * 4.0f), min_u32(kMaxLod4, top * 4)),
                                  min_ceil * 4);
    s3_lod = max4 << uxa::kTm0s3MinMipShift;
    preclamp = true;
  } else {
    const uint32_t maxl = max_u32(min_u32(static_cast<uint32_t>(clampf(m.max_lod, 0.0f, static_cast<float>(kMaxLod)) + 0.5f), top), min_ceil);
    s3_lod = maxl << 5;   // mesa-amber MIN_MIP_SHIFT_830; overlaps bits 10:9 of the minimum LOD as Mesa writes it (10)
  }
  const float bias16 = m.lod_bias * 16.0f;
  const int32_t bias = bias16 <= static_cast<float>(kMinBias) ? kMinBias : bias16 >= static_cast<float>(kMaxBias) ? kMaxBias : static_cast<int32_t>(bias16);

  uint32_t min = static_cast<uint32_t>(m.min), mag = static_cast<uint32_t>(m.mag), mip = static_cast<uint32_t>(m.mip);
  if (m.max_anisotropy > 1) {   // 4.3: both filters anisotropic, mip filter nearest (at most 2x on these chips)
    min = mag = uxa::kFilterAnisotropic;
    mip = uxa::kMipfilterNearest;
  }

  MapWords r;
  r.tm[0] = static_cast<uint32_t>(base) | (m.use_fence ? uxa::kTm0s0UseFence : 0u);
  r.tm[1] = ((height - 1) << uxa::kTm0s1HeightShift) | ((width - 1) << uxa::kTm0s1WidthShift) |
            (uint32_t{code.surface} << uxa::kTm0s1MapsurfFormatShift) | (uint32_t{code.texel} << uxa::kTm0s1MtFormatShift) |
            (fi.yuv422 ? uxa::kTm0s1ColorspaceConversion : 0u) | (m.tiling != Tiling::None ? uxa::kTm0s1TiledSurface : 0u) |
            (m.tiling == Tiling::Y ? uxa::kTm0s1TileWalk : 0u);
  r.tm[2] = ((m.pitch / 4 - 1) << uxa::kTm0s2PitchShift) | uxa::kTm0s2CubeFaceEnaMask | (cube ? uxa::kTm0s2Map3dCube : uxa::kTm0s2Map2d) |
            (m.vertical_line_stride ? uxa::kTm0s2VerticalLineStride : 0u) |
            (m.vertical_line_offset ? uxa::kTm0s2VeritcalLineStrideOff : 0u) | (preclamp ? 1u : 0u);
  r.tm[3] = (mip << uxa::kTm0s3MipFilterShift) | (mag << uxa::kTm0s3MagFilterShift) | (min << uxa::kTm0s3MinFilterShift) |
            ((static_cast<uint32_t>(bias) << uxa::kTm0s3LodBiasShift) & uxa::kTm0s3LodBiasMask) | (min16 << uxa::kTm0s3MaxMipShift) |
            s3_lod;
  r.tm[4] = m.border_argb;
  r.alpha_one = code.alpha_one;
  *out = r;
  return Status::Ok;
}

Status emit_load_state_immediate2(IntelMemCommandWriter& w, const Immediate2& s) {
  uint32_t dwords[1 + 1 + 2 * kUnits + 5 * kUnits] = {};
  uint32_t n = 1, mask = 0;
  if (s.has_factor) {
    mask |= uxa::kLoadGlobalColorFactor;
    dwords[n++] = s.factor;
  }
  for (uint32_t i = 0; i < kUnits; ++i) {
    if (!s.has_stage[i]) continue;
    mask |= 1u << (7 + i);
    dwords[n++] = s.tbc[i];
    dwords[n++] = s.tba[i];
  }
  for (uint32_t i = 0; i < kUnits; ++i) {
    if (!s.has_map[i]) continue;
    mask |= 1u << (11 + i);
    for (uint32_t word : s.tm[i]) dwords[n++] = word;
  }
  if (n == 1) [[unlikely]] return Status::BadArgument;
  dwords[0] = uxa::k3dstateLoadStateImmediate2 | mask | (n - 2);
  return emit_all(w, ArrayView<const uint32_t>(dwords, n));
}

// ---- 4.5 ----

Status emit_map_coord_set(IntelMemCommandWriter& w, const CoordSet& c) {
  if (c.unit >= kUnits || static_cast<uint8_t>(c.type) > 2 || !coord_mode_ok(c.u) || !coord_mode_ok(c.v)) [[unlikely]] return Status::BadArgument;
  return emit_one(w, uxa::k3dstateMapCoordSetCmd | (c.unit << 16) | uxa::kEnableTexcoordParams |
                         (c.normalized ? uxa::kTexcoordsAreNormal : uxa::kTexcoordsAreInTexelunits) |
                         (uint32_t{static_cast<uint8_t>(c.type)} << 11) | uxa::kEnableAddrVCntl | (uint32_t{static_cast<uint8_t>(c.v)} << 4) |
                         uxa::kEnableAddrUCntl | uint32_t{static_cast<uint8_t>(c.u)});
}

Status emit_coord_set_bindings(IntelMemCommandWriter& w, const uint8_t (&sources)[kUnits]) {
  uint32_t d1 = 0;
  for (uint32_t n = 0; n < kUnits; ++n) {
    const uint8_t s = sources[n];
    if (s != uxa::kTexcoordsrcKeep && s != uxa::kTexcoordsrcDefault && (s < uxa::kTexcoordsrcVtxset0 || s > uxa::kTexcoordsrcVtxset3)) [[unlikely]]
      return Status::BadArgument;
    d1 |= uint32_t{s} << (4 * n);
  }
  const uint32_t dwords[2] = {uxa::k3dstateMapCoordSetbindCmd, d1};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_map_texture_stream(IntelMemCommandWriter& w, uint32_t unit, uint32_t set, uint32_t index) {
  if (unit >= kUnits || set >= kUnits || index >= kUnits) [[unlikely]] return Status::BadArgument;
  return emit_one(w, uxa::k3dstateMapTexStreamCmd | (unit << 16) | uxa::kDisableTexStreamBump | uxa::kEnableTexStreamCoordSet | (set << 4) |
                         uxa::kEnableTexStreamMapIdx | index);
}

Status emit_map_cube(IntelMemCommandWriter& w, uint32_t unit, bool cube) {
  if (unit >= kUnits) [[unlikely]] return Status::BadArgument;
  constexpr uint32_t kAllFaces = uxa::kCubeNegxEnable | uxa::kCubePosxEnable | uxa::kCubeNegyEnable | uxa::kCubePosyEnable |
                                 uxa::kCubeNegzEnable | uxa::kCubePoszEnable;
  return emit_one(w, uxa::k3dstateMapCube | (unit << 16) | (cube ? kAllFaces : 0u));
}

Status emit_map_coord_transform_disabled(IntelMemCommandWriter& w, uint32_t set) {
  if (set >= kUnits) [[unlikely]] return Status::BadArgument;
  const uint32_t dwords[2] = {uxa::k3dstateMapCoordTransform, uxa::kDisableTexTransform | (set << 29)};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

// ---- 4.8, 4.9 ----

Status emit_fog_mode(IntelMemCommandWriter& w, FogFunction function, bool source_w, uint32_t c1, uint32_t c2, uint32_t density) {
  if (static_cast<uint8_t>(function) > 3 || c1 > 0xFFFF || c2 >= 0x80000000u || density >= 0x80000000u) [[unlikely]] return Status::BadArgument;
  const uint32_t dwords[4] = {uxa::k3dstateFogModeCmd,
                              uxa::kFogfuncEnable | (uint32_t{static_cast<uint8_t>(function)} << 28) |
                                  (source_w ? uxa::kFogsrcIndexW : uxa::kFogsrcIndexZ) | uxa::kFogLinearConst | uxa::kEnableFogDensity |
                                  (c1 << 4),
                              c2, density};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_vertex_transform_disabled(IntelMemCommandWriter& w) {
  const uint32_t dwords[2] = {uxa::k3dstateVertexTransform, uxa::kDisableViewportTransform | uxa::kDisablePerspectiveDivide};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

Status emit_w_state(IntelMemCommandWriter& w, float far_w) {
  if (far_w != far_w) [[unlikely]] return Status::BadArgument;
  const uint32_t dwords[3] = {uxa::k3dstateWStateCmd, uxa::kMagicWStateDword1, float_bits(far_w)};
  return emit_all(w, ArrayView<const uint32_t>(dwords));
}

// ---- 6 ----

namespace {

Status invariant_into(IntelMemCommandWriter& w, bool color_blend) {
  Status s = emit_default_values(w, 0, 0, 0.0f);                                                  // 1
  if (s == Status::Ok) s = gen2::emit_fog_mode(w, FogFunction::PerVertex, false, 0, 0, 0);         // 2
  for (uint32_t unit = 0; unit < kUnits && s == Status::Ok; ++unit) {                              // 3
    s = emit_map_texture_stream(w, unit, unit, unit);
    if (s == Status::Ok) s = emit_map_coord_transform_disabled(w, unit);
    if (s == Status::Ok) s = emit_map_cube(w, unit, false);
  }
  const uint8_t bindings[kUnits] = {8, 9, 10, 11};
  if (s == Status::Ok) s = emit_coord_set_bindings(w, bindings);                                  // 4
  if (s == Status::Ok) s = emit_raster_rules(w, RasterRules{});                                    // 5
  if (s == Status::Ok) s = emit_scissor_enable(w, false);
  if (s == Status::Ok) s = emit_vertex_transform_disabled(w);
  if (s == Status::Ok) s = emit_w_state(w, 1.0f);
  if (s == Status::Ok) s = emit_one(w, kIndependentAlphaOff);                                      // 6
  if (s == Status::Ok) s = emit_constant_blend_color(w, 0);
  if (s == Status::Ok) s = emit_modes1(w, BlendFunc::Add, BlendFactor::One, BlendFactor::Zero);
  Enables1 e1;
  e1.color_blend = color_blend;
  if (s == Status::Ok) s = emit_enables1(w, e1);                                                   // 7
  if (s == Status::Ok) s = emit_enables2(w, Enables2{});
  if (s == Status::Ok) s = emit_stipple(w, false, 0);                                              // 8
  if (s == Status::Ok) s = emit_color_factor(w, 0x80808080u);
  if (s == Status::Ok) s = emit_blend_stage(w, 0, diffuse_stage());                                // 9
  return s;
}

}  // namespace

Status emit_invariant_state(IntelMemCommandWriter& w, bool color_blend) {
  Scratch<96> s;
  const Status st = invariant_into(s.w, color_blend);
  if (st != Status::Ok) [[unlikely]] return st;
  return commit(w, s);
}

Status emit_draw_state(const Chip& chip, IntelMemCommandWriter& w, const DrawState& d) {
  if (!chip.gen2()) [[unlikely]] return Status::Unsupported;
  if (d.stages == 0 || d.stages > kUnits) [[unlikely]] return Status::BadArgument;
  if (!vertex_format_valid(d.vertex)) [[unlikely]] return Status::BadArgument;
  const uint32_t ccpp = gen2::color_format_bytes(d.destination.color);
  if (ccpp == 0) [[unlikely]] return Status::BadArgument;
  Scratch<320> s;
  IntelMemCommandWriter& o = s.w;
  const uint64_t base = w.count();
  Status st = emit_raster_rules(o, d.raster);
  if (st == Status::Ok) st = emit_modes1(o, d.blend_func, d.src, d.dst);
  if (st == Status::Ok) st = emit_modes2(o, d.global_depth_bias, d.alpha_func, d.alpha_reference);
  if (st == Status::Ok) st = emit_modes3(o, d.depth_func, d.shade, d.cull);
  if (st == Status::Ok) st = gen2::emit_modes4(o, d.logic_op, d.stencil_test_mask, d.stencil_write_mask);
  if (st == Status::Ok) st = emit_modes5(o, d.modes5);
  if (st == Status::Ok) st = gen2::emit_independent_alpha_blend(o, d.independent_alpha);
  if (st == Status::Ok) st = emit_stencil_test(o, d.stencil);
  if (st == Status::Ok) st = emit_enables1(o, d.enables1);
  if (st == Status::Ok) st = emit_enables2(o, d.enables2);
  if (st == Status::Ok) st = emit_antialiasing(o, d.aa_end_cap, d.aa_region, d.aa_lines);
  if (st == Status::Ok) st = emit_fog_color(o, d.fog_red, d.fog_green, d.fog_blue);
  if (st == Status::Ok) st = emit_constant_blend_color(o, d.constant_blend_color);
  if (st == Status::Ok) st = emit_vertex_format(o, d.vertex);
  if (st == Status::Ok) st = emit_coord_set_bindings(o, d.coord_sources);
  // Buffers
  if (st == Status::Ok) st = buffer_info_into(chip, o, base, BufferId::Color, d.color, ccpp);
  if (st == Status::Ok && d.has_depth) {
    const uint32_t dcpp = gen2::depth_format_bytes(d.destination.depth);
    st = dcpp == 0 ? Status::BadArgument : buffer_info_into(chip, o, base, BufferId::Depth, d.depth, dcpp);
  }
  if (st == Status::Ok) st = gen2::emit_destination_variables(o, d.destination);
  if (st == Status::Ok && d.scissor) st = emit_scissor_rectangle(o, d.scissor_xmin, d.scissor_ymin, d.scissor_xmax, d.scissor_ymax);
  if (st == Status::Ok) st = emit_scissor_enable(o, d.scissor);
  if (st == Status::Ok) st = emit_drawing_rectangle_change(o, d.rect, d.rect_origin_changed);
  if (st == Status::Ok) st = emit_stipple(o, d.stipple, d.stipple_pattern);
  // Units
  for (uint32_t u = 0; u < kUnits && st == Status::Ok; ++u) {
    const UnitState& unit = d.units[u];
    if (!unit.enabled) continue;
    MapWords mw;
    st = gen2::map_words(chip, unit.map, &mw);
    if (st != Status::Ok) break;
    if ((unit.map.layout->desc.kind == TextureKind::Cube) != unit.cube) [[unlikely]] {
      st = Status::BadArgument;
      break;
    }
    Immediate2 imm;
    imm.has_map[u] = true;
    for (uint32_t i = 0; i < 5; ++i) imm.tm[u][i] = mw.tm[i];
    st = emit_load_state_immediate2(o, imm);
    CoordSet c = unit.coords;
    c.unit = u;
    if (unit.cube) c.type = CoordType::Vector;   // 4.5: cube maps use vector coordinates
    if (st == Status::Ok) st = emit_map_coord_set(o, c);
    if (st == Status::Ok) st = emit_map_cube(o, u, unit.cube);
  }
  // Blend stages
  for (uint32_t i = 0; i < d.stages && st == Status::Ok; ++i) {
    if (d.stage_factor[i]) st = emit_stage_color_factor(o, i, d.stage_factor_argb[i]);
    BlendStage stage = d.stage[i];
    stage.last = i + 1 == d.stages;
    if (st == Status::Ok) st = emit_blend_stage(o, i, stage);
  }
  if (st != Status::Ok) [[unlikely]] return st;
  return commit(w, s);
}

// ---- 7 ----

Status emit_textured_copy(const Chip& chip, IntelMemCommandWriter& w, const CopyRequest& r) {
  if (!chip.gen2()) [[unlikely]] return Status::Unsupported;
  const uint32_t cpp = gen2::color_format_bytes(r.destination_format);
  if (cpp == 0) [[unlikely]] return Status::BadArgument;
  if (r.source.layout == nullptr || r.source.mip != MipFilter::None) [[unlikely]] return Status::BadArgument;
  MapDesc src = r.source;
  src.min = src.mag = TexFilter::Nearest;
  src.max_anisotropy = 1;
  MapWords mw;
  Status st = gen2::map_words(chip, src, &mw);
  if (st != Status::Ok) [[unlikely]] return st;
  const uint32_t tw = minify(src.layout->desc.width, src.base_level), th = minify(src.layout->desc.height, src.base_level);
  if (r.width == 0 || r.height == 0 || r.src_x > tw || r.width > tw - r.src_x || r.src_y > th || r.height > th - r.src_y) [[unlikely]]
    return Status::BadArgument;
  if (!rect_ok(r.destination, r.dst_x, r.dst_y, r.width, r.height)) [[unlikely]] return Status::BadArgument;

  Scratch<128> s;
  IntelMemCommandWriter& o = s.w;
  const uint64_t base = w.count();
  st = invariant_into(o, false);                                                                     // 1
  if (st == Status::Ok) st = emit_one(o, kIndependentAlphaOff);                                      // 2
  if (st == Status::Ok) st = emit_enables1(o, Enables1{});
  BlendStage stage;                                                                                  // 3
  stage.color.op = BlendOp::Arg1;
  stage.color.arg1.source = BlendSource::Texel0;
  stage.alpha.op = BlendOp::Arg1;
  stage.alpha.arg1.source = mw.alpha_one ? BlendSource::One : BlendSource::Texel0;
  stage.last = true;
  Immediate2 blend;
  blend.has_stage[0] = true;
  if (st == Status::Ok) st = blend_stage_words(stage, &blend.tbc[0], &blend.tba[0]);
  if (st == Status::Ok) st = emit_load_state_immediate2(o, blend);
  if (st == Status::Ok) st = buffer_info_into(chip, o, base, BufferId::Color, r.destination, cpp);   // 4
  DestinationVariables dv;
  dv.color = r.destination_format;
  if (st == Status::Ok) st = gen2::emit_destination_variables(o, dv);
  if (st == Status::Ok) st = emit_drawing_rectangle(o, whole(r.destination));
  Immediate2 map;                                                                                    // 5
  map.has_map[0] = true;
  for (uint32_t i = 0; i < 5; ++i) map.tm[0][i] = mw.tm[i];
  if (st == Status::Ok) st = emit_load_state_immediate2(o, map);
  CoordSet coords;
  coords.u = coords.v = CoordMode::ClampBorder;
  if (st == Status::Ok) st = emit_map_coord_set(o, coords);
  Immediate1 imm1;                                                                                   // 6
  imm1.has_s2 = imm1.has_s3 = imm1.has_s8 = true;
  imm1.s2 = s2_word(1);
  imm1.s3 = uxa::kS3CullmodeNone | uxa::kS3VertexhasXy;
  imm1.s8 = uxa::kS8EnableColorBufferWrite;
  if (st == Status::Ok) st = gen2::emit_load_state_immediate1(o, imm1);
  if (st == Status::Ok) st = emit_one(o, uxa::k3dstateVertexFormat2Cmd);                             // 7: set 0 = 2 floats
  if (st != Status::Ok) [[unlikely]] return st;
  // 8: bottom-right, bottom-left, top-left; X, Y, U, V.
  const float x1 = static_cast<float>(r.dst_x), y1 = static_cast<float>(r.dst_y);
  const float x2 = static_cast<float>(r.dst_x + r.width), y2 = static_cast<float>(r.dst_y + r.height);
  const float u1 = static_cast<float>(r.src_x) / static_cast<float>(tw), v1 = static_cast<float>(r.src_y) / static_cast<float>(th);
  const float u2 = static_cast<float>(r.src_x + r.width) / static_cast<float>(tw);
  const float v2 = static_cast<float>(r.src_y + r.height) / static_cast<float>(th);
  const uint32_t vertices[12] = {float_bits(x2), float_bits(y2), float_bits(u2), float_bits(v2),
                                 float_bits(x1), float_bits(y2), float_bits(u1), float_bits(v2),
                                 float_bits(x1), float_bits(y1), float_bits(u1), float_bits(v1)};
  st = emit_inline_primitive(o, PrimitiveType::RectList, 4, ArrayView<const uint32_t>(vertices));
  if (st != Status::Ok) [[unlikely]] return st;
  return commit(w, s);
}

Status emit_fill(const Chip& chip, IntelMemCommandWriter& w, const FillRequest& r) {
  if (!chip.gen2()) [[unlikely]] return Status::Unsupported;
  const uint32_t cpp = gen2::color_format_bytes(r.destination_format);
  if (cpp == 0) [[unlikely]] return Status::BadArgument;
  if (!rect_ok(r.destination, r.x, r.y, r.width, r.height)) [[unlikely]] return Status::BadArgument;
  Scratch<128> s;
  IntelMemCommandWriter& o = s.w;
  Status st = invariant_into(o, false);
  if (st == Status::Ok) st = buffer_info_into(chip, o, w.count(), BufferId::Color, r.destination, cpp);
  DestinationVariables dv;
  dv.color = r.destination_format;
  if (st == Status::Ok) st = gen2::emit_destination_variables(o, dv);
  if (st == Status::Ok) st = emit_drawing_rectangle(o, whole(r.destination));
  Immediate1 imm1;
  imm1.has_s2 = imm1.has_s3 = imm1.has_s8 = true;
  imm1.s2 = s2_word(0);
  imm1.s3 = uxa::kS3CullmodeNone | uxa::kS3VertexhasXy | uxa::kS3DiffusePresent;
  imm1.s8 = uxa::kS8EnableColorBufferWrite;
  if (st == Status::Ok) st = gen2::emit_load_state_immediate1(o, imm1);
  if (st != Status::Ok) [[unlikely]] return st;
  const float x1 = static_cast<float>(r.x), y1 = static_cast<float>(r.y);
  const float x2 = static_cast<float>(r.x + r.width), y2 = static_cast<float>(r.y + r.height);
  const uint32_t vertices[9] = {float_bits(x2), float_bits(y2), r.argb, float_bits(x1), float_bits(y2), r.argb,
                                float_bits(x1), float_bits(y1), r.argb};
  st = emit_inline_primitive(o, PrimitiveType::RectList, 3, ArrayView<const uint32_t>(vertices));
  if (st != Status::Ok) [[unlikely]] return st;
  return commit(w, s);
}

}  // namespace hardware::intel_gen3::gen2
