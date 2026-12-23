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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300State.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300FloatBits.hpp"

namespace hardware::amd_r300 {

namespace r = state_reg;

const char* state_status_name(StateStatus status) {
  switch (status) {
    case StateStatus::Ok: return "ok";
    case StateStatus::BadTarget: return "bad render target";
    case StateStatus::BadValue: return "bad value";
    case StateStatus::BadSamples: return "bad sample count";
    case StateStatus::NoMemory: return "out of memory";
  }
  return "?";
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.1

void append_cache_flush(AmdR300CommandWriter& writer, const AmdR300Chip& chip, uint32_t width, uint32_t height) {
  uint32_t tl = 0, br = 0;
  if (!encode_scissor(chip, ScissorRect{0, 0, width, height}, &tl, &br)) [[unlikely]] {
    writer.fail();
    return;
  }
  const uint32_t scissor[] = {tl, br};
  writer.regs(r::kScScissorsTl, ArrayView<const uint32_t>(scissor, 2));
  writer.reg(r::kRb3dDstcacheCtlstat, 0xA);   // free | flush
  writer.reg(r::kZbZcacheCtlstat, 0x3);       // flush and free
  writer.reg(r::kWaitUntil, 1u << 17);        // 3D idle clean
}

uint32_t vap_cntl_without_vertex_engine() { return 10u | 5u << 4 | 2u << 8 | 5u << 18; }

void append_invariant_state(AmdR300CommandWriter& writer, const AmdR300Chip& chip, uint32_t clip_rule) {
  writer.reg(r::kGbSelect, 0);
  writer.reg(r::kFgFogBlend, 0);
  writer.reg(r::kGaOffset, 0);
  writer.reg(r::kSuTexWrap, 0);
  const uint32_t depth[] = {f32::kDepthScale, 0};
  writer.regs(r::kSuDepthScale, ArrayView<const uint32_t>(depth, 2));
  writer.reg(r::kScEdgeRule, 0x2DA49525);
  if (chip.at_least(Family::RV350)) {
    const uint32_t thresholds[] = {0x01010101, 0xFEFEFEFE};
    writer.regs(r::kRb3dDiscardLte, ArrayView<const uint32_t>(thresholds, 2));
  }
  if (chip.r500_group()) {
    writer.reg(r::kGaColorControlPs3, 0);
    writer.reg(r::kSuTexWrapPs3, 0);
  }
  writer.reg(r::kVapPvsVtxTimeout, 0xFFFF);
  const uint32_t guard[] = {f32::kOne, f32::kOne, f32::kOne, f32::kOne};
  writer.regs(r::kVapGbVertClipAdj, ArrayView<const uint32_t>(guard, 4));
  writer.reg(r::kVapPscSgnNormCntl, 0xAAAAAAAA);
  if (chip.r500_group()) writer.reg(r::kVapTexToColorCntl, 0);
  if (!chip.has_vertex_engine()) writer.reg(r::kVapCntl, vap_cntl_without_vertex_engine());
  writer.reg(r::kVapVtxStateCntl, 0x5555);
  writer.reg(r::kScClipRule, clip_rule & 0xFFFFu);
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.13

namespace {

bool address_ok(const BufferRef& buffer, uint32_t alignment) {
  return buffer.address <= 0xFFFFFFFFull && (buffer.address & (alignment - 1)) == 0;
}

// Packing codes of US_OUT_FMT bits 4:0 (11.13): 0-13 and 15-21; 14 is not a code.
constexpr bool packing_ok(uint32_t packing) { return packing <= 21 && packing != 14; }

}  // namespace

bool encode_out_format(const OutputFormat& format, uint32_t* out) {
  if (!packing_ok(format.packing) || format.signed_mask > 0xF) [[unlikely]] return false;
  uint32_t value = format.packing;
  for (uint32_t c = 0; c < 4; ++c) {
    if (format.source[c] > 3) [[unlikely]] return false;
    value |= static_cast<uint32_t>(format.source[c]) << (8 + 2 * c);
  }
  value |= format.signed_mask << 16;
  value |= static_cast<uint32_t>(format.round_adjust) << 20;
  *out = value;
  return true;
}

StateStatus encode_framebuffer(const AmdR300Chip& chip, const FramebufferState& state, FramebufferRegisters* out) {
  FramebufferRegisters regs;
  const uint32_t max_dim = max_render_dimension(chip);
  if (state.width == 0 || state.height == 0 || state.width > max_dim || state.height > max_dim || state.color_count > 4) [[unlikely]] {
    return StateStatus::BadTarget;
  }
  if (state.samples != 1 && state.samples != 2 && state.samples != 4 && state.samples != 6) [[unlikely]] return StateStatus::BadSamples;
  if (state.samples > 1 && !multisample_width_ok(chip, state.width, state.samples, state.fp16_targets)) [[unlikely]] {
    return StateStatus::BadSamples;
  }
  if (state.cmask && !chip.capabilities().cmask) [[unlikely]] return StateStatus::BadTarget;
  bool formats_differ = false;
  for (uint32_t i = 0; i < state.color_count; ++i) {
    const ColorTarget& target = state.color[i];
    const uint32_t pitch = target.pitch_pixels;
    if (pitch < 2 || pitch > 0x3FFE || (pitch & 1) != 0 || pitch < state.width) [[unlikely]] return StateStatus::BadTarget;
    if (!color_format_supported(chip, target.format) || color_bytes_per_pixel(target.format) == 0) [[unlikely]] {
      return StateStatus::BadTarget;
    }
    if (static_cast<uint32_t>(target.micro) > 2 || target.endian_swap > 3) [[unlikely]] return StateStatus::BadTarget;
    // RB3D_COLOROFFSET keeps bits 31:5 (R300.Registers.md: R300_COLOROFFSET_MASK).
    if (!address_ok(target.buffer, 32)) [[unlikely]] return StateStatus::BadTarget;
    formats_differ |= target.format != state.color[0].format;
    regs.color_pitch[i] = pitch | static_cast<uint32_t>(target.macro) << 16 | static_cast<uint32_t>(target.micro) << 17 |
                          target.endian_swap << 19 | target.format << 21;
    if (!encode_out_format(state.output[i], &regs.out_fmt[i])) [[unlikely]] return StateStatus::BadValue;
  }
  // Before R500 every target has the same format (11.13); R500 marks independent formats in bit 14.
  if (formats_differ && !chip.r500_group()) [[unlikely]] return StateStatus::BadTarget;
  for (uint32_t i = state.color_count; i < 4; ++i) regs.out_fmt[i] = kOutFmtUnused;
  regs.color_count = state.color_count;
  regs.cctl = (state.color_count > 0 ? (state.color_count - 1) << 5 : 0u) | static_cast<uint32_t>(state.aa_compression) << 9 |
              static_cast<uint32_t>(state.cmask) << 10 | static_cast<uint32_t>(state.independent_channel_masks) << 12 |
              static_cast<uint32_t>(state.disable_write_compression) << 13 | static_cast<uint32_t>(formats_differ) << 14;
  if (state.has_depth) {
    const DepthTarget& depth = state.depth;
    const uint32_t pitch = depth.pitch_pixels;
    if (static_cast<uint32_t>(depth.format) > 2 || pitch < 4 || pitch > 0x3FFC || (pitch & 3) != 0 ||
        static_cast<uint32_t>(depth.micro) > 2 || depth.endian_swap > 3 || !address_ok(depth.buffer, 4)) [[unlikely]] {
      return StateStatus::BadTarget;
    }
    regs.has_depth = true;
    regs.zb_format = static_cast<uint32_t>(depth.format);
    regs.zb_pitch = pitch | static_cast<uint32_t>(depth.macro) << 16 | static_cast<uint32_t>(depth.micro) << 17 | depth.endian_swap << 19;
  }
  *out = regs;
  return StateStatus::Ok;
}

void append_framebuffer(AmdR300CommandWriter& writer, const FramebufferState& state, const FramebufferRegisters& regs,
                        const StreamForm& form) {
  writer.reg(r::kRb3dCctl, regs.cctl);
  for (uint32_t i = 0; i < regs.color_count && i < 4; ++i) {
    writer.reg_address(r::kRb3dColorOffset0 + 4 * i, state.color[i].buffer);
    writer.reg(r::kRb3dColorPitch0 + 4 * i, regs.color_pitch[i]);
    // Without the keep-tiling flag the kernel takes the tiling bits from the buffer: the pitch needs the buffer's relocation (17.2).
    if (!form.keep_tiling) writer.reloc(state.color[i].buffer);
  }
  writer.regs(r::kUsOutFmt0, ArrayView<const uint32_t>(regs.out_fmt, 4));
  if (regs.has_depth) {
    writer.reg(r::kZbFormat, regs.zb_format);
    writer.reg_address(r::kZbDepthOffset, state.depth.buffer);
    writer.reg(r::kZbDepthPitch, regs.zb_pitch);
    if (!form.keep_tiling) writer.reloc(state.depth.buffer);
  }
}

DepthTarget dummy_depth_target(const BufferRef& buffer) {
  DepthTarget depth;
  depth.buffer = buffer;
  depth.format = DepthFormat::Z16;
  depth.pitch_pixels = 4;
  depth.micro = MicroTile::Square;
  return depth;
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.5

void guard_band_axis(uint32_t scale, uint32_t offset, uint32_t point_or_line, uint32_t* clip, uint32_t* discard) {
  uint32_t s = fbits::absolute(scale);
  if (s == f32::kZero) s = f32::kHalf;
  constexpr uint32_t kLimit = 0x467FFC00;   // 16383.0
  const uint32_t a = fbits::div(fbits::add(kLimit, offset), s);
  const uint32_t b = fbits::div(fbits::sub(kLimit, offset), s);
  const uint32_t c = fbits::less(a, b) ? a : b;
  uint32_t d = point_or_line;
  if (fbits::less(d, f32::kZero)) d = f32::kZero;
  constexpr uint32_t kSix = 0x40C00000;
  if (fbits::less(kSix, d)) d = kSix;
  const uint32_t disc = fbits::add(f32::kOne, fbits::div(d, fbits::add(s, s)));
  *clip = c;
  *discard = fbits::less(disc, c) ? disc : c;
}

StateStatus encode_viewport(const AmdR300Chip& chip, const ViewportState& state, ViewportRegisters* out) {
  for (uint32_t i = 0; i < 3; ++i) {
    if (!fbits::finite(state.scale[i]) || !fbits::finite(state.offset[i])) [[unlikely]] return StateStatus::BadValue;
  }
  if (!fbits::finite(state.largest_point_or_line) || state.user_clip_planes > 0x3F) [[unlikely]] return StateStatus::BadValue;
  if ((state.r500_color2_as_texcoord || state.r500_color3_as_texcoord) && !chip.r500_group()) [[unlikely]] return StateStatus::BadValue;
  ViewportRegisters regs;
  for (uint32_t i = 0; i < 3; ++i) {
    regs.vport[2 * i] = state.scale[i];
    regs.vport[2 * i + 1] = state.offset[i];
  }
  // VTE: the six scale/offset enables plus VTX_W0_FMT with a vertex program; XY and Z format bits only for window-space vertices.
  regs.vte_cntl = state.window_space ? (1u << 8 | 1u << 9) : (0x3Fu | 1u << 10);
  if (state.guard_band && !state.window_space) {
    guard_band_axis(state.scale[1], state.offset[1], state.largest_point_or_line, &regs.guard_band[0], &regs.guard_band[1]);
    guard_band_axis(state.scale[0], state.offset[0], state.largest_point_or_line, &regs.guard_band[2], &regs.guard_band[3]);
  } else {
    for (uint32_t& value : regs.guard_band) value = f32::kOne;
  }
  regs.clip_cntl = state.user_clip_planes | 3u << 14 | static_cast<uint32_t>(state.clipping_disabled) << 16 |
                   static_cast<uint32_t>(state.user_planes_cull_only) << 17 | static_cast<uint32_t>(state.boundary_edge_flags) << 18 |
                   static_cast<uint32_t>(state.r500_color2_as_texcoord) << 20 | static_cast<uint32_t>(state.r500_color3_as_texcoord) << 21;
  *out = regs;
  return StateStatus::Ok;
}

void append_viewport(AmdR300CommandWriter& writer, const ViewportRegisters& regs) {
  writer.regs(r::kVportXscale, ArrayView<const uint32_t>(regs.vport, 6));
  writer.reg(r::kVapVteCntl, regs.vte_cntl);
  writer.reg(r::kVapPvsStateFlush, 0);
  writer.regs(r::kVapGbVertClipAdj, ArrayView<const uint32_t>(regs.guard_band, 4));
  writer.reg(r::kVapClipCntl, regs.clip_cntl);
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.6

bool encode_scissor(const AmdR300Chip& chip, const ScissorRect& rect, uint32_t* tl, uint32_t* br) {
  if (rect.x1 <= rect.x0 || rect.y1 <= rect.y0) [[unlikely]] return false;
  const uint32_t offset = chip.scissor_offset();
  const uint32_t x1 = rect.x1 - 1, y1 = rect.y1 - 1;
  if (x1 > 0x1FFFu - offset || y1 > 0x1FFFu - offset) [[unlikely]] return false;
  *tl = (rect.x0 + offset) | (rect.y0 + offset) << 13;
  *br = (x1 + offset) | (y1 + offset) << 13;
  return true;
}

StateStatus append_scissor(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const ScissorRect& rect) {
  uint32_t words[2] = {};
  if (!encode_scissor(chip, rect, &words[0], &words[1])) [[unlikely]] return StateStatus::BadValue;
  writer.regs(r::kScScissorsTl, ArrayView<const uint32_t>(words, 2));
  return writer.ok() ? StateStatus::Ok : StateStatus::NoMemory;
}

StateStatus append_clip_rects(AmdR300CommandWriter& writer, const AmdR300Chip& chip, ArrayView<const ScissorRect> rects,
                              uint32_t clip_rule) {
  if (rects.empty() || rects.size() > 4 || clip_rule > 0xFFFF) [[unlikely]] return StateStatus::BadValue;
  uint32_t words[8] = {};
  uint32_t n = 0;
  for (const ScissorRect& rect : rects) {
    if (!encode_scissor(chip, rect, &words[n], &words[n + 1])) [[unlikely]] return StateStatus::BadValue;
    n += 2;
  }
  writer.regs(r::kScCliprectTl0, ArrayView<const uint32_t>(words, n));
  writer.reg(r::kScClipRule, clip_rule);
  return writer.ok() ? StateStatus::Ok : StateStatus::NoMemory;
}

uint32_t screendoor_of(uint32_t sample_mask) {
  const uint32_t m = sample_mask & 0x3F;
  return m | m << 6 | m << 12 | m << 18;
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.7

uint32_t sixths_of_pixel(uint32_t pixels_f32) {
  constexpr uint32_t kSix = 0x40C00000;
  return fbits::to_unsigned_truncate(fbits::mul(pixels_f32, kSix), 16);
}

uint32_t provoking_vertex(Primitive primitive, bool flatshade_first) {
  if (!flatshade_first) return 3;
  switch (primitive) {
    case Primitive::TriangleFan: return 1;
    case Primitive::Quads:
    case Primitive::QuadStrip:
    case Primitive::Polygon: return 3;
    default: return 0;
  }
}

uint32_t color_control_for(const RasterizerRegisters& regs, Primitive primitive) {
  return regs.color_control_base | provoking_vertex(primitive, regs.flatshade_first) << 16;
}

StateStatus encode_rasterizer(const AmdR300Chip& chip, const RasterizerState& state, RasterizerRegisters* out) {
  (void)chip;
  if (!fbits::finite(state.point_size) || !fbits::finite(state.point_min) || !fbits::finite(state.point_max) ||
      !fbits::finite(state.line_width) || !fbits::finite(state.offset_scale) || !fbits::finite(state.offset_units)) [[unlikely]] {
    return StateStatus::BadValue;
  }
  if (state.line_end_type > 3 || static_cast<uint32_t>(state.front_fill) > 2 || static_cast<uint32_t>(state.back_fill) > 2 ||
      static_cast<uint32_t>(state.shading) > 2 || state.texcoord_stuffing > 0xFFFF) [[unlikely]] {
    return StateStatus::BadValue;
  }
  for (uint32_t set = 0; set < 8; ++set) {
    if (((state.texcoord_stuffing >> (2 * set)) & 3u) == 3u) [[unlikely]] return StateStatus::BadValue;
  }
  if (state.line_stipple && (state.stipple_factor < 1 || state.stipple_factor > 256 || state.stipple_pattern > 0xFFFF)) [[unlikely]] {
    return StateStatus::BadValue;
  }
  RasterizerRegisters regs;
  const uint32_t point = sixths_of_pixel(state.point_size);
  regs.point_size = point | point << 16;
  regs.point_minmax = sixths_of_pixel(state.point_min) | sixths_of_pixel(state.point_max) << 16;
  regs.line_cntl = sixths_of_pixel(state.line_width) | state.line_end_type << 16;
  if (state.line_stipple) {
    // Restart at each line; bits 31:2 from the float of the repeat factor as the reference driver passes it (GL factor - 1).
    regs.stipple_config = 1u | (fbits::from_unsigned(state.stipple_factor - 1) & 0xFFFFFFFCu);
    regs.stipple_value = state.stipple_pattern;
  }
  if (state.two_sided_poly_mode) {
    regs.poly_mode = 1u | static_cast<uint32_t>(state.front_fill) << 4 | static_cast<uint32_t>(state.back_fill) << 7;
  }
  regs.round_mode = static_cast<uint32_t>(state.geometry_round_nearest) | static_cast<uint32_t>(state.color_round_nearest) << 2 |
                    static_cast<uint32_t>(state.clamp_rgb_fp20) << 4 | static_cast<uint32_t>(state.clamp_alpha_fp20) << 5;
  regs.color_control_base = static_cast<uint32_t>(state.shading) * 0x5555u;
  regs.flatshade_first = state.flatshade_first;
  regs.cull_mode = static_cast<uint32_t>(state.cull_front) | static_cast<uint32_t>(state.cull_back) << 1 |
                   static_cast<uint32_t>(state.front_clockwise) << 2;
  regs.poly_offset_enable = static_cast<uint32_t>(state.offset_front) | static_cast<uint32_t>(state.offset_back) << 1;
  // 16-bit Z: scale x 16 x 12, units x 256 x 2; 24-bit: scale x 12, units x 2.
  const uint32_t scale_factor = state.depth_16bit ? 0x43400000u /* 192 */ : 0x41400000u /* 12 */;
  const uint32_t units_factor = state.depth_16bit ? 0x44000000u /* 512 */ : 0x40000000u /* 2 */;
  const uint32_t scale = fbits::mul(state.offset_scale, scale_factor), units = fbits::mul(state.offset_units, units_factor);
  regs.poly_offset[0] = scale, regs.poly_offset[1] = units, regs.poly_offset[2] = scale, regs.poly_offset[3] = units;
  regs.point_coords[0] = f32::kZero;
  regs.point_coords[1] = state.point_sprite_flip_t ? f32::kOne : f32::kZero;
  regs.point_coords[2] = f32::kOne;
  regs.point_coords[3] = state.point_sprite_flip_t ? f32::kZero : f32::kOne;
  regs.gb_enable = static_cast<uint32_t>(state.point_stuffing) | static_cast<uint32_t>(state.line_stuffing) << 1 |
                   static_cast<uint32_t>(state.triangle_stuffing) << 2 | state.texcoord_stuffing << 16;
  *out = regs;
  return StateStatus::Ok;
}

void append_rasterizer(AmdR300CommandWriter& writer, const RasterizerRegisters& regs) {
  writer.regs(r::kGaPointS0, ArrayView<const uint32_t>(regs.point_coords, 4));
  writer.reg(r::kGaPointSize, regs.point_size);
  const uint32_t line[] = {regs.point_minmax, regs.line_cntl, regs.stipple_config};
  writer.regs(r::kGaPointMinmax, ArrayView<const uint32_t>(line, 3));
  writer.reg(r::kGaLineStippleValue, regs.stipple_value);
  writer.reg(r::kGaPolyMode, regs.poly_mode);
  writer.reg(r::kGaRoundMode, regs.round_mode);
  const uint32_t offset[] = {regs.poly_offset[0], regs.poly_offset[1], regs.poly_offset[2], regs.poly_offset[3], regs.poly_offset_enable,
                             regs.cull_mode};
  writer.regs(r::kSuPolyOffsetFrontScale, ArrayView<const uint32_t>(offset, 6));
  writer.reg(r::kGbEnable, regs.gb_enable);
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.14

uint32_t depth_function_code(CompareFunc func) {
  // never, less, less-equal, equal, greater-equal, greater, not-equal, always
  constexpr uint8_t kCode[8] = {0, 1, 3, 2, 5, 6, 4, 7};   // indexed by CompareFunc
  return kCode[static_cast<uint32_t>(func) & 7];
}

uint32_t alpha_function_code(CompareFunc func) {
  // never, less, equal, less-equal, greater, not-equal, greater-equal, always: the CompareFunc order itself.
  return static_cast<uint32_t>(func) & 7;
}

namespace {

bool face_ok(const StencilFace& face) {
  return static_cast<uint32_t>(face.func) <= 7 && static_cast<uint32_t>(face.fail) <= 7 && static_cast<uint32_t>(face.zpass) <= 7 &&
         static_cast<uint32_t>(face.zfail) <= 7;
}
uint32_t face_bits(const StencilFace& face) {
  return depth_function_code(face.func) | static_cast<uint32_t>(face.fail) << 3 | static_cast<uint32_t>(face.zpass) << 6 |
         static_cast<uint32_t>(face.zfail) << 9;
}
uint32_t ref_mask(const StencilFace& face) {
  return static_cast<uint32_t>(face.ref) | static_cast<uint32_t>(face.value_mask) << 8 | static_cast<uint32_t>(face.write_mask) << 16;
}

}  // namespace

StateStatus encode_depth_stencil_alpha(const AmdR300Chip& chip, const DepthStencilAlphaState& state, DepthStencilAlphaRegisters* out) {
  if (static_cast<uint32_t>(state.depth_func) > 7 || static_cast<uint32_t>(state.alpha_func) > 7 || !face_ok(state.front) ||
      !face_ok(state.back) || !fbits::finite(state.alpha_ref)) [[unlikely]] {
    return StateStatus::BadValue;
  }
  const bool r500 = chip.r500_group();
  const bool two_sided = state.stencil && state.two_sided;
  // Before R500 there is one reference/mask register for both faces: different back values cannot be expressed (the caller draws
  // the two faces in separate passes).
  if (two_sided && !r500 && ref_mask(state.front) != ref_mask(state.back)) [[unlikely]] return StateStatus::BadValue;
  if (state.fp16_target && !r500) [[unlikely]] return StateStatus::BadValue;
  DepthStencilAlphaRegisters regs;
  regs.r500 = r500;
  regs.zb_cntl = static_cast<uint32_t>(state.stencil) | static_cast<uint32_t>(state.depth_test) << 1 |
                 static_cast<uint32_t>(state.depth_test && state.depth_write) << 2 | static_cast<uint32_t>(two_sided) << 4 |
                 static_cast<uint32_t>(two_sided && r500) << 6;
  const StencilFace& back = two_sided ? state.back : state.front;
  regs.zstencil_cntl = depth_function_code(state.depth_func) | face_bits(state.front) << 3 | face_bits(back) << 15;
  regs.stencil_ref_mask = ref_mask(state.front);
  regs.stencil_ref_mask_bf = ref_mask(back);
  if (state.alpha_test) {
    regs.alpha_func = channel_8bit(state.alpha_ref) | alpha_function_code(state.alpha_func) << 8 | 1u << 11 |
                      static_cast<uint32_t>(r500) << 12;   // R500: the 8-bit reference form
    if (state.fp16_target) {
      regs.alpha_func |= 1u << 28;
      regs.alpha_value = fbits::to_half(fbits::clamp01(state.alpha_ref));
    }
  }
  regs.alpha_func |= static_cast<uint32_t>(state.alpha_to_coverage) << 16 | static_cast<uint32_t>(state.alpha_to_coverage_3of6) << 17 |
                     static_cast<uint32_t>(state.alpha_dither) << 20;
  *out = regs;
  return StateStatus::Ok;
}

void append_depth_stencil_alpha(AmdR300CommandWriter& writer, const DepthStencilAlphaRegisters& regs) {
  const uint32_t z[] = {regs.zb_cntl, regs.zstencil_cntl, regs.stencil_ref_mask};
  writer.regs(r::kZbCntl, ArrayView<const uint32_t>(z, 3));
  if (regs.r500) writer.reg(r::kZbStencilRefMaskBf, regs.stencil_ref_mask_bf);
  writer.reg(r::kFgAlphaFunc, regs.alpha_func);
  if (regs.r500) writer.reg(r::kFgAlphaValue, regs.alpha_value);
}

bool ztop_allowed(const ZTopInputs& inputs) {
  return !inputs.shader_writes_depth & !inputs.query_active_on_miscounting_chip &
         !(inputs.depth_or_stencil_writes & inputs.alpha_test_or_kill);
}

void append_ztop(AmdR300CommandWriter& writer, bool enable) { writer.reg(r::kZbZtop, enable ? 1u : 0u); }

namespace {

bool factor_ok(BlendFactor factor) {
  const uint32_t code = static_cast<uint32_t>(factor);
  return code >= 32 && code <= 46;
}
bool factor_reads_destination(BlendFactor factor) {
  return factor == BlendFactor::DstColor || factor == BlendFactor::InvDstColor || factor == BlendFactor::DstAlpha ||
         factor == BlendFactor::InvDstAlpha || factor == BlendFactor::SrcAlphaSaturate;
}
bool channel_reads_destination(const BlendChannel& channel) {
  return channel.op == BlendOp::Min || channel.op == BlendOp::Max || channel.dst != BlendFactor::Zero ||
         factor_reads_destination(channel.src);
}
// Combine codes: add 0/1, subtract 2/3, min 4, max 5, reverse subtract 6/7 (odd: unclamped, needed by FP16 targets).
bool combine_code(BlendOp op, bool unclamped, uint32_t* out) {
  const uint32_t u = unclamped ? 1u : 0u;
  switch (op) {
    case BlendOp::Add: *out = 0 + u; return true;
    case BlendOp::Subtract: *out = 2 + u; return true;
    case BlendOp::ReverseSubtract: *out = 6 + u; return true;
    case BlendOp::Min: *out = 4; return true;
    case BlendOp::Max: *out = 5; return true;
  }
  return false;
}
bool channel_word(const BlendChannel& channel, bool unclamped, uint32_t* out) {
  uint32_t combine = 0;
  if (!factor_ok(channel.src) || !factor_ok(channel.dst) || !combine_code(channel.op, unclamped, &combine)) [[unlikely]] return false;
  *out = combine << 12 | static_cast<uint32_t>(channel.src) << 16 | static_cast<uint32_t>(channel.dst) << 24;
  return true;
}

}  // namespace

uint32_t constant_10bit(uint32_t value_f32) {
  constexpr uint32_t k1023_9 = 0x447FF99A;   // 1023.9
  return fbits::to_unsigned_truncate(fbits::mul(fbits::clamp01(value_f32), k1023_9), 10);
}

uint32_t channel_8bit(uint32_t value_f32) {
  constexpr uint32_t k255 = 0x437F0000;
  return fbits::to_unsigned_round(fbits::mul(fbits::clamp01(value_f32), k255), 8);
}

StateStatus encode_blend(const AmdR300Chip& chip, const BlendState& state, BlendRegisters* out) {
  const bool r500 = chip.r500_group();
  if (state.rop > 15 || state.color_dither > 2 || state.alpha_dither > 2 || state.discard_src > 6) [[unlikely]] return StateStatus::BadValue;
  if ((state.r500_no_dst_read_alpha0 || state.r500_no_dst_read_alpha1 || state.fp16_target) && !r500) [[unlikely]] {
    return StateStatus::BadValue;
  }
  for (uint32_t mask : state.color_mask) {
    if (mask > 0xF) [[unlikely]] return StateStatus::BadValue;
  }
  for (uint32_t value : state.constant) {
    if (fbits::is_nan(value)) [[unlikely]] return StateStatus::BadValue;
  }
  BlendRegisters regs;
  regs.r500 = r500;
  uint32_t color = 0, alpha = 0;
  if (!channel_word(state.color, state.fp16_target, &color) || !channel_word(state.alpha, state.fp16_target, &alpha)) [[unlikely]] {
    return StateStatus::BadValue;
  }
  if (state.enable) {
    const bool separate = state.color.op != state.alpha.op || state.color.src != state.alpha.src || state.color.dst != state.alpha.dst;
    const bool read = channel_reads_destination(state.color) || channel_reads_destination(state.alpha);
    regs.cblend = 1u | static_cast<uint32_t>(separate) << 1 | static_cast<uint32_t>(read) << 2 | state.discard_src << 3 | color |
                  static_cast<uint32_t>(state.r500_no_dst_read_alpha0) << 30 | static_cast<uint32_t>(state.r500_no_dst_read_alpha1) << 31;
    regs.ablend = alpha;
  } else if (!r500 && state.micro_tiled_target && (state.color_mask[0] & 0xF) != 0xF) {
    // 11.14: a masked write to a micro-tiled target before R500 needs blending on as source x 1 + destination x 0 with read enable.
    const uint32_t passthrough = static_cast<uint32_t>(BlendFactor::One) << 16 | static_cast<uint32_t>(BlendFactor::Zero) << 24;
    regs.cblend = 1u | 1u << 2 | passthrough;
    regs.ablend = passthrough;
  }
  regs.channel_mask = state.color_mask[0] & 0xF;
  if (state.independent_masks) {
    for (uint32_t i = 1; i < 4; ++i) regs.channel_mask |= (state.color_mask[i] & 0xF) << (4 * i);
  }
  regs.rop_cntl = state.logic_op ? (1u << 2 | state.rop << 8) : 0u;
  regs.dither_ctl = state.color_dither | state.alpha_dither << 2;
  if (r500) {
    uint32_t c[4];
    for (uint32_t i = 0; i < 4; ++i) {
      c[i] = state.fp16_target ? fbits::to_half(state.constant[i]) : constant_10bit(state.constant[i]);
    }
    regs.constant_ar = c[0] | c[3] << 16;   // red low, alpha high
    regs.constant_gb = c[2] | c[1] << 16;   // blue low, green high
  } else {
    regs.blend_color = channel_8bit(state.constant[3]) << 24 | channel_8bit(state.constant[0]) << 16 |
                       channel_8bit(state.constant[1]) << 8 | channel_8bit(state.constant[2]);
  }
  *out = regs;
  return StateStatus::Ok;
}

void append_blend(AmdR300CommandWriter& writer, const BlendRegisters& regs) {
  const uint32_t blend[] = {regs.cblend, regs.ablend, regs.channel_mask};
  writer.regs(r::kRb3dCblend, ArrayView<const uint32_t>(blend, 3));
  writer.reg(r::kRb3dRopCntl, regs.rop_cntl);
  writer.reg(r::kRb3dDitherCtl, regs.dither_ctl);
  if (regs.r500) {
    const uint32_t constant[] = {regs.constant_ar, regs.constant_gb};
    writer.regs(r::kRb3dConstantColorAr, ArrayView<const uint32_t>(constant, 2));
  } else {
    writer.reg(r::kRb3dBlendColor, regs.blend_color);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.15

namespace {

struct SamplePositions {
  uint8_t xy[12];   // X0, Y0, ... X5, Y5 in 1/12 pixel; unused samples repeat valid ones
};
constexpr SamplePositions kPositions1 = {{6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6}};
constexpr SamplePositions kPositions2 = {{3, 9, 9, 3, 3, 9, 9, 3, 3, 9, 9, 3}};
constexpr SamplePositions kPositions4 = {{4, 4, 8, 8, 2, 10, 10, 2, 4, 4, 8, 8}};
constexpr SamplePositions kPositions6 = {{3, 1, 7, 3, 11, 5, 1, 7, 5, 9, 9, 10}};

}  // namespace

StateStatus encode_multisample(uint32_t samples, MultisampleRegisters* out) {
  const SamplePositions* positions = nullptr;
  uint32_t code = 0;
  switch (samples) {
    case 1: positions = &kPositions1; break;
    case 2: positions = &kPositions2, code = 0; break;
    case 4: positions = &kPositions4, code = 2; break;
    case 6: positions = &kPositions6, code = 3; break;
    default: return StateStatus::BadSamples;
  }
  const uint8_t* p = positions->xy;
  // The edge distances: the smallest X and the smallest Y over the six positions (starting from 11), with an X distance of 8 written as
  // 7; MSPOS1 takes the smallest of all twelve values (the reference driver's rule, see the status file).
  uint32_t min_x = 11, min_y = 11, min_all = 11;
  for (uint32_t i = 0; i < 12; i += 2) {
    min_x = p[i] < min_x ? p[i] : min_x;
    min_y = p[i + 1] < min_y ? p[i + 1] : min_y;
  }
  for (uint32_t i = 0; i < 12; ++i) min_all = p[i] < min_all ? p[i] : min_all;
  min_x = min_x == 8 ? 7 : min_x;
  MultisampleRegisters regs;
  regs.mspos0 = static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 4 | static_cast<uint32_t>(p[2]) << 8 |
                static_cast<uint32_t>(p[3]) << 12 | static_cast<uint32_t>(p[4]) << 16 | static_cast<uint32_t>(p[5]) << 20 | min_y << 24 |
                min_x << 28;
  regs.mspos1 = static_cast<uint32_t>(p[6]) | static_cast<uint32_t>(p[7]) << 4 | static_cast<uint32_t>(p[8]) << 8 |
                static_cast<uint32_t>(p[9]) << 12 | static_cast<uint32_t>(p[10]) << 16 | static_cast<uint32_t>(p[11]) << 20 |
                min_all << 24;
  regs.aa_config = samples > 1 ? (1u | code << 1) : 0u;
  *out = regs;
  return StateStatus::Ok;
}

void append_multisample(AmdR300CommandWriter& writer, const MultisampleRegisters& regs) {
  const uint32_t pos[] = {regs.mspos0, regs.mspos1};
  writer.regs(r::kGbMspos0, ArrayView<const uint32_t>(pos, 2));
  writer.reg(r::kGbAaConfig, regs.aa_config);
}

bool multisample_width_ok(const AmdR300Chip& chip, uint32_t width, uint32_t samples, bool fp16) {
  if (samples <= 1) return true;
  if (!chip.r500_group()) return !fp16;   // FP16 multisampling needs R500 (11.16)
  if (fp16 && samples == 6) return width <= 1360;
  if (fp16 && samples == 4) return width <= 2048;
  if (!fp16 && samples == 6) return width <= 2720;
  return true;
}

StateStatus append_resolve_begin(AmdR300CommandWriter& writer, const ResolveTarget& target) {
  if (!address_ok(target.buffer, 32) || target.pitch_pixels < 2 || target.pitch_pixels > 0x3FFE || (target.pitch_pixels & 1) != 0)
      [[unlikely]] {
    return StateStatus::BadTarget;
  }
  writer.reg_address(r::kRb3dAaresolveOffset, target.buffer);
  writer.reg(r::kRb3dAaresolvePitch, target.pitch_pixels);
  writer.reg(r::kRb3dAaresolveCtl, 1u | 1u << 2 | static_cast<uint32_t>(target.gamma_22) << 1);
  return writer.ok() ? StateStatus::Ok : StateStatus::NoMemory;
}

void append_resolve_end(AmdR300CommandWriter& writer) { writer.reg(r::kRb3dAaresolveCtl, 0); }

// ---------------------------------------------------------------------------------------------------------------------------- 11.17

uint32_t pipe_select_bit(const AmdR300Chip& chip, uint32_t pipe) {
  if (pipe == 1) return 1u << chip.capabilities().second_pipe_bit;
  return 1u << (pipe & 3);
}

namespace {

bool query_uses_z_pipes(const AmdR300Chip& chip) { return chip.capabilities().two_z_pipes_possible; }

bool pipes_ok(const AmdR300Chip& chip, const QueryPipes& pipes) {
  return query_uses_z_pipes(chip) ? (pipes.z_pipes >= 1 && pipes.z_pipes <= 2) : (pipes.pipes >= 1 && pipes.pipes <= 4);
}

}  // namespace

uint32_t query_result_dwords(const AmdR300Chip& chip, const QueryPipes& pipes) {
  return query_uses_z_pipes(chip) ? pipes.z_pipes : pipes.pipes;
}

StateStatus append_query_begin(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const QueryPipes& pipes) {
  if (!pipes_ok(chip, pipes)) [[unlikely]] return StateStatus::BadValue;
  if (query_uses_z_pipes(chip)) {
    writer.reg(r::kFgZbregDest, (1u << pipes.z_pipes) - 1);
  } else {
    uint32_t all = 0;
    for (uint32_t pipe = 0; pipe < pipes.pipes; ++pipe) all |= pipe_select_bit(chip, pipe);
    writer.reg(r::kSuRegDest, all);
  }
  writer.reg(r::kZbZpassData, 0);
  return writer.ok() ? StateStatus::Ok : StateStatus::NoMemory;
}

StateStatus append_query_end(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const QueryPipes& pipes, const BufferRef& result) {
  if (!pipes_ok(chip, pipes)) [[unlikely]] return StateStatus::BadValue;
  const uint32_t count = query_result_dwords(chip, pipes);
  if ((result.address & 3) != 0 || result.address > 0xFFFFFFFFull - 4ull * count) [[unlikely]] return StateStatus::BadValue;
  const bool z = query_uses_z_pipes(chip);
  const uint32_t select = z ? r::kFgZbregDest : r::kSuRegDest;
  for (uint32_t pipe = 0; pipe < count; ++pipe) {
    writer.reg(select, z ? 1u << pipe : pipe_select_bit(chip, pipe));
    BufferRef slot = result;
    slot.address += 4ull * pipe;
    writer.reg_address(r::kZbZpassAddr, slot);
  }
  writer.reg(select, 0xF);
  return writer.ok() ? StateStatus::Ok : StateStatus::NoMemory;
}

uint64_t query_result_sum(ArrayView<const uint32_t> results) {
  uint64_t sum = 0;
  for (uint32_t value : results) sum += value;
  return sum;
}

}  // namespace hardware::amd_r300
