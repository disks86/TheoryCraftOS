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

// The first part of the 3D state programming (GCSeries.md section 11, VivGc3d.hpp) run through the front-end model: the context
// initialisation per HALTI level (every row of the document's table), the state-change flush order with its stalls, vertex streams and
// attributes on the three generations (runs, NONCONSECUTIVE, END, HALTI5 scale), the index stream, vertex reuse, the draw command choice,
// vertex/instance id, viewport, scissor and rasterizer, and every refusal. The integer float helpers (VivGcFloat.hpp) are compared with the
// host's float arithmetic over edge cases and a pseudo-random sweep.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeVivGcStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGc3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using drivertest::FakeVivGcStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t bits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}
float value(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}

VivGc3dCaps core(int8_t halti) {
  VivGc3dCaps c;
  c.halti = halti;
  c.model = halti >= 5 ? 0x7000 : halti >= 0 ? 0x2000 : 0x400;
  c.stream_count = halti >= 2 ? 16 : halti >= 0 ? 4 : 1;
  c.vertex_elements = halti >= 5 ? 32 : halti >= 0 ? 16 : 10;
  c.register_max = 64;
  return c;
}

// --- Floats
uint32_t xorshift(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return s;
}
bool same_float(uint32_t got, float want) {
  if (isnan(want)) return f32::is_nan(got);
  return got == bits(want);
}

void test_float() {
  CHECK(f32::add(bits(1.0f), bits(2.0f)) == bits(3.0f));
  CHECK(f32::sub(bits(1.0f), bits(1.0f)) == f32::kZero);
  CHECK(f32::add(bits(-0.0f), bits(-0.0f)) == bits(-0.0f));
  CHECK(f32::add(bits(INFINITY), bits(-INFINITY)) == f32::kNan);
  CHECK(f32::mul(bits(INFINITY), 0) == f32::kNan);
  CHECK(f32::scale(bits(3.0f), 1) == bits(6.0f) && f32::scale(bits(3.0f), -1) == bits(1.5f));
  CHECK(f32::scale(0x00000001, -1) == 0);                    // half the smallest subnormal rounds to even (0)
  CHECK(f32::scale(0x00000003, -1) == 0x00000002);           // 1.5 ulp -> 2 ulp
  CHECK(f32::scale(bits(3.0e38f), 1) == f32::kInfinity);
  CHECK(f32::from_uint(65535) == 0x477FFF00 && f32::from_uint(16777215) == 0x4B7FFFFF);
  CHECK(f32::from_uint(16777217) == bits(16777216.0f));       // ties to even
  CHECK(f32::from_int(-3) == bits(-3.0f));
  CHECK(f32::to_fixed16(bits(1.5f)) == 0x18000 && f32::to_fixed16(bits(-2.25f)) == -0x24000);
  CHECK(f32::to_fixed16(bits(1.0e10f)) == INT32_MAX && f32::to_fixed16(bits(-1.0e10f)) == INT32_MIN);
  CHECK(f32::to_fixed16(f32::kNan) == 0 && f32::to_fixed16(bits(1.0f / 131072.0f)) == 0);   // exactly half a unit: to even
  CHECK(f32::less(bits(-1.0f), bits(0.5f)) && !f32::less(bits(-0.0f), 0) && f32::less(bits(-2.0f), bits(-1.0f)));
  // A sweep over random patterns (finite, subnormal, infinite, NaN), compared with the host's float.
  uint32_t seed = 0x1234567;
  int mismatches = 0;
  for (int i = 0; i < 200000; ++i) {
    uint32_t a = xorshift(seed), b = xorshift(seed);
    if ((i & 7) == 0) b = (a & 0xFF800000) | (b & 0x007FFFFF);   // same exponent: cancellation
    if ((i & 15) == 1) a &= 0x807FFFFF;                            // subnormal
    const float fa = value(a), fb = value(b);
    if (!same_float(f32::add(a, b), fa + fb)) ++mismatches;
    if (!same_float(f32::sub(a, b), fa - fb)) ++mismatches;
    if (!same_float(f32::mul(a, b), fa * fb)) ++mismatches;
    const int n = int(xorshift(seed) % 61) - 30;
    if (!same_float(f32::scale(a, n), ldexpf(fa, n))) ++mismatches;
    if (mismatches > 0 && mismatches < 4) printf("  mismatch at a=0x%08x b=0x%08x n=%d\n", a, b, n);
  }
  CHECK(mismatches == 0);
  for (int i = 0; i < 20000; ++i) {
    const float f = (int32_t(xorshift(seed)) / 65536.0f) / 8.0f;
    const double want = nearbyint(double(f) * 65536.0);
    CHECK(f32::to_fixed16(bits(f)) == int32_t(want));
    const uint32_t u = xorshift(seed);
    CHECK(f32::from_uint(u) == bits(float(u)));
  }
}

// --- Context initialisation
void test_context_init() {
  struct Row {
    uint32_t state, value;
    int8_t min_halti;
  };
  const Row rows[] = {
      {reg::kGlApiMode, 0, -1}, {reg::kPaWClipLimit, 0x34000001, -1}, {reg::kPaFlags, 0, -1}, {reg::kPaViewportUnk00a80, 0x38A01404, -1},
      {reg::kPaViewportUnk00a84, bits(8192.0f), -1}, {reg::kPaZfarclipping, 0, -1}, {reg::kRaHdepthControl, 0x7000, -1},
      {reg::kPsControlExt, 0, -1}, {reg::kVsHalti1Unk00884, 0x808, 1}, {reg::kRaUnk00e0c, 0, 2}, {reg::kPsHalti3Unk0103c, 0x76543210, 3},
      {reg::kNteDescriptorControl, 1, 5}, {reg::kFeHalti5Unk007d8, 2, 5}, {reg::kPsSamplerBase, 0, 5}, {reg::kShConfig, 2, 5},
      {reg::kNteDescriptorFlush, 0, 5}, {reg::kGlFlushCache, 0x3000, 5}, {reg::kVsIcacheInvalidate, 0x1F, 5},
  };
  for (int8_t halti : {int8_t(-1), int8_t(0), int8_t(1), int8_t(2), int8_t(3), int8_t(4), int8_t(5)}) {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    VivGc3dCaps caps = core(halti);
    CHECK(emit_context_init(w, caps));
    CHECK(s.run(w));
    for (const Row& row : rows) {
      if (halti >= row.min_halti) {
        CHECK(s.fe.state.count(row.state) == 1 && s.fe.state[row.state] == row.value);
      } else {
        CHECK(s.fe.state.count(row.state) == 0);
      }
    }
    CHECK(s.fe.state.count(reg::kVsSamplerBase) == (halti >= 5 ? 1u : 0u));
    CHECK(s.fe.state.count(reg::kGlBugFixes) == 0);
    // Every vertex element config is written (0): 12 before HALTI0, 16 after, the 32 NFE ones on HALTI5.
    const uint32_t base = halti >= 5 ? reg::kNfeGenericAttribConfig0.at(0) : reg::kFeVertexElementConfig.at(0);
    const uint32_t count = halti >= 5 ? 32 : halti >= 0 ? 16 : 12;
    for (uint32_t i = 0; i < count; ++i) CHECK(s.fe.state.count(base + 4 * i) == 1 && s.fe.state[base + 4 * i] == 0);
    CHECK(s.fe.state.count(base + 4 * count) == 0);
    // The descriptor flush precedes the GL_FLUSH_CACHE of the same row.
    if (halti >= 5) CHECK(s.find(reg::kNteDescriptorFlush) < s.find(reg::kGlFlushCache));
  }
  // Unified sampler allocation: no VS_SAMPLER_BASE; BUG_FIXES18: GL_BUG_FIXES 6.
  FakeVivGcStream s;
  VivGcCommandWriter w = s.writer();
  VivGc3dCaps caps = core(5);
  caps.unified_samplers = true;
  caps.features.set(MesaFeature::BugFixes18);
  CHECK(emit_context_init(w, caps) && s.run(w));
  CHECK(s.fe.state.count(reg::kVsSamplerBase) == 0 && s.fe.state[reg::kGlBugFixes] == 6);
  // A stream too small for it fails, and says so.
  uint32_t tiny[8];
  VivGcCommandWriter small{ArrayView<uint32_t>(tiny)};
  CHECK(!emit_context_init(small, caps) && !small.ok());
}

// --- Flush rules
void test_flush_rules() {
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_state_change_flush(w, core(0), change::kShader | change::kBlend | change::kTexture | change::kTileStatus));
    CHECK(s.run(w));
    const auto& wr = s.fe.writes;
    // FE->PE first (shader on HALTI0), then COLOR | SHADER_L1, RA->PE, TEXTURE, FE->PE, TEXTUREVS, TS flush.
    CHECK(wr.size() == 8);
    CHECK(wr[0] == std::make_pair(reg::kGlSemaphoreToken, 0x0701u));
    CHECK(wr[1] == std::make_pair(reg::kGlFlushCache, 0x22u));
    CHECK(wr[2] == std::make_pair(reg::kGlSemaphoreToken, 0x0705u) && wr[3] == std::make_pair(reg::kGlStallToken, 0x0705u));
    CHECK(wr[4] == std::make_pair(reg::kGlFlushCache, 0x04u));
    CHECK(wr[5] == std::make_pair(reg::kGlSemaphoreToken, 0x0701u));
    CHECK(wr[6] == std::make_pair(reg::kGlFlushCache, 0x10u));
    CHECK(wr[7] == std::make_pair(reg::kTsFlushCache, 1u));
  }
  {
    // HALTI5: no stall between the two texture flushes; pre-HALTI0: no FE->PE for a shader change; depth alone flushes DEPTH.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_state_change_flush(w, core(5), change::kTexture) && s.run(w));
    CHECK(s.fe.writes.size() == 2 && s.fe.writes[0].second == 0x04 && s.fe.writes[1].second == 0x10);
    FakeVivGcStream s2;
    VivGcCommandWriter w2 = s2.writer();
    CHECK(emit_state_change_flush(w2, core(-1), change::kShader | change::kUniforms) && s2.run(w2));
    CHECK(s2.fe.writes.size() == 1 && s2.fe.writes[0] == std::make_pair(reg::kGlFlushCache, 0x20u));
    FakeVivGcStream s3;
    VivGcCommandWriter w3 = s3.writer();
    CHECK(emit_state_change_flush(w3, core(2), change::kDepthStencilAlpha | change::kSamplers) && s3.run(w3));
    CHECK(s3.fe.writes[0].first == reg::kGlSemaphoreToken && s3.find(reg::kGlFlushCache) >= 0 &&
          s3.fe.writes[s3.find(reg::kGlFlushCache)].second == 0x01);
    FakeVivGcStream s4;
    VivGcCommandWriter w4 = s4.writer();
    CHECK(emit_state_change_flush(w4, core(2), change::kFramebuffer) && s4.run(w4));
    CHECK(s4.fe.writes[0] == std::make_pair(reg::kGlFlushCache, 0x03u));
    FakeVivGcStream s5;
    VivGcCommandWriter w5 = s5.writer();
    CHECK(!emit_state_change_flush(w5, core(2), 0x100));                     // an unknown change kind
  }
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_flush_for_resolve(w) && emit_stall_ra_blt(w) && s.run(w));
    CHECK(s.fe.writes[0] == std::make_pair(reg::kGlFlushCache, 0x03u));
    CHECK(s.fe.writes[1].second == 0x0705 && s.fe.writes[2] == std::make_pair(reg::kGlStallToken, 0x0705u));
    CHECK(s.fe.writes[3] == std::make_pair(reg::kBltEnable, 1u) && s.fe.writes[4] == std::make_pair(reg::kGlSemaphoreToken, 0x1005u));
    CHECK(s.fe.writes[5] == std::make_pair(reg::kGlStallToken, 0x1005u) && s.fe.writes[6] == std::make_pair(reg::kBltEnable, 0u));
    CHECK(w.position() == 6 + 8);   // flush and SEM + STALL token: 6 words; the BLT-bracketed stall: 8
  }
}

// --- Vertex fetch
void test_vertex_streams() {
  const VivGcVertexStream two[] = {{0x1000, 16, 0}, {0x2000, 12, 3}};
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_vertex_streams(w, core(2), ArrayView<const VivGcVertexStream>(two)) && s.run(w));
    CHECK(s.fe.state[reg::kNfeVertexStreamsBaseAddr.at(1)] == 0x2000 && s.fe.state[reg::kNfeVertexStreamsControl.at(1)] == 12);
    CHECK(s.fe.state[reg::kNfeVertexStreamsVertexDivisor.at(1)] == 3 && s.fe.state[reg::kNfeVertexStreamsVertexDivisor.at(0)] == 0);
  }
  {
    // HALTI0 multi-stream: FE_VERTEX_STREAMS; a divisor is refused there.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    const VivGcVertexStream plain[] = {{0x1000, 16, 0}, {0x2000, 12, 0}};
    CHECK(emit_vertex_streams(w, core(0), ArrayView<const VivGcVertexStream>(plain)) && s.run(w));
    CHECK(s.fe.state[reg::kFeVertexStreamsBaseAddr.at(1)] == 0x2000 && s.fe.state[reg::kFeVertexStreamsControl.at(0)] == 16);
    VivGcCommandWriter w2 = s.writer();
    CHECK(!emit_vertex_streams(w2, core(0), ArrayView<const VivGcVertexStream>(two)) && !w2.ok());
  }
  {
    // Single-stream core: the one-stream states; two streams refused; stride 256 is beyond the legacy field.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    const VivGcVertexStream one[] = {{0x3000, 255, 0}};
    CHECK(emit_vertex_streams(w, core(-1), ArrayView<const VivGcVertexStream>(one)) && s.run(w));
    CHECK(s.fe.state[reg::kFeVertexStreamBaseAddr] == 0x3000 && s.fe.state[reg::kFeVertexStreamControl] == 255);
    VivGcCommandWriter w2 = s.writer();
    const VivGcVertexStream plain[] = {{0x1000, 16, 0}, {0x2000, 12, 0}};
    CHECK(!emit_vertex_streams(w2, core(-1), ArrayView<const VivGcVertexStream>(plain)));
    VivGcCommandWriter w3 = s.writer();
    const VivGcVertexStream wide[] = {{0x3000, 256, 0}};
    CHECK(!emit_vertex_streams(w3, core(0), ArrayView<const VivGcVertexStream>(wide)));
    VivGcCommandWriter w4 = s.writer();
    const VivGcVertexStream nfe_wide[] = {{0x3000, 4096, 0}};
    CHECK(!emit_vertex_streams(w4, core(2), ArrayView<const VivGcVertexStream>(nfe_wide)));
    VivGcCommandWriter w5 = s.writer();
    CHECK(!emit_vertex_streams(w5, core(2), ArrayView<const VivGcVertexStream>()));
    VivGcVertexStream many[17] = {};
    VivGcCommandWriter w6 = s.writer();
    CHECK(!emit_vertex_streams(w6, core(2), ArrayView<const VivGcVertexStream>(many)));
  }
}

void test_vertex_elements() {
  CHECK(vertex_element_bytes(reg::kFeDataTypeFloat, 3) == 12 && vertex_element_bytes(reg::kFeDataTypeHalfFloat, 2) == 4);
  CHECK(vertex_element_bytes(reg::kFeDataTypeUnsignedByte, 4) == 4 && vertex_element_bytes(reg::kFeDataTypeInt2101010Rev, 4) == 4);
  CHECK(vertex_element_bytes(reg::kFeDataTypeInt2101010Rev, 3) == 0 && vertex_element_bytes(reg::kFeDataTypeFloat, 0) == 0);
  CHECK(vertex_element_bytes(0x10, 1) == 0);
  // position (float3 at 0), colour (ubyte4 at 12): one run in stream 0; texcoord (float2 at 0) in stream 1; normal (float3 at 32) in
  // stream 0 again, not adjacent: a run of its own.
  const VivGcVertexElement e[] = {
      {0, uint8_t(reg::kFeDataTypeFloat), 3, VertexNormalize::Off, false, 0, 0},
      {0, uint8_t(reg::kFeDataTypeUnsignedByte), 4, VertexNormalize::On, false, 0, 12},
      {1, uint8_t(reg::kFeDataTypeFloat), 2, VertexNormalize::Off, false, 0, 0},
      {0, uint8_t(reg::kFeDataTypeShortI), 1, VertexNormalize::Off, true, 2, 32},
  };
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_vertex_elements(w, core(0), ArrayView<const VivGcVertexElement>(e)) && s.run(w));
    const uint32_t c0 = s.fe.state[reg::kFeVertexElementConfig.at(0)], c1 = s.fe.state[reg::kFeVertexElementConfig.at(1)];
    const uint32_t c2 = s.fe.state[reg::kFeVertexElementConfig.at(2)], c3 = s.fe.state[reg::kFeVertexElementConfig.at(3)];
    // TYPE 8, NUM 3, START 0, END 12, consecutive.
    CHECK(c0 == (8u | (3u << 12) | (0u << 16) | (12u << 24)));
    // TYPE 1, NONCONSECUTIVE, NUM 0 (4), NORMALIZE ON, START 12, END 16 (from the run's start).
    CHECK(c1 == (1u | (1u << 7) | (0u << 12) | (2u << 14) | (12u << 16) | (16u << 24)));
    CHECK(c2 == (8u | (1u << 7) | (1u << 8) | (2u << 12) | (8u << 24)));
    CHECK(c3 == (0xFu | (2u << 4) | (1u << 7) | (1u << 12) | (32u << 16) | (2u << 24)));
  }
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_vertex_elements(w, core(5), ArrayView<const VivGcVertexElement>(e)) && s.run(w));
    CHECK(s.fe.state[reg::kNfeGenericAttribConfig0.at(1)] == (1u | (2u << 14) | (12u << 16)));
    CHECK(s.fe.state[reg::kNfeGenericAttribConfig1.at(0)] == 12u && s.fe.state[reg::kNfeGenericAttribConfig1.at(1)] == (16u | (1u << 11)));
    CHECK(s.fe.state[reg::kNfeGenericAttribScale.at(0)] == bits(1.0f) && s.fe.state[reg::kNfeGenericAttribScale.at(1)] == bits(1.0f));
    CHECK(s.fe.state[reg::kNfeGenericAttribScale.at(3)] == 1u);   // pure integer
    CHECK(s.fe.state.count(reg::kFeVertexElementConfig.at(0)) == 0);
  }
  // Refusals: an offset beyond the legacy START field (but fine on HALTI5), too many elements, a bad stream, a bad type.
  FakeVivGcStream s;
  {
    VivGcVertexElement far = {0, uint8_t(reg::kFeDataTypeFloat), 1, VertexNormalize::Off, false, 0, 300};
    VivGcCommandWriter w = s.writer();
    CHECK(!emit_vertex_elements(w, core(0), ArrayView<const VivGcVertexElement>(&far, 1)));
    VivGcCommandWriter w2 = s.writer();
    CHECK(emit_vertex_elements(w2, core(5), ArrayView<const VivGcVertexElement>(&far, 1)));
    VivGcVertexElement run_end[2] = {{0, uint8_t(reg::kFeDataTypeFloat), 4, VertexNormalize::Off, false, 0, 240},
                                     {0, uint8_t(reg::kFeDataTypeFloat), 4, VertexNormalize::Off, false, 0, 256}};
    VivGcCommandWriter w3 = s.writer();
    CHECK(!emit_vertex_elements(w3, core(0), ArrayView<const VivGcVertexElement>(run_end)));   // START 256 overflows
    VivGcVertexElement bad_stream = {9, uint8_t(reg::kFeDataTypeFloat), 1, VertexNormalize::Off, false, 0, 0};
    VivGcCommandWriter w4 = s.writer();
    CHECK(!emit_vertex_elements(w4, core(0), ArrayView<const VivGcVertexElement>(&bad_stream, 1)));
    VivGcVertexElement bad_type = {0, 0x10, 1, VertexNormalize::Off, false, 0, 0};
    VivGcCommandWriter w5 = s.writer();
    CHECK(!emit_vertex_elements(w5, core(5), ArrayView<const VivGcVertexElement>(&bad_type, 1)));
    VivGcVertexElement eleven[11] = {};
    for (auto& x : eleven) x.type = uint8_t(reg::kFeDataTypeFloat), x.components = 1;
    VivGcCommandWriter w6 = s.writer();
    CHECK(!emit_vertex_elements(w6, core(-1), ArrayView<const VivGcVertexElement>(eleven)));
    VivGcCommandWriter w7 = s.writer();
    CHECK(emit_vertex_elements(w7, core(0), ArrayView<const VivGcVertexElement>(eleven)));
    VivGcCommandWriter w8 = s.writer();
    CHECK(!emit_vertex_elements(w8, core(0), ArrayView<const VivGcVertexElement>()));
  }
}

void test_indices_and_draws() {
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    VivGcIndexBuffer ib{0x4000, 2, 5, true, 0xFFFF};
    CHECK(emit_index_buffer(w, core(0), ib) && s.run(w));
    CHECK(s.fe.state[reg::kFeIndexStreamBaseAddr] == 0x400A && s.fe.state[reg::kFeIndexStreamControl] == (1u | 0x100u));
    CHECK(s.fe.state[reg::kFePrimitiveRestartIndex] == 0xFFFF);
    VivGcCommandWriter w2 = s.writer();
    CHECK(!emit_index_buffer(w2, core(0), VivGcIndexBuffer{0x4000, 4, 0, false, 0}));   // no HAS_32BIT_INDICES
    VivGc3dCaps c = core(0);
    c.features.set(MesaFeature::Has32BitIndices);
    FakeVivGcStream s3;
    VivGcCommandWriter w3 = s3.writer();
    CHECK(emit_index_buffer(w3, c, VivGcIndexBuffer{0x4000, 4, 1, false, 0}) && s3.run(w3));
    CHECK(s3.fe.state[reg::kFeIndexStreamControl] == 2 && s3.fe.state.count(reg::kFePrimitiveRestartIndex) == 0);
    VivGcCommandWriter w4 = s.writer();
    CHECK(!emit_index_buffer(w4, core(0), VivGcIndexBuffer{0xFFFFFFF0, 2, 100, false, 0}));   // past 4 GiB
    VivGcCommandWriter w5 = s.writer();
    CHECK(!emit_index_buffer(w5, core(0), VivGcIndexBuffer{0x4001, 2, 0, false, 0}));         // misaligned
    VivGcCommandWriter w6 = s.writer();
    CHECK(!emit_index_buffer(w6, core(0), VivGcIndexBuffer{0x4000, 3, 0, false, 0}));
  }
  {
    // Vertex reuse without NEW_GPIPE.
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_vertex_reuse(w, core(0), cmd::Primitive::TriangleStrip) && s.run(w));
    CHECK(s.fe.state[reg::kGlVertexElementConfig] == 0x11);
    FakeVivGcStream s2;
    VivGcCommandWriter w2 = s2.writer();
    CHECK(emit_vertex_reuse(w2, core(0), cmd::Primitive::Triangles) && s2.run(w2));
    CHECK(s2.fe.state[reg::kGlVertexElementConfig] == 0x01);
    VivGc3dCaps c = core(5);
    c.features.set(MesaFeature::NewGpipe);
    VivGcCommandWriter w3 = s.writer();
    CHECK(emit_vertex_reuse(w3, c, cmd::Primitive::LineStrip) && w3.position() == 0);
  }
  CHECK(primitive_count(cmd::Primitive::Triangles, 7) == 2 && primitive_count(cmd::Primitive::TriangleFan, 2) == 0);
  CHECK(primitive_count(cmd::Primitive::LineLoop, 5) == 5 && primitive_count(cmd::Primitive::LineStrip, 1) == 0);
  CHECK(primitive_count(cmd::Primitive::Lines, 5) == 2 && primitive_count(cmd::Primitive::Points, 3) == 3);
  {
    // HALTI2: DRAW_INSTANCED with the count and START_INDEX = base vertex (indexed) or first vertex.
    uint32_t buffer[16];
    VivGcCommandWriter w{ArrayView<uint32_t>(buffer)};
    CHECK(emit_draw(w, core(2), VivGcDraw{cmd::Primitive::Triangles, true, 36, 0, 7, 3}));
    CHECK(w.position() == 4 && buffer[0] == (0x60000000u | 3u | (4u << 16) | (1u << 20)) && buffer[1] == 36 && buffer[2] == 7);
    VivGcCommandWriter w2{ArrayView<uint32_t>(buffer)};
    CHECK(emit_draw(w2, core(2), VivGcDraw{cmd::Primitive::TriangleStrip, false, 4, 10, 0, 1}));
    CHECK(buffer[0] == (0x60000000u | 1u | (5u << 16)) && buffer[1] == 4 && buffer[2] == 10);
    // Older cores: DRAW_PRIMITIVES (START = first vertex) and DRAW_INDEXED_PRIMITIVES (START 0, OFFSET = base vertex), primitive counts.
    VivGcCommandWriter w3{ArrayView<uint32_t>(buffer)};
    CHECK(emit_draw(w3, core(1), VivGcDraw{cmd::Primitive::Triangles, false, 9, 6, 0, 1}));
    CHECK(buffer[0] == 0x28000000u && buffer[1] == 4 && buffer[2] == 6 && buffer[3] == 3);
    VivGcCommandWriter w4{ArrayView<uint32_t>(buffer)};
    CHECK(emit_draw(w4, core(0), VivGcDraw{cmd::Primitive::TriangleFan, true, 6, 99, 12, 1}));
    CHECK(buffer[0] == 0x30000000u && buffer[1] == 6 && buffer[2] == 0 && buffer[3] == 4 && buffer[4] == 12);
    // Nothing to draw: success, nothing written.
    VivGcCommandWriter w5{ArrayView<uint32_t>(buffer)};
    CHECK(emit_draw(w5, core(0), VivGcDraw{cmd::Primitive::Triangles, false, 2, 0, 0, 1}) && w5.position() == 0);
    CHECK(emit_draw(w5, core(2), VivGcDraw{cmd::Primitive::Triangles, false, 3, 0, 0, 0}) && w5.position() == 0);
    // Refusals: instancing before HALTI2, line loops without LINE_LOOP, quads, a count beyond DRAW_INSTANCED's field.
    VivGcCommandWriter w6{ArrayView<uint32_t>(buffer)};
    CHECK(!emit_draw(w6, core(1), VivGcDraw{cmd::Primitive::Triangles, false, 3, 0, 0, 2}));
    VivGcCommandWriter w7{ArrayView<uint32_t>(buffer)};
    CHECK(!emit_draw(w7, core(2), VivGcDraw{cmd::Primitive::LineLoop, false, 3, 0, 0, 1}));
    VivGc3dCaps loop = core(2);
    loop.features.set(MesaFeature::LineLoop);
    VivGcCommandWriter w8{ArrayView<uint32_t>(buffer)};
    CHECK(emit_draw(w8, loop, VivGcDraw{cmd::Primitive::LineLoop, false, 3, 0, 0, 1}));
    VivGcCommandWriter w9{ArrayView<uint32_t>(buffer)};
    CHECK(!emit_draw(w9, core(2), VivGcDraw{cmd::Primitive::Quads, false, 4, 0, 0, 1}));
    VivGcCommandWriter w10{ArrayView<uint32_t>(buffer)};
    CHECK(!emit_draw(w10, core(2), VivGcDraw{cmd::Primitive::Points, false, 0x1000000, 0, 0, 1}));
  }
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_vertex_instance_id(w, core(5), true, 3) && s.run(w));
    CHECK(s.fe.state[reg::kFeHalti5IdConfig] == (3u | (12u << 8) | (13u << 16)));
    VivGcCommandWriter w2 = s.writer();
    CHECK(!emit_vertex_instance_id(w2, core(4), true, 3));
    VivGcCommandWriter w3 = s.writer();
    CHECK(emit_vertex_instance_id(w3, core(4), false, 0) && w3.position() == 0);
    VivGcCommandWriter w4 = s.writer();
    CHECK(!emit_vertex_instance_id(w4, core(5), true, 64));
    FakeVivGcStream s5;
    VivGcCommandWriter w5 = s5.writer();
    CHECK(emit_vertex_instance_id(w5, core(5), false, 0) && s5.run(w5) && s5.fe.state[reg::kFeHalti5IdConfig] == 0);
  }
}

// --- Viewport, scissor, rasterizer
void test_viewport_scissor_rasterizer() {
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    VivGcViewport vp;
    vp.scale[0] = bits(320.0f), vp.scale[1] = bits(-240.0f), vp.scale[2] = bits(0.5f);
    vp.translate[0] = bits(320.5f), vp.translate[1] = bits(240.0f), vp.translate[2] = bits(0.5f);
    CHECK(emit_viewport(w, vp) && s.run(w));
    CHECK(s.fe.state[reg::kPaViewportScaleX] == 320u << 16 && s.fe.state[reg::kPaViewportScaleY] == uint32_t(-240 * 65536));
    CHECK(s.fe.state[reg::kPaViewportOffsetX] == 0x1408000 && s.fe.state[reg::kPaViewportOffsetY] == 240u << 16);
    CHECK(s.fe.state[reg::kPaViewportScaleZ] == bits(1.0f) && s.fe.state[reg::kPaViewportOffsetZ] == bits(0.0f));
    CHECK(s.fe.state[reg::kPeDepthNear] == 0 && s.fe.state[reg::kPeDepthFar] == bits(1.0f));
    VivGcViewport nan = vp;
    nan.translate[2] = f32::kNan;
    VivGcCommandWriter w2 = s.writer();
    CHECK(!emit_viewport(w2, nan));
  }
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    CHECK(emit_scissor(w, VivGcRect32{10, 20, 2000, 300}, VivGcRect32{0, 0, 640, 480}) && s.run(w));
    CHECK(s.fe.state[reg::kSeScissorLeft] == 10u << 16 && s.fe.state[reg::kSeScissorTop] == 20u << 16);
    CHECK(s.fe.state[reg::kSeScissorRight] == (640u << 16) + 0x1119 && s.fe.state[reg::kSeScissorBottom] == (300u << 16) + 0x1111);
    CHECK(s.fe.state[reg::kSeClipRight] == (640u << 16) + 0xFFFF && s.fe.state[reg::kSeClipBottom] == (300u << 16) + 0xFFFF);
    FakeVivGcStream s2;
    VivGcCommandWriter w2 = s2.writer();
    CHECK(emit_scissor(w2, VivGcRect32{700, 0, 800, 10}, VivGcRect32{0, 0, 640, 480}) && s2.run(w2));
    CHECK(s2.fe.state[reg::kSeScissorLeft] == 0 && s2.fe.state[reg::kSeScissorRight] == 0x1119);   // empty
    VivGcCommandWriter w3 = s.writer();
    CHECK(!emit_scissor(w3, VivGcRect32{0, 0, 0x8000, 10}, VivGcRect32{0, 0, 640, 480}));
  }
  {
    FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    VivGcRasterizer r;
    r.cull = CullFace::Back;
    r.front_ccw = true;
    r.fill = FillMode::Wireframe;
    r.flat_shade = true;
    r.point_size_per_vertex = true;
    r.line_width = bits(3.0f);
    r.point_size = bits(5.0f);
    r.polygon_offset = true;
    r.offset_scale = bits(1.5f);
    r.offset_units = bits(2.0f);
    r.depth_bits = 16;
    r.line_last_pixel = true;
    VivGc3dCaps c = core(2);
    c.features.set(MesaFeature::WideLine);
    CHECK(emit_rasterizer(w, c, r) && s.run(w));
    CHECK(s.fe.state[reg::kPaConfig] == ((1u << 8) | (1u << 12) | (0u << 16) | (1u << 2) | (1u << 22)));
    CHECK(s.fe.state[reg::kPaSystemMode] == 0x11);
    CHECK(s.fe.state[reg::kPaLineWidth] == bits(1.5f) && s.fe.state[reg::kPaPointSize] == bits(2.5f));
    CHECK(s.fe.state[reg::kPaWideLineWidth0] == bits(1.5f) && s.fe.state[reg::kPaWideLineWidth1] == bits(1.5f));
    CHECK(s.fe.state[reg::kSeConfig] == 1 && s.fe.state[reg::kSeDepthScale] == bits(1.5f));
    CHECK(s.fe.state[reg::kSeDepthBias] == bits(4.0f * (1.0f / 65535.0f)));
    // Front culling with clockwise front faces culls CW; no wide line states without WIDE_LINE.
    FakeVivGcStream s2;
    VivGcCommandWriter w2 = s2.writer();
    VivGcRasterizer r2;
    r2.cull = CullFace::Front;
    r2.front_ccw = false;
    r2.flat_shade_first = true;
    r2.half_pixel_center = false;
    CHECK(emit_rasterizer(w2, core(2), r2) && s2.run(w2));
    CHECK(s2.fe.state[reg::kPaConfig] == ((1u << 8) | (2u << 12) | (1u << 16)));
    CHECK(s2.fe.state[reg::kPaSystemMode] == 0 && s2.fe.state.count(reg::kPaWideLineWidth0) == 0);
    CHECK(s2.fe.state[reg::kSeDepthScale] == 0 && s2.fe.state[reg::kSeDepthBias] == 0);
    VivGcRasterizer both;
    both.cull = CullFace::FrontAndBack;
    VivGcCommandWriter w3 = s.writer();
    CHECK(!emit_rasterizer(w3, core(2), both));
    VivGcRasterizer odd;
    odd.depth_bits = 32;
    VivGcCommandWriter w4 = s.writer();
    CHECK(!emit_rasterizer(w4, core(2), odd));
  }
  CHECK(vs_needs_z_div(core(-1)) && !vs_needs_z_div(core(0)));
  VivGc3dCaps gc880 = core(-1);
  gc880.model = kModelGc880;
  CHECK(!vs_needs_z_div(gc880));
}

void test_caps_from_identity() {
  VivGcIdentity id;
  id.model = 0x7000;
  id.revision = 0x6214;
  id.view.halti = 5;
  id.view.pixel_pipes = 2;
  id.view.stream_count = 16;
  id.view.shader_core_count = 4;
  id.view.num_constants = 576;
  id.view.register_max = 64;
  id.view.features.set(MesaFeature::Halti5);
  id.limits.vertex_elements = 16;
  id.limits.shader_instructions = 8192;
  id.limits.unified_samplers = true;
  id.limits.vs_uniforms = 512;
  const VivGc3dCaps c = gc3d_caps(id);
  CHECK(c.model == 0x7000 && c.halti == 5 && c.pixel_pipes == 2 && c.shader_core_count == 4 && c.stream_count == 16);
  CHECK(c.vertex_elements == 16 && c.instruction_count == 8192 && c.unified_samplers && c.vs_uniforms == 512);
  CHECK(c.has(MesaFeature::Halti5) && c.usc_max_pages == 0);
  VivGcIdentity empty;
  const VivGc3dCaps e = gc3d_caps(empty);
  CHECK(e.pixel_pipes == 1 && e.shader_core_count == 1 && e.stream_count == 1);
}

}  // namespace

int main() {
  test_float();
  test_context_init();
  test_flush_rules();
  test_vertex_streams();
  test_vertex_elements();
  test_indices_and_draws();
  test_viewport_scissor_rasterizer();
  test_caps_from_identity();
  if (g_failed) {
    printf("VivGc3dTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGc3dTest: all passed\n");
  return 0;
}
