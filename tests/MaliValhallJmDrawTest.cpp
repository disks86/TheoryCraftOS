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

// Draws and frame shaders (MaliValhallJm.md 11.4 to 11.6, 11.8): attribute descriptors with the per-vertex, power-of-two and magic-multiplier
// divisor forms worked through by hand, varyings in the vertex packet, the allocation strides, the Depth/stencil descriptor, the pixel-kill and
// ZS-update rules case by case, the Draw record and the malloc vertex job field by field against the Descriptors companion with their refusals;
// then on the device model: a malloc vertex job walked and checked by the model (and its failures: an unmapped index buffer, a program of the
// wrong stage), the frame-shader Draw records, and a colour preload that reads a texture (linear and U-interleaved, D9) into a render target.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "FakeMaliValhallJmBoard.hpp"
#include "FakeMaliValhallJmShading.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFrameShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmTiler.hpp"

using namespace hardware::mali_valhall_jm;
using drivertest::FakeMaliValhallJmBoard;
using drivertest::FakeMaliValhallJmGpu;
using hardware::driver::DmaBuffer;
using hardware::driver::FenceStatus;
using formats::PixelFormat;
using state::StateError;

namespace {

int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

uint64_t get(const uint8_t* record, uint32_t bytes, const desc::DescriptorField& field) { return *pack::get_raw(ConstByteView(record, bytes), field); }

// --- Attributes and varyings (11.4)

void test_divisors() {
  // d = 3: r = 1, f0 = 2^33 + 1, fi = 2863311531, ff = 0.
  state::NpotDivisor three = *state::npot_divisor(3);
  CHECK(three.r == 1 && three.d == 2863311531u - 2147483648u && !three.e);
  // d = 5: r = 2, f0 = 2^34 + 2 = 17179869186, fi = 3435973837, ff = 1 (not above 2).
  state::NpotDivisor five = *state::npot_divisor(5);
  CHECK(five.r == 2 && five.d == 3435973837u - 2147483648u && !five.e);
  // d = 7: r = 2, f0 = 2^34 + 3, fi = 2454267026, ff = 5 > 3.
  state::NpotDivisor seven = *state::npot_divisor(7);
  CHECK(seven.r == 2 && seven.d == 2454267026u - 2147483648u && seven.e);
  // The largest divisor: r = 31, no overflow; fi = 2^31 + 1, ff = 2^31 - 1 + ... (recomputed by hand from 2^63 + (2^32 - 1) / 2).
  state::NpotDivisor big = *state::npot_divisor(0xFFFFFFFFu);
  const uint64_t f0 = (uint64_t{1} << 63) + 0x7FFFFFFFull, fi = f0 / 0xFFFFFFFFull, ff = f0 - fi * 0xFFFFFFFFull;
  CHECK(big.r == 31 && big.d == static_cast<uint32_t>(fi - (uint64_t{1} << 31)) && big.e == (ff > 0x7FFFFFFFull));
  CHECK(!state::npot_divisor(0));
}

void test_attributes() {
  uint8_t out[32];
  state::AttributeDesc a;
  a.format = PixelFormat::kR32G32B32A32_FLOAT;
  a.buffer_index = 3;
  a.offset = -4;
  a.stride = 28;
  memset(out, 0xEE, 32);
  CHECK(state::write_attribute(ByteView(out, 32), a) == StateError::None);
  CHECK(get(out, 32, desc::Attribute::kType) == desc::DescriptorType::kAttribute && get(out, 32, desc::Attribute::kAttributeType) == desc::AttributeType::kN1d);
  CHECK(get(out, 32, desc::Attribute::kOffsetEnable) == 1 && get(out, 32, desc::Attribute::kFormat) == *formats::pixel_format_word(a.format));
  CHECK(get(out, 32, desc::Attribute::kTable) == state::kTableAttributeBuffer && get(out, 32, desc::Attribute::kFrequency) == desc::AttributeFrequency::kVertex);
  CHECK(get(out, 32, desc::Attribute::kOffset) == 0xFFFFFFFCu && get(out, 32, desc::Attribute::kBufferIndex) == 3 && get(out, 32, desc::Attribute::kStride) == 28);
  CHECK(get(out, 32, desc::Attribute::kDivisorR) == 0 && get(out, 32, desc::Attribute::kDivisorD) == 0 && get(out, 32, desc::Attribute::kDivisorE) == 0);
  // Per instance, power of two: the shift.
  a.per_instance = true;
  a.divisor = 8;
  CHECK(state::write_attribute(ByteView(out, 32), a) == StateError::None);
  CHECK(get(out, 32, desc::Attribute::kAttributeType) == desc::AttributeType::kN1dPotDivisor && get(out, 32, desc::Attribute::kDivisorR) == 3);
  CHECK(get(out, 32, desc::Attribute::kFrequency) == desc::AttributeFrequency::kInstance && get(out, 32, desc::Attribute::kStride) == 28);
  a.divisor = 1;
  CHECK(state::write_attribute(ByteView(out, 32), a) == StateError::None && get(out, 32, desc::Attribute::kDivisorR) == 0);
  // Other divisors: the magic multiplier.
  a.divisor = 7;
  CHECK(state::write_attribute(ByteView(out, 32), a) == StateError::None);
  CHECK(get(out, 32, desc::Attribute::kAttributeType) == desc::AttributeType::kN1dNpotDivisor && get(out, 32, desc::Attribute::kDivisorR) == 2);
  CHECK(get(out, 32, desc::Attribute::kDivisorD) == 2454267026u - 2147483648u && get(out, 32, desc::Attribute::kDivisorE) == 1);
  // Zero divisor: every instance reads element 0.
  a.divisor = 0;
  CHECK(state::write_attribute(ByteView(out, 32), a) == StateError::None);
  CHECK(get(out, 32, desc::Attribute::kAttributeType) == desc::AttributeType::kN1dPotDivisor && get(out, 32, desc::Attribute::kStride) == 0);
  // Formats without the vertex binding.
  uint8_t keep[32];
  memcpy(keep, out, 32);
  a.format = PixelFormat::kZ24_UNORM_S8_UINT;
  CHECK(state::write_attribute(ByteView(out, 32), a) == StateError::BadArguments);
  a.format = PixelFormat::kDXT1_RGBA;
  CHECK(state::write_attribute(ByteView(out, 32), a) == StateError::BadArguments);
  a.format = PixelFormat::kNONE;
  CHECK(state::write_attribute(ByteView(out, 32), a) == StateError::BadArguments);
  a.format = PixelFormat::kR8G8B8A8_UNORM;
  CHECK(state::write_attribute(ByteView(out, 31), a) == StateError::NoSpace);
  CHECK(memcmp(keep, out, 32) == 0);
}

void test_varyings() {
  CHECK(state::vertex_allocation(0)->packet_stride == 16 && state::vertex_allocation(0)->attribute_stride == 0);
  CHECK(state::vertex_allocation(100)->packet_stride == 116 && state::vertex_allocation(100)->attribute_stride == 100);
  CHECK(state::vertex_allocation(65519).has_value() && !state::vertex_allocation(65520));
  uint8_t out[32];
  memset(out, 0xEE, 32);
  CHECK(state::write_varying(ByteView(out, 32), PixelFormat::kR32G32B32A32_FLOAT, 16, 32) == StateError::None);
  CHECK(get(out, 32, desc::Attribute::kAttributeType) == desc::AttributeType::kVertexPacket && get(out, 32, desc::Attribute::kTable) == 61);
  CHECK(get(out, 32, desc::Attribute::kFrequency) == desc::AttributeFrequency::kVertex && get(out, 32, desc::Attribute::kBufferIndex) == 0);
  CHECK(get(out, 32, desc::Attribute::kOffset) == 1024 + 16 && get(out, 32, desc::Attribute::kOffsetEnable) == 0);
  CHECK(get(out, 32, desc::Attribute::kAttributeStride) == 32 && get(out, 32, desc::Attribute::kPacketStride) == 48);
  uint8_t keep[32];
  memcpy(keep, out, 32);
  CHECK(state::write_varying(ByteView(out, 32), PixelFormat::kR32G32B32A32_FLOAT, 20, 32) == StateError::BadArguments);   // past the vertex's varyings
  CHECK(state::write_varying(ByteView(out, 32), PixelFormat::kR32_FLOAT, 0, 0) == StateError::BadArguments);
  CHECK(state::write_varying(ByteView(out, 32), PixelFormat::kR32_FLOAT, 0, 65520) == StateError::BadArguments);
  CHECK(state::write_varying(ByteView(out, 32), PixelFormat::kASTC_4x4, 0, 16) == StateError::BadArguments);
  CHECK(memcmp(keep, out, 32) == 0);
}

// --- Depth/stencil and pixel kill (11.6)

void test_depth_stencil() {
  uint8_t out[32];
  state::DepthStencilState zs;
  memset(out, 0xEE, 32);
  CHECK(state::write_depth_stencil(ByteView(out, 32), zs) == StateError::None);
  CHECK(get(out, 32, desc::DepthStencil::kType) == desc::DescriptorType::kDepthStencil && get(out, 32, desc::DepthStencil::kDepthFunction) == desc::Func::kAlways);
  CHECK(get(out, 32, desc::DepthStencil::kDepthWriteEnable) == 0 && get(out, 32, desc::DepthStencil::kStencilTestEnable) == 0);
  CHECK(get(out, 32, desc::DepthStencil::kFrontWriteMask) == 0 && get(out, 32, desc::DepthStencil::kFrontCompareFunction) == desc::Func::kAlways);
  CHECK(get(out, 32, desc::DepthStencil::kDepthSource) == desc::DepthSource::kFixedFunction && get(out, 32, desc::DepthStencil::kDepthCullEnable) == 0);
  CHECK(get(out, 32, desc::DepthStencil::kDepthClampMode) == desc::DepthClampMode::kN01);
  CHECK(state::depth_stencil_always_passes(zs) && !state::depth_stencil_writes(zs));
  // Depth LESS with writes, stencil with two faces, bias, shader depth.
  zs.depth_test = true;
  zs.depth_function = desc::Func::kLess;
  zs.depth_write = true;
  zs.stencil_test = true;
  zs.front = {desc::Func::kEqual, desc::StencilOp::kZero, desc::StencilOp::kIncrWrap, desc::StencilOp::kReplace, 0x0F, 0xF0, 0x42};
  zs.back = {desc::Func::kGreater, desc::StencilOp::kInvert, desc::StencilOp::kDecrSat, desc::StencilOp::kKeep, 0x33, 0x00, 0x24};
  zs.depth_bias = true;
  zs.depth_units = 0x40000000u;
  zs.depth_factor = 0x3F000000u;
  zs.depth_bias_clamp = 0x3DCCCCCDu;
  zs.depth_clamp_mode = desc::DepthClampMode::kBounds;
  zs.shader_writes_depth = true;
  zs.shader_writes_stencil = true;
  CHECK(state::write_depth_stencil(ByteView(out, 32), zs) == StateError::None);
  CHECK(get(out, 32, desc::DepthStencil::kDepthFunction) == desc::Func::kLess && get(out, 32, desc::DepthStencil::kDepthWriteEnable) == 1);
  CHECK(get(out, 32, desc::DepthStencil::kDepthCullEnable) == 1 && get(out, 32, desc::DepthStencil::kDepthSource) == desc::DepthSource::kShader);
  CHECK(get(out, 32, desc::DepthStencil::kStencilFromShader) == 1 && get(out, 32, desc::DepthStencil::kStencilTestEnable) == 1);
  CHECK(get(out, 32, desc::DepthStencil::kFrontCompareFunction) == desc::Func::kEqual && get(out, 32, desc::DepthStencil::kFrontStencilFail) == desc::StencilOp::kZero);
  CHECK(get(out, 32, desc::DepthStencil::kFrontDepthFail) == desc::StencilOp::kIncrWrap && get(out, 32, desc::DepthStencil::kFrontDepthPass) == desc::StencilOp::kReplace);
  CHECK(get(out, 32, desc::DepthStencil::kBackCompareFunction) == desc::Func::kGreater && get(out, 32, desc::DepthStencil::kBackStencilFail) == desc::StencilOp::kInvert);
  CHECK(get(out, 32, desc::DepthStencil::kBackDepthFail) == desc::StencilOp::kDecrSat && get(out, 32, desc::DepthStencil::kBackDepthPass) == desc::StencilOp::kKeep);
  CHECK(get(out, 32, desc::DepthStencil::kFrontValueMask) == 0x0F && get(out, 32, desc::DepthStencil::kFrontWriteMask) == 0xF0);
  CHECK(get(out, 32, desc::DepthStencil::kBackValueMask) == 0x33 && get(out, 32, desc::DepthStencil::kBackWriteMask) == 0);
  CHECK(get(out, 32, desc::DepthStencil::kFrontReferenceValue) == 0x42 && get(out, 32, desc::DepthStencil::kBackReferenceValue) == 0x24);
  CHECK(get(out, 32, desc::DepthStencil::kDepthBiasEnable) == 1 && get(out, 32, desc::DepthStencil::kDepthUnits) == 0x40000000u);
  CHECK(get(out, 32, desc::DepthStencil::kDepthFactor) == 0x3F000000u && get(out, 32, desc::DepthStencil::kDepthBiasClamp) == 0x3DCCCCCDu);
  CHECK(get(out, 32, desc::DepthStencil::kDepthClampMode) == desc::DepthClampMode::kBounds);
  CHECK(!state::depth_stencil_always_passes(zs) && state::depth_stencil_writes(zs));
  // Writes: depth write without the test writes nothing; a stencil op with a zero write mask writes nothing.
  state::DepthStencilState w;
  w.depth_write = true;
  CHECK(!state::depth_stencil_writes(w));
  w.stencil_test = true;
  w.front.depth_pass = desc::StencilOp::kReplace;
  w.front.write_mask = 0;
  CHECK(!state::depth_stencil_writes(w));
  w.front.write_mask = 1;
  CHECK(state::depth_stencil_writes(w) && state::depth_stencil_always_passes(w));
  // Refusals.
  uint8_t keep[32];
  memcpy(keep, out, 32);
  state::DepthStencilState bad = zs;
  bad.depth_function = 8;
  CHECK(state::write_depth_stencil(ByteView(out, 32), bad) == StateError::BadArguments);
  bad = zs;
  bad.back.fail = 8;
  CHECK(state::write_depth_stencil(ByteView(out, 32), bad) == StateError::BadArguments);
  bad = zs;
  bad.depth_clamp_mode = 0;
  CHECK(state::write_depth_stencil(ByteView(out, 32), bad) == StateError::BadArguments);
  CHECK(state::write_depth_stencil(ByteView(out, 31), zs) == StateError::NoSpace);
  CHECK(memcmp(keep, out, 32) == 0);
}

void test_pixel_kill() {
  using desc::PixelKill::kForceEarly;
  using desc::PixelKill::kForceLate;
  using desc::PixelKill::kWeakEarly;
  state::PixelKillInputs in;
  // No fragment shader.
  in.fragment.present = false;
  in.zs_always_passes = false;
  state::PixelKill k = state::select_pixel_kill(in);
  CHECK(k.kill == kForceEarly && k.update == kForceEarly && k.allow_forward_pixel_to_kill && k.allow_forward_pixel_to_be_killed);
  // A plain shader: weak early when depth/stencil always passes, else force early.
  in.fragment = state::FragmentInfo{};
  k = state::select_pixel_kill(in);
  CHECK(k.kill == kForceEarly && k.update == kForceEarly && k.allow_forward_pixel_to_kill && !k.shader_modifies_coverage);
  in.zs_always_passes = true;
  k = state::select_pixel_kill(in);
  CHECK(k.kill == kWeakEarly && k.update == kWeakEarly);
  // Depth written by the shader: both late; it may not kill.
  in.fragment.writes_depth = true;
  k = state::select_pixel_kill(in);
  CHECK(k.kill == kForceLate && k.update == kForceLate && !k.allow_forward_pixel_to_kill && k.allow_forward_pixel_to_be_killed);
  // ... unless the shader asks for early tests.
  in.fragment.early_fragment_tests = true;
  k = state::select_pixel_kill(in);
  CHECK(k.kill == kForceEarly && k.update == kForceEarly);
  // Side effects: late kill, the update keeps its early mode; it may not be killed.
  in.fragment = state::FragmentInfo{};
  in.fragment.side_effects = true;
  k = state::select_pixel_kill(in);
  CHECK(k.kill == kForceLate && k.update == kWeakEarly && !k.allow_forward_pixel_to_be_killed && !k.allow_forward_pixel_to_kill);
  // Discard: late update only while depth/stencil is written or an occlusion query counts.
  in.fragment = state::FragmentInfo{};
  in.fragment.can_discard = true;
  k = state::select_pixel_kill(in);
  CHECK(k.update == kWeakEarly && k.kill == kWeakEarly && k.shader_modifies_coverage && !k.allow_forward_pixel_to_kill);
  in.zs_writes = true;
  CHECK(state::select_pixel_kill(in).update == kForceLate && state::select_pixel_kill(in).kill == kWeakEarly);
  in.zs_writes = false;
  in.occlusion_query = true;
  CHECK(state::select_pixel_kill(in).update == kForceLate);
  in.occlusion_query = false;
  in.fragment.can_discard = false;
  in.fragment.writes_sample_mask = true;
  in.zs_writes = true;
  CHECK(state::select_pixel_kill(in).update == kForceLate && state::select_pixel_kill(in).shader_modifies_coverage);
  // Alpha-to-coverage: late update, coverage modified.
  in = state::PixelKillInputs{};
  in.alpha_to_coverage = true;
  k = state::select_pixel_kill(in);
  CHECK(k.update == kForceLate && k.kill == kWeakEarly && k.shader_modifies_coverage);
  // Reading the depth/stencil tile buffer: late update.
  in = state::PixelKillInputs{};
  in.fragment.reads_zs_tile_buffer = true;
  k = state::select_pixel_kill(in);
  CHECK(k.update == kForceLate && !k.allow_forward_pixel_to_kill);
  // Blending that reads the destination keeps earlier fragments alive.
  in = state::PixelKillInputs{};
  in.blend_opaque = false;
  CHECK(!state::select_pixel_kill(in).allow_forward_pixel_to_kill && state::select_pixel_kill(in).allow_forward_pixel_to_be_killed);
  in.blend_opaque = true;
  in.fragment.reads_colour_tile_buffer = true;
  CHECK(!state::select_pixel_kill(in).allow_forward_pixel_to_kill);
}

// --- Draw record and malloc vertex job (11.5, 11.6)

state::DrawDesc sample_draw() {
  state::DrawDesc draw;
  draw.kill.kill = desc::PixelKill::kWeakEarly;
  draw.kill.update = desc::PixelKill::kForceLate;
  draw.kill.allow_forward_pixel_to_kill = false;
  draw.kill.shader_modifies_coverage = true;
  draw.allow_primitive_reorder = true;
  draw.occlusion_mode = desc::OcclusionMode::kCounter;
  draw.occlusion = 0x5000'0008ull;
  draw.front_face_ccw = false;
  draw.cull_back = true;
  draw.multisample = true;
  draw.evaluate_per_sample = true;
  draw.sample_mask = 0x000F;
  draw.render_target_mask = 0x3;
  draw.minimum_z = 0x3E800000u;   // 0.25
  draw.maximum_z = 0x3F400000u;   // 0.75
  draw.depth_stencil = 0x5000'0100ull;
  draw.blend = 0x5000'0200ull;
  draw.blend_count = 2;
  draw.fragment.shader = 0x5000'0300ull;
  draw.fragment.thread_storage = 0x5000'0400ull;
  draw.fragment.resources = 0x5000'0500ull | 8;
  draw.fragment.push_words = 3;
  draw.fragment.fau = 0x5000'0600ull;
  return draw;
}

void test_draw_record() {
  uint8_t out[128];
  memset(out, 0xEE, sizeof(out));
  const state::DrawDesc draw = sample_draw();
  CHECK(state::write_draw(ByteView(out, 128), draw) == StateError::None);
  const uint8_t* f0 = out;
  CHECK(get(f0, 4, desc::DcdFlags0::kAllowForwardPixelToKill) == 0 && get(f0, 4, desc::DcdFlags0::kAllowForwardPixelToBeKilled) == 1);
  CHECK(get(f0, 4, desc::DcdFlags0::kPixelKillOperation) == desc::PixelKill::kWeakEarly && get(f0, 4, desc::DcdFlags0::kZsUpdateOperation) == desc::PixelKill::kForceLate);
  CHECK(get(f0, 4, desc::DcdFlags0::kAllowPrimitiveReorder) == 1 && get(f0, 4, desc::DcdFlags0::kOcclusionQuery) == desc::OcclusionMode::kCounter);
  CHECK(get(f0, 4, desc::DcdFlags0::kFrontFaceCcw) == 0 && get(f0, 4, desc::DcdFlags0::kCullBackFace) == 1 && get(f0, 4, desc::DcdFlags0::kCullFrontFace) == 0);
  CHECK(get(f0, 4, desc::DcdFlags0::kMultisampleEnable) == 1 && get(f0, 4, desc::DcdFlags0::kEvaluatePerSample) == 1);
  CHECK(get(f0, 4, desc::DcdFlags0::kShaderModifiesCoverage) == 1 && get(f0, 4, desc::DcdFlags0::kAlphaToCoverage) == 0);
  CHECK(get(out + 4, 4, desc::DcdFlags1::kSampleMask) == 0xF && get(out + 4, 4, desc::DcdFlags1::kRenderTargetMask) == 3);
  CHECK(get(out + 8, 12, desc::VertexArray::kPacket) == 1);
  CHECK(get(out, 128, desc::Draw::kMinimumZ) == 0x3E800000u && get(out, 128, desc::Draw::kMaximumZ) == 0x3F400000u);
  CHECK(get(out, 128, desc::Draw::kDepthStencil) == 0x5000'0100ull && get(out, 128, desc::Draw::kBlendCount) == 2);
  CHECK(*pack::get(ConstByteView(out, 128), desc::Draw::kBlend) == 0x5000'0200ull && get(out, 128, desc::Draw::kOcclusion) == 0x5000'0008ull);
  const uint8_t* env = out + 64;
  CHECK(get(env, 64, desc::ShaderEnvironment::kShader) == 0x5000'0300ull && get(env, 64, desc::ShaderEnvironment::kFauCount) == 2);
  CHECK(get(env, 64, desc::ShaderEnvironment::kResources) == (0x5000'0500ull | 8) && get(env, 64, desc::ShaderEnvironment::kFau) == 0x5000'0600ull);
  // Alpha-to-coverage always reports modified coverage.
  state::DrawDesc a2c = draw;
  a2c.kill.shader_modifies_coverage = false;
  a2c.alpha_to_coverage = true;
  a2c.alpha_to_coverage_invert = true;
  CHECK(state::write_draw(ByteView(out, 128), a2c) == StateError::None);
  CHECK(get(out, 4, desc::DcdFlags0::kShaderModifiesCoverage) == 1 && get(out, 4, desc::DcdFlags0::kAlphaToCoverageInvert) == 1);
  // A fullscreen-style vertex array in memory.
  state::DrawDesc vertices = draw;
  vertices.vertex_packet = false;
  vertices.vertex_array = 0x6000'0040ull;
  vertices.vertex_packet_stride = 32;
  vertices.vertex_attribute_stride = 16;
  CHECK(state::write_draw(ByteView(out, 128), vertices) == StateError::None);
  CHECK(get(out + 8, 12, desc::VertexArray::kPacket) == 0 && *pack::get(ConstByteView(out + 8, 12), desc::VertexArray::kPointer) == 0x6000'0040ull);
  CHECK(get(out + 8, 12, desc::VertexArray::kVertexPacketStride) == 32 && get(out + 8, 12, desc::VertexArray::kVertexAttributeStride) == 16);
  // Without a fragment shader the environment stays zero.
  state::DrawDesc depth_only = draw;
  depth_only.has_fragment_shader = false;
  depth_only.fragment = state::ShaderEnvironmentDesc{};
  CHECK(state::write_draw(ByteView(out, 128), depth_only) == StateError::None);
  bool zero = true;
  for (uint32_t i = 64; i < 128; ++i) zero &= out[i] == 0;
  CHECK(zero);
  // Refusals leave the record.
  uint8_t keep[128];
  memcpy(keep, out, 128);
  state::DrawDesc bad = draw;
  bad.depth_stencil = 0;
  CHECK(state::write_draw(ByteView(out, 128), bad) == StateError::BadArguments);
  bad = draw;
  bad.depth_stencil = 0x5000'0110ull;
  CHECK(state::write_draw(ByteView(out, 128), bad) == StateError::Misaligned);
  bad = draw;
  bad.blend = 0x5000'0208ull;
  CHECK(state::write_draw(ByteView(out, 128), bad) == StateError::Misaligned);
  bad = draw;
  bad.blend_count = 9;
  CHECK(state::write_draw(ByteView(out, 128), bad) == StateError::BadArguments);
  bad = draw;
  bad.blend = 0;
  CHECK(state::write_draw(ByteView(out, 128), bad) == StateError::BadArguments);
  bad = draw;
  bad.occlusion = 0;
  CHECK(state::write_draw(ByteView(out, 128), bad) == StateError::BadArguments);
  bad = draw;
  bad.occlusion_mode = 2;
  CHECK(state::write_draw(ByteView(out, 128), bad) == StateError::BadArguments);
  bad = draw;
  bad.kill.kill = 1;
  CHECK(state::write_draw(ByteView(out, 128), bad) == StateError::BadArguments);
  bad = vertices;
  bad.vertex_array = 0x6000'0020ull;
  CHECK(state::write_draw(ByteView(out, 128), bad) == StateError::Misaligned);
  bad = draw;
  bad.fragment.shader = 0;
  CHECK(state::write_draw(ByteView(out, 128), bad) == StateError::BadArguments);
  CHECK(state::write_draw(ByteView(out, 127), draw) == StateError::NoSpace);
  CHECK(memcmp(keep, out, 128) == 0);
}

state::MallocVertexJobDesc sample_job() {
  state::MallocVertexJobDesc job;
  job.draw_mode = desc::DrawMode::kTriangles;
  job.index_type = desc::IndexType::kUint16;
  job.indices = 0x7000'0002ull;
  job.index_count = 6;
  job.base_vertex = -1;
  job.first_instance = 3;
  job.instance_count = 2;
  job.primitive_restart = true;
  job.tiler = 0x7000'1000ull;
  job.scissor = {1, 2, 39, 23};
  job.idvs_programs = 0x7000'2000ull;
  job.vertex.thread_storage = 0x7000'3000ull;
  job.vertex.resources = 0x7000'4000ull | 4;
  job.varying_bytes = 32;
  job.draw = sample_draw();
  return job;
}

void test_malloc_vertex_job() {
  alignas(128) static uint8_t memory[1600];   // room for four jobs
  memset(memory, 0, sizeof(memory));
  MaliValhallJmChainBuilder chain(ByteView(memory, sizeof(memory)), 0x9000'0000ull);
  state::MallocVertexJobDesc job = sample_job();
  uint64_t address = 0;
  CHECK(state::add_malloc_vertex_job(chain, job, JobOptions(), &address) == ChainError::None && address == 0x9000'0000ull);
  const uint8_t* rec = memory;
  CHECK(get(rec, 32, desc::JobHeader::kType) == desc::JobType::kMallocVertex && get(rec, 32, desc::JobHeader::kIndex) == 1);
  const uint8_t* prim = rec + desc::MallocVertexJobLayout::kPrimitiveOffset;
  CHECK(get(prim, 16, desc::Primitive::kDrawMode) == desc::DrawMode::kTriangles && get(prim, 16, desc::Primitive::kIndexType) == desc::IndexType::kUint16);
  CHECK(get(prim, 16, desc::Primitive::kPointSizeArrayFormat) == desc::PointSizeArrayFormat::kNone);
  CHECK(get(prim, 16, desc::Primitive::kAllowRotatingPrimitives) == 1 && get(prim, 16, desc::Primitive::kLowDepthCull) == 1);
  CHECK(get(prim, 16, desc::Primitive::kHighDepthCull) == 1 && get(prim, 16, desc::Primitive::kSecondaryShader) == 1);
  CHECK(get(prim, 16, desc::Primitive::kPrimitiveRestart) == 1 && get(prim, 16, desc::Primitive::kBaseVertexOffset) == 0xFFFFFFFFu);
  CHECK(get(prim, 16, desc::Primitive::kInstanceOffset) == 3 && get(prim, 16, desc::Primitive::kIndexCount) == 6);
  CHECK(*pack::get_u32(ConstByteView(rec, 384), desc::MallocVertexJobLayout::kInstanceCountOffset) == 2);
  const uint8_t* alloc = rec + desc::MallocVertexJobLayout::kAllocationOffset;
  CHECK(get(alloc, 4, desc::Allocation::kVertexPacketStride) == 48 && get(alloc, 4, desc::Allocation::kVertexAttributeStride) == 32);
  CHECK(*pack::get_u64(ConstByteView(rec, 384), desc::MallocVertexJobLayout::kTilerOffset) == 0x7000'1000ull);
  const uint8_t* sc = rec + desc::MallocVertexJobLayout::kScissorOffset;
  CHECK(get(sc, 8, desc::Scissor::kScissorMinimumX) == 1 && get(sc, 8, desc::Scissor::kScissorMinimumY) == 2);
  CHECK(get(sc, 8, desc::Scissor::kScissorMaximumX) == 39 && get(sc, 8, desc::Scissor::kScissorMaximumY) == 23);
  CHECK(*pack::get_u32(ConstByteView(rec, 384), desc::MallocVertexJobLayout::kPrimitiveSizeOffset) == 0x3F800000u);
  CHECK(*pack::get_u64(ConstByteView(rec, 384), desc::MallocVertexJobLayout::kIndicesOffset) == 0x7000'0002ull);
  // The Draw record is the one write_draw() writes; the environments point at the IDVS variants.
  uint8_t draw[128] = {};
  CHECK(state::write_draw(ByteView(draw, 128), job.draw) == StateError::None);
  CHECK(memcmp(draw, rec + desc::MallocVertexJobLayout::kDrawOffset, 128) == 0);
  const uint8_t* position = rec + desc::MallocVertexJobLayout::kPositionOffset;
  const uint8_t* varying = rec + desc::MallocVertexJobLayout::kVaryingOffset;
  CHECK(get(position, 64, desc::ShaderEnvironment::kShader) == 0x7000'2020ull && get(varying, 64, desc::ShaderEnvironment::kShader) == 0x7000'2040ull);
  CHECK(get(position, 64, desc::ShaderEnvironment::kThreadStorage) == 0x7000'3000ull && get(varying, 64, desc::ShaderEnvironment::kResources) == (0x7000'4000ull | 4));
  // Points: the position environment takes [0]; lines and flat shading do not rotate; a shader-written point size uses the FP16 array.
  state::MallocVertexJobDesc points = sample_job();
  points.draw_mode = desc::DrawMode::kPoints;
  points.writes_point_size = true;
  points.depth_clip = false;
  points.varying_shader = false;
  points.varying_bytes = 0;
  CHECK(state::add_malloc_vertex_job(chain, points) == ChainError::None);
  const uint8_t* second = memory + 384;
  CHECK(get(second, 32, desc::JobHeader::kIndex) == 2 && get(second, 32, desc::JobHeader::kDependency2) == 1);   // after the previous tiling job
  CHECK(get(rec, 32, desc::JobHeader::kNext) == 0x9000'0000ull + 384);
  prim = second + 32;
  CHECK(get(prim, 16, desc::Primitive::kPointSizeArrayFormat) == desc::PointSizeArrayFormat::kFp16 && get(prim, 16, desc::Primitive::kLowDepthCull) == 0);
  CHECK(get(prim, 16, desc::Primitive::kSecondaryShader) == 0);
  CHECK(get(second + desc::MallocVertexJobLayout::kPositionOffset, 64, desc::ShaderEnvironment::kShader) == 0x7000'2000ull);
  CHECK(get(second + desc::MallocVertexJobLayout::kVaryingOffset, 64, desc::ShaderEnvironment::kShader) == 0);
  CHECK(get(second + desc::MallocVertexJobLayout::kAllocationOffset, 4, desc::Allocation::kVertexPacketStride) == 16);
  CHECK(get(second + desc::MallocVertexJobLayout::kAllocationOffset, 4, desc::Allocation::kVertexAttributeStride) == 0);
  CHECK(*pack::get_u32(ConstByteView(second, 384), desc::MallocVertexJobLayout::kPrimitiveSizeOffset) == 0);
  state::MallocVertexJobDesc lines = sample_job();
  lines.draw_mode = desc::DrawMode::kLineStrip;
  CHECK(state::add_malloc_vertex_job(chain, lines) == ChainError::None);
  CHECK(get(memory + 768 + 32, 16, desc::Primitive::kAllowRotatingPrimitives) == 0);
  state::MallocVertexJobDesc flat = sample_job();
  flat.flat_shading = true;
  CHECK(state::add_malloc_vertex_job(chain, flat) == ChainError::None);
  CHECK(get(memory + 1152 + 32, 16, desc::Primitive::kAllowRotatingPrimitives) == 0);
  CHECK(chain.job_count() == 4);
  // Refusals add nothing.
  const auto refused = [&](const state::MallocVertexJobDesc& bad) {
    return state::add_malloc_vertex_job(chain, bad) == ChainError::BadArguments && chain.job_count() == 4;
  };
  state::MallocVertexJobDesc bad = sample_job();
  bad.draw_mode = 7;
  CHECK(refused(bad));
  bad.draw_mode = 0;
  CHECK(refused(bad));
  bad = sample_job();
  bad.index_type = 4;
  CHECK(refused(bad));
  bad = sample_job();
  bad.indices = 0x7000'0001ull;   // a u16 index buffer on an odd address
  CHECK(refused(bad));
  bad = sample_job();
  bad.indices = 0;
  CHECK(refused(bad));
  bad = sample_job();
  bad.index_type = desc::IndexType::kNone;
  bad.indices = 0;   // restart without indices
  CHECK(refused(bad));
  bad = sample_job();
  bad.index_count = 0;
  CHECK(refused(bad));
  bad = sample_job();
  bad.instance_count = 0;
  CHECK(refused(bad));
  bad = sample_job();
  bad.tiler = 0x7000'1020ull;
  CHECK(refused(bad));
  bad = sample_job();
  bad.idvs_programs = 0x7000'2010ull;
  CHECK(refused(bad));
  bad = sample_job();
  bad.scissor = {10, 0, 9, 10};
  CHECK(refused(bad));
  bad = sample_job();
  bad.scissor.max_y = 0x10000;
  CHECK(refused(bad));
  bad = sample_job();
  bad.varying_shader = false;   // varyings without a varying shader
  CHECK(refused(bad));
  bad = sample_job();
  bad.varying_bytes = 65520;
  CHECK(refused(bad));
  bad = sample_job();
  bad.draw.vertex_packet = false;
  bad.draw.vertex_array = 0x6000'0040ull;
  CHECK(refused(bad));
  bad = sample_job();
  bad.draw.depth_stencil = 0;
  CHECK(refused(bad));
  bad = sample_job();
  bad.vertex.push_words = 2;   // push constants without an FAU address
  CHECK(refused(bad));
  // No room: NoSpace, nothing added.
  CHECK(state::add_malloc_vertex_job(chain, sample_job()) == ChainError::NoSpace && chain.job_count() == 4);
}

// --- Frame shaders (11.8)

void test_frame_shader_draws() {
  alignas(64) uint8_t out[384];
  memset(out, 0xEE, sizeof(out));
  state::FrameShaderDraw colour;
  colour.shader.shader = 0x5000'0300ull;
  colour.depth_stencil = 0x5000'0100ull;
  colour.blend = 0x5000'0200ull;
  colour.blend_count = 2;
  colour.render_target_mask = 3;
  state::FrameShaderDraw zs;
  zs.shader.shader = 0x5000'0340ull;
  zs.depth_stencil = 0x5000'0120ull;
  zs.writes_zs = true;
  zs.sample_shading = true;
  state::FrameShaderSetup setup;
  setup.colour_preload = &colour;
  setup.zs_preload = &zs;
  setup.samples = 4;
  state::FrameShaders modes;
  CHECK(state::write_frame_shader_draws(ByteView(out, 384), 0x5000'1000ull, setup, &modes) == StateError::None);
  CHECK(modes.pre_frame0 == desc::PrePostFrameShaderMode::kIntersect && modes.pre_frame1 == desc::PrePostFrameShaderMode::kEarlyZsAlways);
  CHECK(modes.post_frame == desc::PrePostFrameShaderMode::kNever && modes.draws == 0x5000'1000ull);
  // Pre-frame 0: force early, may kill and be killed, clean fragment write, multisampled, every sample, maximum Z 1.
  CHECK(get(out, 4, desc::DcdFlags0::kPixelKillOperation) == desc::PixelKill::kForceEarly && get(out, 4, desc::DcdFlags0::kZsUpdateOperation) == desc::PixelKill::kForceEarly);
  CHECK(get(out, 4, desc::DcdFlags0::kAllowForwardPixelToKill) == 1 && get(out, 4, desc::DcdFlags0::kAllowForwardPixelToBeKilled) == 1);
  CHECK(get(out, 4, desc::DcdFlags0::kCleanFragmentWrite) == 1 && get(out, 4, desc::DcdFlags0::kMultisampleEnable) == 1);
  CHECK(get(out, 4, desc::DcdFlags0::kEvaluatePerSample) == 0);
  CHECK(get(out + 4, 4, desc::DcdFlags1::kSampleMask) == 0xFFFF && get(out + 4, 4, desc::DcdFlags1::kRenderTargetMask) == 3);
  CHECK(get(out, 128, desc::Draw::kBlendCount) == 2 && get(out, 128, desc::Draw::kMaximumZ) == 0x3F800000u);
  CHECK(get(out + 64, 64, desc::ShaderEnvironment::kShader) == 0x5000'0300ull);
  // Pre-frame 1: late kill and update, may not kill.
  const uint8_t* pre1 = out + 128;
  CHECK(get(pre1, 4, desc::DcdFlags0::kPixelKillOperation) == desc::PixelKill::kForceLate && get(pre1, 4, desc::DcdFlags0::kZsUpdateOperation) == desc::PixelKill::kForceLate);
  CHECK(get(pre1, 4, desc::DcdFlags0::kAllowForwardPixelToKill) == 0 && get(pre1, 4, desc::DcdFlags0::kEvaluatePerSample) == 1);
  CHECK(get(pre1, 128, desc::Draw::kDepthStencil) == 0x5000'0120ull && get(pre1, 128, desc::Draw::kBlendCount) == 0);
  // The post-frame record is zero.
  bool zero = true;
  for (uint32_t i = 256; i < 384; ++i) zero &= out[i] == 0;
  CHECK(zero);
  // A post-frame shader, colour Always.
  state::FrameShaderDraw post = colour;
  setup.post_frame = &post;
  setup.colour_mode = desc::PrePostFrameShaderMode::kAlways;
  CHECK(state::write_frame_shader_draws(ByteView(out, 384), 0x5000'1000ull, setup, &modes) == StateError::None);
  CHECK(modes.pre_frame0 == desc::PrePostFrameShaderMode::kAlways && modes.post_frame == desc::PrePostFrameShaderMode::kAlways);
  CHECK(get(out + 256, 4, desc::DcdFlags0::kAllowForwardPixelToKill) == 0);
  // Nothing given: every mode Never and no address.
  state::FrameShaderSetup none;
  CHECK(state::write_frame_shader_draws(ByteView(out, 384), 0x5000'1000ull, none, &modes) == StateError::None);
  CHECK(modes.pre_frame0 == 0 && modes.pre_frame1 == 0 && modes.post_frame == 0 && modes.draws == 0);
  // Refusals leave memory.
  CHECK(state::write_frame_shader_draws(ByteView(out, 384), 0x5000'1000ull, setup, &modes) == StateError::None);
  uint8_t keep[384];
  memcpy(keep, out, 384);
  CHECK(state::write_frame_shader_draws(ByteView(out, 384), 0x5000'1020ull, setup, &modes) == StateError::Misaligned);
  CHECK(state::write_frame_shader_draws(ByteView(out, 383), 0x5000'1000ull, setup, &modes) == StateError::NoSpace);
  state::FrameShaderSetup bad = setup;
  bad.samples = 2;
  CHECK(state::write_frame_shader_draws(ByteView(out, 384), 0x5000'1000ull, bad, &modes) == StateError::BadArguments);
  bad = setup;
  bad.colour_mode = desc::PrePostFrameShaderMode::kNever;
  CHECK(state::write_frame_shader_draws(ByteView(out, 384), 0x5000'1000ull, bad, &modes) == StateError::BadArguments);
  bad.colour_mode = 4;
  CHECK(state::write_frame_shader_draws(ByteView(out, 384), 0x5000'1000ull, bad, &modes) == StateError::BadArguments);
  state::FrameShaderDraw no_zs = zs;
  no_zs.writes_zs = false;
  bad = setup;
  bad.zs_preload = &no_zs;
  CHECK(state::write_frame_shader_draws(ByteView(out, 384), 0x5000'1000ull, bad, &modes) == StateError::BadArguments);
  state::FrameShaderDraw no_blend = colour;
  no_blend.blend_count = 0;
  no_blend.blend = 0;
  bad = setup;
  bad.colour_preload = &no_blend;
  CHECK(state::write_frame_shader_draws(ByteView(out, 384), 0x5000'1000ull, bad, &modes) == StateError::BadArguments);
  state::FrameShaderDraw no_zsd = colour;
  no_zsd.depth_stencil = 0;
  bad = setup;
  bad.colour_preload = &no_zsd;
  CHECK(state::write_frame_shader_draws(ByteView(out, 384), 0x5000'1000ull, bad, &modes) == StateError::BadArguments);
  CHECK(state::write_frame_shader_draws(ByteView(out, 384), 0x5000'1000ull, setup, nullptr) == StateError::BadArguments);
  CHECK(memcmp(keep, out, 384) == 0);
  // The preload Depth/stencil and Blend descriptors.
  uint8_t zsd[32];
  CHECK(state::write_preload_depth_stencil(ByteView(zsd, 32), true, true) == StateError::None);
  CHECK(get(zsd, 32, desc::DepthStencil::kDepthFunction) == desc::Func::kAlways && get(zsd, 32, desc::DepthStencil::kDepthWriteEnable) == 1);
  CHECK(get(zsd, 32, desc::DepthStencil::kDepthSource) == desc::DepthSource::kShader && get(zsd, 32, desc::DepthStencil::kStencilFromShader) == 1);
  CHECK(get(zsd, 32, desc::DepthStencil::kStencilTestEnable) == 1 && get(zsd, 32, desc::DepthStencil::kFrontDepthPass) == desc::StencilOp::kReplace);
  CHECK(get(zsd, 32, desc::DepthStencil::kBackStencilFail) == desc::StencilOp::kReplace && get(zsd, 32, desc::DepthStencil::kBackWriteMask) == 0xFF);
  CHECK(get(zsd, 32, desc::DepthStencil::kDepthCullEnable) == 0 && get(zsd, 32, desc::DepthStencil::kFrontCompareFunction) == desc::Func::kAlways);
  CHECK(state::write_preload_depth_stencil(ByteView(zsd, 32), false, false) == StateError::None);
  CHECK(get(zsd, 32, desc::DepthStencil::kDepthWriteEnable) == 0 && get(zsd, 32, desc::DepthStencil::kStencilTestEnable) == 0);
  CHECK(state::write_preload_depth_stencil(ByteView(zsd, 31), false, false) == StateError::NoSpace);
  uint8_t blend[16];
  CHECK(state::write_preload_blend(ByteView(blend, 16), PixelFormat::kB8G8R8A8_UNORM, 1) == StateError::None);
  CHECK(get(blend + 8, 8, desc::InternalBlend::kMode) == desc::BlendMode::kOpaque && get(blend + 8, 8, desc::BlendFixedFunction::kRt) == 1);
  CHECK(state::write_preload_blend(ByteView(blend, 16), PixelFormat::kR32_UINT, 0) == StateError::Unsupported);
}

// --- On the device model

struct Rig {
  FakeMaliValhallJmBoard board;
  MaliValhallJmDevice device{board.arena};
  Rig() {
    board.power_on_by_hand();
    DeviceSetup setup;
    setup.registers = &board.gpu.registers();
    setup.time = &board.time;
    setup.window_bytes = board.gpu.registers().length();
    setup.start_housekeeping = false;
    if (device.start(setup) != StartError::None) abort();
  }
};

constexpr uint32_t kWidth = 40, kHeight = 24;
// Offsets in the shared memory buffer.
constexpr uint64_t kJobs = 0, kFramebuffer = 0x1000, kSamplePositions = 0x2000, kPrograms = 0x3000, kFragmentProgram = 0x3080,
                   kPreloadProgram = 0x30C0, kCode = 0x3100, kHeapDescriptor = 0x3200, kTilerContext = 0x3240, kDepthStencil = 0x3400,
                   kBlend = 0x3440, kResources = 0x3500, kTextures = 0x3600, kPlanes = 0x3640, kSamplers = 0x3680, kIndices = 0x3700,
                   kLocalStorage = 0x3800, kFrameDraws = 0x3900, kImage = 0x4000, kHeap = 0x8000;

struct Pass {
  MaliValhallJmVm vm;
  DmaBuffer memory, colour;
  uint64_t va = 0, colour_va = 0;
  explicit Pass(Rig& rig) : vm(rig.board.arena, rig.device.mmu()) {
    if (!vm.initialize()) abort();
    if (!memory.allocate(rig.board.arena, 64 * 1024) || !colour.allocate(rig.board.arena, 16 * 1024)) abort();
    if (vm.map(memory.bus(), memory.size(), kMapRead | kMapWrite, &va) != MapError::None) abort();
    if (vm.map(colour.bus(), colour.size(), kMapRead | kMapWrite, &colour_va) != MapError::None) abort();
    memory.view().fill(0);
    colour.view().fill(0x11);
    colour.clean();
  }
  ByteView at(uint64_t offset, uint64_t bytes) { return memory.view().subview(offset, bytes); }
};

bool write_programs(Pass& pass) {
  state::ShaderProgramDesc vertex;
  vertex.stage = desc::ShaderStage::kVertex;
  vertex.binary = pass.va + kCode;
  bool ok = state::write_idvs_programs(pass.at(kPrograms, 96), vertex, 0x40, 0x80) == StateError::None;
  state::ShaderProgramDesc fragment;
  fragment.stage = desc::ShaderStage::kFragment;
  fragment.binary = pass.va + kCode;
  ok &= state::write_shader_program(pass.at(kFragmentProgram, 32), fragment) == StateError::None;
  ok &= state::write_shader_program(pass.at(kPreloadProgram, 32), fragment) == StateError::None;
  state::LocalStorageDesc storage;
  ok &= state::write_local_storage(pass.at(kLocalStorage, 32), storage) == StateError::None;
  return ok;
}

FenceStatus submit(Rig& rig, Pass& pass, const MaliValhallJmChainBuilder& chain, uint32_t slot) {
  pass.memory.clean();
  ChainSubmission submission;
  submission.slot = slot;
  submission.first_job = chain.first();
  submission.vm = &pass.vm;
  submission.memory = ConstByteView(pass.memory.view());
  submission.memory_gpu_address = pass.va;
  uint64_t fence = 0;
  if (rig.device.submit(submission, &fence) != SubmitError::None) return FenceStatus::Failed;
  return rig.device.wait(slot, fence, 1'000'000);
}

// A full draw's descriptors: programs, tiler heap and context, depth/stencil, blend, indices.
state::MallocVertexJobDesc model_job(Rig& rig, Pass& pass) {
  bool ok = write_programs(pass);
  ok &= state::write_tiler_heap(pass.at(kHeapDescriptor, 32), pass.va + kHeap, 4096) == StateError::None;
  state::TilerContextDesc context;
  context.heap = pass.va + kHeapDescriptor;
  context.hierarchy_mask = *state::hierarchy_mask(rig.device.properties().tiler_max_levels, kWidth, kHeight, 4096);
  context.width = kWidth;
  context.height = kHeight;
  ok &= state::write_tiler_context(pass.at(kTilerContext, 192), context) == StateError::None;
  state::DepthStencilState zs;
  zs.depth_test = true;
  zs.depth_function = desc::Func::kLequal;
  zs.depth_write = true;
  ok &= state::write_depth_stencil(pass.at(kDepthStencil, 32), zs) == StateError::None;
  state::BlendTarget target;
  target.format = PixelFormat::kB8G8R8A8_UNORM;
  ok &= state::write_blend(pass.at(kBlend, 16), target) == StateError::None;
  for (uint32_t i = 0; i < 6; ++i) ok &= pack::put_u32(pass.at(kIndices, 16), 2 * i, i);   // u16 indices (two per word)
  if (!ok) abort();
  state::MallocVertexJobDesc job;
  job.draw_mode = desc::DrawMode::kTriangles;
  job.index_type = desc::IndexType::kUint16;
  job.indices = pass.va + kIndices;
  job.index_count = 6;
  job.base_vertex = 2;
  job.instance_count = 3;
  job.tiler = pass.va + kTilerContext;
  job.scissor = {0, 0, kWidth - 1, kHeight - 1};
  job.idvs_programs = pass.va + kPrograms;
  job.vertex.thread_storage = pass.va + kLocalStorage;
  job.varying_bytes = 16;
  state::PixelKillInputs inputs;
  inputs.zs_writes = state::depth_stencil_writes(zs);
  inputs.zs_always_passes = state::depth_stencil_always_passes(zs);
  job.draw.kill = state::select_pixel_kill(inputs);
  job.draw.depth_stencil = pass.va + kDepthStencil;
  job.draw.blend = pass.va + kBlend;
  job.draw.blend_count = 1;
  job.draw.render_target_mask = 1;
  job.draw.fragment.shader = pass.va + kFragmentProgram;
  job.draw.fragment.thread_storage = pass.va + kLocalStorage;
  return job;
}

void test_malloc_vertex_on_model() {
  Rig rig;
  Pass pass(rig);
  const state::MallocVertexJobDesc job = model_job(rig, pass);
  MaliValhallJmChainBuilder chain(pass.at(kJobs, 4096), pass.va + kJobs);
  CHECK(state::add_malloc_vertex_job(chain, job) == ChainError::None);
  CHECK(submit(rig, pass, chain, 1) == FenceStatus::Done);
  CHECK(rig.board.gpu.malloc_vertex_jobs() == 1);
  const FakeMaliValhallJmGpu::MallocVertexSeen seen = rig.board.gpu.last_malloc_vertex();
  CHECK(seen.draw_mode == desc::DrawMode::kTriangles && seen.index_type == desc::IndexType::kUint16 && seen.index_count == 6);
  CHECK(seen.instance_count == 3 && seen.base_vertex == 2 && seen.secondary && seen.rotating && seen.low_cull && seen.high_cull);
  CHECK(seen.packet_stride == 32 && seen.attribute_stride == 16 && seen.tiler == pass.va + kTilerContext);
  CHECK(seen.position_shader == pass.va + kPrograms + 32 && seen.varying_shader == pass.va + kPrograms + 64);
  CHECK(seen.fragment_shader == pass.va + kFragmentProgram && seen.depth_stencil == pass.va + kDepthStencil && seen.blend == pass.va + kBlend);
  CHECK(seen.scissor[2] == kWidth - 1 && seen.scissor[3] == kHeight - 1 && seen.indices == pass.va + kIndices);
  // Depth LEQUAL with writes: force early both ways (the depth test can fail).
  CHECK(((seen.flags0 >> 2) & 3) == desc::PixelKill::kForceEarly && ((seen.flags0 >> 4) & 3) == desc::PixelKill::kForceEarly);
  CHECK(rig.board.gpu.violations().empty());

  // The draw and a fragment job of the same pass on the fragment slot: the framebuffer names the tiler context.
  MaliValhallJmChainBuilder fragment_chain(pass.at(0x800, 0x800), pass.va + 0x800);
  CHECK(state::write_sample_positions(pass.at(kSamplePositions, state::kSamplePositionBufferBytes)) == StateError::None);
  state::ColourTarget rt;
  rt.format = PixelFormat::kB8G8R8A8_UNORM;
  rt.base = pass.colour_va;
  rt.row_stride = 4 * kWidth;
  state::FramebufferDesc fb;
  fb.width = kWidth;
  fb.height = kHeight;
  fb.colour = ArrayView<const state::ColourTarget>(&rt, 1);
  fb.sample_positions = pass.va + kSamplePositions;
  fb.tiler = pass.va + kTilerContext;
  state::FramebufferResult result;
  CHECK(state::write_framebuffer(pass.at(kFramebuffer, 1024), pass.va + kFramebuffer, fb, *rig.device.identity().model, &result) == StateError::None);
  state::FragmentJobDesc fragment;
  fragment.framebuffer_pointer = result.pointer;
  fragment.max_x = kWidth - 1;
  fragment.max_y = kHeight - 1;
  CHECK(state::add_fragment_job(fragment_chain, fragment) == ChainError::None);
  CHECK(submit(rig, pass, fragment_chain, 0) == FenceStatus::Done);
  CHECK(rig.board.gpu.last_fragment().tiler == pass.va + kTilerContext && rig.board.gpu.violations().empty());
}

void test_malloc_vertex_failures() {
  {
    // An index buffer beyond the mapping: a translation fault fails the job.
    Rig rig;
    Pass pass(rig);
    state::MallocVertexJobDesc job = model_job(rig, pass);
    job.indices = pass.colour_va + 16 * 1024 - 4;   // the last mapping
    job.index_count = 64;   // runs past the end of the mapping
    MaliValhallJmChainBuilder chain(pass.at(kJobs, 4096), pass.va + kJobs);
    CHECK(state::add_malloc_vertex_job(chain, job) == ChainError::None);
    CHECK(submit(rig, pass, chain, 1) == FenceStatus::Failed);
    CHECK((rig.device.jobs().last_failure().status & 0xF8u) == 0xC0u);   // a translation fault
  }
  {
    // A fragment program where the IDVS programs should be: DATA_INVALID_FAULT and the model's complaint.
    Rig rig;
    Pass pass(rig);
    state::MallocVertexJobDesc job = model_job(rig, pass);
    job.idvs_programs = pass.va + kFragmentProgram - 32;   // [1] is the fragment program
    MaliValhallJmChainBuilder chain(pass.at(kJobs, 4096), pass.va + kJobs);
    CHECK(state::add_malloc_vertex_job(chain, job) == ChainError::None);
    CHECK(submit(rig, pass, chain, 1) == FenceStatus::Failed);
    CHECK(rig.device.jobs().last_failure().status == 0x58 && rig.board.gpu.violations().size() == 1);
  }
}

// The shading model (FakeMaliValhallJmShading.hpp) refuses what it cannot run: the job fails and the model says why.
uint8_t arch_of(Rig& rig) {
  const GpuId& id = rig.device.identity().id;
  return static_cast<uint8_t>(id.arch_major << 4 | (id.arch_minor & 0xF));
}
bool violation_says(Rig& rig, const char* text) {
  for (const std::string& v : rig.board.gpu.violations())
    if (v.find(text) != std::string::npos) return true;
  for (const std::string& v : rig.board.gpu.violations()) printf("  model: %s\n", v.c_str());
  printf("  status %#x\n", rig.device.jobs().last_failure().status);
  return false;
}
void test_shading_failures() {
  {
    // Code that does not decode (zero words) where the position program should be.
    Rig rig;
    drivertest::FakeMaliValhallJmShading shading(rig.board.gpu, arch_of(rig));
    Pass pass(rig);
    const state::MallocVertexJobDesc job = model_job(rig, pass);
    MaliValhallJmChainBuilder chain(pass.at(kJobs, 4096), pass.va + kJobs);
    CHECK(state::add_malloc_vertex_job(chain, job) == ChainError::None);
    CHECK(submit(rig, pass, chain, 1) == FenceStatus::Failed);
    CHECK(rig.device.jobs().last_failure().status == 0x58 && violation_says(rig, "shading: position program"));
    CHECK(shading.stats().vertices == 0 && shading.stats().triangles == 0);
  }
  {
    // The model's test program in a draw.
    Rig rig;
    drivertest::FakeMaliValhallJmShading shading(rig.board.gpu, arch_of(rig));
    Pass pass(rig);
    const state::MallocVertexJobDesc job = model_job(rig, pass);
    const uint32_t code[4] = {FakeMaliValhallJmGpu::kFakeProgramMagic, 1, 0, 0};
    for (uint32_t i = 0; i < 4; ++i) CHECK(pack::put_u32(pass.at(kCode + 0x40, 16), 4 * i, code[i]));   // the triangle position program ([1])
    MaliValhallJmChainBuilder chain(pass.at(kJobs, 4096), pass.va + kJobs);
    CHECK(state::add_malloc_vertex_job(chain, job) == ChainError::None);
    CHECK(submit(rig, pass, chain, 1) == FenceStatus::Failed);
    CHECK(rig.device.jobs().last_failure().status == 0x58 && violation_says(rig, "a test program in a malloc vertex job"));
  }
  {
    // FAU words outside every mapping: a translation fault fails the job.
    Rig rig;
    drivertest::FakeMaliValhallJmShading shading(rig.board.gpu, arch_of(rig));
    Pass pass(rig);
    state::MallocVertexJobDesc job = model_job(rig, pass);
    job.vertex.fau = pass.colour_va + 64 * 1024;
    job.vertex.push_words = 4;
    MaliValhallJmChainBuilder chain(pass.at(kJobs, 4096), pass.va + kJobs);
    CHECK(state::add_malloc_vertex_job(chain, job) == ChainError::None);
    CHECK(submit(rig, pass, chain, 1) == FenceStatus::Failed);
    CHECK((rig.device.jobs().last_failure().status & 0xF8u) == 0xC0u);
  }
  {
    // Lines and points are counted, not drawn; the job completes and nothing is binned.
    Rig rig;
    drivertest::FakeMaliValhallJmShading shading(rig.board.gpu, arch_of(rig));
    Pass pass(rig);
    state::MallocVertexJobDesc job = model_job(rig, pass);
    job.draw_mode = desc::DrawMode::kLines;
    MaliValhallJmChainBuilder chain(pass.at(kJobs, 4096), pass.va + kJobs);
    CHECK(state::add_malloc_vertex_job(chain, job) == ChainError::None);
    CHECK(submit(rig, pass, chain, 1) == FenceStatus::Done);
    CHECK(shading.stats().unrasterized == 6 * 3 && shading.stats().triangles == 0 && rig.board.gpu.violations().empty());
  }
}

// --- Fullscreen job (11.5, type 12)

void test_fullscreen_job() {
  alignas(128) static uint8_t memory[1024];
  memset(memory, 0xEE, sizeof(memory));
  MaliValhallJmChainBuilder chain(ByteView(memory, sizeof(memory)), 0x9000'0000ull);
  state::FullscreenJobDesc job;
  job.draw = 0x7000'0040ull;
  job.tiler = 0x7000'1000ull;
  job.scissor = {2, 3, 39, 23};
  job.depth_clip = false;
  uint64_t address = 0;
  CHECK(state::add_fullscreen_job(chain, job, JobOptions(), &address) == ChainError::None && address == 0x9000'0000ull);
  const uint8_t* rec = memory;
  CHECK(get(rec, 32, desc::JobHeader::kType) == desc::JobType::kFullscreen && get(rec, 32, desc::JobHeader::kIndex) == 1);
  const uint8_t* prim = rec + desc::FullscreenJobLayout::kPrimitiveOffset;
  CHECK(get(prim, 16, desc::Primitive::kDrawMode) == desc::DrawMode::kTriangleStrip && get(prim, 16, desc::Primitive::kIndexType) == 0);
  CHECK(get(prim, 16, desc::Primitive::kScissorArrayEnable) == 0 && get(prim, 16, desc::Primitive::kIndexCount) == 4);
  CHECK(get(prim, 16, desc::Primitive::kLowDepthCull) == 0 && get(prim, 16, desc::Primitive::kHighDepthCull) == 0);
  CHECK(get(prim, 16, desc::Primitive::kSecondaryShader) == 0 && get(prim, 16, desc::Primitive::kBaseVertexOffset) == 0);
  CHECK(*pack::get_u64(ConstByteView(rec, 128), desc::FullscreenJobLayout::kDcdOffset) == 0x7000'0040ull);
  CHECK(*pack::get_u64(ConstByteView(rec, 128), desc::FullscreenJobLayout::kTilerOffset) == 0x7000'1000ull);
  const uint8_t* sc = rec + desc::FullscreenJobLayout::kScissorOffset;
  CHECK(get(sc, 8, desc::Scissor::kScissorMinimumX) == 2 && get(sc, 8, desc::Scissor::kScissorMinimumY) == 3);
  CHECK(get(sc, 8, desc::Scissor::kScissorMaximumX) == 39 && get(sc, 8, desc::Scissor::kScissorMaximumY) == 23);
  // Bytes 64..103 and 112..127 of the record are not fields of the fullscreen job: zero.
  bool zero = true;
  for (uint32_t i = 64; i < 104; ++i) zero &= rec[i] == 0;
  for (uint32_t i = 112; i < 128; ++i) zero &= rec[i] == 0;
  CHECK(zero);
  // A second tiling job depends on the first (Dependency 2).
  CHECK(state::add_fullscreen_job(chain, job, JobOptions(), &address) == ChainError::None && address == 0x9000'0080ull);
  CHECK(get(memory + 128, 32, desc::JobHeader::kIndex) == 2 && get(memory + 128, 32, desc::JobHeader::kDependency2) == 1);

  // Refusals leave the chain as it was.
  uint8_t keep[1024];
  memcpy(keep, memory, sizeof(memory));
  auto refused = [&](const state::FullscreenJobDesc& bad) {
    return state::add_fullscreen_job(chain, bad) == ChainError::BadArguments && memcmp(keep, memory, sizeof(memory)) == 0;
  };
  state::FullscreenJobDesc bad = job;
  bad.draw_mode = 7;   // not in the enumeration
  CHECK(refused(bad));
  bad = job;
  bad.draw_mode = desc::DrawMode::kNone;
  CHECK(refused(bad));
  bad = job;
  bad.vertex_count = 0;
  CHECK(refused(bad));
  bad.vertex_count = 65;
  CHECK(refused(bad));
  bad = job;
  bad.draw = 0;
  CHECK(refused(bad));
  bad.draw = 0x7000'0020ull;   // 32-byte aligned only
  CHECK(refused(bad));
  bad = job;
  bad.tiler = 0x7000'1010ull;
  CHECK(refused(bad));
  bad.tiler = 0;
  CHECK(refused(bad));
  bad = job;
  bad.scissor = {10, 0, 9, 5};
  CHECK(refused(bad));
  bad.scissor = {0, 0, 0x10000, 5};
  CHECK(refused(bad));
  // A full chain: NoSpace.
  alignas(128) static uint8_t small[128];
  MaliValhallJmChainBuilder full(ByteView(small, sizeof(small)), 0x9100'0000ull);
  CHECK(state::add_fullscreen_job(full, job) == ChainError::None);
  CHECK(state::add_fullscreen_job(full, job) == ChainError::NoSpace);

  // The vertex array: positions first, texture coordinates from byte 1024, the rest zero.
  static uint8_t array[2048];
  memset(array, 0x55, sizeof(array));
  state::FullscreenVertex vertices[4];
  for (uint32_t i = 0; i < 4; ++i) {
    vertices[i].position[0] = 0x100 + i;
    vertices[i].position[1] = 0x200 + i;
    vertices[i].texcoord[0] = 0x300 + i;
    vertices[i].texcoord[3] = 0x400 + i;
  }
  CHECK(state::write_fullscreen_vertices(ByteView(array, 2048), ArrayView<const state::FullscreenVertex>(vertices, 4)) == StateError::None);
  const ConstByteView a(array, 2048);
  CHECK(*pack::get_u32(a, 0) == 0x100 && *pack::get_u32(a, 4) == 0x200 && *pack::get_u32(a, 8) == 0 && *pack::get_u32(a, 12) == 0x3F800000u);
  CHECK(*pack::get_u32(a, 48) == 0x103 && *pack::get_u32(a, 52) == 0x203);
  CHECK(*pack::get_u32(a, 1024) == 0x300 && *pack::get_u32(a, 1036) == 0x400 && *pack::get_u32(a, 1024 + 48) == 0x303);
  bool rest_zero = true;
  for (uint32_t i = 64; i < 1024; ++i) rest_zero &= array[i] == 0;
  for (uint32_t i = 1024 + 64; i < 2048; ++i) rest_zero &= array[i] == 0;
  CHECK(rest_zero);
  static state::FullscreenVertex many[65];
  memset(array, 0x55, sizeof(array));
  CHECK(state::write_fullscreen_vertices(ByteView(array, 2048), ArrayView<const state::FullscreenVertex>(many, 65)) == StateError::BadArguments);
  CHECK(state::write_fullscreen_vertices(ByteView(array, 2047), ArrayView<const state::FullscreenVertex>(vertices, 4)) == StateError::BadArguments);
  CHECK(array[0] == 0x55 && array[2046] == 0x55);
  CHECK(state::write_fullscreen_vertices(ByteView(array, 2048), ArrayView<const state::FullscreenVertex>(many, 64)) == StateError::None);
}

constexpr uint64_t kFullscreenDraw = 0x3980, kVertexArray = 0x4000;

// A fullscreen job of a pass on the model: Draw record with the vertex array in memory.
bool fullscreen_job(Rig& rig, Pass& pass, state::FullscreenJobDesc* out) {
  state::MallocVertexJobDesc draw = model_job(rig, pass);
  state::FullscreenVertex vertices[4];
  vertices[0].position[0] = 0xBF800000u;   // -1.0
  vertices[0].texcoord[1] = 0x3F000000u;   // 0.5
  bool ok = state::write_fullscreen_vertices(pass.at(kVertexArray, 2048), ArrayView<const state::FullscreenVertex>(vertices, 4)) == StateError::None;
  draw.draw.vertex_packet = false;
  draw.draw.vertex_array = pass.va + kVertexArray;
  ok &= state::write_draw(pass.at(kFullscreenDraw, 128), draw.draw) == StateError::None;
  out->draw = pass.va + kFullscreenDraw;
  out->tiler = draw.tiler;
  out->scissor = {0, 0, kWidth - 1, kHeight - 1};
  return ok;
}

void test_fullscreen_on_model() {
  {
    Rig rig;
    Pass pass(rig);
    state::FullscreenJobDesc job;
    CHECK(fullscreen_job(rig, pass, &job));
    MaliValhallJmChainBuilder chain(pass.at(kJobs, 4096), pass.va + kJobs);
    CHECK(state::add_fullscreen_job(chain, job) == ChainError::None);
    CHECK(submit(rig, pass, chain, 1) == FenceStatus::Done);
    CHECK(rig.board.gpu.fullscreen_jobs() == 1);
    const FakeMaliValhallJmGpu::FullscreenSeen seen = rig.board.gpu.last_fullscreen();
    CHECK(seen.draw_mode == desc::DrawMode::kTriangleStrip && seen.vertex_count == 4 && seen.index_type == 0 && !seen.scissor_array);
    CHECK(seen.low_cull && seen.high_cull && seen.draw == pass.va + kFullscreenDraw && seen.tiler == pass.va + kTilerContext);
    CHECK(seen.vertex_array == pass.va + kVertexArray && seen.first_position[0] == 0xBF800000u && seen.first_position[3] == 0x3F800000u);
    CHECK(seen.first_texcoord[1] == 0x3F000000u && seen.fragment_shader == pass.va + kFragmentProgram);
    CHECK(seen.depth_stencil == pass.va + kDepthStencil && seen.scissor[2] == kWidth - 1 && seen.scissor[3] == kHeight - 1);
    CHECK(rig.board.gpu.violations().empty());
  }
  {
    // A Draw record that names the vertex packet: the model refuses it (DATA_INVALID_FAULT).
    Rig rig;
    Pass pass(rig);
    state::FullscreenJobDesc job;
    CHECK(fullscreen_job(rig, pass, &job));
    state::MallocVertexJobDesc draw = model_job(rig, pass);
    CHECK(state::write_draw(pass.at(kFullscreenDraw, 128), draw.draw) == StateError::None);   // vertex_packet true
    MaliValhallJmChainBuilder chain(pass.at(kJobs, 4096), pass.va + kJobs);
    CHECK(state::add_fullscreen_job(chain, job) == ChainError::None);
    CHECK(submit(rig, pass, chain, 1) == FenceStatus::Failed);
    CHECK(rig.device.jobs().last_failure().status == 0x58 && rig.board.gpu.violations().size() == 1);
  }
  {
    // A Draw record outside the mappings: a translation fault fails the job.
    Rig rig;
    Pass pass(rig);
    state::FullscreenJobDesc job;
    CHECK(fullscreen_job(rig, pass, &job));
    job.draw = pass.colour_va + 16 * 1024;   // just past the colour mapping
    MaliValhallJmChainBuilder chain(pass.at(kJobs, 4096), pass.va + kJobs);
    CHECK(state::add_fullscreen_job(chain, job) == ChainError::None);
    CHECK(submit(rig, pass, chain, 1) == FenceStatus::Failed);
    CHECK((rig.device.jobs().last_failure().status & 0xF8u) == 0xC0u);
  }
}

// The colour preload: a texture of `modifier` read into render target 0 by the frame shader in `mode`.
void run_preload(layout::Modifier modifier, uint32_t mode, bool clean_fragment_write, uint64_t expect_written) {
  Rig rig;
  Pass pass(rig);
  CHECK(write_programs(pass));
  // The texture: RGBA8 40x24, texel (x, y) = (x, y, x + y, 0xA0).
  state::TextureView view;
  view.format = PixelFormat::kR8G8B8A8_UNORM;
  view.modifier = modifier;
  view.width = kWidth;
  view.height = kHeight;
  view.base = pass.va + kImage;
  layout::ImageDesc image;
  image.format = view.format;
  image.modifier = modifier;
  image.width = kWidth;
  image.height = kHeight;
  layout::ImageLayout laid_out;
  CHECK(layout::compute(image, laid_out) == layout::LayoutError::None && laid_out.size <= kHeap - kImage);
  for (uint32_t y = 0; y < kHeight; ++y)
    for (uint32_t x = 0; x < kWidth; ++x) {
      const uint64_t offset = *layout::texel_offset(image, laid_out, 0, 0, 0, x, y, 0);
      const uint8_t texel[4] = {static_cast<uint8_t>(x), static_cast<uint8_t>(y), static_cast<uint8_t>(x + y), 0xA0};
      CHECK(pass.at(kImage + offset, 4).copy_from(ConstByteView(texel, 4)));
    }
  const uint32_t features[4] = {0, 0, 0, 0};
  CHECK(state::write_texture(pass.at(kTextures, 32), pass.at(kPlanes, 32), pass.va + kPlanes, view, features) == StateError::None);
  state::SamplerState sampler;
  CHECK(state::write_sampler(pass.at(kSamplers, 32), sampler) == StateError::None);
  // Resource table (Mesa's numbering): samplers in 3, textures in 4.
  state::ResourceEntry entries[5] = {};
  entries[state::kTableSampler] = {pass.va + kSamplers, 1};
  entries[state::kTableTexture] = {pass.va + kTextures, 1};
  uint32_t count = 0;
  CHECK(state::write_resource_table(pass.at(kResources, 128), ArrayView<const state::ResourceEntry>(entries, 5), &count) == StateError::None);
  // The preload program's test code: copy texture (4, 0).
  const uint32_t code[4] = {FakeMaliValhallJmGpu::kFakeProgramMagic, FakeMaliValhallJmGpu::kFakeOpPreloadTexture, state::resource_handle(4, 0), 0};
  for (uint32_t i = 0; i < 4; ++i) CHECK(pack::put_u32(pass.at(kCode, 16), 4 * i, code[i]));
  CHECK(state::write_preload_depth_stencil(pass.at(kDepthStencil, 32), false, false) == StateError::None);
  CHECK(state::write_preload_blend(pass.at(kBlend, 16), PixelFormat::kB8G8R8A8_UNORM, 0) == StateError::None);
  state::FrameShaderDraw colour;
  colour.shader.resources = *state::resources_word(pass.va + kResources, count);
  colour.shader.shader = pass.va + kPreloadProgram;
  colour.shader.thread_storage = pass.va + kLocalStorage;
  colour.depth_stencil = pass.va + kDepthStencil;
  colour.blend = pass.va + kBlend;
  colour.blend_count = 1;
  colour.render_target_mask = 1;
  colour.clean_fragment_write = clean_fragment_write;
  state::FrameShaderSetup setup;
  setup.colour_preload = &colour;
  setup.colour_mode = mode;
  state::FramebufferDesc fb;
  CHECK(state::write_frame_shader_draws(pass.at(kFrameDraws, 384), pass.va + kFrameDraws, setup, &fb.frame_shaders) == StateError::None);
  // The render target: BGRA8 linear, not cleared.
  CHECK(state::write_sample_positions(pass.at(kSamplePositions, state::kSamplePositionBufferBytes)) == StateError::None);
  state::ColourTarget rt;
  rt.format = PixelFormat::kB8G8R8A8_UNORM;
  rt.base = pass.colour_va;
  rt.row_stride = 4 * kWidth;
  fb.width = kWidth;
  fb.height = kHeight;
  fb.colour = ArrayView<const state::ColourTarget>(&rt, 1);
  fb.sample_positions = pass.va + kSamplePositions;
  state::FramebufferResult result;
  CHECK(state::write_framebuffer(pass.at(kFramebuffer, 1024), pass.va + kFramebuffer, fb, *rig.device.identity().model, &result) == StateError::None);
  MaliValhallJmChainBuilder chain(pass.at(kJobs, 4096), pass.va + kJobs);
  state::FragmentJobDesc job;
  job.framebuffer_pointer = result.pointer;
  job.max_x = kWidth - 1;
  job.max_y = kHeight - 1;
  CHECK(state::add_fragment_job(chain, job) == ChainError::None);
  CHECK(submit(rig, pass, chain, 0) == FenceStatus::Done);
  const FakeMaliValhallJmGpu::FragmentSeen seen = rig.board.gpu.last_fragment();
  CHECK(seen.pre_frame[0] == mode && seen.frame_shaders_checked == 1 && seen.frame_shader_dcds == pass.va + kFrameDraws);
  CHECK(seen.preloaded_pixels == (mode == desc::PrePostFrameShaderMode::kIntersect ? 0u : uint64_t{kWidth} * kHeight));
  CHECK(seen.pixels_written == expect_written);
  CHECK(rig.board.gpu.violations().empty());
  pass.colour.invalidate();
  const ConstByteView pixels = pass.colour.view();
  bool all = true;
  for (uint32_t y = 0; y < kHeight; ++y)
    for (uint32_t x = 0; x < kWidth; ++x) {
      const uint64_t o = (uint64_t{y} * kWidth + x) * 4;
      if (expect_written != 0) {
        // BGRA in memory.
        all &= pixels[o] == static_cast<uint8_t>(x + y) && pixels[o + 1] == y && pixels[o + 2] == x && pixels[o + 3] == 0xA0;
      } else {
        all &= pixels[o] == 0x11 && pixels[o + 3] == 0x11;
      }
    }
  CHECK(all);
}

void test_preload_on_model() {
  const uint64_t all = uint64_t{kWidth} * kHeight;
  run_preload(layout::Modifier::Linear, desc::PrePostFrameShaderMode::kAlways, false, all);
  run_preload(layout::Modifier::UInterleaved, desc::PrePostFrameShaderMode::kAlways, false, all);
  run_preload(layout::Modifier::Linear, desc::PrePostFrameShaderMode::kEarlyZsAlways, false, all);
  // Clean fragment writes leave the tile clean: nothing is written back without Clean Tile Write Enable.
  run_preload(layout::Modifier::Linear, desc::PrePostFrameShaderMode::kAlways, true, 0);
  // Intersect runs only on tiles with primitives: none here.
  run_preload(layout::Modifier::Linear, desc::PrePostFrameShaderMode::kIntersect, false, 0);
}

}  // namespace

int main() {
  test_divisors();
  test_attributes();
  test_varyings();
  test_depth_stencil();
  test_pixel_kill();
  test_draw_record();
  test_malloc_vertex_job();
  test_frame_shader_draws();
  test_malloc_vertex_on_model();
  test_malloc_vertex_failures();
  test_shading_failures();
  test_preload_on_model();
  test_fullscreen_job();
  test_fullscreen_on_model();
  if (g_failed) {
    printf("MaliValhallJmDrawTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliValhallJmDrawTest: all passed\n");
  return 0;
}
