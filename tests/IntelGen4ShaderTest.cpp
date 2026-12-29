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

// The shader glue of the Intel Gen4 unit (IntelGen4Shaders): TGSI compiled by the EU unit's back end for 965G, G45 and Ironlake, the
// VS_STATE and WM_STATE fields taken from the metadata, and the link of a vertex kernel's VUE to a pixel kernel's setup inputs, whose
// setup kernel is then built.
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Shaders.hpp"

using namespace hardware::intel_gen4;
namespace e = hardware::intel_eu;
namespace st = hardware::intel_eu::shader_target;
namespace gpu = hardware::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr Group kGroups[] = {Group::I965G, Group::G45, Group::Ironlake};

const char* kVertex =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\n"
    "DCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], COLOR[0]\nDCL OUT[3], GENERIC[2]\n"
    "DCL CONST[0..3]\nDCL TEMP[0]\n"
    "MUL TEMP[0], IN[0].xxxx, CONST[0]\nMAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\nMAD TEMP[0], IN[0].zzzz, CONST[2], TEMP[0]\n"
    "ADD OUT[0], TEMP[0], CONST[3]\nMOV OUT[1], IN[1]\nMOV OUT[2], IN[2]\nMOV OUT[3], IN[1].yxwz\nEND\n";

const char* kFragment =
    "FRAG\nDCL IN[0], GENERIC[2], PERSPECTIVE\nDCL IN[1], COLOR[0], CONSTANT\nDCL IN[2], GENERIC[5], PERSPECTIVE\nDCL IN[3], POSITION\n"
    "DCL OUT[0], COLOR[0]\nDCL TEMP[0]\n"
    "ADD TEMP[0], IN[0], IN[1]\nMAD OUT[0], IN[2], IN[3].wwww, TEMP[0]\nEND\n";

const char* kKill =
    "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[0]\nDCL OUT[1], POSITION\nDCL SAMP[0..1]\nDCL SVIEW[0], 2D, FLOAT\n"
    "DCL SVIEW[1], 2D, FLOAT\nDCL TEMP[0..1]\nTEX TEMP[0], IN[0], SAMP[1], 2D\nKILL_IF TEMP[0].xxxx\nMOV OUT[0], TEMP[0]\n"
    "MOV OUT[1].z, TEMP[0].yyyy\nEND\n";

bool compile(drivertest::DmaArena& arena, Group g, gpu::ShaderBackendStage stage, const char* text, uint8_t simd, gpu::ShaderBinary& out) {
  gpu::ShaderSource src;
  src.stage = stage;
  src.text = StringView(text);
  e::Gen4FragmentState state;
  state.depth_test = true;
  state.depth_write = true;
  const gpu::ShaderError err = compile_gen4_shader(arena, g, src, gen4_shader_config(simd, state), out);
  if (err != gpu::ShaderError::None) printf("  compile: %s (%s, line %u)\n", gpu::shader_error_name(err), out.message, out.line);
  return err == gpu::ShaderError::None;
}

uint32_t location_of(const gpu::ShaderMetadata& m, bool outputs, ::gcn::TgsiSemantic sem, uint8_t index) {
  const uint32_t n = outputs ? m.output_count : m.input_count;
  for (uint32_t i = 0; i < n; ++i) {
    const gpu::ShaderLink& l = outputs ? m.outputs[i] : m.inputs[i];
    if (l.semantic == sem && l.semantic_index == index) return l.location;
  }
  return 0xFFFF;
}

void test_vertex_and_link() {
  using ::gcn::TgsiSemantic;
  for (Group g : kGroups) {
    drivertest::DmaArena arena;
    gpu::ShaderBinary vs(arena), fs(arena);
    CHECK(compile(arena, g, gpu::ShaderBackendStage::Vertex, kVertex, 0, vs));
    CHECK(compile(arena, g, gpu::ShaderBackendStage::Fragment, kFragment, 8, fs));
    VsStateDesc vd;
    vd.kernel.start = 0x1000;
    CHECK(apply_vertex_kernel(g, vs.metadata, vd));
    CHECK(vd.kernel.start == 0x1000);
    CHECK(vd.kernel.grf_registers == vs.metadata.target[st::kRegistersUsed] && vd.kernel.grf_registers <= 128);
    CHECK(vd.dispatch_grf == vs.metadata.target[st::kConstantStart]);
    CHECK(vd.vertex_read_length == (vs.metadata.target[st::kVertexElements] + 1) / 2 && vd.vertex_read_length == 2);
    CHECK(vd.constant_read_length == vs.metadata.target[st::kConstantRegisters] && vd.constant_read_length >= 1);
    CHECK(vd.kernel.scratch_bytes == 0);
    // The VS of another group, or a pixel kernel, is refused.
    CHECK(!apply_vertex_kernel(g == Group::G45 ? Group::Ironlake : Group::G45, vs.metadata, vd));
    CHECK(!apply_vertex_kernel(g, fs.metadata, vd));

    WmStateDesc wd;
    CHECK(apply_pixel_kernel(g, fs.metadata, 0, wd));
    CHECK(wd.kernels.has_simd8 && !wd.kernels.has_simd16 && wd.kernels.grf8 == fs.metadata.target[st::kRegistersUsed]);
    CHECK(wd.kernels.dispatch_grf == fs.metadata.target[st::kConstantStart]);
    CHECK(wd.writes_color && !wd.discards && !wd.writes_depth_computed);
    CHECK(wd.binding_table_entries == 1 && wd.sampler_count == 0);
    CHECK(!apply_pixel_kernel(g, fs.metadata, 32, wd));
    CHECK(!apply_pixel_kernel(g, vs.metadata, 0, wd));

    SfKernelDesc sd;
    CHECK(link_setup(vs.metadata, fs.metadata, SfPrimitiveClass::Triangle, sd) == LinkStatus::Ok);
    CHECK(sd.vue_slots == vs.metadata.target[st::kVueSlots] && sd.vue_slots == 6);
    // Each pixel input reads the VUE slot of the vertex output with its semantic.
    const uint32_t g2 = location_of(fs.metadata, false, TgsiSemantic::Generic, 2), c0 = location_of(fs.metadata, false, TgsiSemantic::Color, 0),
                   g5 = location_of(fs.metadata, false, TgsiSemantic::Generic, 5);
    CHECK(g2 >= 1 && c0 >= 1 && g5 >= 1 && g2 != 0xFFFF && c0 != 0xFFFF && g5 != 0xFFFF);
    if (g2 < 20 && c0 < 20 && g5 < 20) {
      CHECK(sd.source[2 + g2] == location_of(vs.metadata, true, TgsiSemantic::Generic, 2));
      CHECK(sd.source[2 + c0] == location_of(vs.metadata, true, TgsiSemantic::Color, 0));
      CHECK(sd.source[2 + g5] == 3);   // written by no output: undefined, the first varying
      CHECK(sd.slots[2 + g2] == SfInterpolation::Perspective && sd.slots[2 + c0] == SfInterpolation::Flat);
      uint32_t highest = g2 > c0 ? g2 : c0;
      highest = highest > g5 ? highest : g5;
      CHECK(sf_output_slots(sd) == 3 + highest);
    }
    IntelGen4FfKernel sf(arena);
    CHECK(build_sf_kernel(arena, g, sd, sf) == KernelStatus::Ok);
    CHECK(sf.attribute_rows == (sf_output_slots(sd) + 1) / 2 - 1);
    wd.varying_slots = sf.attribute_rows;
    // Wrong stages.
    CHECK(link_setup(fs.metadata, fs.metadata, SfPrimitiveClass::Triangle, sd) == LinkStatus::NotVertex);
    CHECK(link_setup(vs.metadata, vs.metadata, SfPrimitiveClass::Triangle, sd) == LinkStatus::NotFragment);
    CHECK(strcmp(link_status_name(LinkStatus::TooManyVaryings), "too many varyings") == 0);
  }
}

void test_pixel_kernels() {
  for (Group g : kGroups) {
    drivertest::DmaArena arena;
    gpu::ShaderBinary k8(arena), k16(arena);
    CHECK(compile(arena, g, gpu::ShaderBackendStage::Fragment, kKill, 8, k8));
    CHECK(compile(arena, g, gpu::ShaderBackendStage::Fragment, kKill, 16, k16));
    WmStateDesc wd;
    CHECK(apply_pixel_kernel(g, k16.metadata, 0x40, wd));
    CHECK(wd.kernels.has_simd16 && wd.kernels.offset16 == 0x40 && wd.kernels.dispatch_grf == k16.metadata.target[st::kConstantStart]);
    CHECK(!apply_pixel_kernel(g, k16.metadata, 0x80, wd));   // the width is set already
    if (g == Group::Ironlake) {
      CHECK(apply_pixel_kernel(g, k8.metadata, 0, wd));
      CHECK(wd.kernels.has_simd8 && wd.kernels.has_simd16 && wd.kernels.offset8 == 0);
      CHECK(wd.kernels.dispatch_grf == k8.metadata.target[st::kConstantStart]);
    } else {
      CHECK(!apply_pixel_kernel(g, k8.metadata, 0, wd));    // one width per state
      CHECK(!wd.kernels.has_simd8);
    }
    CHECK(wd.discards && wd.writes_depth_computed && wd.writes_color);
    CHECK(wd.sampler_count == 0 && wd.binding_table_entries == e::kShaderTextureBindingBase + 2);
    // The state builds with these fields (the program pointer and a SIMD8/16 pair).
    uint32_t words[16] = {};
    wd.program = 0x10000;
    CHECK(build_wm_state(g, wd, ArrayView<uint32_t>(words, wm_state_dwords(gen_index(g)))) == MemStatus::Ok);
  }
}

void test_scratch_and_refusals() {
  uint32_t s = 7;
  CHECK(gen4_scratch_size(0, &s) && s == 0);
  CHECK(gen4_scratch_size(1, &s) && s == 1024);
  CHECK(gen4_scratch_size(1024, &s) && s == 1024);
  CHECK(gen4_scratch_size(1025, &s) && s == 2048);
  CHECK(gen4_scratch_size(1024u << 11, &s) && s == (1024u << 11));
  CHECK(!gen4_scratch_size((1024u << 11) + 1, &s));
  drivertest::DmaArena arena;
  gpu::ShaderBinary bin(arena);
  gpu::ShaderSource src;
  src.stage = gpu::ShaderBackendStage::Compute;
  src.text = StringView("COMP\nEND\n");
  CHECK(compile_gen4_shader(arena, Group::G45, src, gen4_shader_config(0, {}), bin) == gpu::ShaderError::Unsupported);
  // SIMD32 does not exist before Gen7.
  CHECK(!compile(arena, Group::Ironlake, gpu::ShaderBackendStage::Fragment, kFragment, 32, bin));
  // A parse error is the back end's.
  src.stage = gpu::ShaderBackendStage::Vertex;
  src.text = StringView("VERT\nFOO\nEND\n");
  CHECK(compile_gen4_shader(arena, Group::G45, src, gen4_shader_config(0, {}), bin) == gpu::ShaderError::Parse);
}

}  // namespace

int main() {
  test_vertex_and_link();
  test_pixel_kernels();
  test_scratch_and_refusals();
  if (g_failed) {
    printf("IntelGen4ShaderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4ShaderTest: all passed\n");
  return 0;
}
