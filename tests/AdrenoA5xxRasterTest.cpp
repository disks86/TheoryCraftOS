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

// Host test of the A5xx rasterizer helpers (AdrenoA5xxRaster) on the stream decoder: the viewport transform (with negative heights and NaN
// depths), its pixel rectangle, scissors at and past the register limits, GRAS_SU_CNTL and PC_PRIMITIVE_CNTL, constants loaded in chunks,
// stream-output buffer bindings and refusals, how many primitives fit the buffers, and the sampler LOD fixed point.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA5xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRaster.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "ObjectContainer/List.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::FakeAdrenoA5xxStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

uint32_t f(float v) { return __builtin_bit_cast(uint32_t, v); }

drivertest::DmaArena g_arena;

struct Stream {
  List<uint32_t> words{g_arena};
  adreno_cs::StreamWriter w{adreno_cs::Generation::A5xx, words};
  FakeAdrenoA5xxStream decoded;
  bool decode() { return decoded.decode(ArrayView<const uint32_t>(words.view().data(), words.count())); }
};

uint32_t xy(uint32_t x, uint32_t y) { return reg::kGrasScScreenScissorTl0_X.place(x) | reg::kGrasScScreenScissorTl0_Y.place(y); }

void test_viewport() {
  ViewportBits v;
  v.x = f(10), v.y = f(20), v.width = f(40), v.height = f(10), v.min_depth = f(0.25f), v.max_depth = f(0.75f);
  ViewportRegisters r = viewport_registers(v);
  CHECK_EQ(r.xscale, f(20));
  CHECK_EQ(r.xoffset, f(30));
  CHECK_EQ(r.yscale, f(5));
  CHECK_EQ(r.yoffset, f(25));
  CHECK_EQ(r.zoffset, f(0.25f));
  CHECK_EQ(r.zscale, f(0.5f));
  CHECK_EQ(r.zclamp_near, f(0.25f));
  CHECK_EQ(r.zclamp_far, f(0.75f));
  // Reversed depth: the scale is negative, the clamp still near <= far.
  v.min_depth = f(1), v.max_depth = f(0);
  r = viewport_registers(v);
  CHECK_EQ(r.zscale, f(-1));
  CHECK_EQ(r.zclamp_near, f(0));
  CHECK_EQ(r.zclamp_far, f(1));
  // A negative height (the Vulkan flip): y offset y + h/2, scale h/2 negative; the pixel rectangle is the rows it covers.
  v.y = f(30), v.height = f(-10);
  r = viewport_registers(v);
  CHECK_EQ(r.yscale, f(-5));
  CHECK_EQ(r.yoffset, f(25));
  GpuRect px = viewport_rect(v, 64, 64);
  CHECK_EQ(px.y, 20);
  CHECK_EQ(px.height, 10);
  // Fractions round outwards; the rectangle is clamped to the target, and empty when outside it.
  v = ViewportBits();
  v.x = f(-3.5f), v.y = f(1.25f), v.width = f(10), v.height = f(100);
  px = viewport_rect(v, 32, 16);
  CHECK_EQ(px.x, 0);
  CHECK_EQ(px.width, 7);   // -3.5 .. 6.5 -> 0 .. 7
  CHECK_EQ(px.y, 1);
  CHECK_EQ(px.height, 15);
  v.x = f(100);
  px = viewport_rect(v, 32, 16);
  CHECK(px.width == 0 || px.height == 0);
  v = ViewportBits();
  v.width = __builtin_bit_cast(uint32_t, 0x7fc00000u), v.height = f(4);   // NaN width
  px = viewport_rect(v, 32, 16);
  CHECK_EQ(px.width, 0);
  Stream s;
  CHECK(emit_viewport(s.w, viewport_registers(v)) == StateError::None);
  CHECK(s.decode());
  CHECK(s.decoded.last(reg::kGrasClVportXoffset0).has_value());
  CHECK(s.decoded.last(reg::kGrasClViewportZclampFar0).has_value());
}

void test_scissors() {
  CHECK_EQ(intersect(GpuRect{0, 0, 10, 10}, GpuRect{5, 5, 10, 10}).width, 5);
  CHECK_EQ(intersect(GpuRect{0, 0, 10, 10}, GpuRect{20, 0, 10, 10}).width, 0);
  Stream s;
  CHECK(emit_scissors(s.w, GpuRect{2, 3, 4, 5}, GpuRect{0, 0, 64, 32}) == StateError::None);
  CHECK(s.decode());
  CHECK_EQ(s.decoded.value(reg::kGrasScScreenScissorTl0), xy(2, 3));
  CHECK_EQ(s.decoded.value(reg::kGrasScScreenScissorBr0), xy(5, 7));
  CHECK_EQ(s.decoded.value(reg::kGrasScViewportScissorBr0), xy(63, 31));
  // The largest coordinate fits; one past it, and an empty rectangle, are refused (and write nothing).
  Stream edge;
  CHECK(emit_scissors(edge.w, GpuRect{kMaxRegisterCoordinate, kMaxRegisterCoordinate, 1, 1}, GpuRect{0, 0, 1, 1}) == StateError::None);
  Stream bad;
  CHECK(emit_scissors(bad.w, GpuRect{kMaxRegisterCoordinate, 0, 2, 1}, GpuRect{0, 0, 1, 1}) == StateError::BadArgument);
  CHECK(emit_scissors(bad.w, GpuRect{0, 0, 0, 1}, GpuRect{0, 0, 1, 1}) == StateError::BadArgument);
  CHECK(emit_scissors(bad.w, GpuRect{0, 0, 1, 1}, GpuRect{0, 0, 1, 0}) == StateError::BadArgument);
  CHECK(emit_scissors(bad.w, GpuRect{0xFFFFFFFFu, 0, 2, 1}, GpuRect{0, 0, 1, 1}) == StateError::BadArgument);
  CHECK_EQ(bad.words.count(), 0);
}

void test_rasterizer() {
  RasterizerDesc d;
  d.cull_back = true;
  d.front_cw = true;
  d.provoking_last = true;
  d.primitive_restart = true;
  d.stride_in_vpc = 12;
  const uint32_t su = gras_su_cntl(d);
  CHECK_EQ(reg::kGrasSuCntl_CullBack.take(su), 1);
  CHECK_EQ(reg::kGrasSuCntl_CullFront.take(su), 0);
  CHECK_EQ(reg::kGrasSuCntl_FrontCw.take(su), 1);
  CHECK_EQ(reg::kGrasSuCntl_Linehalfwidth.take(su), 2);
  const uint32_t pc = pc_primitive_cntl(d);
  CHECK_EQ(reg::kPcPrimitiveCntl_StrideInVpc.take(pc), 12);
  CHECK_EQ(reg::kPcPrimitiveCntl_PrimitiveRestart.take(pc), 1);
  CHECK_EQ(reg::kPcPrimitiveCntl_ProvokingVtxLast.take(pc), 1);
  Stream s;
  CHECK(emit_rasterizer(s.w, d) == StateError::None);
  CHECK(s.decode());
  CHECK_EQ(s.decoded.value(reg::kPcPrimitiveCntl), pc);
  CHECK_EQ(s.decoded.value(reg::kGrasSuCntl), su);
  CHECK_EQ(reg::kGrasClCntl_VpClipCodeIgnore.take(s.decoded.value(reg::kGrasClCntl)), 0);
  d.gmem = true;
  Stream g;
  CHECK(emit_rasterizer(g.w, d) == StateError::None);
  CHECK(g.decode());
  CHECK_EQ(reg::kGrasClCntl_VpClipCodeIgnore.take(g.decoded.value(reg::kGrasClCntl)), 1);
  // A stride past its 7 bits is refused.
  d.stride_in_vpc = 0x80;
  Stream bad;
  CHECK(emit_rasterizer(bad.w, d) == StateError::BadArgument);
}

void test_constants() {
  // 70 vec4: chunks of 32, 32 and 6, at their offsets, into the FS block.
  std::vector<uint8_t> bytes(70 * 16);
  for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<uint8_t>(i);
  Stream s;
  CHECK(emit_constants(s.w, ShaderStage::Fragment, ConstByteView(bytes.data(), bytes.size())) == StateError::None);
  CHECK(s.decode());
  const std::vector<const FakeAdrenoA5xxStream::Entry*> loads = s.decoded.packets(op::kCpLoadState4);
  CHECK_EQ(loads.size(), 3);
  if (loads.size() == 3) {
    CHECK_EQ(loads[0]->payload[0] & 0x3FFF, 0);
    CHECK_EQ(loads[1]->payload[0] & 0x3FFF, 32);
    CHECK_EQ(loads[2]->payload[0] & 0x3FFF, 64);
    CHECK_EQ((loads[2]->payload[0] >> 18) & 0xF, penum::a4xx_state_block::kSb4FsShader);
    CHECK_EQ(loads[2]->payload.size(), 3 + 6 * 4);
    CHECK_EQ(loads[1]->payload[3], 0x03020100u);   // bytes 512..515 of the pattern (i mod 256)
    CHECK_EQ(loads[2]->payload[4], 0x07060504u);
  }
  // Empty is nothing; a size that is not whole vec4 or past the stage's constants is refused.
  Stream e;
  CHECK(emit_constants(e.w, ShaderStage::Vertex, ConstByteView()) == StateError::None);
  CHECK_EQ(e.words.count(), 0);
  CHECK(emit_constants(e.w, ShaderStage::Vertex, ConstByteView(bytes.data(), 20)) == StateError::BadArgument);
  std::vector<uint8_t> big((kMaxGraphicsConstVec4 + 1) * 16);
  CHECK(emit_constants(e.w, ShaderStage::Vertex, ConstByteView(big.data(), big.size())) == StateError::BadArgument);
  CHECK(emit_constants(e.w, ShaderStage::Compute, ConstByteView(bytes.data(), 16)) == StateError::BadArgument);
}

void test_stream_out_buffers() {
  StreamOutBuffer b[kStreamOutBuffers];
  b[0] = StreamOutBuffer{true, 0x10000, 100, 16};
  b[2] = StreamOutBuffer{true, 0x1'0002'0000ull, 64, 0};
  Stream s;
  CHECK(emit_stream_out_buffers(s.w, ArrayView<const StreamOutBuffer>(b, kStreamOutBuffers), 0b101) == StateError::None);
  CHECK(s.decode());
  CHECK_EQ(s.decoded.value(reg::kVpcSoBufferBase), 0x10000);
  CHECK_EQ(s.decoded.value(reg::kVpcSoBufferSize), 100);
  CHECK_EQ(s.decoded.value(reg::kVpcSoBufferOffset), 16);
  CHECK_EQ(s.decoded.value(reg::kVpcSoBufferBase + 2 * reg::kVpcSoArrayStride), 0x20000);
  CHECK_EQ(s.decoded.value(reg::kVpcSoBufferBase + 2 * reg::kVpcSoArrayStride + 1), 1);
  CHECK(!s.decoded.last(reg::kVpcSoBufferBase + reg::kVpcSoArrayStride).has_value());
  // Refused: a used buffer not bound, a base 0 or unaligned, an offset past the end, a used bit past the four.
  Stream bad;
  CHECK(emit_stream_out_buffers(bad.w, ArrayView<const StreamOutBuffer>(b, kStreamOutBuffers), 0b010) == StateError::BadArgument);
  StreamOutBuffer c[kStreamOutBuffers];
  c[0] = StreamOutBuffer{true, 0x10002, 100, 0};
  CHECK(emit_stream_out_buffers(bad.w, ArrayView<const StreamOutBuffer>(c, kStreamOutBuffers), 1) == StateError::BadArgument);
  c[0] = StreamOutBuffer{true, 0, 100, 0};
  CHECK(emit_stream_out_buffers(bad.w, ArrayView<const StreamOutBuffer>(c, kStreamOutBuffers), 1) == StateError::BadArgument);
  c[0] = StreamOutBuffer{true, 0x10000, 100, 104};
  CHECK(emit_stream_out_buffers(bad.w, ArrayView<const StreamOutBuffer>(c, kStreamOutBuffers), 1) == StateError::BadArgument);
  CHECK(emit_stream_out_buffers(bad.w, ArrayView<const StreamOutBuffer>(b, kStreamOutBuffers), 0x10) == StateError::BadArgument);
  CHECK(emit_stream_out_buffers(bad.w, ArrayView<const StreamOutBuffer>(b, 2), 0b100) == StateError::BadArgument);   // truncated array
  CHECK_EQ(bad.words.count(), 0);
  // How many triangles fit: buffer 0 has 84 bytes left (3 vertices of 24 = 72: one); buffer 2 has 64 (3 of 8 = 24: two). The least wins.
  const uint32_t stride[kStreamOutBuffers] = {24, 0, 8, 0};
  CHECK_EQ(stream_out_fit(ArrayView<const StreamOutBuffer>(b, kStreamOutBuffers), stride, 0b101, 10, 3), 1);
  CHECK_EQ(stream_out_fit(ArrayView<const StreamOutBuffer>(b, kStreamOutBuffers), stride, 0b100, 10, 3), 2);
  CHECK_EQ(stream_out_fit(ArrayView<const StreamOutBuffer>(b, kStreamOutBuffers), stride, 0b100, 1, 3), 1);
  CHECK_EQ(stream_out_fit(ArrayView<const StreamOutBuffer>(b, kStreamOutBuffers), stride, 0, 10, 3), 10);
  const uint32_t zero[kStreamOutBuffers] = {};
  // A buffer that takes nothing a vertex (stride 0, or no vertices) does not limit the draw.
  CHECK_EQ(stream_out_fit(ArrayView<const StreamOutBuffer>(b, kStreamOutBuffers), zero, 0b1, 10, 3), 10);
  CHECK_EQ(stream_out_fit(ArrayView<const StreamOutBuffer>(b, kStreamOutBuffers), stride, 0b1, 10, 0), 10);
  // A buffer already full takes none.
  StreamOutBuffer full[kStreamOutBuffers];
  full[0] = StreamOutBuffer{true, 0x10000, 64, 64};
  CHECK_EQ(stream_out_fit(ArrayView<const StreamOutBuffer>(full, kStreamOutBuffers), stride, 0b1, 10, 3), 0);
  CHECK_EQ(stream_out_fit(ArrayView<const StreamOutBuffer>(b, kStreamOutBuffers), stride, 0b1, ~0ull, 3), 1);
}

void test_lod() {
  CHECK_EQ(lod_fixed(f(1.5f), 0, 4095), 384);
  CHECK_EQ(lod_fixed(f(-2.0f), -4096, 4095), -512);
  CHECK_EQ(lod_fixed(f(-2.0f), 0, 4095), 0);
  CHECK_EQ(lod_fixed(f(1000.0f), 0, 4095), 4095);
  CHECK_EQ(lod_fixed(f(1.0f / 512), 0, 4095), 0);   // half a step: to even
  CHECK_EQ(lod_fixed(0x7fc00000u, 0, 4095), 0);    // NaN
  CHECK_EQ(lod_fixed(0x7f800000u, 0, 4095), 4095);  // infinity
}

}  // namespace

int main() {
  test_viewport();
  test_scissors();
  test_rasterizer();
  test_constants();
  test_stream_out_buffers();
  test_lod();
  if (g_failed) {
    printf("AdrenoA5xxRasterTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxRasterTest: all passed\n");
  return 0;
}
