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

// Host tests of the Bifrost back end (MaliIsaBifrostBackend): TGSI vertex and fragment programs are compiled for the seven Bifrost chips, run on
// the clause-level model (FakeMaliIsaBifrostCore.hpp, on the fixed-function and the blend-shader path) and compared with a CPU interpreter of the
// TGSI program; every program is decoded and checked again by validate_program and the disassembler; metadata and target words are checked;
// failure paths (parse errors, unsupported operations, the G71 transcendentals, wrong stage, limits, register pressure) and an allocation failure
// at every point are walked.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliIsaBifrostCore.hpp"
#include "FakeMaliIsaTgsiReference.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaTables.hpp"

using namespace hardware;
using namespace hardware::mali_isa;
using gcn::TgsiSemantic;
using gpu::ShaderBackendStage;
using gpu::ShaderError;
using maliisatest::bitsf;
using maliisatest::fbits;
namespace bf = hardware::mali_isa::bifrost;
namespace bt = hardware::mali_isa::bifrost_target;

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

// G71, G72, G51, G31, G76, G52, G52 r1 (section 1: arch major, minor, product major in bits 31:28, 27:24, 19:16).
static const uint32_t kChips[] = {0x60000000u, 0x62010000u, 0x70000000u, 0x70030000u, 0x72010000u, 0x72020000u, 0x74020000u};
static const uint32_t kG71 = 0x60000000u, kG76 = 0x72010000u;
static const Codec kBifrost(table::kBifrostTables);
static drivertest::DmaArena arena;

static uint64_t g_seed = 0x9E3779B97F4A7C15ull;
static uint64_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return g_seed;
}
static float random_float(float lo, float hi) { return lo + (hi - lo) * static_cast<float>(next_random() % 1000001) / 1000000.0f; }

using maliisatest::close;
using maliisatest::Reference;

// ---- compiling and running

struct Compiled {
  Compiled() : bin(arena) {}
  gpu::ShaderBinary bin;
  ShaderError error = ShaderError::None;
};

static void compile(const char* text, ShaderBackendStage stage, uint32_t gpu_id, Compiled& c, const gpu::ShaderOptions& options = gpu::ShaderOptions()) {
  MaliIsaBifrostBackend backend(arena, gpu_id);
  gpu::ShaderSource source;
  source.stage = stage;
  source.text = StringView(text, strlen(text));
  c.error = backend.compile(source, options, c.bin);
}

// The program decoded again from its bytes: clause rules (validate_program, with the chip's quirks and the first-clause waits of the target
// words), the disassembly, and the clause and tuple counts of the target words.
static void check_program(const Compiled& c, uint32_t gpu_id, const char* what) {
  const GpuId gpu = decode_gpu_id(gpu_id);
  const uint8_t arch = gpu.table_arch;
  const gpu::ShaderMetadata& md = c.bin.metadata;
  List<bf::ProgramClause> program(arena);
  const ConstByteView code = c.bin.code.view();
  const bf::ProgramDecode d = bf::decode_program(ArrayView<const uint8_t>(code.data(), code.size()), program);
  CHECK(d.status == bf::ProgramStatus::Ok);
  if (d.status != bf::ProgramStatus::Ok) return;
  std::vector<bf::Clause> clauses;
  std::vector<uint8_t> sr_counts;
  uint32_t tuples = 0;
  for (const bf::ProgramClause& pc : program) {
    clauses.push_back(pc.clause);
    tuples += pc.clause.tuple_count;
    const bf::TupleInfo t = bf::analyze_tuple(kBifrost, arch, pc.clause.tuples[pc.clause.tuple_count - 1], pc.clause.tuple_count == 1);
    // BLEND reads four colour registers; TEXC's range holds its four results.
    const bool four = t.add.valid && t.add.row != nullptr && (t.add.row->message_type == bf::message::kBlend || t.add.row->message_type == bf::message::kTexture);
    sr_counts.push_back(four ? 4 : 0);
  }
  CHECK(md.target[bt::kClauses] == clauses.size() && md.target[bt::kTuples] == tuples);
  bf::ValidateOptions vo;
  vo.quirks = gpu.quirks;
  vo.first_clause_waits = static_cast<uint8_t>(md.target[bt::kFirstClauseWaits]);
  vo.sr_counts = ArrayView<const uint8_t>(sr_counts.data(), sr_counts.size());
  const bf::ScheduleCheck check = bf::validate_program(kBifrost, arch, ArrayView<const bf::Clause>(clauses.data(), clauses.size()), vo);
  if (check.error != bf::ScheduleError::None)
    printf("  %s on %08x: clause %u tuple %u breaks %s\n", what, gpu_id, check.clause, check.tuple, bf::schedule_error_name(check.error));
  CHECK(check.error == bf::ScheduleError::None);
  std::vector<char> buffer(code.size() * 64 + 256);
  TextWriter out(ArrayView<char>(buffer.data(), buffer.size()));
  CHECK(bf::disassemble_program(kBifrost, arch, ArrayView<const uint8_t>(code.data(), code.size()), arena, out).status == bf::ProgramStatus::Ok);
  CHECK(!out.overflow() && out.text().size() > 0);
  // v6 cannot carry first-clause waits; v7 carries them in renderer state bits 30 and 31.
  if (gpu.arch_major == 6) CHECK(md.target[bt::kFirstClauseWaits] == 0 && md.target[bt::kRendererStateWaitBits] == 0);
  else CHECK(md.target[bt::kRendererStateWaitBits] == bf::renderer_state_wait_bits(arch, static_cast<uint8_t>(md.target[bt::kFirstClauseWaits])).value());
}

static void fill_consts(Reference& ref, maliisatest::BifrostCore& core, uint32_t rows) {
  ref.consts.assign(rows * 4u + 4, 0);
  for (uint32_t k = 0; k < rows * 4; ++k) ref.consts[k] = fbits(random_float(-2.0f, 2.0f));
  core.uniforms.assign(ref.consts.begin(), ref.consts.begin() + rows * 4);
  if (core.uniforms.size() % 2) core.uniforms.push_back(0);
}

static uint32_t output_record(TgsiSemantic sem, uint32_t index) {
  if (sem == TgsiSemantic::Position) return bifrost_link::kPositionRecord;
  if (sem == TgsiSemantic::PointSize) return bifrost_link::kPointSizeRecord;
  const Optional<uint32_t> r = bifrost_varying_record(sem, index);
  return r.has_value() ? r.value() : 0xFFFFFFFFu;
}

// Texels: a function of the coordinates the target has and of the LOD or bias, the same for the reference and the model. The bias is taken as
// the signed 8.8 fixed-point number TEXC receives (clamped to [-16, 16], truncated), so that the reference's exact float and the model's
// fixed-point value give the same texel. The layer of an array target is the coordinate rounded to the nearest (ties to even), at least 0.
static maliisatest::SampleFunction sampler_for(const gcn::TgsiShader& shader) {
  uint8_t targets[gcn::TgsiShader::kMaxSamplers];
  for (uint32_t s = 0; s < gcn::TgsiShader::kMaxSamplers; ++s) targets[s] = shader.sampler_target[s];
  return [targets](uint32_t s, const float* c, float bias, float* rgba) {
    const uint8_t t = s < gcn::TgsiShader::kMaxSamplers ? targets[s] : gcn::TgsiShader::kTarget2D;
    auto layer = [](float v) { return isnan(v) || v <= 0.0f ? 0.0f : rintf(v); };
    float x = c[0], y = 0.0f, z = 0.0f, l = 0.0f;
    if (t == gcn::TgsiShader::kTarget1DArray) l = layer(c[1]);
    if (t == gcn::TgsiShader::kTarget2D || t == gcn::TgsiShader::kTarget3D || t == gcn::TgsiShader::kTarget2DArray) y = c[1];
    if (t == gcn::TgsiShader::kTarget3D) z = c[2];
    if (t == gcn::TgsiShader::kTarget2DArray) l = layer(c[2]);
    const float clamped = bias < -16.0f ? -16.0f : bias > 16.0f ? 16.0f : bias;
    const float lod = truncf(clamped * 256.0f) / 256.0f;
    rgba[0] = x * 0.5f + static_cast<float>(s);
    rgba[1] = y - z * 0.25f + l * 3.0f;
    rgba[2] = x * y + 0.125f * static_cast<float>(s) - l;
    rgba[3] = lod + 1.0f;
  };
}

// Compiles and runs a vertex program on every chip with `runs` random inputs; integer inputs (`integer_inputs`: bit k for IN[k]) get small random
// integers. `transcendental`: the program needs FRCP, FRSQ or FEXP, which Mali-G71 does not have (compile must refuse it there).
static void vertex_case(const char* name, const char* text, uint32_t runs = 4, uint32_t integer_inputs = 0, float lo = -4.0f, float hi = 4.0f,
                        bool transcendental = false) {
  for (const uint32_t gpu_id : kChips) {
    Compiled c;
    compile(text, ShaderBackendStage::Vertex, gpu_id, c);
    if (transcendental && gpu_id == kG71) {
      CHECK(c.error == ShaderError::Unsupported);
      continue;
    }
    if (c.error != ShaderError::None) printf("  %s on %08x: %s (%s, line %u)\n", name, gpu_id, gpu::shader_error_name(c.error), c.bin.message, c.bin.line);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    gcn::TgsiShader shader(arena);
    const char* message = nullptr;
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(arena, StringView(text, strlen(text)), &shader, &message, &line));
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.target[bt::kGpuId] == gpu_id && md.target[bt::kArchitecture] == decode_gpu_id(gpu_id).table_arch);
    CHECK(md.code_alignment == 128 && md.code_bytes == c.bin.code.size() && md.code_bytes % 16 == 0);
    CHECK(md.uniform_count == md.constant_rows * 4 && c.bin.uniforms.count() == md.uniform_count);
    check_program(c, gpu_id, name);

    for (uint32_t run = 0; run < runs; ++run) {
      Reference ref(shader);
      maliisatest::BifrostCore core(kBifrost, decode_gpu_id(gpu_id).table_arch);
      const uint32_t vid = static_cast<uint32_t>(next_random() % 1000), iid = static_cast<uint32_t>(next_random() % 8);
      ref.in.assign(shader.inputs * 4u + 4, 0);
      for (uint32_t k = 0; k < shader.inputs; ++k) {
        for (uint32_t comp = 0; comp < 4; ++comp) {
          uint32_t value = integer_inputs >> k & 1 ? static_cast<uint32_t>(next_random() % 200) - 100u : fbits(random_float(lo, hi));
          if (shader.input_semantic[k] == TgsiSemantic::VertexId) value = vid;
          if (shader.input_semantic[k] == TgsiSemantic::Instance) value = iid;
          ref.in[k * 4 + comp] = value;
        }
      }
      fill_consts(ref, core, shader.consts);
      core.preload_vertex(vid, iid);
      ref.sample = core.sample = sampler_for(shader);
      core.first_clause_waits = static_cast<uint8_t>(md.target[bt::kFirstClauseWaits]);
      core.attributes.assign(shader.inputs, std::vector<uint32_t>(4, 0));
      for (uint32_t k = 0; k < shader.inputs; ++k)
        for (uint32_t comp = 0; comp < 4; ++comp) core.attributes[k][comp] = ref.in[k * 4 + comp];
      ref.run();
      const bool ran = core.run(c.bin.code.view().data(), c.bin.code.size());
      if (!ran) printf("  %s on %08x: %s\n", name, gpu_id, core.error.c_str());
      CHECK(ran);
      if (!ran) return;
      CHECK(core.stored.size() == shader.outputs);
      for (uint32_t k = 0; k < shader.outputs; ++k) {
        const uint32_t record = output_record(shader.output_semantic[k], shader.output_semantic_index[k]);
        auto it = core.stored.find(record);
        CHECK(it != core.stored.end());
        if (it == core.stored.end()) continue;
        const uint32_t components = record == bifrost_link::kPointSizeRecord ? 1 : 4;
        CHECK(it->second.size() == components);
        for (uint32_t comp = 0; comp < components && comp < it->second.size(); ++comp) {
          const uint32_t got = it->second[comp], want = ref.outs[k * 4 + comp];
          if (!close(got, want))
            printf("  %s on %08x: OUT[%u].%c = %08x (%g), want %08x (%g)\n", name, gpu_id, k, "xyzw"[comp], got, bitsf(got), want, bitsf(want));
          CHECK(close(got, want));
        }
      }
    }
  }
}

struct FragmentSetup {
  uint32_t color_targets = 1;
};

static void fragment_case(const char* name, const char* text, uint32_t runs = 4, const FragmentSetup& setup = FragmentSetup()) {
  for (const uint32_t gpu_id : kChips) {
    Compiled c;
    gpu::ShaderOptions options;
    options.color_targets = setup.color_targets;
    compile(text, ShaderBackendStage::Fragment, gpu_id, c, options);
    if (c.error != ShaderError::None) printf("  %s on %08x: %s (%s, line %u)\n", name, gpu_id, gpu::shader_error_name(c.error), c.bin.message, c.bin.line);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    gcn::TgsiShader shader(arena);
    const char* message = nullptr;
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(arena, StringView(text, strlen(text)), &shader, &message, &line));
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.stage == ShaderBackendStage::Fragment);
    CHECK((md.target[bt::kPreloadBits] & 0x80) != 0);   // the coverage r60 (bit 7): ATEST reads it
    check_program(c, gpu_id, name);

    for (uint32_t run = 0; run < runs; ++run) {
      for (const bool shader_path : {false, true}) {
        Reference ref(shader);
        maliisatest::BifrostCore core(kBifrost, decode_gpu_id(gpu_id).table_arch);
        const uint32_t px = static_cast<uint32_t>(next_random() % 4096), py = static_cast<uint32_t>(next_random() % 4096);
        const bool back = (next_random() & 1) != 0;
        const uint32_t coverage = 0xF;
        core.preload_fragment(px, py, back, coverage);
        core.frag_z = fbits(random_float(0, 1));
        core.frag_w = fbits(random_float(0.5f, 4));
        core.blend_shader_path = shader_path;
        core.first_clause_waits = static_cast<uint8_t>(md.target[bt::kFirstClauseWaits]);
        core.records.assign(bifrost_link::kRecords, std::vector<uint32_t>(4, 0));
        for (std::vector<uint32_t>& record : core.records)
          for (uint32_t& value : record) value = fbits(random_float(-2.0f, 2.0f));
        ref.in.assign(shader.inputs * 4u + 4, 0);
        for (uint32_t k = 0; k < shader.inputs; ++k) {
          const TgsiSemantic sem = shader.input_semantic[k];
          if (sem == TgsiSemantic::Position) {
            ref.in[k * 4 + 0] = fbits(static_cast<float>(px) + 0.5f);
            ref.in[k * 4 + 1] = fbits(static_cast<float>(py) + 0.5f);
            ref.in[k * 4 + 2] = core.frag_z;
            ref.in[k * 4 + 3] = core.frag_w;
          } else if (sem == TgsiSemantic::Face) {
            ref.in[k * 4 + 0] = fbits(back ? -1.0f : 1.0f);
          } else {
            const Optional<uint32_t> record = bifrost_varying_record(sem, shader.input_semantic_index[k]);
            CHECK(record.has_value());
            if (record.has_value())
              for (uint32_t comp = 0; comp < 4; ++comp) ref.in[k * 4 + comp] = core.records[record.value()][comp];
          }
        }
        fill_consts(ref, core, shader.consts);
        ref.sample = core.sample = sampler_for(shader);
        ref.run();
        const bool ran = core.run(c.bin.code.view().data(), c.bin.code.size());
        if (!ran) printf("  %s on %08x: %s\n", name, gpu_id, core.error.c_str());
        CHECK(ran);
        if (!ran) return;
        CHECK(core.discarded == ref.discarded);
        // Every linked input was read once with the interpolation its declaration names.
        for (uint32_t k = 0; k < shader.inputs; ++k) {
          const Optional<uint32_t> record = bifrost_varying_record(shader.input_semantic[k], shader.input_semantic_index[k]);
          if (!record.has_value()) continue;
          const bool flat = shader.input_flat[k];
          CHECK((flat ? core.flat_reads : core.smooth_reads).count(record.value()) == 1);
          CHECK((flat ? core.smooth_reads : core.flat_reads).count(record.value()) == 0);
        }
        if (ref.discarded) continue;
        for (uint32_t rt = 0; rt < setup.color_targets; ++rt) {
          int32_t k = -1;
          for (uint32_t o = 0; o < shader.outputs; ++o)
            if (shader.output_semantic[o] == TgsiSemantic::Color && shader.output_semantic_index[o] == (shader.color0_writes_all_cbufs ? 0 : rt))
              k = static_cast<int32_t>(o);
          CHECK(((core.blended >> rt) & 1) == (k >= 0 ? 1u : 0u));
          if (k < 0) continue;
          CHECK(((md.color_outputs >> rt) & 1) == 1);
          CHECK(core.coverage_at_blend[rt] == coverage);
          for (uint32_t comp = 0; comp < 4; ++comp) {
            const uint32_t got = core.colour[rt][comp], want = ref.outs[static_cast<uint32_t>(k) * 4 + comp];
            if (!close(got, want))
              printf("  %s on %08x (%s path): RT%u.%c = %08x (%g), want %08x (%g)\n", name, gpu_id, shader_path ? "shader" : "fixed", rt, "xyzw"[comp],
                     got, bitsf(got), want, bitsf(want));
            CHECK(close(got, want));
          }
        }
        for (uint32_t o = 0; o < shader.outputs; ++o) {
          if (shader.output_semantic[o] != TgsiSemantic::Position) continue;
          CHECK(core.wrote_depth && md.writes_depth);
          CHECK(close(core.depth, ref.outs[o * 4 + 2]));
        }
      }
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
  vertex_case("position only", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
MOV OUT[0], IN[0]
END
)");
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
CMP OUT[2], IN[0], IN[1], IN[2]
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
  vertex_case("scalar functions", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
DCL TEMP[0]
RCP OUT[0].x, IN[0].y
RSQ OUT[0].yz, IN[0].x
SQRT OUT[0].w, |IN[0].z|
EX2 OUT[1], IN[0].w
DIV OUT[2], IN[0], IN[0].wzyx
END
)",
              6, 0, 0.25f, 3.0f, true);
  vertex_case("logarithm power sine cosine", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
LG2 OUT[0].xy, IN[0].z
POW OUT[0].zw, IN[0].x, IN[0].y
SIN OUT[1].xz, IN[0].w
COS_SAT OUT[1].yw, -IN[0].y
LG2_SAT OUT[2].x, |IN[0].x|
POW OUT[2].y, IN[0].w, -IN[0].z
SIN OUT[2].z, -|IN[0].w|
COS OUT[2].w, IN[0].z
END
)",
              8, 0, 0.25f, 3.0f, true);
  // SIN and COS are arithmetic only, so Mali-G71 runs them too.
  vertex_case("sine cosine range", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
SIN OUT[1].x, IN[0].x
COS OUT[1].y, IN[0].y
COS_SAT OUT[1].z, IN[0].z
SIN OUT[1].w, -|IN[0].w|
MOV OUT[0], IN[0]
END
)",
              12, 0, -40.0f, 40.0f);
  vertex_case("logarithm range", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
LG2 OUT[0].x, |IN[0].x|
LG2 OUT[0].y, IN[0].y
LG2 OUT[0].z, IN[0].z
LG2 OUT[0].w, -IN[0].w
END
)",
              12, 0, -40.0f, 40.0f, true);
  // Every special input of LG2 (zero, -0, a negative number, infinities, NaN, denormals, the largest float, values around the sqrt(2) fold) and
  // of SIN/COS (infinity, NaN, multiples of pi/2).
  vertex_case("logarithm special values", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
DCL OUT[3], GENERIC[2]
DCL OUT[4], GENERIC[3]
IMM[0] UINT32 { 0, 2147483648, 3212836864, 2139095040 }
IMM[1] UINT32 { 4286578688, 2143289344, 1, 4194304 }
IMM[2] UINT32 { 2139095039, 1068827891, 1068827890, 8388608 }
IMM[3] FLT32 { 1.0, 0.5, 1.5707963, 3.1415927 }
LG2 OUT[1].x, IMM[0].xxxx
LG2 OUT[1].y, IMM[0].yyyy
LG2 OUT[1].z, IMM[0].zzzz
LG2 OUT[1].w, IMM[0].wwww
LG2 OUT[2].x, IMM[1].xxxx
LG2 OUT[2].y, IMM[1].yyyy
LG2 OUT[2].z, IMM[1].zzzz
LG2 OUT[2].w, IMM[1].wwww
LG2 OUT[3].x, IMM[2].xxxx
LG2 OUT[3].y, IMM[2].yyyy
LG2 OUT[3].z, IMM[2].zzzz
LG2 OUT[3].w, IMM[2].wwww
SIN OUT[4].x, IMM[0].wwww
COS OUT[4].y, IMM[1].yyyy
SIN OUT[4].z, IMM[3].wwww
COS OUT[4].w, IMM[3].zzzz
LG2 OUT[0].x, IMM[3].xxxx
LG2 OUT[0].y, IMM[3].yyyy
POW OUT[0].z, IMM[0].xxxx, IMM[3].yyyy
POW OUT[0].w, IMM[3].yyyy, IMM[0].xxxx
END
)",
              1, 0, -4.0f, 4.0f, true);
  vertex_case("ex2 range", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
EX2 OUT[0].x, IN[0].x
EX2 OUT[0].y, -IN[0].y
EX2 OUT[0].zw, |IN[0].z|
END
)",
              8, 0, -20.0f, 20.0f, true);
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
UADD OUT[0], IN[0], IN[1]
UMUL OUT[1], IN[0], IN[1]
UMUL_HI OUT[2], IN[0], IMM[1].yyyy
UMAD OUT[3], IN[0], IN[1], IMM[1].xxxx
INEG OUT[4].xy, IN[0]
IMAX OUT[4].zw, IN[0], IN[1]
IMIN TEMP[0].xy, IN[0], IN[1]
UMAX TEMP[0].zw, IN[0], IN[1]
XOR OUT[5], TEMP[0], IMM[1].zzzz
SHL TEMP[1].x, IN[0], IMM[0].xxxx
USHR TEMP[1].y, IN[0], IMM[0].zzzz
ISHR TEMP[1].z, IN[0], IN[1]
NOT TEMP[1].w, IN[1]
OR OUT[6], TEMP[1], IMM[0].wwww
END
)",
              6, 3);
  vertex_case("integer compare convert", R"(VERT
DCL IN[0]
DCL IN[1]
DCL IN[2]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
DCL OUT[3], GENERIC[2]
DCL TEMP[0]
USEQ OUT[0].x, IN[0], IN[0]
USNE OUT[0].y, IN[0], IN[1]
USLT OUT[0].z, IN[0], IN[1]
USGE OUT[0].w, IN[0], IN[1]
ISLT OUT[1].xy, IN[0], IN[1]
ISGE OUT[1].zw, IN[0], IN[1]
I2F OUT[2].xy, IN[0]
U2F OUT[2].zw, IN[1]
F2I TEMP[0].xy, IN[2]
F2U TEMP[0].zw, |IN[2]|
UCMP OUT[3], IN[0], TEMP[0], IN[1]
UMIN OUT[3].w, IN[0], IN[1]
END
)",
              6, 3);
  vertex_case("four-register select", R"(VERT
DCL IN[0]
DCL IN[1]
DCL IN[2]
DCL IN[3]
DCL OUT[0], POSITION
UCMP OUT[0], IN[0], IN[1], IN[2]
IMAX OUT[0].w, IN[3], IN[2]
END
)",
              6, 15);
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
IMM[1] UINT32 { 1, 0, 0, 0 }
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
IF IN[1].zzzz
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
  vertex_case("many constants", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL TEMP[0..1]
IMM[0] FLT32 { 0.125, 1.25, -3.5, 1000.0 }
IMM[1] FLT32 { 0.3, -0.7, 9.0, 0.0625 }
IMM[2] FLT32 { 17.0, 0.001, -64.0, 3.0 }
MAD TEMP[0], IN[0], IMM[0], IMM[1]
MAD TEMP[1], TEMP[0], IMM[2], IMM[0].wzyx
MAD TEMP[0], TEMP[1], IMM[1].yxwz, IMM[2].zwxy
ADD OUT[0], TEMP[0], IMM[2]
MUL OUT[1], TEMP[1], IMM[1].wwzz
END
)");
  vertex_case("vertex texturing", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
DCL OUT[3], GENERIC[2]
DCL OUT[4], GENERIC[3]
DCL SAMP[0]
DCL SAMP[2]
DCL SAMP[5]
DCL SAMP[15]
DCL SVIEW[0], 2D, FLOAT
DCL SVIEW[2], 3D, FLOAT
DCL SVIEW[5], 1D, FLOAT
DCL SVIEW[15], 2D_ARRAY, FLOAT
DCL TEMP[0]
TEX OUT[1], IN[0], SAMP[0], 2D
TEX TEMP[0], -IN[0].zyxw, SAMP[2], 3D
MOV OUT[2].xw, TEMP[0]
ADD OUT[2].yz, TEMP[0], TEMP[0].wwww
TXL OUT[3], IN[0].yxzw, SAMP[5], 1D
TXL OUT[4], IN[0].xywz, SAMP[15], 2D_ARRAY
MOV OUT[0], IN[0]
END
)",
              4, 0, -20.0f, 20.0f);
  vertex_case("high varying records and point size", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[20]
DCL OUT[2], GENERIC[31]
DCL OUT[3], PSIZE
DCL OUT[4], GENERIC[14]
IMM[0] FLT32 { 2.0, 1.0, 0.0, 0.0 }
MOV OUT[0], IN[0]
MUL OUT[1], IN[0], IMM[0].xxxx
ADD OUT[2], IN[0], IMM[0].yyyy
MOV OUT[3], IN[0].wwww
MOV OUT[4], IN[0].zyxw
END
)");
}

static void test_fragment_programs() {
  fragment_case("interpolated colour", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
MOV OUT[0], IN[0]
END
)");
  fragment_case("constant colour", R"(FRAG
DCL OUT[0], COLOR
IMM[0] FLT32 { 0.25, 0.5, 0.75, 1.0 }
MOV OUT[0], IMM[0]
END
)");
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
  fragment_case("branch to the end", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL TEMP[0]
IMM[0] FLT32 { 0.0, 1.0, 0.0, 0.0 }
MOV TEMP[0], IN[0]
SLT TEMP[0].x, IN[0].yyyy, IMM[0].xxxx
IF TEMP[0].xxxx
  MOV TEMP[0].yz, IMM[0].yyyy
ENDIF
MOV OUT[0], TEMP[0]
END
)",
                12);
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
DCL TEMP[0..3]
MOV TEMP[2], IN[1]
TEX TEMP[0], IN[0], SAMP[0], 2D
TXB TEMP[1], IN[1], SAMP[3], 3D
TEX TEMP[2].yw, |IN[1].wzyx|, SAMP[1], 1D
TXL_SAT TEMP[3], -IN[0].wzyx, SAMP[0], 2D
ADD TEMP[0], TEMP[0], TEMP[1]
MAD TEMP[0], TEMP[2], TEMP[0], IN[0]
ADD OUT[0], TEMP[0], TEMP[3]
END
)",
                4);
  // Array layers: rounded to the nearest (ties to even), negative layers 0; the LOD or bias goes before the layer in the staging registers.
  fragment_case("array textures", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL SAMP[0]
DCL SAMP[4]
DCL SVIEW[0], 2D_ARRAY, FLOAT
DCL SVIEW[4], 1D_ARRAY, FLOAT
DCL TEMP[0..3]
IMM[0] FLT32 { 2.5, 3.5, -0.75, 6.0 }
MUL TEMP[3], IN[0], IMM[0].wwww
TEX TEMP[0], TEMP[3], SAMP[0], 2D_ARRAY
TXB TEMP[1], TEMP[3].yxzw, SAMP[4], 1D_ARRAY
TXL TEMP[2], IMM[0].xyxz, SAMP[0], 2D_ARRAY
TEX TEMP[3].xz, IMM[0].zyxw, SAMP[4], 1D_ARRAY
ADD TEMP[0], TEMP[0], TEMP[1]
MAD TEMP[0], TEMP[2], TEMP[0], TEMP[3]
MOV OUT[0], TEMP[0]
END
)",
                8);
  // A bias or LOD past the 8.8 range is clamped to [-16, 16].
  fragment_case("texture bias range", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL SAMP[0]
DCL SVIEW[0], 2D, FLOAT
DCL TEMP[0..1]
IMM[0] FLT32 { 40.0, -40.0, 15.99, -0.004 }
MUL TEMP[1], IN[0], IMM[0]
TXB TEMP[0].x, TEMP[1].xyzx, SAMP[0], 2D
TXB TEMP[0].y, TEMP[1].xyzy, SAMP[0], 2D
TXL TEMP[0].z, TEMP[1].xyzz, SAMP[0], 2D
TXL TEMP[0].w, IMM[0].wzyw, SAMP[0], 2D
MOV OUT[0], TEMP[0].wzyx
END
)",
                6);
  fragment_case("texture into its own coordinates", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL SAMP[0]
DCL SVIEW[0], 2D, FLOAT
DCL TEMP[0]
MOV TEMP[0], IN[0]
TEX TEMP[0], TEMP[0], SAMP[0], 2D
TXB TEMP[0], TEMP[0].yxzw, SAMP[0], 2D
IF TEMP[0].xxxx
  TEX TEMP[0], TEMP[0].zwxy, SAMP[0], 2D
ENDIF
KILL_IF TEMP[0].xxxx
MOV OUT[0], TEMP[0]
END
)",
                8);
  fragment_case("texture from constants and uniforms", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL CONST[0]
DCL SAMP[1]
DCL SAMP[2]
DCL SVIEW[1], 1D, FLOAT
DCL SVIEW[2], 3D, FLOAT
DCL TEMP[0..1]
IMM[0] FLT32 { 0.25, 0.5, 0.75, 1.5 }
TEX TEMP[0], IMM[0], SAMP[2], 3D
TXB TEMP[1], CONST[0], SAMP[1], 1D
KILL_IF -IN[0].xxxx
ADD OUT[0], TEMP[0], TEMP[1]
END
)",
                6);
  fragment_case("depth", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
DCL OUT[1], POSITION
MOV OUT[0], IN[0]
MOV_SAT OUT[1].z, IN[0].wwww
END
)");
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
                4, three);
  fragment_case("colour 0 to every target", R"(FRAG
PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
MOV OUT[0], IN[0].wzyx
END
)",
                4, three);
  FragmentSetup two;
  two.color_targets = 2;
  fragment_case("a target without a colour", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR[1]
MOV OUT[0], IN[0]
END
)",
                4, two);
  fragment_case("no colour output", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL TEMP[0]
KILL_IF IN[0]
END
)");
}

// Random straight-line float programs over four temporaries, compared with the reference.
static void test_random_programs() {
  static const char* kBinary[] = {"ADD", "SUB", "MUL", "MAX", "MIN", "SLT", "SGE", "SEQ", "SNE", "DP3", "DP4", "XPD", "DP2"};
  static const char* kUnary[] = {"MOV", "ABS", "NEG", "FRC", "FLR", "CEIL", "TRUNC", "ROUND", "SSG"};
  static const char* kTernary[] = {"MAD", "LRP", "CMP"};
  static const char kComp[] = "xyzw";
  for (uint32_t program = 0; program < 24; ++program) {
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
      std::string op;
      std::string line;
      if (kind == 0) {
        op = kUnary[next_random() % (sizeof(kUnary) / sizeof(kUnary[0]))];
        line = op + (next_random() % 6 == 0 ? "_SAT " : " ") + dst + ", " + source();
      } else if (kind == 1) {
        op = kBinary[next_random() % (sizeof(kBinary) / sizeof(kBinary[0]))];
        line = op + (next_random() % 6 == 0 ? "_SAT " : " ") + dst + ", " + source() + ", " + source();
      } else {
        op = kTernary[next_random() % (sizeof(kTernary) / sizeof(kTernary[0]))];
        line = op + (next_random() % 6 == 0 ? "_SAT " : " ") + dst + ", " + source() + ", " + source() + ", " + source();
      }
      text += line + "\n";
    }
    text += "MOV OUT[0], TEMP[0]\nADD OUT[1], TEMP[1], TEMP[2]\nMUL OUT[1].w, TEMP[3], TEMP[0]\nEND\n";
    char name[32];
    snprintf(name, sizeof(name), "random %u", program);
    const int before = g_failed;
    vertex_case(name, text.c_str(), 2, 0, -3.0f, 3.0f);
    if (g_failed != before) printf("%s", text.c_str());
  }
}

static void expect_error(const char* name, const char* text, ShaderBackendStage stage, ShaderError want, uint32_t gpu_id = kG76, uint32_t line = 0) {
  Compiled c;
  compile(text, stage, gpu_id, c);
  if (c.error != want) printf("  %s: %s (%s), want %s\n", name, gpu::shader_error_name(c.error), c.bin.message, gpu::shader_error_name(want));
  CHECK(c.error == want);
  CHECK(c.bin.message != nullptr && c.bin.message[0] != 0);
  CHECK(c.bin.code.size() == 0 && c.bin.uniforms.count() == 0);
  if (line) CHECK(c.bin.line == line);
}

static void test_failures() {
  const ShaderBackendStage V = ShaderBackendStage::Vertex, F = ShaderBackendStage::Fragment;
  expect_error("parse", "VERT\nDCL OUT[0], POSITION\nBOGUS OUT[0], IN[0]\nEND\n", V, ShaderError::Parse);
  expect_error("cube texture", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE, FLOAT\nTEX OUT[0], IN[0], SAMP[0], CUBE\nEND\n",
               F, ShaderError::Unsupported, kG76, 6);
  expect_error("cube array texture",
               "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE_ARRAY, FLOAT\nTEX OUT[0], IN[0], SAMP[0], CUBE_ARRAY\nEND\n",
               F, ShaderError::Unsupported, kG76, 6);
  expect_error("txb in a vertex shader", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTXB OUT[0], IN[0], SAMP[0], 2D\nEND\n", V,
               ShaderError::Unsupported, kG76, 6);
  expect_error("undeclared sampler", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SVIEW[1], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[1], 2D\nEND\n", F,
               ShaderError::BadArgument, kG76, 5);
  for (const char* op : {"RCP", "RSQ", "SQRT", "EX2", "LG2"}) {
    const std::string text = std::string("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n") + op + " OUT[0], IN[0].xxxx\nEND\n";
    expect_error("G71 transcendental", text.c_str(), V, ShaderError::Unsupported, kG71, 4);
  }
  expect_error("G71 power", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nPOW OUT[0], IN[0].xxxx, IN[0].yyyy\nEND\n", V, ShaderError::Unsupported, kG71,
               4);
  expect_error("G71 divide", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDIV OUT[0], IN[0], IN[0].yyyy\nEND\n", V, ShaderError::Unsupported, kG71, 4);
  expect_error("no position", "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("two positions", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("two point sizes", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], PSIZE\nDCL OUT[2], PSIZE\nMOV OUT[0], IN[0]\nEND\n", V,
               ShaderError::BadArgument);
  expect_error("two generics", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[2]\nDCL OUT[2], GENERIC[2]\nMOV OUT[0], IN[0]\nEND\n", V,
               ShaderError::BadArgument);
  expect_error("generic 32", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[32]\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::Unsupported);
  expect_error("kill in a vertex program", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nKILL\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("const row 32", "VERT\nDCL OUT[0], POSITION\nDCL CONST[0..32]\nMOV OUT[0], CONST[32]\nEND\n", V, ShaderError::TooLarge, kG76, 4);
  expect_error("undeclared temp", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0]\nMOV OUT[0], TEMP[3]\nEND\n", V, ShaderError::BadArgument);
  expect_error("undeclared input", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[4]\nEND\n", V, ShaderError::BadArgument);
  expect_error("undeclared const", "VERT\nDCL OUT[0], POSITION\nDCL CONST[0]\nMOV OUT[0], CONST[2]\nEND\n", V, ShaderError::BadArgument);
  expect_error("undeclared output", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[3], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("undeclared immediate", "VERT\nDCL OUT[0], POSITION\nMOV OUT[0], IMM[2]\nEND\n", V, ShaderError::BadArgument);
  expect_error("else without if", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nELSE\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::Parse);
  expect_error("endif without if", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nENDIF\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::Parse);
  expect_error("end inside if", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nIF IN[0].xxxx\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::Parse);
  expect_error("fragment output", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], GENERIC[0]\nMOV OUT[0], IN[0]\nEND\n", F, ShaderError::Unsupported);
  expect_error("fragment input", "FRAG\nDCL IN[0], GENERIC[40], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", F, ShaderError::Unsupported);
  expect_error("wrong stage", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("compute", "VERT\nDCL OUT[0], POSITION\nEND\n", ShaderBackendStage::Compute, ShaderError::BadArgument);
  expect_error("empty", "", V, ShaderError::BadArgument);

  // Register pressure: 52 values live at once do not fit the 48 work registers (no spilling).
  std::string pressure = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..13]\n";
  for (uint32_t k = 0; k < 13; ++k) pressure += "MUL TEMP[" + std::to_string(k) + "], IN[0], IN[0].yzwx\n";
  pressure += "MOV TEMP[13], IN[0]\n";
  for (uint32_t k = 0; k < 13; ++k) pressure += "ADD TEMP[13], TEMP[13], TEMP[" + std::to_string(k) + "]\n";
  pressure += "MOV OUT[0], TEMP[13]\nEND\n";
  expect_error("register pressure", pressure.c_str(), V, ShaderError::TooLarge);
  std::string fits = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..9]\n";
  for (uint32_t k = 0; k < 9; ++k) fits += "MUL TEMP[" + std::to_string(k) + "], IN[0], IN[0].yzwx\n";
  fits += "MOV TEMP[9], IN[0]\n";
  for (uint32_t k = 0; k < 9; ++k) fits += "ADD TEMP[9], TEMP[9], TEMP[" + std::to_string(k) + "]\n";
  fits += "MOV OUT[0], TEMP[9]\nEND\n";
  vertex_case("nine live temporaries", fits.c_str(), 2);

  // GPU IDs and options.
  {
    const char* vs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
    Compiled c;
    gpu::ShaderOptions options;
    options.target_revision = 0x90010000u;   // a Valhall chip
    compile(vs, V, kG76, c, options);
    CHECK(c.error == ShaderError::BadArgument);
    options.target_revision = 0x71050000u;   // v7.1: no such Bifrost product
    compile(vs, V, kG76, c, options);
    CHECK(c.error == ShaderError::BadArgument);
    options.target_revision = 0x74020000u;
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nSQRT OUT[0], IN[0].xxxx\nEND\n", V, kG71, c, options);
    CHECK(c.error == ShaderError::None && c.bin.metadata.target[bt::kArchitecture] == 0x74 && c.bin.metadata.target[bt::kGpuId] == 0x74020000u);
    options.target_revision = 0;
    compile(vs, V, 0x0750, c, options);   // a Midgard product ID
    CHECK(c.error == ShaderError::BadArgument);
    options.max_code_bytes = 64;
    compile(vs, V, kG76, c, options);
    CHECK(c.error == ShaderError::TooLarge);
    options.max_code_bytes = 0;
    options.standalone = false;
    compile(vs, V, kG76, c, options);
    CHECK(c.error == ShaderError::Unsupported);
  }
  {
    MaliIsaBifrostBackend g71(arena, kG71), g52(arena, 0x74020000u), valhall(arena, 0x90010000u), midgard(arena, 0x0860);
    CHECK(g71.supports(V) && g71.supports(F) && !g71.supports(ShaderBackendStage::Compute) && !g71.supports(ShaderBackendStage::Geometry));
    CHECK(g52.supports(V) && !valhall.supports(V) && !midgard.supports(F));
    CHECK(strcmp(g71.name(), "Mali Bifrost (v6, v7)") == 0);
  }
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
DCL CONST[0..5]
MAD OUT[0], IN[0], CONST[5], IN[2]
U2F OUT[1], IN[3]
MOV OUT[2], CONST[1]
END
)";
  for (const uint32_t gpu_id : kChips) {
    Compiled c;
    compile(vs, ShaderBackendStage::Vertex, gpu_id, c);
    CHECK(c.error == ShaderError::None);
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.stage == ShaderBackendStage::Vertex);
    CHECK(md.attributes_used == 0x5);                    // IN[1] is never read, IN[3] is r61
    CHECK(md.target[bt::kAttributeCount] == 3);
    CHECK(md.constant_rows == 6 && md.uniform_count == 24 && c.bin.uniforms.count() == 24);
    for (uint32_t k = 0; k < c.bin.uniforms.count(); ++k) {
      const gpu::ShaderUniform& u = c.bin.uniforms[k];
      CHECK(u.kind == gpu::ShaderUniform::Kind::Constant && u.index == k / 4 && u.component == k % 4);
    }
    CHECK(md.target[bt::kFauSlots] == 12);
    CHECK(md.input_count == 4 && md.output_count == 3);
    CHECK(md.outputs[0].location == 0 && md.outputs[1].location == 4 && md.outputs[2].location == 33);
    CHECK(md.inputs[0].location == 0 && md.inputs[2].location == 2 && md.inputs[3].location == gpu::ShaderLink::kNoLocation);
    CHECK(md.target[bt::kVaryingRecords] == 34);
    // r61 and r62 (bits 13 and 14): LD_ATTR and LEA_ATTR read both.
    CHECK(md.target[bt::kPreloadBits] == 0x6000);
    const uint64_t used = uint64_t{md.target[bt::kRegistersUsed]} | uint64_t{md.target[bt::kRegistersUsedHigh]} << 32;
    CHECK(md.vector_registers == 64u - static_cast<uint32_t>(__builtin_clzll(used)));
    const bool v7 = (gpu_id >> 28) == 7;
    CHECK(((md.target[bt::kFlags] & bt::kFlag32Registers) != 0) == (v7 && abi::fits_32_registers(used)));
  }
  const char* fs = R"(FRAG
DCL IN[0], GENERIC[0], CONSTANT
DCL IN[1], POSITION
DCL IN[2], FACE
DCL OUT[0], COLOR
DCL OUT[1], POSITION
MOV OUT[0], IN[0]
ADD OUT[0].x, IN[1], IN[2]
MOV OUT[1].z, IN[1].zzzz
KILL_IF IN[0]
END
)";
  for (const uint32_t gpu_id : kChips) {
    Compiled c;
    compile(fs, ShaderBackendStage::Fragment, gpu_id, c);
    CHECK(c.error == ShaderError::None);
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.discards && md.writes_depth && md.color_outputs == 1);
    const uint32_t want = bt::kFlagDiscards | bt::kFlagWritesDepth | bt::kFlagFlatVaryings | bt::kFlagBlend | bt::kFlagFragCoord | bt::kFlagFrontFacing;
    CHECK((md.target[bt::kFlags] & ~bt::kFlag32Registers) == want);
    CHECK(md.inputs[0].flat && md.inputs[0].location == 1);
    // r58 (face, bit 10), r59 (pixel position, bit 11) and the coverage r60 (bit 7).
    CHECK(md.target[bt::kPreloadBits] == 0x0C80);
    CHECK(md.target[bt::kVaryingRecords] == 2);
  }
  // Texturing: the samplers used, the texture flag, and the TEXC descriptors (section 8.8) the program runs, in program order: sampler and texture
  // index n, op 7, the dimension and array bit, the LOD mode (7 computed in a fragment TEX, 5 bias, 4 explicit, 6 zero in a vertex TEX),
  // format f32, mask 0xF.
  const char* tex = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[1]\nDCL SAMP[3]\nDCL SAMP[9]\nDCL SVIEW[1], 2D, FLOAT\n"
                    "DCL SVIEW[3], 3D, FLOAT\nDCL SVIEW[9], 1D_ARRAY, FLOAT\nDCL TEMP[0..2]\nTEX TEMP[0], IN[0], SAMP[3], 3D\nTXB TEMP[1], IN[0], SAMP[1], 2D\n"
                    "TXL TEMP[2], IN[0], SAMP[9], 1D_ARRAY\nADD TEMP[0], TEMP[0], TEMP[1]\nADD OUT[0], TEMP[0], TEMP[2]\nEND\n";
  const uint32_t want_descriptors[] = {0xF47C7833u, 0xF4587811u, 0xF4467899u};
  CHECK(bifrost_texc_descriptor(3, 3, bifrost_texc::kLodComputed, false) == want_descriptors[0]);
  CHECK(bifrost_texc_descriptor(1, 2, bifrost_texc::kLodBias, false) == want_descriptors[1]);
  CHECK(bifrost_texc_descriptor(9, 1, bifrost_texc::kLodExplicit, true) == want_descriptors[2]);
  CHECK(bifrost_texc_descriptor(0, 2, bifrost_texc::kLodZero, false) == 0xF4687800u);
  for (const uint32_t gpu_id : kChips) {
    Compiled c;
    compile(tex, ShaderBackendStage::Fragment, gpu_id, c);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.samplers_used == 0x20A);
    CHECK((md.target[bt::kFlags] & bt::kFlagTextures) != 0);
    gcn::TgsiShader shader(arena);
    const char* message = nullptr;
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(arena, StringView(tex, strlen(tex)), &shader, &message, &line));
    maliisatest::BifrostCore core(kBifrost, decode_gpu_id(gpu_id).table_arch);
    core.preload_fragment(1, 2, false, 0xF);
    core.first_clause_waits = static_cast<uint8_t>(md.target[bt::kFirstClauseWaits]);
    core.records.assign(bifrost_link::kRecords, std::vector<uint32_t>(4, fbits(0.5f)));
    core.sample = sampler_for(shader);
    CHECK(core.run(c.bin.code.view().data(), c.bin.code.size()));
    CHECK(core.texc_descriptors.size() == 3);
    for (uint32_t k = 0; k < core.texc_descriptors.size() && k < 3; ++k) CHECK(core.texc_descriptors[k] == want_descriptors[k]);
  }
  // A vertex TEX samples level 0 (LOD mode 6, no staging register); a program without textures reports none.
  const char* vtex = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D\nEND\n";
  for (const uint32_t gpu_id : kChips) {
    Compiled c;
    compile(vtex, ShaderBackendStage::Vertex, gpu_id, c);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    gcn::TgsiShader shader(arena);
    const char* message = nullptr;
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(arena, StringView(vtex, strlen(vtex)), &shader, &message, &line));
    maliisatest::BifrostCore core(kBifrost, decode_gpu_id(gpu_id).table_arch);
    core.preload_vertex(3, 0);
    core.attributes.assign(1, std::vector<uint32_t>(4, fbits(0.25f)));
    core.sample = sampler_for(shader);
    CHECK(core.run(c.bin.code.view().data(), c.bin.code.size()));
    CHECK(core.texc_descriptors.size() == 1 && core.texc_descriptors[0] == 0xF4687800u);
    CHECK(c.bin.metadata.samplers_used == 1);
    Compiled plain;
    compile(vs, ShaderBackendStage::Vertex, gpu_id, plain);
    CHECK(plain.bin.metadata.samplers_used == 0 && (plain.bin.metadata.target[bt::kFlags] & bt::kFlagTextures) == 0);
  }
  // A program whose first clause holds ATEST: v6 gets a NOP clause in front, v7 the renderer state bits (ATEST: slot 6, bit 30).
  const char* first = "FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 { 1.0, 0.0, 0.0, 1.0 }\nMOV OUT[0], IMM[0]\nEND\n";
  for (const uint32_t gpu_id : kChips) {
    Compiled c;
    compile(first, ShaderBackendStage::Fragment, gpu_id, c);
    CHECK(c.error == ShaderError::None);
    const gpu::ShaderMetadata& md = c.bin.metadata;
    if ((gpu_id >> 28) == 6) {
      CHECK(md.target[bt::kFirstClauseWaits] == 0 && md.target[bt::kRendererStateWaitBits] == 0);
    } else {
      CHECK(md.target[bt::kFirstClauseWaits] == 0x40 && md.target[bt::kRendererStateWaitBits] == (1u << 30));
    }
  }
}

// Every allocation of a compile made to fail in turn: OutOfMemory, an empty result, nothing leaked; and in the end a success.
static void test_allocation_failures() {
  const char* text = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL IN[1], POSITION
DCL OUT[0], COLOR
DCL OUT[1], COLOR[1]
DCL CONST[0..1]
DCL SAMP[0]
DCL SVIEW[0], 2D_ARRAY, FLOAT
DCL TEMP[0..1]
IMM[0] FLT32 { 0.5, 0.0, 0.0, 0.0 }
MUL TEMP[0], IN[0], CONST[1]
IF TEMP[0].xxxx
  KILL_IF -TEMP[0].yyyy
ELSE
  ADD TEMP[0], TEMP[0], IN[1]
ENDIF
TXB TEMP[1], TEMP[0], SAMP[0], 2D_ARRAY
ADD TEMP[0], TEMP[0], TEMP[1]
SLT TEMP[1], TEMP[0], IMM[0].xxxx
MOV OUT[0], TEMP[0]
MOV OUT[1], TEMP[1]
END
)";
  const char* vs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0]\nMUL TEMP[0], IN[0], IN[0]\nMOV OUT[0], TEMP[0]\nMOV OUT[1], IN[0]\nEND\n";
  for (const char* program : {text, vs}) {
    const ShaderBackendStage stage = program == text ? ShaderBackendStage::Fragment : ShaderBackendStage::Vertex;
    gpu::ShaderOptions options;
    options.color_targets = 2;
    // Parsed beforehand, so that the walk covers the back end's own allocations (the shared parser reports its own failures as Parse).
    gcn::TgsiShader parsed(arena);
    const char* message = nullptr;
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(arena, StringView(program, strlen(program)), &parsed, &message, &line));
    const uint64_t live = arena.live_heap_allocations();
    bool succeeded = false;
    for (uint32_t n = 0; n < 4000 && !succeeded; ++n) {
      MaliIsaBifrostBackend backend(arena, kG76);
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
        }
      }
      CHECK(arena.live_heap_allocations() == live);
    }
    CHECK(succeeded);
  }
}

// Reentrancy: one backend object, compiles interleaved with different programs, results identical to fresh compiles.
static void test_reentrant() {
  const char* a = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMUL OUT[0], IN[0], IN[0]\nEND\n";
  const char* b = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
  MaliIsaBifrostBackend backend(arena, kG76);
  gpu::ShaderSource sa, sb;
  sa.stage = ShaderBackendStage::Vertex;
  sa.text = StringView(a, strlen(a));
  sb.stage = ShaderBackendStage::Fragment;
  sb.text = StringView(b, strlen(b));
  gpu::ShaderBinary first(arena), second(arena), again(arena);
  CHECK(backend.compile(sa, gpu::ShaderOptions(), first) == ShaderError::None);
  CHECK(backend.compile(sb, gpu::ShaderOptions(), second) == ShaderError::None);
  CHECK(backend.compile(sa, gpu::ShaderOptions(), again) == ShaderError::None);
  CHECK(first.code.size() == again.code.size() && memcmp(first.code.view().data(), again.code.view().data(), first.code.size()) == 0);
  CHECK(second.code.size() != first.code.size() || memcmp(first.code.view().data(), second.code.view().data(), first.code.size()) != 0);
}

int main() {
  test_vertex_programs();
  test_fragment_programs();
  test_random_programs();
  test_failures();
  test_metadata();
  test_allocation_failures();
  test_reentrant();
  if (g_failed) {
    printf("MaliIsaBifrostBackendTest: %d of %d check(s) FAILED\n", g_failed, g_checks);
    return 1;
  }
  printf("MaliIsaBifrostBackendTest: all %d checks passed\n", g_checks);
  return 0;
}
