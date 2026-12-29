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

// The per-draw rasterizer state of an A5xx; see AdrenoA5xxRaster.hpp.
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRaster.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

namespace hardware::adreno_a5xx {

using adreno_cs::StreamWriter;
namespace sf = emulation::softfloat;

namespace {

StateError finish(const StreamWriter& out) { return out.ok() ? StateError::None : StateError::Stream; }

uint32_t f_add(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
uint32_t f_sub(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::sub(sf::Format::F32, a, b, env));
}
uint32_t f_mul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, a, b, env));
}
bool f_nan(uint32_t a) { return sf::is_nan(sf::Format::F32, a); }
// The value rounded by `mode` to a signed 32-bit integer (saturating; NaN gives 0).
int64_t f_round(uint32_t a, sf::Rounding mode) {
  sf::Env env;
  return static_cast<int32_t>(static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, a, mode, 32, false, 0, env)));
}

uint32_t clamp_coordinate(int64_t v, uint32_t limit) { return static_cast<uint32_t>(v < 0 ? 0 : v > int64_t{limit} ? int64_t{limit} : v); }

// TL / BR words of the scissor registers: X in 14:0, Y in 30:16 (the same layout in all of them), WINDOW_OFFSET_DISABLE clear.
uint32_t corner(uint32_t x, uint32_t y) { return reg::kGrasScScreenScissorTl0_X.place(x) | reg::kGrasScScreenScissorTl0_Y.place(y); }

bool rect_fits(const GpuRect& r) {
  return r.width != 0 && r.height != 0 && r.x <= kMaxRegisterCoordinate && r.y <= kMaxRegisterCoordinate && r.width - 1 <= kMaxRegisterCoordinate - r.x &&
         r.height - 1 <= kMaxRegisterCoordinate - r.y;
}

}  // namespace

ViewportRegisters viewport_registers(const ViewportBits& v) {
  ViewportRegisters r;
  r.xscale = f_mul(v.width, kF32Half);
  r.xoffset = f_add(v.x, r.xscale);
  r.yscale = f_mul(v.height, kF32Half);
  r.yoffset = f_add(v.y, r.yscale);
  r.zoffset = v.min_depth;
  r.zscale = f_sub(v.max_depth, v.min_depth);
  sf::Env env;
  r.zclamp_near = static_cast<uint32_t>(sf::minimum(sf::Format::F32, v.min_depth, v.max_depth, env));
  r.zclamp_far = static_cast<uint32_t>(sf::maximum(sf::Format::F32, v.min_depth, v.max_depth, env));
  return r;
}

StateError emit_viewport(StreamWriter& out, const ViewportRegisters& r) {
  const uint32_t values[6] = {r.xoffset, r.xscale, r.yoffset, r.yscale, r.zoffset, r.zscale};
  out.write_registers(reg::kGrasClVportXoffset0, ArrayView<const uint32_t>(values, 6));
  const uint32_t clamp[2] = {r.zclamp_near, r.zclamp_far};
  out.write_registers(reg::kGrasClViewportZclampNear0, ArrayView<const uint32_t>(clamp, 2));
  return finish(out);
}

GpuRect viewport_rect(const ViewportBits& v, uint32_t width, uint32_t height) {
  if (f_nan(v.x) || f_nan(v.y) || f_nan(v.width) || f_nan(v.height)) [[unlikely]] return GpuRect{};
  // (a negative width or height covers [x + w, x))
  const int64_t a = f_round(v.x, sf::Rounding::Down), b = f_round(f_add(v.x, v.width), sf::Rounding::Up);
  const int64_t c = f_round(v.y, sf::Rounding::Down), d = f_round(f_add(v.y, v.height), sf::Rounding::Up);
  const int64_t x0 = a < b ? a : b, x1 = a < b ? b : a, y0 = c < d ? c : d, y1 = c < d ? d : c;
  const uint32_t cx0 = clamp_coordinate(x0, width), cx1 = clamp_coordinate(x1, width);
  const uint32_t cy0 = clamp_coordinate(y0, height), cy1 = clamp_coordinate(y1, height);
  return GpuRect{cx0, cy0, cx1 - cx0, cy1 - cy0};
}

GpuRect intersect(const GpuRect& a, const GpuRect& b) {
  const uint64_t ax1 = uint64_t{a.x} + a.width, bx1 = uint64_t{b.x} + b.width, ay1 = uint64_t{a.y} + a.height, by1 = uint64_t{b.y} + b.height;
  const uint64_t x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
  const uint64_t x1 = ax1 < bx1 ? ax1 : bx1, y1 = ay1 < by1 ? ay1 : by1;
  if (x1 <= x0 || y1 <= y0) return GpuRect{};
  return GpuRect{static_cast<uint32_t>(x0), static_cast<uint32_t>(y0), static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)};
}

StateError emit_scissors(StreamWriter& out, const GpuRect& scissor, const GpuRect& viewport) {
  if (!rect_fits(scissor) || !rect_fits(viewport)) [[unlikely]] return StateError::BadArgument;
  const uint32_t screen[2] = {corner(scissor.x, scissor.y), corner(scissor.x + scissor.width - 1, scissor.y + scissor.height - 1)};
  out.write_registers(reg::kGrasScScreenScissorTl0, ArrayView<const uint32_t>(screen, 2));
  const uint32_t view[2] = {corner(viewport.x, viewport.y), corner(viewport.x + viewport.width - 1, viewport.y + viewport.height - 1)};
  out.write_registers(reg::kGrasScViewportScissorTl0, ArrayView<const uint32_t>(view, 2));
  return finish(out);
}

uint32_t gras_su_cntl(const RasterizerDesc& d) {
  return reg::kGrasSuCntl_CullFront.place(d.cull_front ? 1 : 0) | reg::kGrasSuCntl_CullBack.place(d.cull_back ? 1 : 0) |
         reg::kGrasSuCntl_FrontCw.place(d.front_cw ? 1 : 0) | reg::kGrasSuCntl_Linehalfwidth.place(d.line_half_width_q2);
}

uint32_t pc_primitive_cntl(const RasterizerDesc& d) {
  return reg::kPcPrimitiveCntl_StrideInVpc.place(d.stride_in_vpc) | reg::kPcPrimitiveCntl_PrimitiveRestart.place(d.primitive_restart ? 1 : 0) |
         reg::kPcPrimitiveCntl_ProvokingVtxLast.place(d.provoking_last ? 1 : 0);
}

StateError emit_rasterizer(StreamWriter& out, const RasterizerDesc& d) {
  if (d.stride_in_vpc > 0x7F || d.line_half_width_q2 > 0xFF || d.point_size_q4 > 0xFFFF) [[unlikely]] return StateError::BadArgument;
  out.write_register(reg::kGrasSuCntl, gras_su_cntl(d));
  out.write_register(reg::kGrasSuPointSize, d.point_size_q4);
  out.write_register(reg::kPcPrimitiveCntl, pc_primitive_cntl(d));
  out.write_register(reg::kGrasClCntl, reg::kGrasClCntl_ZeroGbScaleZ.place(1) | reg::kGrasClCntl_VpClipCodeIgnore.place(d.gmem ? 1 : 0));
  return finish(out);
}

StateError emit_constants(StreamWriter& out, ShaderStage stage, ConstByteView bytes) {
  if (stage == ShaderStage::Compute || bytes.size() % 16 != 0 || bytes.size() / 16 > kMaxGraphicsConstVec4) [[unlikely]] return StateError::BadArgument;
  const uint32_t block = stage == ShaderStage::Vertex ? penum::a4xx_state_block::kSb4VsShader : penum::a4xx_state_block::kSb4FsShader;
  // In loads of at most kConstantChunkVec4 vec4 (a small payload on the stack), each at its DST_OFF in vec4.
  const uint32_t total = static_cast<uint32_t>(bytes.size() / 16);
  for (uint32_t first = 0; first < total; first += kConstantChunkVec4) {
    const uint32_t count = total - first < kConstantChunkVec4 ? total - first : kConstantChunkVec4;
    uint32_t payload[kConstantChunkVec4 * 4];
    for (uint32_t i = 0; i < count * 4; ++i) {
      const uint64_t at = uint64_t{first} * 16 + uint64_t{i} * 4;
      payload[i] = uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
    }
    const DescriptorError e =
        emit_load_state4(out, block, penum::a4xx_state_type::kSt4Constants, first, count, ArrayView<const uint32_t>(payload, count * 4));
    if (e == DescriptorError::Stream) [[unlikely]] return StateError::Stream;
    if (e != DescriptorError::None) [[unlikely]] return StateError::BadArgument;
  }
  return StateError::None;
}

StateError emit_stream_out_buffers(StreamWriter& out, ArrayView<const StreamOutBuffer> buffers, uint32_t used) {
  if (buffers.size() < kStreamOutBuffers || used >= (1u << kStreamOutBuffers)) [[unlikely]] return StateError::BadArgument;
  for (uint32_t n = 0; n < kStreamOutBuffers; ++n) {
    if (((used >> n) & 1) == 0) continue;
    const StreamOutBuffer& b = buffers[n];
    if (!b.bound || b.base == 0 || (b.base & 3) != 0 || (b.offset & 3) != 0 || b.offset > b.end) [[unlikely]] return StateError::BadArgument;
    const uint32_t stride = n * reg::kVpcSoArrayStride;
    out.write_register64(reg::kVpcSoBufferBase + stride, b.base);
    out.write_register(reg::kVpcSoBufferSize + stride, b.end);
    out.write_register(reg::kVpcSoBufferOffset + stride, b.offset);
  }
  return finish(out);
}

uint64_t stream_out_fit(ArrayView<const StreamOutBuffer> buffers, const uint32_t (&stride)[kStreamOutBuffers], uint32_t used, uint64_t primitives,
                        uint32_t vertices) {
  uint64_t fit = primitives;
  for (uint32_t n = 0; n < kStreamOutBuffers && n < buffers.size(); ++n) {
    if (((used >> n) & 1) == 0 || stride[n] == 0) continue;
    const StreamOutBuffer& b = buffers[n];
    const uint64_t room = b.end > b.offset ? b.end - b.offset : 0;
    const uint64_t each = uint64_t{stride[n]} * vertices;
    const uint64_t here = each ? room / each : primitives;
    fit = here < fit ? here : fit;
  }
  return fit;
}

int32_t lod_fixed(uint32_t f32, int32_t lo, int32_t hi) {
  if (f_nan(f32)) [[unlikely]] return lo;
  sf::Env env;
  const int64_t v = static_cast<int32_t>(static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, f32, sf::Rounding::NearestEven, 32, false, 8, env)));
  return static_cast<int32_t>(v < lo ? lo : v > hi ? hi : v);
}

}  // namespace hardware::adreno_a5xx
