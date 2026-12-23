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

// Host tests of the Midgard back end (MaliIsaMidgardBackend): TGSI vertex and fragment programs are compiled for every Midgard chip of section 1
// (T600 to T880, so every quirk of section 16 that changes code: NO_UPPER_ALU, INTERPIPE_REG_ALIASING), run on the instruction-level model
// (FakeMaliIsaMidgardCore.hpp) from their bytes and compared with the CPU interpreter of the TGSI program (FakeMaliIsaTgsiReference.hpp); every
// program is decoded, validated (validate_program) and disassembled; metadata, uniforms and target words are checked; failure paths (parse errors,
// unsupported operations, wrong stage, limits, register pressure) and an allocation failure at every point are walked.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliIsaMidgardCore.hpp"
#include "FakeMaliIsaTgsiReference.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardAsm.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBundle.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardValidate.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaText.hpp"

using namespace hardware;
using namespace hardware::mali_isa;
using gcn::TgsiFile;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gpu::ShaderBackendStage;
using gpu::ShaderError;
using maliisatest::bitsf;
using maliisatest::close;
using maliisatest::fbits;
using maliisatest::MidgardCore;
using maliisatest::Reference;
namespace mg = hardware::mali_isa::midgard;
namespace mt = hardware::mali_isa::midgard_target;

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      ++g_failed;                                                         \
      printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
    }                                                                     \
  } while (0)

static const uint16_t kProducts[] = {0x0600, 0x0620, 0x0720, 0x0750, 0x0820, 0x0830, 0x0860, 0x0880};
static drivertest::DmaArena arena;

static uint64_t g_seed = 0x2545F4914F6CDD1Dull;
static uint64_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return g_seed;
}
static float random_float(float lo, float hi) { return lo + (hi - lo) * static_cast<float>(next_random() % 1000001) / 1000000.0f; }

static uint32_t quirks_of(uint16_t product) { return decode_gpu_id(uint64_t{product} << 16).quirks; }

// ---- compiling and running

struct Compiled {
  Compiled() : bin(arena) {}
  gpu::ShaderBinary bin;
  ShaderError error = ShaderError::None;
};

static void compile(const char* text, ShaderBackendStage stage, uint16_t product, Compiled& c, const gpu::ShaderOptions& options = gpu::ShaderOptions()) {
  MaliIsaMidgardBackend backend(arena, product);
  gpu::ShaderSource source;
  source.stage = stage;
  source.text = StringView(text, strlen(text));
  c.error = backend.compile(source, options, c.bin);
}

// The program as it is in memory: decodes, follows the rules of section 7 for its chip and stage, has a text form, and agrees with its metadata.
static void check_program(const Compiled& c, uint16_t product, bool fragment, const char* name) {
  const ConstByteView code = c.bin.code.view();
  List<mg::Bundle> bundles(arena);
  const mg::MidgardProgramResult r = mg::decode_program(ArrayView<const uint8_t>(code.data(), code.size()), bundles);
  CHECK(r.status == mg::MidgardProgramStatus::Ok);
  if (r.status != mg::MidgardProgramStatus::Ok) return;
  mg::MidgardValidateOptions vo;
  vo.quirks = quirks_of(product);
  vo.stage = fragment ? mg::MidgardStage::Fragment : mg::MidgardStage::Vertex;
  vo.uniforms = c.bin.metadata.target[mt::kUniformCount];
  const mg::MidgardValidateResult v = mg::validate_program(bundles.view(), vo);
  if (v.rule != mg::MidgardRule::None) printf("  %s on %#x: bundle %u breaks %s\n", name, product, v.bundle, mg::midgard_rule_name(v.rule));
  CHECK(v.rule == mg::MidgardRule::None);
  const Optional<mg::MidgardProgramInfo> info = mg::analyze_program(bundles.view(), vo);
  CHECK(info.has_value());
  if (info.has_value()) {
    CHECK(c.bin.metadata.target[mt::kWorkRegisters] == info.value().work_registers);
    CHECK(c.bin.metadata.target[mt::kRegistersUsed] == info.value().registers);
    CHECK(info.value().discards == c.bin.metadata.discards);
    CHECK(info.value().work_registers <= mg::abi::max_work_registers(vo.uniforms));
  }
  CHECK(c.bin.metadata.target[mt::kBundles] == bundles.count());
  CHECK(c.bin.metadata.target[mt::kFirstTag] == r.first_tag);
  CHECK(c.bin.metadata.code_alignment == 16 && c.bin.metadata.code_bytes == code.size() && code.size() % 16 == 0);
  CHECK(mg::shader_pointer(0x10000, r.first_tag).has_value());
  // NO_UPPER_ALU chips use the plain tags for the writeout bundles, the others the writeout tags (section 16).
  for (const mg::Bundle& b : bundles) {
    if (b.kind != mg::BundleKind::Alu || !b.alu.has_branch || b.alu.branch.op != mg::branch_op::kWriteout) continue;
    CHECK(b.alu.writeout == ((vo.quirks & quirk::kNoUpperAlu) == 0));
  }
  // The text form reads back to the same bytes.
  static char text[1 << 18];
  TextWriter writer(ArrayView<char>(text, sizeof(text)));
  CHECK(mg::disassemble_bytes(arena, ArrayView<const uint8_t>(code.data(), code.size()), writer));
  List<mg::Bundle> again(arena);
  const mg::MidgardAsmStatus st = mg::assemble_program(arena, writer.text(), again);
  CHECK(st.error == mg::MidgardAsmError::None);
  List<uint8_t> bytes(arena);
  CHECK(mg::layout_program(again.view(), bytes).status == mg::MidgardProgramStatus::Ok);
  CHECK(bytes.count() == code.size() && memcmp(bytes.view().data(), code.data(), code.size()) == 0);
}

// The push rows the device loads: from ShaderBinary::uniforms (CONST words and the viewport).
static void load_uniforms(const Compiled& c, const Reference& ref, const float* viewport, MidgardCore& core) {
  const uint32_t rows = c.bin.metadata.target[mt::kUniformCount];
  CHECK(c.bin.uniforms.count() == rows * 4u && c.bin.metadata.uniform_count == rows * 4u);
  for (uint32_t r = 0; r < rows; ++r) {
    uint32_t words[4];
    for (uint32_t comp = 0; comp < 4; ++comp) {
      const gpu::ShaderUniform& u = c.bin.uniforms[r * 4 + comp];
      switch (u.kind) {
        case gpu::ShaderUniform::Kind::Constant: words[comp] = ref.consts[u.index * 4u + u.component]; break;
        case gpu::ShaderUniform::Kind::Target: words[comp] = fbits(viewport[u.bits]); break;
        default: words[comp] = u.bits; break;
      }
    }
    core.push_row(r, words);
  }
  core.ubo = ref.consts;
}

static void fill_consts(Reference& ref, uint32_t rows) {
  ref.consts.assign(rows * 4u + 4, 0);
  for (uint32_t k = 0; k < rows * 4u; ++k) ref.consts[k] = fbits(random_float(-2.0f, 2.0f));
}

// Texels: a function of the coordinates the target has and of the bias, the same for the reference and the model.
static maliisatest::SampleFunction sampler_for(const gcn::TgsiShader& shader) {
  uint32_t dims[gcn::TgsiShader::kMaxSamplers];
  for (uint32_t s = 0; s < gcn::TgsiShader::kMaxSamplers; ++s) {
    const uint8_t t = shader.sampler_target[s];
    dims[s] = t == gcn::TgsiShader::kTarget1D ? 1 : t == gcn::TgsiShader::kTarget3D ? 3 : 2;
  }
  return [dims](uint32_t s, const float* c, float bias, float* rgba) {
    const uint32_t n = s < gcn::TgsiShader::kMaxSamplers ? dims[s] : 2;
    const float x = c[0], y = n > 1 ? c[1] : 0.0f, z = n > 2 ? c[2] : 0.0f;
    rgba[0] = x * 0.5f + static_cast<float>(s);
    rgba[1] = y - z * 0.25f;
    rgba[2] = x * y + 0.125f * static_cast<float>(s);
    rgba[3] = bias + 1.0f;
  };
}

struct Inputs {
  uint32_t integer = 0;   // bit k: IN[k] holds small integers
  float lo = -4.0f, hi = 4.0f;
};

static uint32_t g_vertex_runs = 0, g_fragment_runs = 0;

static void vertex_case(const char* name, const char* text, uint32_t runs = 3, const Inputs& in = Inputs()) {
  for (const uint16_t product : kProducts) {
    Compiled c;
    compile(text, ShaderBackendStage::Vertex, product, c);
    if (c.error != ShaderError::None) printf("  %s on %#x: %s (%s, line %u)\n", name, product, gpu::shader_error_name(c.error), c.bin.message, c.bin.line);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    gcn::TgsiShader shader(arena);
    const char* message = nullptr;
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(arena, StringView(text, strlen(text)), &shader, &message, &line));
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.stage == ShaderBackendStage::Vertex && md.target[mt::kProduct] == product);
    CHECK(md.target[mt::kArchitecture] == (product < 0x0750 ? 4u : 5u));
    check_program(c, product, false, name);
    for (uint32_t run = 0; run < runs; ++run) {
      Reference ref(shader);
      ref.fused = false;
      MidgardCore core(arena, quirks_of(product));
      const uint32_t vid = static_cast<uint32_t>(next_random() % 1000), iid = static_cast<uint32_t>(next_random() % 8);
      ref.in.assign(shader.inputs * 4u + 4, 0);
      for (uint32_t k = 0; k < shader.inputs; ++k) {
        MidgardCore::Vec attribute;
        for (uint32_t comp = 0; comp < 4; ++comp) {
          uint32_t value = in.integer >> k & 1 ? static_cast<uint32_t>(next_random() % 200) - 100u : fbits(random_float(in.lo, in.hi));
          if (shader.input_semantic[k] == TgsiSemantic::VertexId) value = comp == 0 ? vid : 0;
          if (shader.input_semantic[k] == TgsiSemantic::Instance) value = comp == 0 ? iid : 0;
          ref.in[k * 4 + comp] = value;
          attribute.v[comp] = value;
        }
        const uint32_t record = shader.input_semantic[k] == TgsiSemantic::VertexId ? midgard_link::kVertexIdAttribute
                                : shader.input_semantic[k] == TgsiSemantic::Instance ? midgard_link::kInstanceIdAttribute
                                                                                     : k;
        core.attributes[record] = attribute;
      }
      // A TGSI VERTEXID / INSTANCEID input is a scalar: the reference sees it in every component.
      for (uint32_t k = 0; k < shader.inputs; ++k)
        if (shader.input_semantic[k] == TgsiSemantic::VertexId || shader.input_semantic[k] == TgsiSemantic::Instance)
          for (uint32_t comp = 1; comp < 4; ++comp) ref.in[k * 4 + comp] = 0;
      fill_consts(ref, shader.consts);
      float viewport[6];
      for (float& v : viewport) v = random_float(-300.0f, 300.0f);
      load_uniforms(c, ref, viewport, core);
      ref.sample = core.sample = sampler_for(shader);
      ref.run();
      const bool ran = core.run(c.bin.code.view().data(), c.bin.code.size());
      if (!ran) printf("  %s on %#x: %s\n", name, product, core.error.c_str());
      CHECK(ran);
      if (!ran) return;
      ++g_vertex_runs;
      uint32_t expected_records = 0;
      for (uint32_t k = 0; k < shader.outputs; ++k) {
        const TgsiSemantic sem = shader.output_semantic[k];
        uint32_t record = 0, mask = 0xF;
        uint32_t want[4];
        for (uint32_t comp = 0; comp < 4; ++comp) want[comp] = ref.outs[k * 4 + comp];
        if (sem == TgsiSemantic::Position) {
          const float rw = 1.0f / bitsf(want[3]);
          for (uint32_t comp = 0; comp < 3; ++comp) want[comp] = fbits(bitsf(want[comp]) * rw * viewport[comp] + viewport[3 + comp]);
          want[3] = fbits(rw);
          record = midgard_link::kPositionVarying;
        } else if (sem == TgsiSemantic::PointSize) {
          record = midgard_link::kPointSizeVarying;
          mask = 1;
        } else {
          const Optional<uint32_t> location = midgard_varying_index(sem, shader.output_semantic_index[k]);
          CHECK(location.has_value());
          record = midgard_link::kFirstLinkedVarying + location.value_or(0);
          CHECK(md.outputs[k].location == record);
        }
        ++expected_records;
        CHECK(core.stored.count(record) == 1 && core.stored_mask[record] == mask);
        for (uint32_t comp = 0; comp < 4; ++comp) {
          if (!(mask >> comp & 1)) continue;
          const uint32_t got = core.stored[record].v[comp];
          if (!close(got, want[comp]))
            printf("  %s on %#x: OUT[%u].%c = %08x (%g), want %08x (%g)\n", name, product, k, "xyzw"[comp], got, bitsf(got), want[comp], bitsf(want[comp]));
          CHECK(close(got, want[comp]));
        }
      }
      CHECK(core.stored.size() == expected_records);
      CHECK(core.writeouts.empty() && !core.discarded);
    }
  }
}

struct FragmentSetup {
  uint32_t color_targets = 1;
  float lo = -2.0f, hi = 2.0f;
};

static void fragment_case(const char* name, const char* text, uint32_t runs = 3, const FragmentSetup& setup = FragmentSetup()) {
  for (const uint16_t product : kProducts) {
    Compiled c;
    gpu::ShaderOptions options;
    options.color_targets = setup.color_targets;
    compile(text, ShaderBackendStage::Fragment, product, c, options);
    if (c.error != ShaderError::None) printf("  %s on %#x: %s (%s, line %u)\n", name, product, gpu::shader_error_name(c.error), c.bin.message, c.bin.line);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    gcn::TgsiShader shader(arena);
    const char* message = nullptr;
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(arena, StringView(text, strlen(text)), &shader, &message, &line));
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.stage == ShaderBackendStage::Fragment);
    check_program(c, product, true, name);
    for (uint32_t run = 0; run < runs; ++run) {
      Reference ref(shader);
      ref.fused = false;
      MidgardCore core(arena, quirks_of(product));
      ref.in.assign(shader.inputs * 4u + 4, 0);
      for (uint32_t k = 0; k < shader.inputs; ++k) {
        const TgsiSemantic sem = shader.input_semantic[k];
        MidgardCore::Varying v;
        uint32_t record = 0;
        if (sem == TgsiSemantic::Face) {
          const bool front = (next_random() & 1) != 0;
          v.value.v[0] = front ? (next_random() & 1 ? 1u : 0xFFFFFFFFu) : 0u;
          v.flat = true;
          record = midgard_link::kFrontFacingVarying;
          ref.in[k * 4] = fbits(front ? 1.0f : -1.0f);
        } else {
          for (uint32_t comp = 0; comp < 4; ++comp) {
            v.value.v[comp] = fbits(random_float(setup.lo, setup.hi));
            ref.in[k * 4 + comp] = v.value.v[comp];
          }
          if (sem == TgsiSemantic::Position) {
            record = midgard_link::kPositionVarying;
          } else {
            const Optional<uint32_t> location = midgard_varying_index(sem, shader.input_semantic_index[k]);
            CHECK(location.has_value());
            record = midgard_link::kFirstLinkedVarying + location.value_or(0);
            v.flat = shader.input_flat[k];
            CHECK(md.inputs[k].location == record);
          }
        }
        core.varyings_in[record] = v;
      }
      fill_consts(ref, shader.consts);
      const float viewport[6] = {};
      load_uniforms(c, ref, viewport, core);
      ref.sample = core.sample = sampler_for(shader);
      ref.run();
      const bool ran = core.run(c.bin.code.view().data(), c.bin.code.size());
      if (!ran) printf("  %s on %#x: %s\n", name, product, core.error.c_str());
      CHECK(ran);
      if (!ran) return;
      ++g_fragment_runs;
      CHECK(core.discarded == ref.discarded);
      CHECK(core.stored.empty());
      if (ref.discarded) {
        CHECK(core.writeouts.empty());
        continue;
      }
      // The writeouts in render target order, the depth with the first one.
      int32_t depth_output = -1;
      for (uint32_t o = 0; o < shader.outputs; ++o)
        if (shader.output_semantic[o] == TgsiSemantic::Position) depth_output = static_cast<int32_t>(o);
      size_t w = 0;
      for (uint32_t rt = 0; rt < 8; ++rt) {
        int32_t k = -1;
        for (uint32_t o = 0; o < shader.outputs; ++o) {
          if (shader.output_semantic[o] != TgsiSemantic::Color) continue;
          if (shader.color0_writes_all_cbufs ? (shader.output_semantic_index[o] == 0 && rt < setup.color_targets) : shader.output_semantic_index[o] == rt) {
            k = static_cast<int32_t>(o);
          }
        }
        CHECK(((md.color_outputs >> rt) & 1) == (k >= 0 ? 1u : 0u));
        if (k < 0) continue;
        CHECK(w < core.writeouts.size());
        if (w >= core.writeouts.size()) break;
        const MidgardCore::Writeout& out = core.writeouts[w++];
        CHECK(out.argument == rt << 8);
        for (uint32_t comp = 0; comp < 4; ++comp) {
          const uint32_t got = out.colour.v[comp], want = ref.outs[static_cast<uint32_t>(k) * 4 + comp];
          if (!close(got, want))
            printf("  %s on %#x: RT%u.%c = %08x (%g), want %08x (%g)\n", name, product, rt, "xyzw"[comp], got, bitsf(got), want, bitsf(want));
          CHECK(close(got, want));
        }
        if (depth_output >= 0) CHECK(close(out.depth, ref.outs[static_cast<uint32_t>(depth_output) * 4 + 2]));
      }
      if (w == 0 && depth_output >= 0) {
        CHECK(core.writeouts.size() == 1);
        if (!core.writeouts.empty()) {
          CHECK(core.writeouts[0].argument == mg::abi::kDepthStencilOnlyArgument);
          CHECK(close(core.writeouts[0].depth, ref.outs[static_cast<uint32_t>(depth_output) * 4 + 2]));
        }
        w = 1;
      }
      CHECK(core.writeouts.size() == w);
      CHECK(md.writes_depth == (depth_output >= 0));
    }
  }
}

// ---- the cases

static void test_vertex_programs() {
  vertex_case("transform", R"(VERT
DCL IN[0]
DCL IN[1]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], COLOR[1]
DCL CONST[0..3]
DCL TEMP[0]
IMM[0] FLT32 { 1.0, 0.5, 2.0, 0.0 }
MUL TEMP[0], IN[0].xxxx, CONST[0]
MAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]
MAD TEMP[0], IN[0].zzzz, CONST[2], TEMP[0]
MAD OUT[0], IN[0].wwww, CONST[3], TEMP[0]
MUL OUT[1], IN[1], IMM[0].yyyy
MOV_SAT OUT[2], IN[1].wzyx
END
)");
  vertex_case("position only", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n");
  vertex_case("float arithmetic", R"(VERT
DCL IN[0]
DCL IN[1]
DCL IN[2]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
DCL OUT[3], GENERIC[2]
DCL OUT[4], GENERIC[3]
DCL OUT[5], GENERIC[4]
DCL OUT[6], FOG
DCL TEMP[0..3]
IMM[0] FLT32 { 0.25, -3.0, 7.5, 0.0 }
ADD TEMP[0], IN[0], -IN[1].yxwz
SUB TEMP[1], |IN[1]|, IN[2]
MAD TEMP[2], IN[0], IN[1], -IN[2]
LRP TEMP[3], IN[0], IN[1], IN[2]
MAX OUT[0], TEMP[0], TEMP[1]
MIN OUT[1], TEMP[2], -|TEMP[3]|
FRC OUT[2], IN[0]
FLR OUT[3].xy, IN[1]
CEIL OUT[3].zw, IN[1]
TRUNC OUT[4].xy, IN[2]
ROUND OUT[4].zw, IN[2]
SSG OUT[5], IN[0]
ABS OUT[6].xy, IN[1]
NEG OUT[6].zw, IN[2].xxxy
END
)");
  vertex_case("dot cross compare", R"(VERT
DCL IN[0]
DCL IN[1]
DCL IN[2]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
DCL OUT[3], GENERIC[2]
DCL OUT[4], GENERIC[3]
DCL OUT[5], GENERIC[5]
DCL TEMP[0]
DP2 OUT[0].x, IN[0], IN[1]
DP3 OUT[0].y, IN[0], IN[1]
DP4 OUT[0].zw, IN[0], IN[1]
XPD OUT[1], IN[0], IN[1]
CMP OUT[2], IN[0], -IN[1], |IN[2]|
SLT OUT[3].x, IN[0], IN[1]
SGE OUT[3].y, IN[0], IN[1]
SEQ OUT[3].z, IN[0], IN[0]
SNE OUT[3].w, IN[0], IN[1]
SGT OUT[4].xy, IN[0], IN[1]
SLE OUT[4].zw, IN[0], IN[1]
FSLT TEMP[0], IN[0], IN[1]
AND OUT[5], TEMP[0], IN[2]
END
)");
  Inputs positive;
  positive.lo = 0.25f;
  positive.hi = 3.0f;
  vertex_case("scalar functions", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
DCL OUT[3], GENERIC[2]
DCL OUT[4], GENERIC[3]
RCP OUT[0].x, IN[0].y
RSQ OUT[0].yz, -IN[0].x
SQRT OUT[0].w, |IN[0].z|
EX2 OUT[1], IN[0].w
DIV OUT[2], IN[0], IN[0].wzyx
LG2 OUT[3].xy, IN[0].z
POW OUT[3].zw, IN[0].x, IN[0].y
SIN OUT[4].xz, IN[0].w
COS_SAT OUT[4].yw, -IN[0].y
END
)",
              6, positive);
  Inputs wide;
  wide.lo = -12.0f;
  wide.hi = 12.0f;
  vertex_case("sine and cosine range", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
SIN OUT[1].x, IN[0].x
COS OUT[1].y, IN[0].y
EX2 OUT[1].z, IN[0].z
SIN OUT[1].w, -|IN[0].w|
MOV OUT[0], IN[0]
END
)",
              8, wide);
  Inputs ints;
  ints.integer = 3;
  vertex_case("integers", R"(VERT
DCL IN[0]
DCL IN[1]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
DCL OUT[3], GENERIC[2]
DCL OUT[4], GENERIC[3]
DCL OUT[5], GENERIC[4]
DCL OUT[6], GENERIC[6]
DCL TEMP[0..1]
IMM[0] UINT32 { 3, 31, 33, 4294967295 }
IMM[1] UINT32 { 65537, 305419896, 7, 0 }
UADD OUT[1], IN[0], IN[1]
UMUL OUT[2], IN[0], IN[1]
UMUL_HI OUT[3], IN[0], IMM[1].yyyy
UMAD OUT[4], IN[0], IN[1], IMM[1].xxxx
INEG OUT[5].xy, IN[0]
IMAX OUT[5].zw, IN[0], -IN[1]
IMIN TEMP[0].xy, |IN[0]|, IN[1]
UMAX TEMP[0].zw, IN[0], IN[1]
XOR OUT[0], TEMP[0], IMM[1].zzzz
SHL TEMP[1].x, IN[0], IMM[0].xxxx
USHR TEMP[1].y, IN[0], IMM[0].zzzz
ISHR TEMP[1].z, IN[0], IN[1]
NOT TEMP[1].w, IN[1]
OR OUT[6], TEMP[1], IMM[0].wwww
MOV OUT[0].w, IMM[0].wwww
END
)",
              6, ints);
  vertex_case("integer compare convert", R"(VERT
DCL IN[0]
DCL IN[1]
DCL IN[2]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
DCL OUT[3], GENERIC[2]
DCL TEMP[0]
IMM[0] FLT32 { 1.0, 1.0, 1.0, 1.0 }
MOV OUT[0], IMM[0]
USEQ OUT[1].x, IN[0], IN[0]
USNE OUT[1].y, IN[0], IN[1]
USLT OUT[1].z, IN[0], IN[1]
USGE OUT[1].w, IN[0], IN[1]
ISLT OUT[2].xy, IN[0], IN[1]
ISGE OUT[2].zw, IN[0], IN[1]
I2F OUT[3].xy, IN[0]
U2F OUT[3].zw, IN[1]
F2I TEMP[0].xy, IN[2]
F2U TEMP[0].zw, |IN[2]|
UCMP OUT[0].xy, IN[0], TEMP[0], IN[1]
UMIN OUT[0].z, IN[0], IN[1]
END
)",
              6, ints);
  vertex_case("system values", R"(VERT
DCL IN[0], VERTEXID
DCL IN[1], INSTANCEID
DCL IN[2]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
IMM[0] UINT32 { 3, 0, 0, 0 }
U2F OUT[0].xy, IN[0]
U2F OUT[0].zw, IN[1]
UMAD OUT[1], IN[1], IMM[0].xxxx, IN[0]
MOV OUT[0].w, IN[2].xxxx
END
)");
  vertex_case("aliasing swizzles", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL TEMP[0..1]
MOV TEMP[0], IN[0]
ADD TEMP[0], TEMP[0].yzwx, TEMP[0]
MOV TEMP[1], TEMP[0]
MUL TEMP[1].yw, TEMP[1].xxxy, TEMP[1].wwww
XPD TEMP[0], TEMP[0], TEMP[1]
DP4 TEMP[1].x, TEMP[1], TEMP[1]
MOV OUT[0], TEMP[0]
MOV OUT[1], TEMP[1]
END
)");
  vertex_case("branches", R"(VERT
DCL IN[0]
DCL IN[1]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL TEMP[0..1]
DCL CONST[0]
IMM[0] FLT32 { 1.0, 0.0, -1.0, 0.5 }
MOV TEMP[0], IN[0]
MOV TEMP[1], IMM[0].yyyy
SLT TEMP[1].x, IN[0].xxxx, IMM[0].yyyy
IF TEMP[1].xxxx
  MUL TEMP[0], TEMP[0], CONST[0]
  FSLT TEMP[1].y, IN[1].yyyy, IMM[0].yyyy
  UIF TEMP[1].yyyy
    ADD TEMP[0].x, TEMP[0], IMM[0].wwww
  ELSE
    ADD TEMP[0].y, TEMP[0], IMM[0].zzzz
  ENDIF
ELSE
  MOV TEMP[0].zw, IN[1]
ENDIF
IF -IN[1].zzzz
  MOV TEMP[1].w, IMM[0].xxxx
ENDIF
MOV OUT[0], TEMP[0]
MOV OUT[1], TEMP[1]
END
)",
              12);
  vertex_case("constant rows", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL CONST[0..31]
MAD OUT[0], CONST[31], IN[0], CONST[30].wzyx
ADD OUT[0].x, CONST[0].xxxx, CONST[17].yyyy
END
)");
  vertex_case("point size", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], PSIZE
DCL OUT[2], GENERIC[7]
MOV OUT[0], IN[0]
MUL OUT[1].x, IN[0].yyyy, IN[0].zzzz
MOV OUT[2], IN[0].wzyx
END
)");
  vertex_case("vertex texturing", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
DCL SAMP[0]
DCL SAMP[2]
DCL SVIEW[0], 2D, FLOAT
DCL SVIEW[2], 3D, FLOAT
DCL TEMP[0]
TEX OUT[1], IN[0], SAMP[0], 2D
TEX TEMP[0], -IN[0].zyxw, SAMP[2], 3D
MOV OUT[2].xw, TEMP[0]
ADD OUT[2].yz, TEMP[0], TEMP[0].wwww
MOV OUT[0], IN[0]
END
)");
  // A then-block longer than the compact branch reaches (63 quadwords): the extended forms.
  std::string far = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0]\nIMM[0] FLT32 { 0.5, 2.0, 0.0, 0.0 }\nMOV TEMP[0], IN[0]\n";
  far += "IF IN[0].xxxx\n";
  for (uint32_t k = 0; k < 40; ++k) far += "MAD TEMP[0], TEMP[0], IMM[0].xxxx, IMM[0].yyyy\n";
  far += "ELSE\n";
  for (uint32_t k = 0; k < 40; ++k) far += "ADD TEMP[0], TEMP[0].yzwx, IMM[0].xxxx\n";
  far += "ENDIF\nMOV OUT[0], IN[0]\nMOV OUT[1], TEMP[0]\nEND\n";
  vertex_case("far branches", far.c_str(), 6);
  {
    // The branches of that program are extended (conditional, with "always" for the jump over the else block).
    Compiled c;
    compile(far.c_str(), ShaderBackendStage::Vertex, 0x0860, c);
    CHECK(c.error == ShaderError::None);
    List<mg::Bundle> bundles(arena);
    CHECK(mg::decode_program(ArrayView<const uint8_t>(c.bin.code.view().data(), c.bin.code.size()), bundles).status == mg::MidgardProgramStatus::Ok);
    uint32_t extended = 0, conditional_always = 0;
    for (const mg::Bundle& b : bundles) {
      if (b.kind != mg::BundleKind::Alu || !b.alu.has_branch) continue;
      CHECK(b.alu.branch.extended);
      extended += b.alu.branch.extended ? 1 : 0;
      conditional_always += b.alu.branch.op == mg::branch_op::kConditional && b.alu.branch.cond == 0xFFFF ? 1 : 0;
    }
    CHECK(extended == 2 && conditional_always == 1);
  }
}

static void test_fragment_programs() {
  fragment_case("interpolated colour", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n");
  fragment_case("flat and linear inputs", R"(FRAG
DCL IN[0], GENERIC[3], CONSTANT
DCL IN[1], COLOR[0], LINEAR
DCL IN[2], FOG
DCL IN[3], COLOR[1], CONSTANT
DCL OUT[0], COLOR
DCL TEMP[0]
ADD TEMP[0], IN[0], IN[1]
MAD OUT[0], TEMP[0], IN[2].xxxx, IN[3]
END
)");
  fragment_case("high varyings", R"(FRAG
DCL IN[0], GENERIC[31], PERSPECTIVE
DCL IN[1], GENERIC[20], CONSTANT
DCL IN[2], GENERIC[15]
DCL OUT[0], COLOR
DCL TEMP[0]
ADD TEMP[0], IN[0], IN[1]
ADD OUT[0], TEMP[0], IN[2]
END
)");
  fragment_case("frag coord and face", R"(FRAG
DCL IN[0], POSITION, LINEAR
DCL IN[1], FACE, CONSTANT
DCL OUT[0], COLOR
DCL CONST[0]
DCL TEMP[0]
MUL TEMP[0], IN[0], CONST[0]
MUL OUT[0].xyz, TEMP[0], IN[1].xxxx
MOV OUT[0].w, IN[0].zzzz
END
)");
  fragment_case("discard", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
IMM[0] FLT32 { 0.5, 0.0, 0.0, 0.0 }
DCL TEMP[0]
ADD TEMP[0], IN[0], -IMM[0].xxxx
KILL_IF TEMP[0].xyxy
MOV OUT[0], IN[0]
END
)",
                12);
  fragment_case("kill in a branch", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
IMM[0] FLT32 { 0.0, 1.0, 0.0, 0.0 }
DCL TEMP[0]
SLT TEMP[0].x, IN[0].xxxx, IMM[0].xxxx
IF TEMP[0].xxxx
  KILL
ENDIF
MOV OUT[0], IN[0]
END
)",
                12);
  fragment_case("depth", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL OUT[1], POSITION
MOV OUT[0], IN[0]
MOV_SAT OUT[1].z, IN[0].wwww
END
)");
  fragment_case("depth only", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], POSITION\nMUL OUT[0].z, IN[0].xxxx, IN[0].yyyy\nEND\n");
  FragmentSetup three;
  three.color_targets = 3;
  fragment_case("multiple render targets", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL IN[1], GENERIC[1], PERSPECTIVE
DCL OUT[0], COLOR
DCL OUT[1], COLOR[1]
DCL OUT[2], COLOR[2]
DCL TEMP[0..2]
ADD TEMP[0], IN[0], IN[1]
MUL TEMP[1], IN[0], IN[1]
MAD TEMP[2], IN[0], IN[1], IN[1]
MOV OUT[0], TEMP[0]
MOV OUT[1], TEMP[1]
MOV OUT[2], TEMP[2]
END
)",
                3, three);
  fragment_case("colour 0 to every target", R"(FRAG
PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
MOV OUT[0], IN[0].wzyx
END
)",
                3, three);
  FragmentSetup two;
  two.color_targets = 2;
  fragment_case("a target without a colour", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[1]\nMOV OUT[0], IN[0]\nEND\n", 3, two);
  fragment_case("no colour output", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL TEMP[0]\nKILL_IF IN[0]\nEND\n", 6);
  fragment_case("texturing", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL IN[1], GENERIC[1], PERSPECTIVE
DCL OUT[0], COLOR
DCL SAMP[0]
DCL SAMP[1]
DCL SAMP[3]
DCL SVIEW[0], 2D, FLOAT
DCL SVIEW[1], 1D, FLOAT
DCL SVIEW[3], 3D, FLOAT
DCL TEMP[0..2]
MOV TEMP[2], IN[1]
TEX TEMP[0], IN[0], SAMP[0], 2D
TXB TEMP[1], IN[1], SAMP[3], 3D
TEX TEMP[2].yw, |IN[1].wzyx|, SAMP[1], 1D
ADD TEMP[0], TEMP[0], TEMP[1]
MAD OUT[0], TEMP[2], TEMP[0], IN[0]
END
)",
                4);
  fragment_case("texture into its own coordinates", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL SAMP[0]
DCL SVIEW[0], 2D, FLOAT
DCL TEMP[0]
MOV TEMP[0], IN[0]
TEX TEMP[0], TEMP[0], SAMP[0], 2D
TXB TEMP[0], TEMP[0].yxzw, SAMP[0], 2D
KILL_IF TEMP[0].xxxx
MOV OUT[0], TEMP[0]
END
)",
                8);
  fragment_case("branches and kill", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL IN[1], GENERIC[1], CONSTANT
DCL OUT[0], COLOR
DCL OUT[1], COLOR[1]
DCL TEMP[0..1]
IMM[0] FLT32 { 0.0, 1.0, 0.25, -0.5 }
MOV TEMP[0], IN[0]
IF IN[1].xxxx
  KILL_IF IN[1].yyyy
  ADD TEMP[0], TEMP[0], IMM[0].zzzz
ELSE
  IF IN[1].zzzz
    MUL TEMP[0], TEMP[0], IMM[0].wwww
  ENDIF
ENDIF
SGE TEMP[1], TEMP[0], IMM[0].xxxx
MOV OUT[0], TEMP[0]
MOV OUT[1], TEMP[1]
END
)",
                16, two);
}

// Random straight-line float programs over four temporaries, compared with the reference.
static void test_random_programs() {
  static const char* kBinary[] = {"ADD", "SUB", "MUL", "MAX", "MIN", "SLT", "SGE", "SEQ", "SNE", "DP3", "DP4", "XPD", "DP2"};
  static const char* kUnary[] = {"MOV", "ABS", "NEG", "FRC", "FLR", "CEIL", "TRUNC", "ROUND", "SSG"};
  static const char* kTernary[] = {"MAD", "LRP", "CMP"};
  static const char kComp[] = "xyzw";
  for (uint32_t program = 0; program < 20; ++program) {
    std::string text = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0..3]\n";
    text += "IMM[0] FLT32 { 0.5, -1.5, 2.0, 0.125 }\n";
    text += "MOV TEMP[0], IN[0]\nMOV TEMP[1], IN[1]\nMOV TEMP[2], CONST[0]\nMOV TEMP[3], IMM[0]\n";
    auto source = [&]() {
      std::string s;
      const uint32_t kind = static_cast<uint32_t>(next_random() % 8);
      if (next_random() % 5 == 0) s += "-";
      const bool abs = next_random() % 7 == 0;
      if (abs) s += "|";
      if (kind < 5) s += "TEMP[" + std::to_string(next_random() % 4) + "]";
      else if (kind == 5) s += "CONST[" + std::to_string(next_random() % 2) + "]";
      else if (kind == 6) s += "IMM[0]";
      else s += "IN[" + std::to_string(next_random() % 2) + "]";
      if (next_random() % 2) {
        s += ".";
        for (uint32_t k = 0; k < 4; ++k) s += kComp[next_random() % 4];
      }
      if (abs) s += "|";
      return s;
    };
    const uint32_t length = 6 + static_cast<uint32_t>(next_random() % 20);
    for (uint32_t k = 0; k < length; ++k) {
      std::string dst = "TEMP[" + std::to_string(next_random() % 4) + "]";
      if (next_random() % 3 == 0) {
        dst += ".";
        const uint32_t mask = 1 + static_cast<uint32_t>(next_random() % 15);
        for (uint32_t c = 0; c < 4; ++c)
          if (mask >> c & 1) dst += kComp[c];
      }
      const uint32_t kind = static_cast<uint32_t>(next_random() % 3);
      std::string line;
      if (kind == 0) {
        line = std::string(kUnary[next_random() % (sizeof(kUnary) / sizeof(kUnary[0]))]) + (next_random() % 6 == 0 ? "_SAT " : " ") + dst + ", " + source();
      } else if (kind == 1) {
        line = std::string(kBinary[next_random() % (sizeof(kBinary) / sizeof(kBinary[0]))]) + (next_random() % 6 == 0 ? "_SAT " : " ") + dst + ", " +
               source() + ", " + source();
      } else {
        line = std::string(kTernary[next_random() % (sizeof(kTernary) / sizeof(kTernary[0]))]) + (next_random() % 6 == 0 ? "_SAT " : " ") + dst + ", " +
               source() + ", " + source() + ", " + source();
      }
      text += line + "\n";
    }
    text += "MOV OUT[0], TEMP[0]\nADD OUT[1], TEMP[1], TEMP[2]\nMUL OUT[1].w, TEMP[3], TEMP[0]\nEND\n";
    char name[32];
    snprintf(name, sizeof(name), "random %u", program);
    const int before = g_failed;
    Inputs in;
    in.lo = -3.0f;
    in.hi = 3.0f;
    vertex_case(name, text.c_str(), 2, in);
    if (g_failed != before) printf("%s", text.c_str());
  }
}

static void expect_error(const char* name, const char* text, ShaderBackendStage stage, ShaderError want, uint16_t product = 0x0860, uint32_t line = 0) {
  Compiled c;
  compile(text, stage, product, c);
  if (c.error != want) printf("  %s: %s (%s), want %s\n", name, gpu::shader_error_name(c.error), c.bin.message, gpu::shader_error_name(want));
  CHECK(c.error == want);
  CHECK(c.bin.message != nullptr && c.bin.message[0] != 0);
  CHECK(c.bin.code.size() == 0 && c.bin.uniforms.count() == 0);
  if (line) CHECK(c.bin.line == line);
}

static void test_failures() {
  const ShaderBackendStage V = ShaderBackendStage::Vertex, F = ShaderBackendStage::Fragment;
  expect_error("parse", "VERT\nDCL OUT[0], POSITION\nBOGUS OUT[0], IN[0]\nEND\n", V, ShaderError::Parse);
  expect_error("txl", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTXL OUT[0], IN[0], SAMP[0], 2D\nEND\n", F,
               ShaderError::Unsupported, 0x0860, 6);
  expect_error("txb in a vertex shader", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTXB OUT[0], IN[0], SAMP[0], 2D\nEND\n", V,
               ShaderError::Unsupported, 0x0860, 6);
  expect_error("cube", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE, FLOAT\nTEX OUT[0], IN[0], SAMP[0], CUBE\nEND\n", F,
               ShaderError::Unsupported);
  expect_error("array", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D_ARRAY, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D_ARRAY\nEND\n",
               F, ShaderError::Unsupported);
  expect_error("generic 32", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[32]\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::Unsupported);
  expect_error("no position", "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("two positions", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("two generics", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[2]\nDCL OUT[2], GENERIC[2]\nMOV OUT[0], IN[0]\nEND\n", V,
               ShaderError::BadArgument);
  expect_error("kill in a vertex program", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nKILL\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("undeclared temp", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0]\nMOV OUT[0], TEMP[3]\nEND\n", V, ShaderError::BadArgument);
  expect_error("undeclared input", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[4]\nEND\n", V, ShaderError::BadArgument);
  expect_error("undeclared const", "VERT\nDCL OUT[0], POSITION\nDCL CONST[0]\nMOV OUT[0], CONST[2]\nEND\n", V, ShaderError::BadArgument);
  expect_error("undeclared output", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[3], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("undeclared immediate", "VERT\nDCL OUT[0], POSITION\nMOV OUT[0], IMM[2]\nEND\n", V, ShaderError::BadArgument);
  expect_error("undeclared sampler", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SVIEW[1], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[1], 2D\nEND\n", F,
               ShaderError::BadArgument);
  expect_error("else without if", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nELSE\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::Parse);
  expect_error("endif without if", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nENDIF\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::Parse);
  expect_error("end inside if", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nIF IN[0].xxxx\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::Parse);
  expect_error("fragment output", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], GENERIC[0]\nMOV OUT[0], IN[0]\nEND\n", F, ShaderError::Unsupported);
  expect_error("fragment input", "FRAG\nDCL IN[0], GENERIC[40], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", F, ShaderError::Unsupported);
  expect_error("wrong stage", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("compute", "VERT\nDCL OUT[0], POSITION\nEND\n", ShaderBackendStage::Compute, ShaderError::BadArgument);
  expect_error("empty", "", V, ShaderError::BadArgument);
  expect_error("not midgard", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::BadArgument, 0x0900);

  // Register pressure: 16 vec4 values and a sum live at once (68 scalars) do not fit the 16 work registers (64 scalars, section 11.3: 24 less the
  // pushed rows, at most 16); there is no spilling.
  std::string pressure = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..16]\n";
  for (uint32_t k = 0; k < 16; ++k) pressure += "MUL TEMP[" + std::to_string(k) + "], IN[0], IN[0].yzwx\n";
  pressure += "MOV TEMP[16], IN[0]\n";
  for (uint32_t k = 0; k < 16; ++k) pressure += "ADD TEMP[16], TEMP[16], TEMP[" + std::to_string(k) + "]\n";
  pressure += "MOV OUT[0], TEMP[16]\nEND\n";
  expect_error("register pressure", pressure.c_str(), V, ShaderError::TooLarge);
  // 14 vec4 temporaries live at once plus the sum: 15 registers of 16, with 2 viewport rows pushed.
  std::string fits = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..14]\n";
  for (uint32_t k = 0; k < 14; ++k) fits += "MUL TEMP[" + std::to_string(k) + "], IN[0], IN[0].yzwx\n";
  fits += "MOV TEMP[14], IN[0]\n";
  for (uint32_t k = 0; k < 14; ++k) fits += "ADD TEMP[14], TEMP[14], TEMP[" + std::to_string(k) + "]\n";
  fits += "MOV OUT[0], TEMP[14]\nEND\n";
  vertex_case("fourteen live temporaries", fits.c_str(), 2);
  // With 14 CONST rows pushed (16 push rows) only 8 work registers are left: the compile is tried again with 6 CONST rows pushed, the others
  // through the uniform buffer.
  std::string many = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..13]\nDCL TEMP[0..10]\n";
  for (uint32_t k = 0; k < 10; ++k) many += "MUL TEMP[" + std::to_string(k) + "], IN[0], CONST[" + std::to_string(k) + "]\n";
  many += "ADD OUT[1], CONST[13], CONST[12]\nMOV TEMP[10], IN[0]\n";
  for (uint32_t k = 0; k < 10; ++k) many += "ADD TEMP[10], TEMP[10], TEMP[" + std::to_string(k) + "]\n";
  many += "MOV OUT[0], TEMP[10]\nEND\n";
  vertex_case("constant rows through the buffer", many.c_str(), 2);
  {
    Compiled c;
    compile(many.c_str(), V, 0x0860, c);
    CHECK(c.error == ShaderError::None);
    CHECK(c.bin.metadata.target[mt::kUniformCount] == 8 && c.bin.metadata.target[mt::kUboRows] == 14);
    CHECK((c.bin.metadata.target[mt::kFlags] & mt::kFlagUbo) != 0);
    // Few registers needed: all 14 rows pushed.
    Compiled d;
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0..13]\nADD OUT[0], CONST[13], IN[0]\nEND\n", V, 0x0860, d);
    CHECK(d.error == ShaderError::None && d.bin.metadata.target[mt::kUniformCount] == 16 && d.bin.metadata.target[mt::kUboRows] == 0);
    CHECK(d.bin.metadata.target[mt::kWorkRegisters] <= 8);
  }
  vertex_case("constant row 40", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0..40]\nMAD OUT[0], CONST[40], IN[0], CONST[3]\nEND\n");

  // Products and options.
  {
    Compiled c;
    gpu::ShaderOptions options;
    options.target_revision = 0x0900;
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, 0x0860, c, options);
    CHECK(c.error == ShaderError::BadArgument);
    options.target_revision = 0x10750;
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, 0x0860, c, options);
    CHECK(c.error == ShaderError::BadArgument);
    options.target_revision = 0x0600;
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, 0x0860, c, options);
    CHECK(c.error == ShaderError::None && c.bin.metadata.target[mt::kProduct] == 0x0600 && c.bin.metadata.target[mt::kArchitecture] == 4);
    options.target_revision = 0;
    options.max_code_bytes = 64;
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, 0x0860, c, options);
    CHECK(c.error == ShaderError::TooLarge);
    options.max_code_bytes = 0;
    options.standalone = false;
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, 0x0860, c, options);
    CHECK(c.error == ShaderError::Unsupported);
  }
  {
    MaliIsaMidgardBackend t860(arena, 0x0860), t600(arena, 0x0600), g71(arena, 0x6000), none(arena, 0x0700);
    CHECK(t860.supports(V) && t860.supports(F) && !t860.supports(ShaderBackendStage::Compute) && !t860.supports(ShaderBackendStage::Geometry));
    CHECK(t600.supports(V) && !g71.supports(V) && !none.supports(F));
    CHECK(strcmp(t860.name(), "Mali Midgard (v4, v5)") == 0);
  }
  CHECK(midgard_varying_index(TgsiSemantic::Generic, 31).value_or(0) == 31 && !midgard_varying_index(TgsiSemantic::Generic, 32).has_value());
  CHECK(midgard_varying_index(TgsiSemantic::Color, 1).value_or(0) == 33 && midgard_varying_index(TgsiSemantic::Fog, 0).value_or(0) == 34);
  CHECK(!midgard_varying_index(TgsiSemantic::Position, 0).has_value() && !midgard_varying_index(TgsiSemantic::Fog, 1).has_value());
}

static void test_metadata() {
  const char* vs = R"(VERT
DCL IN[0]
DCL IN[1]
DCL IN[2]
DCL IN[3], VERTEXID
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[3]
DCL OUT[2], COLOR[0]
DCL OUT[3], PSIZE
DCL CONST[0..5]
MAD OUT[0], IN[0], CONST[5], IN[2]
U2F OUT[1], IN[3]
MOV OUT[2], CONST[1]
MOV OUT[3], IN[2].yyyy
END
)";
  for (const uint16_t product : kProducts) {
    Compiled c;
    compile(vs, ShaderBackendStage::Vertex, product, c);
    CHECK(c.error == ShaderError::None);
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.attributes_used == 0x5);   // IN[1] is never read, IN[3] is the special record 16
    CHECK(md.target[mt::kAttributeCount] == 17);
    CHECK(md.constant_rows == 6 && md.target[mt::kUniformCount] == 8 && md.uniform_count == 32 && c.bin.uniforms.count() == 32);
    for (uint32_t k = 0; k < c.bin.uniforms.count(); ++k) {
      const gpu::ShaderUniform& u = c.bin.uniforms[k];
      if (k < 8) {
        CHECK(u.kind == ((k % 4) < 3 ? gpu::ShaderUniform::Kind::Target : gpu::ShaderUniform::Kind::Literal));
        if (k % 4 < 3) CHECK(u.bits == (k < 4 ? midgard_uniform::kViewportScaleX : midgard_uniform::kViewportOffsetX) + k % 4);
      } else {
        CHECK(u.kind == gpu::ShaderUniform::Kind::Constant && u.index == (k - 8) / 4 && u.component == k % 4);
      }
    }
    CHECK(md.input_count == 4 && md.output_count == 4);
    CHECK(md.outputs[1].location == 6 && md.outputs[2].location == 35);
    CHECK(md.inputs[0].location == 0 && md.inputs[2].location == 2);
    CHECK(md.target[mt::kVaryingCount] == 36);
    CHECK(md.target[mt::kFlags] == mt::kFlagPointSize);
    CHECK(md.vector_registers == md.target[mt::kWorkRegisters]);
  }
  const char* fs = R"(FRAG
DCL IN[0], GENERIC[0], CONSTANT
DCL IN[1], POSITION
DCL IN[2], FACE
DCL OUT[0], COLOR
DCL OUT[1], POSITION
DCL SAMP[2]
DCL SVIEW[2], 2D, FLOAT
DCL TEMP[0]
TEX TEMP[0], IN[1], SAMP[2], 2D
MOV OUT[0], TEMP[0]
ADD OUT[0].x, IN[1], IN[2]
MOV OUT[1].z, IN[1].zzzz
KILL_IF IN[0]
END
)";
  for (const uint16_t product : kProducts) {
    Compiled c;
    compile(fs, ShaderBackendStage::Fragment, product, c);
    CHECK(c.error == ShaderError::None);
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.discards && md.writes_depth && md.color_outputs == 1 && md.samplers_used == 4);
    const uint32_t want = mt::kFlagDiscards | mt::kFlagWritesDepth | mt::kFlagFragCoord | mt::kFlagFrontFacing | mt::kFlagTextures;
    CHECK(md.target[mt::kFlags] == want);
    CHECK(md.inputs[0].flat && md.inputs[0].location == 3);
    CHECK(md.target[mt::kVaryingCount] == 4 && md.target[mt::kUniformCount] == 0 && c.bin.uniforms.count() == 0);
    // Fragment shaders keep r0 and r1 for the writeout: the work registers include them.
    CHECK((md.target[mt::kRegistersUsed] & 3) == 3);
  }
}

// Every allocation of a compile made to fail in turn: OutOfMemory, an empty result, nothing leaked; and in the end a success.
static void test_allocation_failures() {
  const char* fs = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL IN[1], POSITION
DCL OUT[0], COLOR
DCL OUT[1], COLOR[1]
DCL CONST[0..1]
DCL SAMP[0]
DCL SVIEW[0], 2D, FLOAT
DCL TEMP[0..1]
IMM[0] FLT32 { 0.5, 0.0, 0.0, 0.0 }
MUL TEMP[0], IN[0], CONST[1]
IF TEMP[0].xxxx
  KILL_IF -TEMP[0].yyyy
ELSE
  TEX TEMP[0], TEMP[0], SAMP[0], 2D
ENDIF
SLT TEMP[1], TEMP[0], IMM[0].xxxx
MOV OUT[0], TEMP[0]
MOV OUT[1], TEMP[1]
END
)";
  std::string vs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..13]\nDCL TEMP[0..10]\n";
  for (uint32_t k = 0; k < 10; ++k) vs += "MUL TEMP[" + std::to_string(k) + "], IN[0], CONST[" + std::to_string(k) + "]\n";
  vs += "ADD OUT[1], CONST[13], CONST[12]\nMOV TEMP[10], IN[0]\n";
  for (uint32_t k = 0; k < 10; ++k) vs += "ADD TEMP[10], TEMP[10], TEMP[" + std::to_string(k) + "]\n";
  vs += "MOV OUT[0], TEMP[10]\nEND\n";
  for (const char* program : {fs, vs.c_str()}) {
    const ShaderBackendStage stage = program == fs ? ShaderBackendStage::Fragment : ShaderBackendStage::Vertex;
    gpu::ShaderOptions options;
    options.color_targets = 2;
    // Parsed beforehand, so that the walk covers the back end's own allocations (the shared parser reports its own failures as Parse).
    gcn::TgsiShader parsed(arena);
    const char* message = nullptr;
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(arena, StringView(program, strlen(program)), &parsed, &message, &line));
    const uint64_t live = arena.live_heap_allocations();
    bool succeeded = false;
    uint32_t walked = 0;
    for (uint32_t n = 0; n < 20000 && !succeeded; ++n) {
      MaliIsaMidgardBackend backend(arena, 0x0820);
      gpu::ShaderSource source;
      source.stage = stage;
      source.parsed = &parsed;
      {
        gpu::ShaderBinary bin(arena);
        arena.fail_after(n);
        const ShaderError e = backend.compile(source, options, bin);
        arena.clear_failures();
        if (e == ShaderError::None) {
          succeeded = true;
          CHECK(bin.code.size() > 0);
        } else {
          if (e != ShaderError::OutOfMemory) printf("  allocation %u: %s (%s)\n", n, gpu::shader_error_name(e), bin.message);
          CHECK(e == ShaderError::OutOfMemory);
          CHECK(bin.code.size() == 0 && bin.uniforms.count() == 0);
          ++walked;
        }
      }
      CHECK(arena.live_heap_allocations() == live);
    }
    CHECK(succeeded && walked > 10);
  }
}

// Reentrancy: one backend object, compiles interleaved with different programs, results identical to fresh compiles.
static void test_reentrant() {
  const char* a = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMUL OUT[0], IN[0], IN[0]\nEND\n";
  const char* b = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
  Compiled first, second, again;
  compile(a, ShaderBackendStage::Vertex, 0x0750, first);
  compile(b, ShaderBackendStage::Fragment, 0x0750, second);
  compile(a, ShaderBackendStage::Vertex, 0x0750, again);
  CHECK(first.error == ShaderError::None && again.error == ShaderError::None && second.error == ShaderError::None);
  CHECK(first.bin.code.size() == again.bin.code.size() && memcmp(first.bin.code.view().data(), again.bin.code.view().data(), first.bin.code.size()) == 0);
  CHECK(second.bin.code.size() != first.bin.code.size() || memcmp(second.bin.code.view().data(), first.bin.code.view().data(), first.bin.code.size()) != 0);
}

// The model refuses what it does not know: a word it was not written for fails the run instead of being guessed.
static void test_model() {
  Compiled c;
  compile("FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", ShaderBackendStage::Fragment, 0x0860, c);
  CHECK(c.error == ShaderError::None);
  {
    MidgardCore core(arena, 0);
    CHECK(!core.run(c.bin.code.view().data(), c.bin.code.size()));   // record 3 not provided
    CHECK(!core.error.empty());
  }
  {
    MidgardCore core(arena, 0);
    MidgardCore::Varying v;
    v.flat = true;   // the program interpolates
    core.varyings_in[midgard_link::kFirstLinkedVarying] = v;
    CHECK(!core.run(c.bin.code.view().data(), c.bin.code.size()));
  }
  {
    MidgardCore core(arena, 0);
    core.varyings_in[midgard_link::kFirstLinkedVarying] = MidgardCore::Varying{};
    CHECK(core.run(c.bin.code.view().data(), c.bin.code.size()));
    CHECK(core.writeouts.size() == 1 && core.writeouts[0].argument == 0);
  }
  {
    std::vector<uint8_t> bad(c.bin.code.view().data(), c.bin.code.view().data() + c.bin.code.size());
    bad[0] = 0;   // tag 0
    MidgardCore core(arena, 0);
    CHECK(!core.run(bad.data(), bad.size()));
  }
}

int main() {
  test_vertex_programs();
  test_fragment_programs();
  test_random_programs();
  test_failures();
  test_metadata();
  test_allocation_failures();
  test_reentrant();
  test_model();
  printf("vertex runs %u, fragment runs %u\n", g_vertex_runs, g_fragment_runs);
  if (g_failed) {
    printf("MaliIsaMidgardBackendTest: %d of %d checks failed\n", g_failed, g_checks);
    return 1;
  }
  printf("MaliIsaMidgardBackendTest: all passed (%d checks)\n", g_checks);
  return 0;
}
