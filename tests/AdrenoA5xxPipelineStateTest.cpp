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

// Host test of A5xx depth, stencil, alpha test, LRZ and blending (docs/Hardware/Qualcomm/AdrenoA5xx.md 11 "Depth, stencil, LRZ, blending"):
// RB_DEPTH_CNTL with Z_READ_ENABLE set with the test, the Z test placement, one- and two-sided stencil, the alpha test; the LRZ decision for every
// depth function and every condition that forbids LRZ writes, the invalidation until the next clear; the LRZ buffer registers; blending per target
// (independent or not, logic ops), the blend-control registers and the constant colour in its formats.
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA5xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPipelineState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "ObjectContainer/List.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::FakeAdrenoA5xxStream;
namespace cf = hardware::adreno_a5xx::enums::adreno_compare_func;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

uint32_t bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

void test_depth_stencil() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  DepthStencilDesc d;
  d.depth_test = true;
  d.depth_write = true;
  d.depth_func = cf::kFuncLequal;
  d.stencil_test = true;
  d.front = {cf::kFuncEqual, 1, 2, 3, 0x42, 0xF0, 0x0F};
  d.back = {cf::kFuncNever, 4, 5, 6, 0x11, 0x22, 0x33};
  d.alpha_test = true;
  d.alpha_func = cf::kFuncGreater;
  d.alpha_ref = 0x80;
  FragmentDepthUse use;
  CHECK(emit_depth_stencil(out, d, use) == StateError::None);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  CHECK_EQ(s.value(reg::kRbDepthCntl), 1u | 1u << 1 | cf::kFuncLequal << 2 | 1u << 6);
  CHECK_EQ(s.value(reg::kRbDepthPlaneCntl), enums::a5xx_ztest_mode::kA5xxEarlyZ);
  CHECK_EQ(s.value(reg::kGrasSuDepthPlaneCntl), enums::a5xx_ztest_mode::kA5xxEarlyZ);
  // One-sided: the back-face fields repeat the front, ENABLE_BF clear.
  const uint32_t front = cf::kFuncEqual << 8 | 1u << 11 | 2u << 14 | 3u << 17;
  CHECK_EQ(s.value(reg::kRbStencilControl), 1u | 1u << 2 | front | front << 12);
  CHECK_EQ(s.value(reg::kRbStencilrefmask), 0x42u | 0xF0u << 8 | 0x0Fu << 16);
  CHECK_EQ(s.value(reg::kRbStencilrefmaskBf), 0x42u | 0xF0u << 8 | 0x0Fu << 16);
  CHECK_EQ(s.value(reg::kRbAlphaControl), 0x80u | 1u << 8 | cf::kFuncGreater << 9);
  // Two-sided, depth clamp, a shader that kills: late Z.
  List<uint32_t> w2(arena);
  adreno_cs::StreamWriter o2(adreno_cs::Generation::A5xx, w2);
  d.two_sided = true;
  d.depth_clamp = true;
  use.kills = true;
  CHECK(emit_depth_stencil(o2, d, use) == StateError::None);
  FakeAdrenoA5xxStream s2;
  CHECK(s2.decode(w2.view()));
  const uint32_t back = cf::kFuncNever << 20 | 4u << 23 | 5u << 26 | 6u << 29;
  CHECK_EQ(s2.value(reg::kRbStencilControl), 1u | 1u << 1 | 1u << 2 | front | back);
  CHECK_EQ(s2.value(reg::kRbStencilrefmaskBf), 0x11u | 0x22u << 8 | 0x33u << 16);
  CHECK_EQ(s2.value(reg::kRbDepthCntl) >> 5 & 1, 1);
  CHECK_EQ(s2.value(reg::kRbDepthPlaneCntl), enums::a5xx_ztest_mode::kA5xxLateZ);
  CHECK_EQ(z_test_mode({true, false, false, false}), enums::a5xx_ztest_mode::kA5xxLateZ);
  CHECK_EQ(z_test_mode({false, false, true, false}), enums::a5xx_ztest_mode::kA5xxLateZ);
  CHECK_EQ(z_test_mode({false, false, false, true}), enums::a5xx_ztest_mode::kA5xxEarlyZ);
  // Off: everything 0 (the references stay).
  List<uint32_t> w3(arena);
  adreno_cs::StreamWriter o3(adreno_cs::Generation::A5xx, w3);
  CHECK(emit_depth_stencil(o3, DepthStencilDesc(), FragmentDepthUse()) == StateError::None);
  FakeAdrenoA5xxStream s3;
  CHECK(s3.decode(w3.view()));
  CHECK_EQ(s3.value(reg::kRbDepthCntl), 0);
  CHECK_EQ(s3.value(reg::kRbStencilControl), 0);
  CHECK_EQ(s3.value(reg::kRbAlphaControl) >> 8 & 1, 0);
  // Refused.
  DepthStencilDesc bad;
  bad.depth_func = 8;
  CHECK(emit_depth_stencil(o3, bad, use) == StateError::BadArgument);
  bad = DepthStencilDesc();
  bad.back.zfail = 8;
  CHECK(emit_depth_stencil(o3, bad, use) == StateError::BadArgument);
}

void test_lrz() {
  LrzState lrz;
  DepthStencilDesc d;
  d.depth_test = true;
  d.depth_write = true;
  d.depth_func = cf::kFuncLess;
  FragmentDepthUse frag;
  LrzDrawUse use;
  // Before any clear: no LRZ.
  CHECK_EQ(lrz.draw(d, frag, use, true), 0);
  lrz.depth_cleared();
  CHECK_EQ(lrz.draw(d, frag, use, true), 0x3);    // ENABLE | LRZ_WRITE in the binning pass
  CHECK_EQ(lrz.draw(d, frag, use, false), 0x1);   // ENABLE only outside it
  // GREATER after LESS with depth writes invalidates until the next clear.
  DepthStencilDesc g = d;
  g.depth_func = cf::kFuncGreater;
  CHECK_EQ(lrz.draw(g, frag, use, true), 0);
  CHECK(!lrz.valid());
  CHECK_EQ(lrz.draw(d, frag, use, true), 0);
  lrz.depth_cleared();
  CHECK_EQ(lrz.draw(g, frag, use, true), 0x7);    // GREATER direction established
  g.depth_func = cf::kFuncGequal;
  CHECK_EQ(lrz.draw(g, frag, use, false), 0x5);
  // A test in the other direction without writes: off for that draw, buffer kept.
  DepthStencilDesc read_only = d;
  read_only.depth_write = false;
  CHECK_EQ(lrz.draw(read_only, frag, use, true), 0);
  CHECK(lrz.valid());
  // EQUAL without writes: off, kept; ALWAYS with writes: invalidated.
  DepthStencilDesc eq = g;
  eq.depth_func = cf::kFuncEqual;
  eq.depth_write = false;
  CHECK_EQ(lrz.draw(eq, frag, use, true), 0);
  CHECK(lrz.valid());
  eq.depth_func = cf::kFuncAlways;
  eq.depth_write = true;
  CHECK_EQ(lrz.draw(eq, frag, use, true), 0);
  CHECK(!lrz.valid());
  // A shader writing depth with depth writes on invalidates.
  lrz.depth_cleared();
  FragmentDepthUse writes;
  writes.writes_depth = true;
  CHECK_EQ(lrz.draw(d, writes, use, true), 0);
  CHECK(!lrz.valid());
  // Each condition that forbids LRZ_WRITE keeps ENABLE.
  struct Forbid {
    bool stencil, alpha, blend, logic, kill, sample_mask, a2c;
  } forbids[] = {{true, 0, 0, 0, 0, 0, 0}, {0, true, 0, 0, 0, 0, 0}, {0, 0, true, 0, 0, 0, 0}, {0, 0, 0, true, 0, 0, 0},
                 {0, 0, 0, 0, true, 0, 0}, {0, 0, 0, 0, 0, true, 0}, {0, 0, 0, 0, 0, 0, true}};
  for (const Forbid& f : forbids) {
    lrz.depth_cleared();
    DepthStencilDesc x = d;
    x.stencil_test = f.stencil;
    x.alpha_test = f.alpha;
    FragmentDepthUse fu;
    fu.kills = f.kill;
    fu.writes_sample_mask = f.sample_mask;
    LrzDrawUse u;
    u.blending = f.blend;
    u.logic_op_reads_destination = f.logic;
    u.alpha_to_coverage = f.a2c;
    CHECK_EQ(lrz.draw(x, fu, u, true), 0x1);
    CHECK(lrz.valid());
  }
  // No depth test: no LRZ, no change.
  lrz.depth_cleared();
  DepthStencilDesc none;
  CHECK_EQ(lrz.draw(none, frag, use, true), 0);
  CHECK(lrz.valid());
  // The buffer registers.
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  LrzLayout layout;
  CHECK(compute_lrz(1024, 768, 4, &layout));
  CHECK(emit_lrz_buffer(out, 0x40000, layout) == StateError::None);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  CHECK_EQ(s.value(reg::kGrasLrzBufferBase), 0x41000);
  CHECK_EQ(s.value(reg::kGrasLrzBufferPitch), layout.pitch >> 5);
  CHECK_EQ(s.value(reg::kGrasLrzFastClearBufferBase), 0x40000);
  CHECK(emit_lrz_buffer(out, 0x40020, layout) == StateError::BadArgument);
  LrzLayout bad = layout;
  bad.pitch = 40;
  CHECK(emit_lrz_buffer(out, 0x40000, bad) == StateError::BadArgument);
}

void test_blend() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  namespace bf = enums::adreno_rb_blend_factor;
  BlendDesc d;
  d.target_count = 3;
  d.independent = true;
  d.target[0] = {true, bf::kFactorSrcAlpha, bf::kFactorOneMinusSrcAlpha, 0, bf::kFactorOne, bf::kFactorZero, 0, 0xF};
  d.target[1] = {false, 1, 0, 0, 1, 0, 0, 0x7};
  d.target[2] = {true, bf::kFactorDstColor, bf::kFactorZero, enums::a3xx_rb_blend_opcode::kBlendMaxDstSrc, bf::kFactorOne, bf::kFactorOne, 2, 0x1};
  d.sample_mask = 0x00F0;
  d.alpha_to_coverage = true;
  const float c[4] = {1.0f, 0.5f, -1.0f, 0.25f};
  for (uint32_t i = 0; i < 4; ++i) d.constant[i] = bits(c[i]);
  CHECK(emit_blend(out, d) == StateError::None);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  CHECK_EQ(s.value(reg::kRbMrtControl), 1u | 1u << 1 | 0xCu << 3 | 0xFu << 7);
  CHECK_EQ(s.value(reg::kRbMrtBlendControl), bf::kFactorSrcAlpha | 0u << 5 | bf::kFactorOneMinusSrcAlpha << 8 | bf::kFactorOne << 16 | 0u << 24);
  CHECK_EQ(s.value(reg::kRbMrtControl + 7), 0xCu << 3 | 0x7u << 7);
  CHECK_EQ(s.value(reg::kRbMrtBlendControl + 14), bf::kFactorDstColor | 4u << 5 | 0u << 8 | bf::kFactorOne << 16 | 2u << 21 | bf::kFactorOne << 24);
  CHECK_EQ(s.value(reg::kRbBlendCntl), 0x5u | 1u << 8 | 1u << 10 | 0xF0u << 16);
  CHECK_EQ(s.value(reg::kSpBlendCntl), 0x5u | 1u << 10);
  CHECK_EQ(s.value(reg::kRbBlendRed), 0x3C00u << 16 | 127u << 8 | 255u);
  CHECK_EQ(s.value(reg::kRbBlendRedF32), bits(1.0f));
  CHECK_EQ(s.value(reg::kRbBlendBlue), 0xBC00u << 16 | (static_cast<uint32_t>(-127) & 0xFF) << 8 | 0u);
  CHECK_EQ(s.value(reg::kRbBlendAlphaF32), bits(0.25f));
  // Not independent: every target takes target 0's factors (its own write mask stays).
  List<uint32_t> w2(arena);
  adreno_cs::StreamWriter o2(adreno_cs::Generation::A5xx, w2);
  d.independent = false;
  CHECK(emit_blend(o2, d) == StateError::None);
  FakeAdrenoA5xxStream s2;
  CHECK(s2.decode(w2.view()));
  CHECK_EQ(s2.value(reg::kRbMrtBlendControl + 14), s2.value(reg::kRbMrtBlendControl));
  CHECK_EQ(s2.value(reg::kRbMrtControl + 14) >> 7 & 0xF, 0x1);
  CHECK_EQ(s2.value(reg::kRbBlendCntl) & 0xFF, 0x7);
  // A logic op turns blending off and sets ROP_ENABLE with the code.
  List<uint32_t> w3(arena);
  adreno_cs::StreamWriter o3(adreno_cs::Generation::A5xx, w3);
  d.logic_op = true;
  d.rop = enums::a3xx_rop_code::kRopXor;
  CHECK(emit_blend(o3, d) == StateError::None);
  FakeAdrenoA5xxStream s3;
  CHECK(s3.decode(w3.view()));
  CHECK_EQ(s3.value(reg::kRbMrtControl), 1u << 2 | 6u << 3 | 0xFu << 7);
  CHECK_EQ(s3.value(reg::kRbBlendCntl) & 0xFF, 0);
  // Refused.
  BlendDesc bad;
  bad.target_count = 9;
  CHECK(emit_blend(o3, bad) == StateError::BadArgument);
  bad = BlendDesc();
  bad.target[0].rgb_src = 0x18;
  CHECK(emit_blend(o3, bad) == StateError::BadArgument);
  bad = BlendDesc();
  bad.target[0].alpha_op = 5;
  CHECK(emit_blend(o3, bad) == StateError::BadArgument);
}

}  // namespace

int main() {
  test_depth_stencil();
  test_lrz();
  test_blend();
  if (g_failed) {
    printf("AdrenoA5xxPipelineStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxPipelineStateTest: all passed\n");
  return 0;
}
