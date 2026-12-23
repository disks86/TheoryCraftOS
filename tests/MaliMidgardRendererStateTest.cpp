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

// Host test: renderer state descriptors of docs/Hardware/Arm/MaliMidgard.md 11.6 (MaliMidgardRendererState). The shader half from hand-made
// metadata and from programs compiled by the MaliIsa Midgard back end; vertex and fragment RSDs on v4 and v5 compared word by word with
// values worked out by hand from the Descriptors companion's bit positions (Shader, Renderer Properties, Multisample Misc, Stencil Mask Misc,
// Stencil, Renderer State, Blend); the fixed-function and blend-shader paths, the v5 Blend array (absent, masked and blend-shader targets,
// the legacy word), a draw without a fragment shader, multisampling, two-sided stencil, the alpha test and depth bias; the discard/early-z
// rules; and every refusal, which must leave the output untouched.
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRendererState.hpp"

using namespace hardware;
using namespace hardware::mali_midgard;
namespace mt = hardware::mali_isa::midgard_target;

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    ++g_checks;                                                       \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static drivertest::DmaArena arena;

static uint32_t float_bits(float f) {
  uint32_t u;
  memcpy(&u, &f, sizeof(u));
  return u;
}

// The opaque equation "source x 1 + destination x 0" as translate() writes it: A zero (1), B source (2 << 4), C zero inverted (1 << 8 | 1 << 11),
// for RGB and alpha, mask 0xF.
static constexpr uint32_t kOpaqueFunction = 0x921;
static constexpr uint32_t kOpaqueEquation = 0xF0000000u | kOpaqueFunction << 12 | kOpaqueFunction;

static rsd::ShaderState fragment_shader() {
  rsd::ShaderState s;
  s.stage = rsd::Stage::kFragment;
  s.code = 0x0200'0000;
  s.first_tag = 5;
  s.work_registers = 4;
  s.uniform_count = 1;
  s.uniform_buffers = 1;
  s.samplers = 2;
  s.textures = 2;
  s.varyings = 4;
  return s;
}

static rsd::Target opaque_target() {
  rsd::Target t;
  t.present = true;
  blend::TargetState state;
  t.blend = blend::translate_target(state, blend::TargetFormat{});
  return t;
}

static void test_tables() {
  CHECK(rsd::stencil_op(rsd::StencilOp::kKeep) == 0 && rsd::stencil_op(rsd::StencilOp::kReplace) == 1 && rsd::stencil_op(rsd::StencilOp::kZero) == 2);
  CHECK(rsd::stencil_op(rsd::StencilOp::kInvert) == 3 && rsd::stencil_op(rsd::StencilOp::kIncrementWrap) == 4 &&
        rsd::stencil_op(rsd::StencilOp::kDecrementWrap) == 5);
  CHECK(rsd::stencil_op(rsd::StencilOp::kIncrementClamp) == 6 && rsd::stencil_op(rsd::StencilOp::kDecrementClamp) == 7);
  CHECK(rsd::descriptor_words(4, 0) == 16 && rsd::descriptor_words(4, 1) == 16);
  CHECK(rsd::descriptor_words(5, 0) == 20 && rsd::descriptor_words(5, 1) == 20 && rsd::descriptor_words(5, 8) == 48);
  CHECK(rsd::kMaxWords == 48);
  CHECK(kOpaqueEquation == 0xF0921921u);
  CHECK(blend::translate_target(blend::TargetState{}, blend::TargetFormat{}).equation == kOpaqueEquation);
}

static void test_metadata() {
  gpu::ShaderMetadata md;
  md.stage = gpu::ShaderBackendStage::Fragment;
  md.code_alignment = 16;
  md.samplers_used = 0b1011;
  md.target[mt::kArchitecture] = 5;
  md.target[mt::kFirstTag] = 9;
  md.target[mt::kWorkRegisters] = 6;
  md.target[mt::kUniformCount] = 2;
  md.target[mt::kFlags] = mt::kFlagDiscards | mt::kFlagUbo | mt::kFlagWritesDepth;
  md.target[mt::kVaryingCount] = 4;
  md.target[mt::kAttributeCount] = 3;   // ignored for a fragment shader
  rsd::ShaderState s;
  CHECK(rsd::shader_from_metadata(md, 0x0100'0040, 5, &s));
  CHECK(s.stage == rsd::Stage::kFragment && s.code == 0x0100'0040 && s.first_tag == 9 && s.work_registers == 6 && s.uniform_count == 2);
  CHECK(s.uniform_buffers == 1 && s.samplers == 4 && s.textures == 4 && s.attributes == 0 && s.varyings == 4);
  CHECK(s.discards && s.writes_depth && !s.writes_stencil && !s.side_effects);

  md.stage = gpu::ShaderBackendStage::Vertex;
  md.target[mt::kFlags] = mt::kFlagDiscards;   // not a fragment shader: ignored
  md.samplers_used = 0;
  CHECK(rsd::shader_from_metadata(md, 0x0100'0040, 5, &s));
  CHECK(s.stage == rsd::Stage::kVertex && s.attributes == 3 && s.varyings == 4 && s.uniform_buffers == 0 && s.samplers == 0 && !s.discards);

  // Refusals: the output keeps its value.
  rsd::ShaderState keep;
  keep.first_tag = 0xA;
  rsd::ShaderState out = keep;
  CHECK(!rsd::shader_from_metadata(md, 0x0100'0040, 4, &out) && out.first_tag == 0xA);   // compiled for v5
  CHECK(!rsd::shader_from_metadata(md, 0x0100'0048, 5, &out) && out.first_tag == 0xA);   // not 16-byte aligned
  CHECK(!rsd::shader_from_metadata(md, 0, 5, &out) && out.first_tag == 0xA);             // null
  gpu::ShaderMetadata bad = md;
  bad.stage = gpu::ShaderBackendStage::Geometry;
  CHECK(!rsd::shader_from_metadata(bad, 0x0100'0040, 5, &out));
  bad = md;
  bad.target[mt::kFirstTag] = 0;
  CHECK(!rsd::shader_from_metadata(bad, 0x0100'0040, 5, &out));
  bad.target[mt::kFirstTag] = 16;
  CHECK(!rsd::shader_from_metadata(bad, 0x0100'0040, 5, &out));
  bad = md;
  bad.target[mt::kWorkRegisters] = 17;
  CHECK(!rsd::shader_from_metadata(bad, 0x0100'0040, 5, &out));
  bad = md;
  bad.target[mt::kUniformCount] = 17;
  CHECK(!rsd::shader_from_metadata(bad, 0x0100'0040, 5, &out));
  bad = md;
  bad.code_alignment = 24;
  CHECK(!rsd::shader_from_metadata(bad, 0x0100'0040, 5, &out));
  bad = md;
  bad.target[mt::kVaryingCount] = 0x10000;
  CHECK(!rsd::shader_from_metadata(bad, 0x0100'0040, 5, &out));
  CHECK(out.first_tag == 0xA);
}

// Programs compiled by the back end: the metadata it writes is accepted and maps onto the RSD fields.
static void test_compiled() {
  const char* fragment = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL SAMP[0]
DCL SAMP[2]
DCL SVIEW[0], 2D, FLOAT
DCL SVIEW[2], 2D, FLOAT
DCL TEMP[0..1]
IMM[0] FLT32 { 0.5, 0.0, 0.0, 0.0 }
ADD TEMP[0], IN[0], -IMM[0].xxxx
KILL_IF TEMP[0].xyxy
TEX TEMP[0], IN[0], SAMP[0], 2D
TEX TEMP[1], IN[0], SAMP[2], 2D
ADD OUT[0], TEMP[0], TEMP[1]
END
)";
  const char* vertex = R"(VERT
DCL IN[0]
DCL IN[1]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
MOV OUT[0], IN[0]
MOV OUT[1], IN[1]
END
)";
  const uint16_t products[] = {0x0620, 0x0860};
  for (uint16_t product : products) {
    const uint8_t arch = product >= 0x0750 ? 5 : 4;
    mali_isa::MaliIsaMidgardBackend backend(arena, product);
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Fragment;
    source.text = StringView(fragment, strlen(fragment));
    gpu::ShaderBinary fs(arena);
    CHECK(backend.compile(source, gpu::ShaderOptions(), fs) == gpu::ShaderError::None);
    rsd::ShaderState s;
    CHECK(rsd::shader_from_metadata(fs.metadata, 0x0300'0000, arch, &s));
    CHECK(s.stage == rsd::Stage::kFragment && s.discards && !s.writes_depth);
    CHECK(s.first_tag == fs.metadata.target[mt::kFirstTag] && s.first_tag != 0);
    CHECK(s.samplers == 3 && s.textures == 3);
    CHECK(s.work_registers == fs.metadata.target[mt::kWorkRegisters] && s.varyings == fs.metadata.target[mt::kVaryingCount]);
    CHECK(!rsd::shader_from_metadata(fs.metadata, 0x0300'0000, arch == 4 ? 5 : 4, &s));

    source.stage = gpu::ShaderBackendStage::Vertex;
    source.text = StringView(vertex, strlen(vertex));
    gpu::ShaderBinary vs(arena);
    CHECK(backend.compile(source, gpu::ShaderOptions(), vs) == gpu::ShaderError::None);
    CHECK(rsd::shader_from_metadata(vs.metadata, 0x0300'1000, arch, &s));
    CHECK(s.stage == rsd::Stage::kVertex && s.attributes == 2 && s.varyings == vs.metadata.target[mt::kVaryingCount]);
    CHECK(s.uniform_count == 2);   // the two viewport rows
    uint32_t w[rsd::kWords];
    memset(w, 0xEE, sizeof(w));
    CHECK(rsd::encode_shader(Words(w, rsd::kWords), arch, s));
    CHECK(w[0] == (0x0300'1000u | s.first_tag) && w[1] == 0);
    CHECK(w[3] == (2u | uint32_t{s.varyings} << 16));
    CHECK(((w[4] >> 16) & 0x1F) == s.work_registers && ((w[4] >> 21) & 0x1F) == 2);
  }
}

static void test_vertex_rsd() {
  rsd::ShaderState s;
  s.stage = rsd::Stage::kVertex;
  s.code = 0x0400'0000;
  s.first_tag = 3;
  s.work_registers = 9;
  s.uniform_count = 4;
  s.uniform_buffers = 1;
  s.samplers = 1;
  s.textures = 1;
  s.attributes = 18;
  s.varyings = 5;
  s.side_effects = true;
  uint32_t w[rsd::kWords];
  memset(w, 0xEE, sizeof(w));
  CHECK(rsd::encode_shader(Words(w, rsd::kWords), 5, s));
  CHECK(w[0] == 0x0400'0003 && w[1] == 0 && w[2] == 0x0001'0001 && w[3] == 0x0005'0012);
  // UBO count 1, side effects bit 13, work registers 9 << 16, uniform count 4 << 21, FP mode 0, depth source 0 (not a fragment shader).
  CHECK(w[4] == (1u | 1u << 13 | 9u << 16 | 4u << 21));
  for (uint32_t i = 5; i < rsd::kWords; ++i) CHECK(w[i] == 0);
  s.stage = rsd::Stage::kCompute;
  s.barrier = true;
  CHECK(rsd::encode_shader(Words(w, rsd::kWords), 4, s));
  CHECK(w[4] == (1u | 1u << 11 | 1u << 13 | 9u << 16 | 4u << 21));

  // Refusals leave the words untouched.
  memset(w, 0xEE, sizeof(w));
  rsd::ShaderState f = s;
  f.stage = rsd::Stage::kFragment;
  CHECK(!rsd::encode_shader(Words(w, rsd::kWords), 5, f));
  CHECK(!rsd::encode_shader(Words(w, rsd::kWords - 1), 5, s));
  CHECK(!rsd::encode_shader(Words(w, rsd::kWords), 6, s));
  rsd::ShaderState bad = s;
  bad.code = 0x0400'0008;
  CHECK(!rsd::encode_shader(Words(w, rsd::kWords), 5, bad));
  bad = s;
  bad.first_tag = 0;
  CHECK(!rsd::encode_shader(Words(w, rsd::kWords), 5, bad));
  bad = s;
  bad.work_registers = 17;
  CHECK(!rsd::encode_shader(Words(w, rsd::kWords), 5, bad));
  bad = s;
  bad.uniform_count = 17;
  CHECK(!rsd::encode_shader(Words(w, rsd::kWords), 5, bad));
  for (uint32_t x : w) CHECK(x == 0xEEEEEEEEu);
}

static void test_fragment_v4() {
  const rsd::ShaderState s = fragment_shader();
  rsd::FragmentState st;
  st.depth_stencil.depth_test = true;
  st.depth_stencil.depth_compare = rsd::Compare::kLess;
  st.depth_stencil.depth_write = true;
  st.target_count = 1;
  st.targets[0] = opaque_target();
  uint32_t w[rsd::kMaxWords];
  memset(w, 0xEE, sizeof(w));
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &s, st));
  CHECK(w[0] == 0x0200'0005 && w[1] == 0 && w[2] == 0x0002'0002 && w[3] == 0x0004'0000);
  // UBO 1, depth source fixed function (2 << 8), force early-z (bit 10), work registers 4, uniform count 1.
  CHECK(w[4] == 0x0024'0601);
  CHECK(w[5] == 0 && w[6] == 0 && w[7] == 0);
  // Sample mask 0xFFFF, shader depth range fixed (20), depth LESS (1 << 24), depth write (27), near and far discard (28, 29).
  CHECK(w[8] == 0x3910'FFFF);
  // Alpha test ALWAYS (7 << 21), colour write enable (20); stencil off, dithering on, linear.
  CHECK(w[9] == 0x00F0'0000);
  // Stencil always passes: compare ALWAYS (7 << 16), mask 0xFF.
  CHECK(w[10] == 0x0007'FF00 && w[11] == 0x0007'FF00);
  CHECK(w[12] == 0 && w[13] == 0 && w[14] == kOpaqueEquation && w[15] == 0);
  CHECK(w[16] == 0xEEEEEEEEu);   // v4: nothing after the RSD

  // Alpha blending, sRGB, no dithering: load destination (21), sRGB (24), dither disable (25); the equation and its constant.
  blend::TargetState alpha;
  alpha.enable = true;
  alpha.rgb = {blend::Op::kAdd, blend::Factor::kSrcAlpha, blend::Factor::kOneMinusSrcAlpha};
  alpha.alpha = alpha.rgb;
  rsd::Target t;
  t.present = true;
  t.blend = blend::translate_target(alpha, blend::TargetFormat{});
  t.srgb = true;
  t.dither = false;
  CHECK(!t.blend.needs_shader && t.blend.reads_destination);
  st.targets[0] = t;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &s, st));
  CHECK(w[8] == (0x3910'FFFFu | 1u << 21) && w[9] == (0x00F0'0000u | 1u << 24 | 1u << 25) && w[14] == t.blend.equation);
  // A constant blend: word 15 holds the float.
  blend::TargetState constant;
  constant.enable = true;
  constant.rgb = {blend::Op::kAdd, blend::Factor::kConstantAlpha, blend::Factor::kOneMinusConstantAlpha};
  constant.alpha = constant.rgb;
  constant.constant[3] = float_bits(0.25f);
  st.targets[0].blend = blend::translate_target(constant, blend::TargetFormat{});
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &s, st));
  CHECK(w[15] == float_bits(0.25f));
  // A write mask of 0: write enable 0.
  blend::TargetState masked;
  masked.write_mask = 0;
  st.targets[0] = opaque_target();
  st.targets[0].blend = blend::translate_target(masked, blend::TargetFormat{});
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &s, st));
  CHECK((w[9] & 1u << 20) == 0 && w[14] >> 28 == 0);

  // A blend shader: its address (with its tag) in words 14-15, blend shader (22), load destination (21), work registers raised to 8.
  rsd::Target shader_target;
  shader_target.present = true;
  blend::TargetState logic;
  logic.logic_op = true;
  shader_target.blend = blend::translate_target(logic, blend::TargetFormat{});
  CHECK(shader_target.blend.needs_shader);
  shader_target.blend_shader = 0x0001'2340'0006ull;
  shader_target.blend_shader_discards = true;
  st.targets[0] = shader_target;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &s, st));
  CHECK(w[14] == 0x2340'0006u && w[15] == 0x0001);
  CHECK((w[8] & (7u << 21)) == (7u << 21));   // load destination, blend shader, blend shader discard
  CHECK(((w[4] >> 16) & 0x1F) == 8);
  rsd::ShaderState wide = s;
  wide.work_registers = 12;   // already above 8: kept
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &wide, st));
  CHECK(((w[4] >> 16) & 0x1F) == 12);

  // No colour target: write enable 0, the opaque equation (the field is not nullable).
  st.target_count = 0;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &s, st));
  CHECK(w[9] == 0x00E0'0000 && w[14] == kOpaqueEquation && w[15] == 0 && (w[8] & (7u << 21)) == 0);

  // Refusals: the output is untouched.
  uint32_t before[rsd::kMaxWords];
  memcpy(before, w, sizeof(w));
  rsd::FragmentState bad = st;
  bad.target_count = 2;   // v4 has one target
  bad.targets[0] = opaque_target();
  bad.targets[1] = opaque_target();
  CHECK(!rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &s, bad));
  bad = st;
  bad.target_count = 1;
  bad.targets[0] = shader_target;
  bad.targets[0].blend_shader = 0;   // needs a shader, has none
  CHECK(!rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &s, bad));
  bad.targets[0].blend_shader = 0x0001'2340'0000ull;   // no tag
  CHECK(!rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &s, bad));
  bad = st;
  bad.multisample.samples = 3;
  CHECK(!rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &s, bad));
  bad.multisample.samples = 32;
  CHECK(!rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &s, bad));
  bad.multisample.samples = 0;
  CHECK(!rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &s, bad));
  rsd::ShaderState vertex = s;
  vertex.stage = rsd::Stage::kVertex;
  CHECK(!rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &vertex, st));
  rsd::ShaderState untagged = s;
  untagged.first_tag = 0;
  CHECK(!rsd::encode_fragment(Words(w, rsd::kMaxWords), 4, &untagged, st));
  CHECK(!rsd::encode_fragment(Words(w, rsd::kWords - 1), 4, &s, st));
  CHECK(!rsd::encode_fragment(Words(w, rsd::kMaxWords), 3, &s, st));
  CHECK(memcmp(before, w, sizeof(w)) == 0);
}

static void test_fragment_rules() {
  uint32_t w[rsd::kMaxWords];
  rsd::FragmentState st;
  st.target_count = 1;
  st.targets[0] = opaque_target();

  // A discarding shader without a depth/stencil test or an occlusion query: "reads tile buffer" (14), not "contains discard" (12); no early-z.
  rsd::ShaderState d = fragment_shader();
  d.discards = true;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &d, st));
  CHECK((w[4] & (1u << 14)) != 0 && (w[4] & (1u << 12)) == 0 && (w[4] & (1u << 10)) == 0);
  // With a depth test: contains discard.
  st.depth_stencil.depth_test = true;
  st.depth_stencil.depth_compare = rsd::Compare::kLessEqual;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &d, st));
  CHECK((w[4] & (1u << 14)) == 0 && (w[4] & (1u << 12)) != 0 && (w[4] & (1u << 10)) == 0);
  CHECK(((w[8] >> 24) & 7) == 3 && (w[8] & (1u << 27)) == 0);   // LEQUAL, no depth write
  // A depth test that always passes does not count; an occlusion query does.
  st.depth_stencil.depth_compare = rsd::Compare::kAlways;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &d, st));
  CHECK((w[4] & (1u << 14)) != 0 && (w[4] & (1u << 12)) == 0);
  st.occlusion_query = true;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &d, st));
  CHECK((w[4] & (1u << 14)) == 0 && (w[4] & (1u << 12)) != 0);
  st.occlusion_query = false;
  st.depth_stencil.depth_test = false;
  // A depth write in a disabled depth test is not written.
  st.depth_stencil.depth_write = true;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &d, st));
  CHECK((w[8] & (1u << 27)) == 0 && ((w[8] >> 24) & 7) == 7);
  st.depth_stencil.depth_write = false;

  // A shader writing depth: depth source shader (3 << 8), no early-z; stencil from shader (28).
  rsd::ShaderState z = fragment_shader();
  z.writes_depth = true;
  z.writes_stencil = true;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &z, st));
  CHECK(((w[4] >> 8) & 3) == 3 && (w[4] & (1u << 10)) == 0 && (w[4] & (1u << 28)) != 0);
  // Early fragment tests asked for by the program force early-z anyway.
  z.early_fragment_tests = true;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &z, st));
  CHECK((w[4] & (1u << 10)) != 0);
  // Side effects, alpha-to-coverage and the alpha test each turn early-z off.
  rsd::ShaderState fx = fragment_shader();
  fx.side_effects = true;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &fx, st));
  CHECK((w[4] & (1u << 10)) == 0 && (w[4] & (1u << 13)) != 0);
  const rsd::ShaderState plain = fragment_shader();
  st.multisample.alpha_to_coverage = true;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &plain, st));
  CHECK((w[4] & (1u << 10)) == 0 && (w[9] & (1u << 17)) != 0);
  st.multisample.alpha_to_coverage = false;
  st.alpha_test.enable = true;
  st.alpha_test.compare = rsd::Compare::kGreater;
  st.alpha_test.reference = float_bits(0.5f);
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &plain, st));
  CHECK((w[4] & (1u << 10)) == 0 && ((w[9] >> 21) & 7) == 4 && w[12] == 0x3F00'0000);
  st.alpha_test.compare = rsd::Compare::kAlways;   // enabled but always: early-z stays
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &plain, st));
  CHECK((w[4] & (1u << 10)) != 0 && ((w[9] >> 21) & 7) == 7);
  st.alpha_test.enable = false;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &plain, st));
  CHECK(w[12] == 0);

  // Multisampling: the mask, multisample enable (16), per-sample shading (18). Single-sampled: mask 0xFFFF whatever the state says.
  st.multisample.samples = 4;
  st.multisample.sample_mask = 0x5;
  st.multisample.per_sample = true;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &plain, st));
  CHECK((w[8] & 0xFFFF) == 0x5 && (w[8] & (1u << 16)) != 0 && (w[8] & (1u << 18)) != 0);
  st.multisample.samples = 1;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &plain, st));
  CHECK((w[8] & 0xFFFF) == 0xFFFF && (w[8] & (1u << 16)) == 0 && (w[8] & (1u << 18)) == 0);
  st.multisample = rsd::Multisample{};

  // Two-sided stencil: masks in word 9 (front [7:0], back [15:8], enable 16), each face in its word.
  st.depth_stencil.stencil_test = true;
  st.depth_stencil.front = {rsd::Compare::kEqual, rsd::StencilOp::kZero, rsd::StencilOp::kIncrementWrap, rsd::StencilOp::kReplace, 0x42, 0x0F, 0xF0};
  st.depth_stencil.back = {rsd::Compare::kNotEqual, rsd::StencilOp::kInvert, rsd::StencilOp::kDecrementClamp, rsd::StencilOp::kIncrementClamp, 0x07,
                           0xFF, 0x3C};
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &plain, st));
  CHECK((w[9] & 0x1FFFF) == (0xF0u | 0x3Cu << 8 | 1u << 16));
  // Front: ref 0x42, mask 0x0F, EQUAL (2), fail ZERO (2), depth fail INCR_WRAP (4), pass REPLACE (1).
  CHECK(w[10] == (0x42u | 0x0Fu << 8 | 2u << 16 | 2u << 19 | 4u << 22 | 1u << 25));
  // Back: ref 7, mask 0xFF, NOTEQUAL (5), fail INVERT (3), depth fail DECR_SAT (7), pass INCR_SAT (6).
  CHECK(w[11] == (0x07u | 0xFFu << 8 | 5u << 16 | 3u << 19 | 7u << 22 | 6u << 25));
  // A stencil test also keeps a discarding shader on "contains discard".
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &d, st));
  CHECK((w[4] & (1u << 12)) != 0 && (w[4] & (1u << 14)) == 0);
  st.depth_stencil.stencil_test = false;

  // Depth bias: units, factor, clamp words and the front/back enables (28, 29); clipping off clears the near/far discards.
  st.depth_stencil.depth_bias_front = true;
  st.depth_stencil.depth_bias_back = true;
  st.depth_stencil.depth_bias_units = float_bits(2.0f);
  st.depth_stencil.depth_bias_factor = float_bits(1.5f);
  st.depth_stencil.depth_bias_clamp = float_bits(0.125f);
  st.depth_stencil.depth_clip_near = false;
  st.depth_stencil.depth_clip_far = false;
  st.force_seamless_cubemaps = true;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &plain, st));
  CHECK(w[5] == float_bits(2.0f) && w[6] == float_bits(1.5f) && w[7] == float_bits(0.125f));
  CHECK((w[9] & (3u << 28)) == (3u << 28) && (w[9] & (1u << 26)) != 0 && (w[8] & (3u << 28)) == 0);
}

static void test_fragment_v5() {
  const rsd::ShaderState s = fragment_shader();
  rsd::FragmentState st;
  st.target_count = 4;
  // Target 0: alpha blending with a constant-free equation, dithered, sRGB.
  blend::TargetState alpha;
  alpha.enable = true;
  alpha.rgb = {blend::Op::kAdd, blend::Factor::kSrcAlpha, blend::Factor::kOneMinusSrcAlpha};
  alpha.alpha = {blend::Op::kAdd, blend::Factor::kOne, blend::Factor::kZero};
  st.targets[0].present = true;
  st.targets[0].blend = blend::translate_target(alpha, blend::TargetFormat{});
  st.targets[0].srgb = true;
  // Target 1: not bound. Target 2: a blend shader. Target 3: opaque, not dithered, write mask 0 (disabled).
  st.targets[2].present = true;
  blend::TargetState logic;
  logic.logic_op = true;
  st.targets[2].blend = blend::translate_target(logic, blend::TargetFormat{});
  st.targets[2].blend_shader = 0x0000'0005'0000'0104ull;
  st.targets[3] = opaque_target();
  blend::TargetState masked;
  masked.write_mask = 0;
  st.targets[3].blend = blend::translate_target(masked, blend::TargetFormat{});
  st.targets[3].dither = false;
  st.multisample.alpha_to_one = true;

  uint32_t w[rsd::kMaxWords];
  memset(w, 0xEE, sizeof(w));
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &s, st));
  // v5 has no load destination / blend shader bits in word 8 and no write enable, sRGB, dither or alpha-to-one in word 9.
  CHECK(w[8] == 0x3710'FFFF);   // mask, shader depth range fixed, depth ALWAYS (7 << 24) with no test, near and far discard
  CHECK(w[9] == 0x00E0'0000);
  // The legacy blend shader word: the last blend shader of the pass.
  CHECK(w[14] == 0x0000'0104 && w[15] == 0x0000'0005);
  CHECK(((w[4] >> 16) & 0x1F) == 8);   // raised for the blend shader
  // Blend 0: load destination (0), alpha-to-one (8), enable (9), sRGB (10); the equation in word 2, no constant.
  CHECK(w[16] == (1u | 1u << 8 | 1u << 9 | 1u << 10) && w[17] == 0 && w[18] == st.targets[0].blend.equation && w[19] == 0);
  // Blend 1: not bound: everything 0 (enable 0).
  CHECK(w[20] == 0 && w[21] == 0 && w[22] == 0 && w[23] == 0);
  // Blend 2: load destination, blend shader (1), alpha-to-one, enable; the shader address in words 2-3.
  CHECK(w[24] == (1u | 1u << 1 | 1u << 8 | 1u << 9) && w[26] == 0x0000'0104 && w[27] == 0x0000'0005);
  // Blend 3: nothing written: enable 0.
  CHECK(w[28] == 0 && w[30] == 0 && w[31] == 0);
  CHECK(w[32] == 0xEEEEEEEEu);   // four targets: 16 + 16 words

  // A target that is not dithered rounds to the framebuffer precision (11); a constant goes to word 3.
  blend::TargetState constant;
  constant.enable = true;
  constant.rgb = {blend::Op::kAdd, blend::Factor::kConstantColor, blend::Factor::kOneMinusConstantColor};
  constant.alpha = {blend::Op::kAdd, blend::Factor::kOne, blend::Factor::kZero};
  constant.constant[0] = constant.constant[1] = constant.constant[2] = float_bits(0.75f);
  rsd::FragmentState one;
  one.target_count = 1;
  one.targets[0].present = true;
  one.targets[0].blend = blend::translate_target(constant, blend::TargetFormat{});
  one.targets[0].dither = false;
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &s, one));
  CHECK(w[16] == (1u | 1u << 9 | 1u << 11) && w[19] == float_bits(0.75f) && w[14] == 0 && w[15] == 0);
  CHECK(((w[4] >> 16) & 0x1F) == 4);   // no blend shader: kept

  // No target: one disabled Blend.
  rsd::FragmentState none;
  memset(w, 0xEE, sizeof(w));
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &s, none));
  CHECK(w[16] == 0 && w[17] == 0 && w[18] == 0 && w[19] == 0 && w[20] == 0xEEEEEEEEu);

  // Eight targets fit; nine do not; a view one Blend short is refused.
  rsd::FragmentState eight;
  eight.target_count = 8;
  for (rsd::Target& t : eight.targets) t = opaque_target();
  CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &s, eight));
  for (uint32_t i = 0; i < 8; ++i) CHECK(w[16 + 4 * i] == 1u << 9 && w[18 + 4 * i] == kOpaqueEquation);
  uint32_t before[rsd::kMaxWords];
  memcpy(before, w, sizeof(w));
  rsd::FragmentState nine = eight;
  nine.target_count = 9;
  CHECK(!rsd::encode_fragment(Words(w, rsd::kMaxWords), 5, &s, nine));
  CHECK(!rsd::encode_fragment(Words(w, rsd::kMaxWords - 1), 5, &s, eight));
  CHECK(memcmp(before, w, sizeof(w)) == 0);
}

static void test_no_fragment_shader() {
  rsd::FragmentState st;
  st.depth_stencil.depth_test = true;
  st.depth_stencil.depth_compare = rsd::Compare::kGreaterEqual;
  st.depth_stencil.depth_write = true;
  uint32_t w[rsd::kMaxWords];
  const uint8_t archs[] = {4, 5};
  for (uint8_t arch : archs) {
    memset(w, 0xEE, sizeof(w));
    CHECK(rsd::encode_fragment(Words(w, rsd::kMaxWords), arch, nullptr, st));
    CHECK(w[0] == 0x1 && w[1] == 0 && w[2] == 0 && w[3] == 0);
    // Depth source fixed function, force early-z, one work register, nothing else.
    CHECK(w[4] == (2u << 8 | 1u << 10 | 1u << 16));
    CHECK(((w[8] >> 24) & 7) == 6 && (w[8] & (1u << 27)) != 0);
  }
}

int main() {
  test_tables();
  test_metadata();
  test_compiled();
  test_vertex_rsd();
  test_fragment_v4();
  test_fragment_rules();
  test_fragment_v5();
  test_no_fragment_shader();
  if (g_failed != 0) {
    printf("MaliMidgardRendererStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardRendererStateTest: all passed (%d checks)\n", g_checks);
  return 0;
}
