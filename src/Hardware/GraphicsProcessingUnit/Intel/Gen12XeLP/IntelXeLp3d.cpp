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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLp3d.hpp"

#if defined(INTEL_XELP_3D_DEVICE)

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPackets.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;
namespace sf = emulation::softfloat;

namespace {

constexpr uint32_t kMaxSurfaceSize = 16384;
constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kSurfType2d = 1, kSurfTypeNull = 7;
constexpr uint32_t kTileLinear = 0, kTileYMajor = 3;

bool finite(uint32_t bits) { return ((bits >> 23) & 0xFFu) != 0xFFu; }

uint32_t f32_add(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
uint32_t f32_sub(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::sub(sf::Format::F32, a, b, env));
}
uint32_t f32_mul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, a, b, env));
}
bool f32_less(uint32_t a, uint32_t b) {
  sf::Env env;
  return sf::compare(sf::Format::F32, a, b, false, env) == sf::Order::Less;
}
// The pixel the right or bottom edge of a viewport ends in: start + size - 1 (as a float).
uint32_t f32_last_pixel(uint32_t start, uint32_t size) { return f32_sub(f32_add(start, size), kF32One); }

uint32_t address_mode(graphics::AddressMode mode, bool* ok) {
  using graphics::AddressMode;
  namespace tcm = pkt::enum_texture_coordinate_mode;
  switch (mode) {
    case AddressMode::Repeat: return tcm::kWRAP;
    case AddressMode::ClampToEdge: return tcm::kCLAMP;
    case AddressMode::MirrorRepeat: return tcm::kMIRROR;
    case AddressMode::MirrorOnce: return tcm::kMIRRORONCE;
    default: *ok = false; return 0;
  }
}

}  // namespace

// --- packets ----------------------------------------------------------------------------------------------------------------------------

XeLpDwords XeLpDwords::packet(uint32_t header, uint32_t dwords, uint32_t bias) {
  XeLpDwords p(dwords);
  if (dwords < bias || dwords - bias > 0xFFu) [[unlikely]] {
    p.fail();
    return p;
  }
  p.d_[0] = (header & ~0xFFu) | (dwords - bias);
  return p;
}

MemStatus XeLpDwords::emit(intel_mem::IntelMemCommandWriter& w) const {
  if (!ok_) [[unlikely]] return MemStatus::BadArgument;
  if (!w.emit(view())) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

bool XeLpDwords::copy_to(ArrayView<uint32_t> out) const {
  if (!ok_ || out.size() < count_) [[unlikely]] return false;
  for (uint32_t i = 0; i < count_; ++i) out[i] = d_[i];
  return true;
}

// --- surfaces ---------------------------------------------------------------------------------------------------------------------------

MemStatus encode_surface_2d(const XeLpSurface2d& s, ArrayView<uint32_t> state) {
  namespace rss = pkt::render_surface_state;
  if (state.size() < rss::kDwords) [[unlikely]] return MemStatus::BadArgument;
  if (s.width == 0 || s.width > kMaxSurfaceSize || s.height == 0 || s.height > kMaxSurfaceSize || s.pitch == 0 || s.pitch > (1u << 18))
      [[unlikely]]
    return MemStatus::BadArgument;
  if (s.address == 0 || s.address >= kAddressLimit || s.mocs == 0) [[unlikely]] return MemStatus::BadArgument;
  if (s.y_tiled && ((s.pitch % kYTileWidth) != 0 || (s.address & (kYTileBytes - 1)) != 0)) [[unlikely]] return MemStatus::BadArgument;
  XeLpDwords d(rss::kDwords);
  namespace scs = pkt::enum_shader_channel_select;
  d.set(rss::kSurfaceType, kSurfType2d)
      .set(rss::kSurfaceFormat, s.format)
      .set(rss::kTileMode, s.y_tiled ? kTileYMajor : kTileLinear)
      .set(rss::kSurfaceHorizontalAlignment, s.halign)
      .set(rss::kSurfaceVerticalAlignment, s.valign)
      .set(rss::kMOCS, s.mocs)
      .set(rss::kWidth, s.width - 1)
      .set(rss::kHeight, s.height - 1)
      .set(rss::kSurfacePitch, s.pitch - 1)
      .set(rss::kShaderChannelSelectRed, scs::kRED)
      .set(rss::kShaderChannelSelectGreen, scs::kGREEN)
      .set(rss::kShaderChannelSelectBlue, scs::kBLUE)
      .set(rss::kShaderChannelSelectAlpha, scs::kALPHA)
      .set(rss::kSurfaceBaseAddress, s.address);
  if (!d.ok()) [[unlikely]] return MemStatus::BadArgument;
  uint32_t built[rss::kDwords] = {};
  const ArrayView<uint32_t> view(built, rss::kDwords);
  if (!d.copy_to(view)) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus st = apply_surface_aux(view, s.aux);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  for (uint32_t i = 0; i < rss::kDwords; ++i) state[i] = built[i];
  return MemStatus::Ok;
}

bool encode_null_surface(uint32_t width, uint32_t height, uint32_t mocs, ArrayView<uint32_t> state) {
  namespace rss = pkt::render_surface_state;
  if (width == 0 || width > kMaxSurfaceSize || height == 0 || height > kMaxSurfaceSize) [[unlikely]] return false;
  XeLpDwords d(rss::kDwords);
  d.set(rss::kSurfaceType, kSurfTypeNull)
      .set(rss::kSurfaceFormat, pkt::surface_format::kB8G8R8A8UNORM)
      .set(rss::kTileMode, kTileYMajor)
      .set(rss::kMOCS, mocs)
      .set(rss::kWidth, width - 1)
      .set(rss::kHeight, height - 1);
  return mocs != 0 && d.copy_to(state);
}

// --- samplers ---------------------------------------------------------------------------------------------------------------------------

bool encode_sampler(const graphics::SamplerDesc& s, ArrayView<uint32_t> state) {
  namespace ss = pkt::sampler_state;
  bool ok = true;
  const uint32_t u = address_mode(s.address_u, &ok), v = address_mode(s.address_v, &ok);
  if (!ok) [[unlikely]] return false;
  // s4.8: the bias times 256, rounded to nearest, clamped to -16 .. 16 - 1/256.
  const uint32_t bias_bits = f32_bits(s.lod_bias);
  int64_t bias = 0;
  if (finite(bias_bits)) {
    sf::Env env;
    bias = sf::to_int(sf::Format::F32, f32_mul(bias_bits, 0x43800000u), 32, false, env);
  } else if ((bias_bits & 0x007FFFFFu) == 0) {
    bias = (bias_bits >> 31) ? -4096 : 4095;   // an infinity clamps; a NaN is no bias
  }
  bias = bias < -4096 ? -4096 : bias > 4095 ? 4095 : bias;
  const uint32_t linear = 1, nearest = 0;
  XeLpDwords d(ss::kDwords);
  d.set(ss::kMinModeFilter, s.filter == graphics::Filter::Linear ? linear : nearest)
      .set(ss::kMagModeFilter, graphics::magnification_filter(s) == graphics::Filter::Linear ? linear : nearest)
      .set(ss::kMipModeFilter, 0)   // MIPFILTER_NONE: single-level images
      .set(ss::kTextureLODBias, static_cast<uint64_t>(bias) & 0x1FFFu)
      .set(ss::kMinLOD, 0)
      .set(ss::kMaxLOD, 0)
      .set(ss::kTCXAddressControlMode, u)
      .set(ss::kTCYAddressControlMode, v)
      .set(ss::kTCZAddressControlMode, u);
  return d.copy_to(state);
}

// --- viewport, scissor, blending ----------------------------------------------------------------------------------------------------------

bool encode_sf_clip_viewport(const graphics::Viewport& v, ArrayView<uint32_t> state) {
  namespace vp = pkt::sf_clip_viewport;
  const uint32_t x = f32_bits(v.x), y = f32_bits(v.y), w = f32_bits(v.width), h = f32_bits(v.height);
  const uint32_t zmin = f32_bits(v.min_depth), zmax = f32_bits(v.max_depth);
  if (!finite(x) || !finite(y) || !finite(w) || !finite(h) || !finite(zmin) || !finite(zmax)) [[unlikely]] return false;
  if (!f32_less(0, w) || !f32_less(0, h)) [[unlikely]] return false;   // also refuses a NaN
  const uint32_t half_w = f32_mul(w, kF32Half), half_h = f32_mul(h, kF32Half);
  const uint32_t minus_one = 0xBF800000u;
  XeLpDwords d(vp::kDwords);
  d.set(vp::kViewportMatrixElementM00, half_w)
      .set(vp::kViewportMatrixElementM11, half_h)
      .set(vp::kViewportMatrixElementM22, f32_sub(zmax, zmin))
      .set(vp::kViewportMatrixElementM30, f32_add(x, half_w))
      .set(vp::kViewportMatrixElementM31, f32_add(y, half_h))
      .set(vp::kViewportMatrixElementM32, zmin)
      .set(vp::kXMinClipGuardband, minus_one)
      .set(vp::kXMaxClipGuardband, kF32One)
      .set(vp::kYMinClipGuardband, minus_one)
      .set(vp::kYMaxClipGuardband, kF32One)
      .set(vp::kXMinViewPort, x)
      .set(vp::kXMaxViewPort, f32_last_pixel(x, w))
      .set(vp::kYMinViewPort, y)
      .set(vp::kYMaxViewPort, f32_last_pixel(y, h));
  return d.copy_to(state);
}

bool encode_cc_viewport(const graphics::Viewport& v, ArrayView<uint32_t> state) {
  namespace cc = pkt::cc_viewport;
  const uint32_t a = f32_bits(v.min_depth), b = f32_bits(v.max_depth);
  if (!finite(a) || !finite(b)) [[unlikely]] return false;
  const bool swap = f32_less(b, a);
  XeLpDwords d(cc::kDwords);
  d.set(cc::kMinimumDepth, swap ? b : a).set(cc::kMaximumDepth, swap ? a : b);
  return d.copy_to(state);
}

bool encode_scissor(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, ArrayView<uint32_t> state) {
  namespace sr = pkt::scissor_rect;
  if (x1 > 0x10000u || y1 > 0x10000u) [[unlikely]] return false;
  XeLpDwords d(sr::kDwords);
  if (x0 >= x1 || y0 >= y1) {
    d.set(sr::kScissorRectangleXMin, 1).set(sr::kScissorRectangleYMin, 1);   // empty: the minima above the (zero) maxima
  } else {
    d.set(sr::kScissorRectangleXMin, x0).set(sr::kScissorRectangleYMin, y0).set(sr::kScissorRectangleXMax, x1 - 1).set(sr::kScissorRectangleYMax, y1 - 1);
  }
  return d.copy_to(state);
}

bool encode_blend_state(const XeLpBlend& b, ArrayView<uint32_t> state) {
  namespace bs = pkt::blend_state;
  namespace be = pkt::blend_state_entry;
  namespace bf = pkt::enum_3d_color_buffer_blend_factor;
  namespace bfn = pkt::enum_3d_color_buffer_blend_function;
  if (state.size() < bs::kDwords + be::kDwords) [[unlikely]] return false;
  XeLpDwords head(bs::kDwords);
  head.set(bs::kIndependentAlphaBlendEnable, b.enable ? 1 : 0);
  XeLpDwords e(be::kDwords);
  e.set(be::kWriteDisableRed, (b.write_mask & 1u) ? 0 : 1)
      .set(be::kWriteDisableGreen, (b.write_mask & 2u) ? 0 : 1)
      .set(be::kWriteDisableBlue, (b.write_mask & 4u) ? 0 : 1)
      .set(be::kWriteDisableAlpha, (b.write_mask & 8u) ? 0 : 1)
      .set(be::kPreBlendColorClampEnable, 1)
      .set(be::kPostBlendColorClampEnable, 1)
      .set(be::kColorClampRange, 2);   // COLORCLAMP_RTFORMAT
  if (b.enable) {
    e.set(be::kColorBufferBlendEnable, 1)
        .set(be::kSourceBlendFactor, bf::kSRCALPHA)
        .set(be::kDestinationBlendFactor, bf::kINVSRCALPHA)
        .set(be::kColorBlendFunction, bfn::kADD)
        .set(be::kSourceAlphaBlendFactor, bf::kONE)
        .set(be::kDestinationAlphaBlendFactor, bf::kINVSRCALPHA)
        .set(be::kAlphaBlendFunction, bfn::kADD);
  }
  return head.copy_to(state) && e.copy_to(state.subview(bs::kDwords, be::kDwords));
}

uint32_t ps_blend_dword(const XeLpBlend& b) {
  namespace pb = pkt::state3d_ps_blend;
  namespace bf = pkt::enum_3d_color_buffer_blend_factor;
  uint32_t dw[2] = {};
  const ArrayView<uint32_t> view(dw, 2);
  bool ok = put_field(view, pb::kHasWriteableRT, b.write_mask != 0 ? 1 : 0);
  if (b.enable) {
    ok = ok && put_field(view, pb::kColorBufferBlendEnable, 1) && put_field(view, pb::kIndependentAlphaBlendEnable, 1) &&
         put_field(view, pb::kSourceBlendFactor, bf::kSRCALPHA) && put_field(view, pb::kDestinationBlendFactor, bf::kINVSRCALPHA) &&
         put_field(view, pb::kSourceAlphaBlendFactor, bf::kONE) && put_field(view, pb::kDestinationAlphaBlendFactor, bf::kINVSRCALPHA);
  }
  return ok ? dw[1] : 0;
}

// --- vertex fetch -------------------------------------------------------------------------------------------------------------------------

bool vertex_float_format(graphics::VertexFormat format, uint32_t* surface_format, uint32_t* components) {
  namespace f = pkt::surface_format;
  static constexpr uint32_t kFloat[4] = {f::kR32FLOAT, f::kR32G32FLOAT, f::kR32G32B32FLOAT, f::kR32G32B32A32FLOAT};
  const uint32_t index = static_cast<uint32_t>(format);
  if (index >= 4) [[unlikely]] return false;
  *surface_format = kFloat[index];
  *components = index + 1;
  return true;
}

bool encode_vertex_element(uint32_t buffer, uint32_t offset, uint32_t surface_format, uint32_t components, ArrayView<uint32_t> state) {
  namespace ve = pkt::vertex_element_state;
  namespace vcc = pkt::enum_3d_vertex_component_control;
  if (components > 4) [[unlikely]] return false;
  const Field controls[4] = {ve::kComponent0Control, ve::kComponent1Control, ve::kComponent2Control, ve::kComponent3Control};
  XeLpDwords d(ve::kDwords);
  d.set(ve::kVertexBufferIndex, buffer).set(ve::kValid, 1);
  if (components == 0) {
    d.set(ve::kSourceElementFormat, pkt::surface_format::kR32G32B32A32FLOAT);
  } else {
    d.set(ve::kSourceElementFormat, surface_format).set(ve::kSourceElementOffset, offset);
  }
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t control = c < components ? vcc::kSTORESRC : c == 3 ? vcc::kSTORE1FP : vcc::kSTORE0;
    d.set(controls[c], control);
  }
  return d.copy_to(state);
}

uint32_t compare_function(graphics::CompareOp op) {
  using graphics::CompareOp;
  namespace cf = pkt::enum_3d_compare_function;
  switch (op) {
    case CompareOp::Never: return cf::kNEVER;
    case CompareOp::Less: return cf::kLESS;
    case CompareOp::Equal: return cf::kEQUAL;
    case CompareOp::LessEqual: return cf::kLEQUAL;
    case CompareOp::Greater: return cf::kGREATER;
    case CompareOp::NotEqual: return cf::kNOTEQUAL;
    case CompareOp::GreaterEqual: return cf::kGEQUAL;
    default: return cf::kALWAYS;
  }
}

}  // namespace hardware::intel_xelp

#endif  // INTEL_XELP_3D_DEVICE
