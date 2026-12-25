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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRender.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"

namespace hardware::vmw_svga {

namespace {
static_assert(cmd::kBytes3dSetrenderstate == 4 && cmd::kBytes3dSettexturestate == 4 && cmd::kBytes3dSetrendertarget == 20 &&
              cmd::kBytes3dSetviewport == 20 && cmd::kBytes3dSetscissorrect == 20 && cmd::kBytes3dSetzrange == 12 && cmd::kBytes3dClear == 20 &&
              cmd::kBytes3dPresent == 4 && cmd::kBytes3dDrawPrimitives == 12);
static_assert(layout::SVGA3dVertexDecl::kBytes == 36 && layout::SVGA3dPrimitiveRange::kBytes == 28 && layout::SVGA3dRect::kBytes == 16 &&
              layout::SVGA3dCopyRect::kBytes == 24);

// The bits of a float: sign, the unbiased exponent and the 24-bit significand (the implicit one included for normal numbers).
struct FloatParts {
  bool negative;
  bool nan;
  bool infinite;
  int32_t exponent;
  uint32_t significand;
};
FloatParts parts_of(uint32_t bits) {
  const uint32_t e = (bits >> 23) & 0xFF, m = bits & 0x7FFFFF;
  FloatParts p{(bits >> 31) != 0, e == 0xFF && m != 0, e == 0xFF && m == 0, 0, 0};
  // value = significand * 2^(exponent - 23)
  p.exponent = e == 0 ? -126 : int32_t(e) - 127;
  p.significand = e == 0 ? m : (m | 0x800000u);
  return p;
}

// |value| as an integer, rounded (half away from zero) or truncated, saturating at 2^40.
uint64_t magnitude(const FloatParts& p, bool round) {
  constexpr uint64_t kCap = uint64_t{1} << 40;
  if (p.infinite) return kCap;
  const int32_t shift = p.exponent - 23;   // value = significand << shift
  if (shift >= 0) return shift >= 17 ? kCap : uint64_t{p.significand} << shift;
  const int32_t right = -shift;
  if (right > 25) return 0;   // below 0.5
  const uint64_t m = p.significand;
  return round ? (m + (uint64_t{1} << (right - 1))) >> right : m >> right;
}

int64_t to_integer(uint32_t bits, int64_t lo, int64_t hi, bool round) {
  const FloatParts p = parts_of(bits);
  if (p.nan) return lo;
  const uint64_t m = magnitude(p, round);
  const int64_t v = p.negative ? -int64_t(m) : int64_t(m);
  return v < lo ? lo : (v > hi ? hi : v);
}

bool fits(ArrayView<const uint32_t> body, ConstByteView trailing) {
  return body.size() * 4 + trailing.size() <= kMaxCommandInBufferBytes - 8;
}
}  // namespace

// --- Floats ---

int64_t float_bits_round(uint32_t bits, int64_t lo, int64_t hi) { return to_integer(bits, lo, hi, true); }
int64_t float_bits_truncate(uint32_t bits, int64_t lo, int64_t hi) { return to_integer(bits, lo, hi, false); }

uint32_t float_bits_unorm8(uint32_t bits) {
  const FloatParts p = parts_of(bits);
  if (p.nan || p.negative) return 0;
  if (p.infinite || bits >= kFloatOne) return 255;
  // value * 255 = significand * 255 * 2^(exponent - 23), rounded; value < 1, so exponent <= -1.
  const int32_t right = 23 - p.exponent;   // >= 24
  if (right > 63) return 0;
  const uint64_t scaled = uint64_t{p.significand} * 255;
  return uint32_t((scaled + (uint64_t{1} << (right - 1))) >> right);
}

#if !defined(__aarch64__)
namespace g = graphics;

uint32_t argb_of(const g::Vec4& color) {
  return float_bits_unorm8(float_bits(color.w)) << 24 | float_bits_unorm8(float_bits(color.x)) << 16 | float_bits_unorm8(float_bits(color.y)) << 8 |
         float_bits_unorm8(float_bits(color.z));
}

uint32_t argb_of_rgba(const float rgba[4]) {
  return float_bits_unorm8(float_bits(rgba[3])) << 24 | float_bits_unorm8(float_bits(rgba[0])) << 16 | float_bits_unorm8(float_bits(rgba[1])) << 8 |
         float_bits_unorm8(float_bits(rgba[2]));
}
#endif  // !__aarch64__

// --- Commands ---

bool write_set_render_states(VmwSvgaCommandWriter& writer, uint32_t cid, ArrayView<const RenderState> states) {
  if (states.empty() || states.size() > kMaxRenderStatesPerCommand) [[unlikely]] return false;
  uint32_t words[2 * kMaxRenderStatesPerCommand];
  uint32_t n = 0;
  for (const RenderState& s : states) {
    if (s.name < def::kRsMin || s.name >= def::kRsMax) [[unlikely]] return false;
    words[n++] = s.name;
    words[n++] = s.value;
  }
  const uint32_t body[1] = {cid};
  return writer.command_3d(cmd::k3dSetrenderstate, ArrayView<const uint32_t>(body, 1), words_as_bytes(ArrayView<const uint32_t>(words, n)));
}

bool write_set_texture_states(VmwSvgaCommandWriter& writer, uint32_t cid, ArrayView<const TextureState> states) {
  if (states.empty() || states.size() > kMaxTextureStatesPerCommand) [[unlikely]] return false;
  uint32_t words[3 * kMaxTextureStatesPerCommand];
  uint32_t n = 0;
  for (const TextureState& s : states) {
    if (s.name < def::kTsMin || s.name >= def::kTsMax || s.stage >= reg::kNumTextureUnits) [[unlikely]] return false;
    words[n++] = s.stage;
    words[n++] = s.name;
    words[n++] = s.value;
  }
  const uint32_t body[1] = {cid};
  return writer.command_3d(cmd::k3dSettexturestate, ArrayView<const uint32_t>(body, 1), words_as_bytes(ArrayView<const uint32_t>(words, n)));
}

bool write_set_render_target(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t type, uint32_t sid, uint32_t face, uint32_t mip) {
  if (type >= def::kRtMax) [[unlikely]] return false;
  const uint32_t body[5] = {cid, type, sid, face, mip};
  return writer.command_3d(cmd::k3dSetrendertarget, ArrayView<const uint32_t>(body, 5));
}

bool write_set_viewport(VmwSvgaCommandWriter& writer, uint32_t cid, const RenderRect& rect) {
  const uint32_t body[5] = {cid, rect.x, rect.y, rect.w, rect.h};
  return writer.command_3d(cmd::k3dSetviewport, ArrayView<const uint32_t>(body, 5));
}

bool write_set_scissor_rect(VmwSvgaCommandWriter& writer, uint32_t cid, const RenderRect& rect) {
  const uint32_t body[5] = {cid, rect.x, rect.y, rect.w, rect.h};
  return writer.command_3d(cmd::k3dSetscissorrect, ArrayView<const uint32_t>(body, 5));
}

bool write_set_zrange(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t min_bits, uint32_t max_bits) {
  const uint32_t body[3] = {cid, min_bits, max_bits};
  return writer.command_3d(cmd::k3dSetzrange, ArrayView<const uint32_t>(body, 3));
}

bool write_clear(VmwSvgaCommandWriter& writer, uint32_t cid, uint32_t flags, uint32_t color, uint32_t depth_bits, uint32_t stencil,
                 ArrayView<const RenderRect> rects) {
  constexpr uint32_t kKnown = def::kClearColor | def::kClearDepth | def::kClearStencil;
  if (flags == 0 || (flags & ~kKnown) != 0 || rects.empty() || rects.size() > kMaxClearRects) [[unlikely]] return false;
  uint32_t words[4 * kMaxClearRects];
  uint32_t n = 0;
  for (const RenderRect& r : rects) {
    words[n++] = r.x;
    words[n++] = r.y;
    words[n++] = r.w;
    words[n++] = r.h;
  }
  const uint32_t body[5] = {cid, flags, color, depth_bits, stencil};
  return writer.command_3d(cmd::k3dClear, ArrayView<const uint32_t>(body, 5), words_as_bytes(ArrayView<const uint32_t>(words, n)));
}

bool write_present(VmwSvgaCommandWriter& writer, uint32_t sid, ArrayView<const CopyRect> rects) {
  if (rects.empty() || rects.size() > kMaxClearRects) [[unlikely]] return false;
  uint32_t words[6 * kMaxClearRects];
  uint32_t n = 0;
  for (const CopyRect& r : rects) {
    words[n++] = r.x;
    words[n++] = r.y;
    words[n++] = r.w;
    words[n++] = r.h;
    words[n++] = r.src_x;
    words[n++] = r.src_y;
  }
  const uint32_t body[1] = {sid};
  return writer.command_3d(cmd::k3dPresent, ArrayView<const uint32_t>(body, 1), words_as_bytes(ArrayView<const uint32_t>(words, n)));
}

bool write_draw_primitives(VmwSvgaCommandWriter& writer, uint32_t cid, ArrayView<const VertexDecl> decls, ArrayView<const PrimitiveRange> ranges) {
  if (decls.empty() || decls.size() > reg::kMaxVertexArrays || ranges.empty() || ranges.size() > reg::kMaxDrawPrimitiveRanges) [[unlikely]] return false;
  uint32_t words[9 * reg::kMaxVertexArrays + 7 * reg::kMaxDrawPrimitiveRanges];
  uint32_t n = 0;
  for (const VertexDecl& d : decls) {
    if (d.type >= def::kDecltypeMax || d.usage >= def::kDeclusageMax || d.sid == def::kInvalidId) [[unlikely]] return false;
    const uint32_t decl[9] = {d.type, d.method, d.usage, d.usage_index, d.sid, d.offset, d.stride, d.first, d.last};
    for (uint32_t w : decl) words[n++] = w;
  }
  for (const PrimitiveRange& r : ranges) {
    if (r.prim_type == def::kPrimitiveInvalid || r.prim_type > def::kPrimitivePredxMax || r.primitive_count == 0) [[unlikely]] return false;
    const bool indexed = r.index_sid != def::kInvalidId;
    if (indexed && ((r.index_width != 2 && r.index_width != 4) || r.index_stride != r.index_width)) [[unlikely]] return false;
    if (!indexed && (r.index_width != 0 || r.index_stride != 0 || r.index_offset != 0 || r.index_bias != 0)) [[unlikely]] return false;
    const uint32_t range[7] = {r.prim_type, r.primitive_count, r.index_sid, r.index_offset, r.index_stride, r.index_width, uint32_t(r.index_bias)};
    for (uint32_t w : range) words[n++] = w;
  }
  const uint32_t body[3] = {cid, uint32_t(decls.size()), uint32_t(ranges.size())};
  const ConstByteView trailing = words_as_bytes(ArrayView<const uint32_t>(words, n));
  if (!fits(ArrayView<const uint32_t>(body, 3), trailing)) [[unlikely]] return false;
  return writer.command_3d(cmd::k3dDrawPrimitives, ArrayView<const uint32_t>(body, 3), trailing);
}

// --- Translation ---
#if !defined(__aarch64__)

uint32_t svga_compare(g::CompareOp op) {
  const uint32_t v = uint32_t(op);
  return v <= uint32_t(g::CompareOp::Always) ? def::kCmpNever + v : 0;   // (the same order: Never .. Always)
}

uint32_t svga_stencil_op(g::StencilOp op) {
  const uint32_t v = uint32_t(op);
  return v <= uint32_t(g::StencilOp::DecrementWrap) ? def::kStencilopKeep + v : 0;   // (Keep, Zero, Replace, IncrSat, DecrSat, Invert, Incr, Decr)
}

uint32_t svga_blend_factor(g::BlendFactor f) {
  constexpr uint32_t kTable[g::kBlendFactorCount] = {
      def::kBlendopZero,        def::kBlendopOne,          def::kBlendopSrccolor,     def::kBlendopInvsrccolor,  def::kBlendopSrcalpha,
      def::kBlendopInvsrcalpha, def::kBlendopDestcolor,    def::kBlendopInvdestcolor, def::kBlendopDestalpha,    def::kBlendopInvdestalpha,
      def::kBlendopSrcalphasat, def::kBlendopBlendfactor,  def::kBlendopInvblendfactor, def::kBlendopBlendfactoralpha, def::kBlendopInvblendfactoralpha,
      0, 0, 0, 0};   // (dual source: not on this device)
  const uint32_t v = uint32_t(f);
  return v < g::kBlendFactorCount ? kTable[v] : 0;
}

uint32_t svga_blend_equation(g::BlendOp op) {
  const uint32_t v = uint32_t(op);
  return v <= uint32_t(g::BlendOp::Max) ? def::kBlendeqAdd + v : 0;   // (Add, Subtract, RevSubtract, Minimum, Maximum)
}

uint32_t svga_cull(g::CullMode mode) {
  return mode == g::CullMode::None ? def::kFaceNone : (mode == g::CullMode::Back ? def::kFaceBack : def::kFaceFront);
}

uint32_t svga_winding(g::FrontFace face) { return face == g::FrontFace::CounterClockwise ? def::kFrontwindingCcw : def::kFrontwindingCw; }

uint32_t svga_address(g::AddressMode mode) {
  constexpr uint32_t kTable[5] = {def::kTexAddressWrap, def::kTexAddressClamp, def::kTexAddressMirror, def::kTexAddressBorder, def::kTexAddressMirroronce};
  const uint32_t v = uint32_t(mode);
  return v < 5 ? kTable[v] : 0;
}

uint32_t svga_filter(g::Filter filter) { return filter == g::Filter::Linear ? def::kTexFilterLinear : def::kTexFilterNearest; }

uint32_t svga_mip_filter(g::MipFilter filter) {
  return filter == g::MipFilter::None ? def::kTexFilterNone : (filter == g::MipFilter::Linear ? def::kTexFilterLinear : def::kTexFilterNearest);
}

uint32_t svga_decl_type(g::VertexFormat format) {
  const uint32_t v = uint32_t(format);
  return v <= uint32_t(g::VertexFormat::Float4) ? def::kDecltypeFloat1 + v : 0xFFFFFFFFu;
}

bool svga_primitives(g::PrimitiveTopology topology, uint32_t vertices, uint32_t* type, uint32_t* count) {
  switch (topology) {
    case g::PrimitiveTopology::TriangleList: *type = def::kPrimitiveTrianglelist, *count = vertices / 3; return true;
    case g::PrimitiveTopology::LineList: *type = def::kPrimitiveLinelist, *count = vertices / 2; return true;
    case g::PrimitiveTopology::PointList: *type = def::kPrimitivePointlist, *count = vertices; return true;
    default: return false;
  }
}
#endif  // !__aarch64__

}  // namespace hardware::vmw_svga
