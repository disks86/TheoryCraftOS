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

// Host test of the A4xx shader compilation (AdrenoA4xxShader; docs/Hardware/Qualcomm/AdrenoA4xx.md 11 "Shaders and program state", 16):
// the ir3 parameters of every part (A418 through the A420 row), the A4xx rules on the result (whole 16-instruction units, constlen in 4-vec4
// units within the stage's area, footprints), pixel LOD, the A420 ASTC sRGB rewrite instruction by instruction and through the compiler
// (applied on A420 only, slots shared per texture, aliasing destinations, saturation), its limits, the refusals, and allocation failure at
// every point.
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using gcn::TgsiFile;
using gcn::TgsiOp;
using gcn::TgsiShader;
using gpu::ShaderBackendStage;
using gpu::ShaderError;
namespace ir3 = hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena{64ull << 20};

const ChipInfo& part(Part p) {
  for (const ChipInfo& c : chip_catalog())
    if (c.part == p) return c;
  return chip_catalog()[0];
}

gpu::ShaderSource source(const char* text) {
  gpu::ShaderSource s;
  s.stage = strncmp(text, "FRAG", 4) == 0 ? ShaderBackendStage::Fragment : ShaderBackendStage::Vertex;
  s.text = StringView(text);
  return s;
}

const char* kVs =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..5]\nDCL TEMP[0..1]\n"
    "0: MUL TEMP[0], IN[0], CONST[5]\n1: ADD OUT[0], TEMP[0], CONST[0]\n2: MOV OUT[1], IN[1]\n3: END\n";
const char* kFsTex =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0]\n"
    "0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MOV OUT[0], TEMP[0]\n2: END\n";
const char* kFsLod =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
    "0: TXL OUT[0], IN[0], SAMP[0], 2D\n1: END\n";
const char* kFsPlain = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";

bool parse(const char* text, TgsiShader& out) {
  const char* message = "";
  uint32_t line = 0;
  return gcn::parse_tgsi(g_arena, StringView(text), &out, &message, &line);
}

void test_chips() {
  for (const ChipInfo& c : chip_catalog()) {
    const Optional<ir3::ChipInfo> info = shader_chip(c);
    CHECK(info.has_value());
    if (!info.has_value()) continue;
    CHECK(info.value().generation == ir3::Generation::A4xx);
    CHECK(info.value().instruction_align == 16);
    CHECK(info.value().const_upload_unit == 4);
    CHECK(info.value().private_unit_bytes == 512);
  }
  // A418 takes the A420 row.
  CHECK(shader_chip(part(Part::A418)).value().gpu_id == 420);
  CHECK(shader_chip(part(Part::A430)).value().gpu_id == 430);
  CHECK(shader_chip(part(Part::A405)).value().gpu_id == 405);
  // A chip id the ir3 table does not know.
  ChipInfo unknown = part(Part::A420);
  unknown.chip_id = 0x04090000;
  CHECK(!shader_chip(unknown).has_value());
  AdrenoA4xxShader s(g_arena);
  CHECK(compile_shader(g_arena, unknown, source(kVs), {}, s) == ShaderError::Unsupported);
  CHECK(constant_area_vec4(Stage::Vertex) == 264);
  CHECK(constant_area_vec4(Stage::Fragment) == 248);
  CHECK(constant_area_vec4(Stage::Compute) == 0);
  CHECK(kVsConstantUnits + kFsConstantUnits == 128);
}

void test_vertex() {
  for (const ChipInfo& c : chip_catalog()) {
    AdrenoA4xxShader s(g_arena);
    CHECK(compile_shader(g_arena, c, source(kVs), {}, s) == ShaderError::None);
    const gpu::ShaderMetadata& md = s.binary.metadata;
    CHECK(s.stage == Stage::Vertex);
    CHECK(s.units >= 1);
    CHECK(s.binary.code.size() == s.units * 128ull);
    CHECK(md.code_bytes == s.units * 128);
    CHECK(s.units >= md.target[ir3::kTargetInstrlen]);
    // CONST[5] is read: six vec4, eight after rounding to the 4-vec4 unit.
    CHECK(s.constlen == 8);
    CHECK(s.constlen % 4 == 0);
    CHECK(s.full_footprint == md.target[ir3::kTargetFullFootprint]);
    CHECK(s.half_footprint == md.target[ir3::kTargetHalfFootprint]);
    CHECK(s.full_footprint >= 1 && s.full_footprint <= 63);
    CHECK(!s.four_quads);
    CHECK(!s.pixel_lod);
    CHECK(s.texture_slots == 0);
    CHECK(s.extra_count == 0);
    CHECK(s.chip.generation == ir3::Generation::A4xx);
    // The object is whole units holding the instructions and at least four nops after them.
    CHECK(md.target[ir3::kTargetInstructions] + 4 <= s.units * 16);
    CHECK(md.target[ir3::kTargetInstructions] + 4 > (s.units - 1) * 16);
  }
}

void test_fragment() {
  const ChipInfo& a430 = part(Part::A430);
  {
    AdrenoA4xxShader s(g_arena);
    CHECK(compile_shader(g_arena, a430, source(kFsTex), {}, s) == ShaderError::None);
    CHECK(s.stage == Stage::Fragment);
    CHECK(s.pixel_lod);
    CHECK(s.texture_slots == 1);
    CHECK(s.binary.metadata.inputs[0].location == 8);   // 8 + 4 x input
    CHECK(s.constlen == 0);
  }
  {
    AdrenoA4xxShader s(g_arena);
    CHECK(compile_shader(g_arena, a430, source(kFsLod), {}, s) == ShaderError::None);
    CHECK(!s.pixel_lod);   // an explicit LOD
    CHECK(s.texture_slots == 1);
  }
  {
    AdrenoA4xxShader s(g_arena);
    CHECK(compile_shader(g_arena, a430, source(kFsPlain), {}, s) == ShaderError::None);
    CHECK(!s.pixel_lod);
    CHECK(s.texture_slots == 0);
  }
  // A texture in a vertex shader is sampled with an explicit LOD and never needs pixel LOD.
  {
    const char* vs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n";
    AdrenoA4xxShader s(g_arena);
    CHECK(compile_shader(g_arena, a430, source(vs), {}, s) == ShaderError::None);
    CHECK(!s.pixel_lod);
  }
}

void test_refusals() {
  const ChipInfo& a420 = part(Part::A420);
  AdrenoA4xxShader s(g_arena);
  gpu::ShaderSource cs = source(kVs);
  cs.stage = ShaderBackendStage::Compute;
  CHECK(compile_shader(g_arena, a420, cs, {}, s) == ShaderError::BadArgument);
  CHECK(s.binary.message[0] != 0);
  gpu::ShaderSource wrong = source(kVs);
  wrong.stage = ShaderBackendStage::Fragment;
  CHECK(compile_shader(g_arena, a420, wrong, {}, s) == ShaderError::BadArgument);
  CHECK(compile_shader(g_arena, a420, source("VERT\nNOPE\n"), {}, s) == ShaderError::Parse);
  gpu::ShaderSource empty;
  CHECK(compile_shader(g_arena, a420, empty, {}, s) == ShaderError::BadArgument);
  // The code limit is passed through.
  ShaderCompileOptions small;
  small.max_code_bytes = 64;
  CHECK(compile_shader(g_arena, a420, source(kVs), small, s) == ShaderError::TooLarge);
  // Array textures are refused by ir3 (the A4xx 0.5 layer offset needs them first).
  const char* array = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D_ARRAY, FLOAT\n"
                      "0: TEX OUT[0], IN[0], SAMP[0], 2D_ARRAY\n1: END\n";
  CHECK(compile_shader(g_arena, a420, source(array), {}, s) == ShaderError::Unsupported);
}

// --- The ASTC sRGB rewrite (section 16, A420) ---

void test_rewrite() {
  // TEX writing RGBA from an ASTC sRGB texture, with the destination aliasing the coordinates and saturation.
  const char* text =
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SAMP[1]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], 3D, FLOAT\n"
      "DCL TEMP[0..2]\n0: MOV TEMP[0], IN[0]\n1: TEX_SAT TEMP[0], TEMP[0], SAMP[1], 3D\n2: TEX TEMP[1].xy, IN[0], SAMP[1], 3D\n"
      "3: TXB TEMP[2].w, IN[0], SAMP[1], 3D\n4: TEX TEMP[2].xyz, IN[0], SAMP[0], 2D\n5: ADD OUT[0], TEMP[0], TEMP[2]\n6: END\n";
  TgsiShader program(g_arena);
  CHECK(parse(text, program));
  TgsiShader out(g_arena);
  uint8_t extra[TgsiShader::kMaxSamplers] = {};
  uint8_t count = 0;
  const char* message = "";
  CHECK(rewrite_astc_srgb(program, 1u << 1, out, extra, &count, &message) == ShaderError::None);
  CHECK(count == 1);
  CHECK(extra[0] == 1);
  CHECK(out.samplers == 3);
  CHECK(out.sampler_target[2] == TgsiShader::kTarget3D);
  CHECK(out.temps == 4);
  CHECK(out.fragment);
  CHECK(out.inputs == program.inputs && out.outputs == program.outputs);
  // 0: MOV; 1 becomes three (alpha, RGB, move); 2 (no alpha) stays; 3 (alpha only) becomes two; 4 (another sampler) stays; ADD; END.
  CHECK(out.instructions.count() == program.instructions.count() + 3);
  const auto& in = out.instructions;
  CHECK(in[0].op == TgsiOp::Mov);
  CHECK(in[1].op == TgsiOp::Tex && in[1].sampler == 2 && in[1].dst.file == TgsiFile::Temp && in[1].dst.index == 3 && in[1].dst.mask == 8 &&
        !in[1].dst.saturate);
  CHECK(in[1].src[0].file == TgsiFile::Temp && in[1].src[0].index == 0);   // still the coordinates
  CHECK(in[2].op == TgsiOp::Tex && in[2].sampler == 1 && in[2].dst.index == 0 && in[2].dst.mask == 7 && in[2].dst.saturate);
  CHECK(in[3].op == TgsiOp::Mov && in[3].dst.file == TgsiFile::Temp && in[3].dst.index == 0 && in[3].dst.mask == 8 && in[3].dst.saturate);
  CHECK(in[3].src[0].file == TgsiFile::Temp && in[3].src[0].index == 3);
  for (uint32_t c = 0; c < 4; ++c) CHECK(in[3].src[0].swizzle[c] == 3);
  CHECK(in[4].op == TgsiOp::Tex && in[4].sampler == 1 && in[4].dst.mask == 3);
  // TXB of alpha alone: the extra-slot sample and the move, no RGB sample; the slot is shared.
  CHECK(in[5].op == TgsiOp::Txb && in[5].sampler == 2 && in[5].dst.index == 3 && in[5].src_count == program.instructions[3].src_count);
  CHECK(in[6].op == TgsiOp::Mov && in[6].dst.index == 2 && in[6].dst.mask == 8);
  CHECK(in[7].op == TgsiOp::Tex && in[7].sampler == 0);
  CHECK(in[8].op == TgsiOp::Add);
  CHECK(in[9].op == TgsiOp::End);

  // Two ASTC textures, but SAMP[0] is sampled without alpha: one slot, nothing else changes.
  TgsiShader two(g_arena);
  CHECK(rewrite_astc_srgb(program, 3, two, extra, &count, &message) == ShaderError::None);
  CHECK(count == 1 && extra[0] == 1);
  CHECK(two.samplers == 3);
  CHECK(two.instructions.count() == out.instructions.count());
  // Both sampled with alpha: two slots in order of first use.
  const char* both = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SAMP[1]\nDCL SVIEW[0], 2D, FLOAT\n"
                     "DCL SVIEW[1], 3D, FLOAT\nDCL TEMP[0..1]\n0: TEX TEMP[0], IN[0], SAMP[1], 3D\n1: TEX TEMP[1], IN[0], SAMP[0], 2D\n"
                     "2: ADD OUT[0], TEMP[0], TEMP[1]\n3: END\n";
  TgsiShader both_program(g_arena);
  CHECK(parse(both, both_program));
  TgsiShader both_out(g_arena);
  CHECK(rewrite_astc_srgb(both_program, 3, both_out, extra, &count, &message) == ShaderError::None);
  CHECK(count == 2 && extra[0] == 1 && extra[1] == 0);
  CHECK(both_out.samplers == 4 && both_out.temps == 3);
  CHECK(both_out.sampler_target[2] == TgsiShader::kTarget3D && both_out.sampler_target[3] == TgsiShader::kTarget2D);
  CHECK(both_out.instructions.count() == both_program.instructions.count() + 4);
  CHECK(both_out.instructions[0].sampler == 2 && both_out.instructions[3].sampler == 3);

  // No ASTC sampler: a copy.
  TgsiShader none(g_arena);
  CHECK(rewrite_astc_srgb(program, 0, none, extra, &count, &message) == ShaderError::None);
  CHECK(count == 0 && none.samplers == 2 && none.temps == 3 && none.instructions.count() == program.instructions.count());
}

void test_rewrite_limits() {
  // All 16 slots declared: no room for an extra one.
  char text[2048];
  int n = snprintf(text, sizeof(text), "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n");
  for (int i = 0; i < 16; ++i) n += snprintf(text + n, sizeof(text) - n, "DCL SAMP[%d]\nDCL SVIEW[%d], 2D, FLOAT\n", i, i);
  snprintf(text + n, sizeof(text) - n, "0: TEX OUT[0], IN[0], SAMP[15], 2D\n1: END\n");
  TgsiShader program(g_arena);
  CHECK(parse(text, program));
  TgsiShader out(g_arena);
  uint8_t extra[TgsiShader::kMaxSamplers] = {};
  uint8_t count = 0;
  const char* message = "";
  CHECK(rewrite_astc_srgb(program, 1u << 15, out, extra, &count, &message) == ShaderError::Unsupported);
  CHECK(message[0] != 0);
  // Through the compiler on A420: Unsupported, nothing extra reported.
  AdrenoA4xxShader s(g_arena);
  ShaderCompileOptions o;
  o.astc_srgb_samplers = 1u << 15;
  CHECK(compile_shader(g_arena, part(Part::A420), source(text), o, s) == ShaderError::Unsupported);
  CHECK(s.extra_count == 0);
  // On A430 the workaround does not apply and the program compiles.
  CHECK(compile_shader(g_arena, part(Part::A430), source(text), o, s) == ShaderError::None);
  CHECK(s.extra_count == 0 && s.texture_slots == 16);

  // Every temporary declared: no room for the alpha.
  const char* temps = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nDCL TEMP[0..127]\n"
                      "0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n";
  TgsiShader full(g_arena);
  CHECK(parse(temps, full));
  TgsiShader out2(g_arena);
  CHECK(rewrite_astc_srgb(full, 1, out2, extra, &count, &message) == ShaderError::Unsupported);
}

void test_astc_compile() {
  ShaderCompileOptions o;
  o.astc_srgb_samplers = 1;
  AdrenoA4xxShader plain(g_arena), a420(g_arena), a430(g_arena);
  CHECK(compile_shader(g_arena, part(Part::A420), source(kFsTex), {}, plain) == ShaderError::None);
  CHECK(compile_shader(g_arena, part(Part::A420), source(kFsTex), o, a420) == ShaderError::None);
  CHECK(compile_shader(g_arena, part(Part::A430), source(kFsTex), o, a430) == ShaderError::None);
  CHECK(a420.extra_count == 1 && a420.extra_source[0] == 0);
  CHECK(a420.texture_slots == 2);
  CHECK((a420.binary.metadata.samplers_used & 3) == 3);
  // The extra sample is real code: more instructions than without the workaround.
  CHECK(a420.binary.metadata.target[ir3::kTargetInstructions] > plain.binary.metadata.target[ir3::kTargetInstructions]);
  CHECK(a430.extra_count == 0 && a430.texture_slots == 1);
  CHECK(a430.binary.code.size() == plain.binary.code.size());
  // A sampler the shader does not sample: nothing changes.
  o.astc_srgb_samplers = 2;
  AdrenoA4xxShader other(g_arena);
  CHECK(compile_shader(g_arena, part(Part::A420), source(kFsTex), o, other) == ShaderError::None);
  CHECK(other.extra_count == 0 && other.texture_slots == 1);
}

void test_allocation_failure() {
  // The program parsed beforehand, so that every allocation counted is the rewrite's or the compiler's.
  TgsiShader program(g_arena);
  CHECK(parse(kFsTex, program));
  gpu::ShaderSource src = source(kFsTex);
  src.parsed = &program;
  ShaderCompileOptions o;
  o.astc_srgb_samplers = 1;
  bool succeeded = false;
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 4000 && !succeeded; ++n) {
    drivertest::DmaArena arena{8ull << 20};
    AdrenoA4xxShader s(arena);
    arena.fail_after(n);
    const ShaderError e = compile_shader(arena, part(Part::A420), src, o, s);
    arena.clear_failures();
    if (e == ShaderError::None) {
      succeeded = true;
      CHECK(s.extra_count == 1);
    } else {
      ++failures;
      CHECK(e == ShaderError::OutOfMemory);
      CHECK(s.extra_count == 0);
    }
  }
  CHECK(succeeded);
  CHECK(failures > 3);
}

}  // namespace

int main() {
  test_chips();
  test_vertex();
  test_fragment();
  test_refusals();
  test_rewrite();
  test_rewrite_limits();
  test_astc_compile();
  test_allocation_failure();
  if (g_failed) {
    printf("AdrenoA4xxShaderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxShaderTest: all passed\n");
  return 0;
}
