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

// Host tests of the Valhall back end (MaliIsaValhallBackend): TGSI vertex and fragment programs are compiled for v9 to v14, run on the
// instruction-level model (FakeMaliIsaValhallCore.hpp) and compared with a CPU interpreter of the TGSI program; the scoreboard model
// (FakeMaliIsaScoreboard.hpp) checks the flow fields; every word is validated; metadata and target words are checked; failure paths
// (parse errors, unsupported operations, wrong stage, limits, register pressure) and an allocation failure at every point are walked.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliIsaScoreboard.hpp"
#include "FakeMaliIsaTgsiReference.hpp"
#include "FakeMaliIsaValhallCore.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaVarying.hpp"

using namespace hardware;
using namespace hardware::mali_isa;
using gcn::TgsiFile;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gpu::ShaderBackendStage;
using gpu::ShaderError;
using maliisatest::bitsf;
using maliisatest::fbits;
namespace v = hardware::mali_isa::valhall;
namespace vt = hardware::mali_isa::valhall_target;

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

static const uint8_t kArches[] = {0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0};
static const Codec kValhall(table::kValhallTables);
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
  std::vector<uint64_t> words;
};

static void compile(const char* text, ShaderBackendStage stage, uint8_t arch, Compiled& c, const gpu::ShaderOptions& options = gpu::ShaderOptions()) {
  MaliIsaValhallBackend backend(arena, arch);
  gpu::ShaderSource source;
  source.stage = stage;
  source.text = StringView(text, strlen(text));
  c.error = backend.compile(source, options, c.bin);
  c.words.clear();
  const ConstByteView code = c.bin.code.view();
  for (uint64_t k = 0; k + 8 <= code.size(); k += 8) {
    uint64_t w = 0;
    for (uint32_t b = 0; b < 8; ++b) w |= uint64_t{code[k + b]} << (8 * b);
    c.words.push_back(w);
  }
}

// The words of one program and the item flags the scoreboard model wants (a branch on the constant zero and a blend call are uniform; the
// blend call after MOV_IMM r48, #0 is a tail call).
static void check_program(const Compiled& c, uint8_t arch, size_t first, size_t count, bool fragment, const char* what) {
  std::vector<uint64_t> words(c.words.begin() + static_cast<long>(first), c.words.begin() + static_cast<long>(first + count));
  std::vector<uint8_t> flags(words.size(), 0);
  for (size_t k = 0; k < words.size(); ++k) {
    const v::InstructionCheck check = v::validate_instruction(kValhall, arch, words[k]);
    if (check.error != v::InstructionError::None) printf("  %s: word %zu breaks %s\n", what, k, v::instruction_error_name(check.error));
    CHECK(check.error == v::InstructionError::None);
    v::InstructionInfo info;
    if (!v::analyze(kValhall, arch, words[k], &info)) continue;
    if (info.role == v::Role::Jump) {
      flags[k] |= v::kItemUniform;
      v::InstructionInfo before;
      if (k > 0 && v::analyze(kValhall, arch, words[k - 1], &before) && before.has_label == false) flags[k] |= v::kItemTailCall;
    }
    if (info.role == v::Role::Branch && info.source_count > 0 && info.sources[0].kind != v::SourceKind::Register) flags[k] |= v::kItemUniform;
  }
  maliisatest::ScoreboardModel model(kValhall, arch);
  model.fragment = fragment;
  model.run(words, flags, 32, next_random());
  for (const std::string& violation : model.violations) printf("  %s: %s\n", what, violation.c_str());
  CHECK(model.violations.empty());
}

struct VertexCase {
  const char* text;
  uint32_t consts = 0;
};

static void fill_consts(Reference& ref, maliisatest::ValhallCore& core, uint32_t rows) {
  ref.consts.assign(rows * 4u + 4, 0);
  for (uint32_t k = 0; k < rows * 4; ++k) ref.consts[k] = fbits(random_float(-2.0f, 2.0f));
  core.uniforms.assign(ref.consts.begin(), ref.consts.begin() + rows * 4);
}

// Compiles and runs a vertex program on every architecture with `runs` random inputs; integer inputs (`integer_inputs`: bit k for IN[k]) get
// small random integers.
// Texels: a function of the coordinates the target has and of the LOD or bias, the same for the reference and the model. The bias is taken as
// the signed 8.8 fixed-point number TEX_SINGLE receives (clamped to [-16, 16], truncated), so that the reference's exact float and the model's
// fixed-point value give the same texel.
static maliisatest::SampleFunction sampler_for(const gcn::TgsiShader& shader) {
  uint32_t dims[gcn::TgsiShader::kMaxSamplers];
  for (uint32_t s = 0; s < gcn::TgsiShader::kMaxSamplers; ++s) {
    const uint8_t t = shader.sampler_target[s];
    dims[s] = t == gcn::TgsiShader::kTarget1D ? 1 : t == gcn::TgsiShader::kTarget3D ? 3 : 2;
  }
  return [dims](uint32_t s, const float* c, float bias, float* rgba) {
    const uint32_t n = s < gcn::TgsiShader::kMaxSamplers ? dims[s] : 2;
    const float x = c[0], y = n > 1 ? c[1] : 0.0f, z = n > 2 ? c[2] : 0.0f;
    const float clamped = bias < -16.0f ? -16.0f : bias > 16.0f ? 16.0f : bias;
    const float lod = truncf(clamped * 256.0f) / 256.0f;
    rgba[0] = x * 0.5f + static_cast<float>(s);
    rgba[1] = y - z * 0.25f;
    rgba[2] = x * y + 0.125f * static_cast<float>(s);
    rgba[3] = lod + 1.0f;
  };
}

static float half_float(uint32_t bits) {
  const uint16_t v = static_cast<uint16_t>(bits);
  _Float16 h;
  memcpy(&h, &v, 2);
  return static_cast<float>(h);
}

static void vertex_case(const char* name, const char* text, uint32_t runs = 4, uint32_t integer_inputs = 0, float lo = -4.0f, float hi = 4.0f) {
  for (const uint8_t arch : kArches) {
    Compiled c;
    compile(text, ShaderBackendStage::Vertex, arch, c);
    if (c.error != ShaderError::None) printf("  %s on %#x: %s (%s, line %u)\n", name, arch, gpu::shader_error_name(c.error), c.bin.message, c.bin.line);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    gcn::TgsiShader shader(arena);
    const char* message = nullptr;
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(arena, StringView(text, strlen(text)), &shader, &message, &line));
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.target[vt::kArchitecture] == arch);
    CHECK(md.code_alignment == 128 && md.code_bytes == c.bin.code.size() && md.code_bytes % 128 == 0);
    CHECK(md.uniform_count == md.constant_rows * 4 && c.bin.uniforms.count() == md.uniform_count);
    const size_t position_words = md.target[vt::kInstructions];
    const size_t varying_offset = md.target[vt::kVaryingProgramOffset] / 8;
    const bool point_size = (md.target[vt::kFlags] & vt::kFlagPointSize) != 0;
    const size_t no_psize_offset = md.target[vt::kNoPointSizeProgramOffset] / 8;
    CHECK(point_size == (no_psize_offset != 0));
    CHECK(md.target[vt::kPositionProgramBytes] ==
          (varying_offset ? md.target[vt::kVaryingProgramOffset] : no_psize_offset ? md.target[vt::kNoPointSizeProgramOffset] : md.code_bytes));
    check_program(c, arch, 0, position_words, false, name);
    if (varying_offset) check_program(c, arch, varying_offset, md.target[vt::kVaryingInstructions], false, name);
    if (point_size) {
      CHECK(no_psize_offset > varying_offset && md.target[vt::kNoPointSizeProgramOffset] % 128 == 0);
      CHECK(md.target[vt::kNoPointSizeInstructions] > 0 && md.target[vt::kNoPointSizeInstructions] < position_words);
      CHECK(md.target[vt::kNoPointSizeRegisterAllocation] == 0 || md.target[vt::kNoPointSizeRegisterAllocation] == 2);
      check_program(c, arch, no_psize_offset, md.target[vt::kNoPointSizeInstructions], false, name);
    } else {
      CHECK(md.target[vt::kNoPointSizeInstructions] == 0 && md.target[vt::kNoPointSizePreloadMask] == 0);
    }

    for (uint32_t run = 0; run < runs; ++run) {
      Reference ref(shader);
      maliisatest::ValhallCore position(kValhall, arch), varying(kValhall, arch), no_psize(kValhall, arch);
      const uint32_t vid = static_cast<uint32_t>(next_random() % 1000), iid = static_cast<uint32_t>(next_random() % 8), vindex = static_cast<uint32_t>(next_random() % 64);
      ref.in.assign(shader.inputs * 4u + 4, 0);
      for (uint32_t k = 0; k < shader.inputs; ++k) {
        for (uint32_t comp = 0; comp < 4; ++comp) {
          uint32_t value = integer_inputs >> k & 1 ? static_cast<uint32_t>(next_random() % 200) - 100u : fbits(random_float(lo, hi));
          if (shader.input_semantic[k] == TgsiSemantic::VertexId) value = vid;
          if (shader.input_semantic[k] == TgsiSemantic::Instance) value = iid;
          ref.in[k * 4 + comp] = value;
        }
      }
      fill_consts(ref, position, shader.consts);
      varying.uniforms = position.uniforms;
      no_psize.uniforms = position.uniforms;
      ref.sample = position.sample = varying.sample = no_psize.sample = sampler_for(shader);
      for (maliisatest::ValhallCore* core : {&position, &varying, &no_psize}) {
        core->preload_vertex(vid, iid, vindex);
        core->attributes.assign(shader.inputs, std::vector<uint32_t>(4, 0));
        for (uint32_t k = 0; k < shader.inputs; ++k)
          for (uint32_t comp = 0; comp < 4; ++comp) core->attributes[k][comp] = ref.in[k * 4 + comp];
      }
      ref.run();
      const bool ran = position.run(c.words.data(), position_words);
      if (!ran) printf("  %s on %#x: position: %s\n", name, arch, position.error.c_str());
      CHECK(ran);
      const bool ran2 = !varying_offset || varying.run(c.words.data() + varying_offset, md.target[vt::kVaryingInstructions]);
      if (!ran2) printf("  %s on %#x: varying: %s\n", name, arch, varying.error.c_str());
      CHECK(ran2);
      const bool ran3 = !point_size || no_psize.run(c.words.data() + no_psize_offset, md.target[vt::kNoPointSizeInstructions]);
      if (!ran3) printf("  %s on %#x: position without point size: %s\n", name, arch, no_psize.error.c_str());
      CHECK(ran3);
      if (!ran || !ran2 || !ran3) return;
      for (uint32_t k = 0; k < shader.outputs; ++k) {
        const TgsiSemantic sem = shader.output_semantic[k];
        uint32_t buffer, offset;
        const maliisatest::ValhallCore* core;
        if (sem == TgsiSemantic::PointSize) {
          // A 16-bit float at byte 0 of the attribs section (index r59 + 4) of the position FIFO; the other program has no such store.
          const uint32_t at = (vindex + 4) * maliisatest::ValhallCore::kStride;
          CHECK(position.has_store16(varying::kPositionFifoIndex, at));
          CHECK(!no_psize.has_store16(varying::kPositionFifoIndex, at));
          const uint32_t got = position.stored(varying::kPositionFifoIndex, at) & 0xFFFF;
          const uint32_t want = maliisatest::ValhallCore::half_bits(bitsf(ref.outs[k * 4]));
          const float g = half_float(got), w = half_float(want);
          const bool ok = got == want || fabsf(g - w) <= 2e-3f * (fabsf(w) > 1.0f ? fabsf(w) : 1.0f);
          if (!ok) printf("  %s on %#x: PSIZE = %04x (%g), want %04x (%g)\n", name, arch, got, g, want, w);
          CHECK(ok);
          continue;
        }
        if (sem == TgsiSemantic::Position) {
          buffer = varying::kPositionFifoIndex;
          offset = vindex * maliisatest::ValhallCore::kStride;
          core = &position;
        } else {
          const Optional<uint32_t> location = varying_location(sem, shader.output_semantic_index[k]);
          CHECK(location.has_value());
          buffer = varying::varying_buffer_index(arch) + maliisatest::ValhallCore::kEStream;
          offset = vindex * maliisatest::ValhallCore::kStride + location.value() * 16;
          core = &varying;
        }
        CHECK(core->has_store(buffer, offset));
        for (uint32_t comp = 0; comp < 4; ++comp) {
          const uint32_t got = core->stored(buffer, offset + comp * 4), want = ref.outs[k * 4 + comp];
          if (!close(got, want))
            printf("  %s on %#x: OUT[%u].%c = %08x (%g), want %08x (%g)\n", name, arch, k, "xyzw"[comp], got, bitsf(got), want, bitsf(want));
          CHECK(close(got, want));
        }
      }
      // The position program stores no varyings and the varying program no position.
      CHECK(position.buffers.size() == 1);
      if (point_size) {
        // The program without the point-size store writes the same position.
        CHECK(no_psize.buffers.size() == 1);
        for (uint32_t comp = 0; comp < 4; ++comp) {
          const uint32_t at = vindex * maliisatest::ValhallCore::kStride + comp * 4;
          CHECK(no_psize.stored(varying::kPositionFifoIndex, at) == position.stored(varying::kPositionFifoIndex, at));
        }
      }
      CHECK(!varying_offset || varying.buffers.size() == 1);
    }
  }
}

struct FragmentSetup {
  uint32_t color_targets = 1;
};

static void fragment_case(const char* name, const char* text, uint32_t runs = 4, const FragmentSetup& setup = FragmentSetup()) {
  for (const uint8_t arch : kArches) {
    Compiled c;
    gpu::ShaderOptions options;
    options.color_targets = setup.color_targets;
    compile(text, ShaderBackendStage::Fragment, arch, c, options);
    if (c.error != ShaderError::None) printf("  %s on %#x: %s (%s, line %u)\n", name, arch, gpu::shader_error_name(c.error), c.bin.message, c.bin.line);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    gcn::TgsiShader shader(arena);
    const char* message = nullptr;
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(arena, StringView(text, strlen(text)), &shader, &message, &line));
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.stage == ShaderBackendStage::Fragment && md.target[vt::kVaryingProgramOffset] == 0);
    // Fragment programs always preload r60 and r61 (bits 12 and 13).
    CHECK((md.target[vt::kPreloadMask] & 0x3000) == 0x3000);
    const size_t count = md.target[vt::kInstructions];
    check_program(c, arch, 0, count, true, name);

    for (uint32_t run = 0; run < runs; ++run) {
      for (const bool shader_path : {false, true}) {
        Reference ref(shader);
        maliisatest::ValhallCore core(kValhall, arch);
        const uint32_t px = static_cast<uint32_t>(next_random() % 4096), py = static_cast<uint32_t>(next_random() % 4096);
        const bool back = (next_random() & 1) != 0;
        const uint32_t coverage = 0xF;
        core.preload_fragment(px, py, back, coverage);
        core.frag_z = fbits(random_float(0, 1));
        core.frag_w = fbits(random_float(0.5f, 4));
        core.blend_shader_path = shader_path;
        core.varyings.assign(kVaryingLocations * 16, 0);
        for (uint32_t k = 0; k < kVaryingLocations * 4; ++k) {
          const uint32_t value = fbits(random_float(-2.0f, 2.0f));
          memcpy(core.varyings.data() + 4 * k, &value, 4);
        }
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
            const Optional<uint32_t> location = varying_location(sem, shader.input_semantic_index[k]);
            CHECK(location.has_value());
            if (location.has_value()) memcpy(&ref.in[k * 4], core.varyings.data() + location.value() * 16, 16);
          }
        }
        fill_consts(ref, core, shader.consts);
        ref.sample = core.sample = sampler_for(shader);
        ref.run();
        const bool ran = core.run(c.words.data(), count);
        if (!ran) printf("  %s on %#x: %s\n", name, arch, core.error.c_str());
        CHECK(ran);
        if (!ran) return;
        CHECK(core.discarded == ref.discarded);
        if (ref.discarded) continue;
        for (uint32_t rt = 0; rt < setup.color_targets; ++rt) {
          int32_t k = -1;
          for (uint32_t o = 0; o < shader.outputs; ++o)
            if (shader.output_semantic[o] == TgsiSemantic::Color && shader.output_semantic_index[o] == (shader.color0_writes_all_cbufs ? 0 : rt)) k = static_cast<int32_t>(o);
          CHECK(((core.blended >> rt) & 1) == (k >= 0 ? 1u : 0u));
          if (k < 0) continue;
          CHECK(((md.color_outputs >> rt) & 1) == 1);
          CHECK(core.coverage_at_blend[rt] == coverage);
          for (uint32_t comp = 0; comp < 4; ++comp) {
            const uint32_t got = core.colour[rt][comp], want = ref.outs[static_cast<uint32_t>(k) * 4 + comp];
            if (!close(got, want))
              printf("  %s on %#x (%s path): RT%u.%c = %08x (%g), want %08x (%g)\n", name, arch, shader_path ? "shader" : "fixed", rt, "xyzw"[comp], got,
                     bitsf(got), want, bitsf(want));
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
              6, 0, 0.25f, 3.0f);
  vertex_case("vertex texturing", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
DCL OUT[2], GENERIC[1]
DCL OUT[3], GENERIC[2]
DCL SAMP[0]
DCL SAMP[2]
DCL SAMP[5]
DCL SVIEW[0], 2D, FLOAT
DCL SVIEW[2], 3D, FLOAT
DCL SVIEW[5], 1D, FLOAT
DCL TEMP[0]
TEX OUT[1], IN[0], SAMP[0], 2D
TEX TEMP[0], -IN[0].zyxw, SAMP[2], 3D
MOV OUT[2].xw, TEMP[0]
ADD OUT[2].yz, TEMP[0], TEMP[0].wwww
TXL OUT[3], IN[0].yxzw, SAMP[5], 1D
MOV OUT[0], IN[0]
END
)",
              4, 0, -20.0f, 20.0f);
  vertex_case("point size", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], PSIZE
DCL OUT[2], GENERIC[3]
MOV OUT[0], IN[0]
MUL OUT[1], IN[0].yyyy, IN[0].zzzz
ADD OUT[2], IN[0], IN[0].wzyx
END
)",
              6, 0, 0.5f, 60.0f);
  vertex_case("point size without varyings", R"(VERT
DCL IN[0]
DCL OUT[0], PSIZE
DCL OUT[1], POSITION
DCL TEMP[0]
MAD TEMP[0], IN[0], IN[0], IN[0].wzyx
MOV OUT[1], TEMP[0]
MOV_SAT OUT[0].x, TEMP[0].yyyy
END
)",
              4);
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
              8, 0, 0.25f, 3.0f);
  vertex_case("sine cosine logarithm range", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
DCL OUT[1], GENERIC[0]
SIN OUT[1].x, IN[0].x
COS OUT[1].y, IN[0].y
LG2 OUT[1].z, |IN[0].z|
SIN OUT[1].w, -|IN[0].w|
MOV OUT[0], IN[0]
END
)",
              12, 0, -40.0f, 40.0f);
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
              1);
  vertex_case("ex2 range", R"(VERT
DCL IN[0]
DCL OUT[0], POSITION
EX2 OUT[0].x, IN[0].x
EX2 OUT[0].y, -IN[0].y
EX2 OUT[0].zw, |IN[0].z|
END
)",
              8, 0, -20.0f, 20.0f);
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
}

static void test_fragment_programs() {
  fragment_case("interpolated colour", R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL OUT[0], COLOR
MOV OUT[0], IN[0]
END
)");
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

static void expect_error(const char* name, const char* text, ShaderBackendStage stage, ShaderError want, uint8_t arch = 0x90, uint32_t line = 0) {
  Compiled c;
  compile(text, stage, arch, c);
  if (c.error != want) printf("  %s: %s (%s), want %s\n", name, gpu::shader_error_name(c.error), c.bin.message, gpu::shader_error_name(want));
  CHECK(c.error == want);
  CHECK(c.bin.message != nullptr && c.bin.message[0] != 0);
  CHECK(c.bin.code.size() == 0 && c.bin.uniforms.count() == 0);
  if (line) CHECK(c.bin.line == line);
}

static void test_failures() {
  const ShaderBackendStage V = ShaderBackendStage::Vertex, F = ShaderBackendStage::Fragment;
  expect_error("parse", "VERT\nDCL OUT[0], POSITION\nBOGUS OUT[0], IN[0]\nEND\n", V, ShaderError::Parse);
  expect_error("txb in a vertex shader", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTXB OUT[0], IN[0], SAMP[0], 2D\nEND\n", V,
               ShaderError::Unsupported, 0x90, 6);
  expect_error("cube", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE, FLOAT\nTEX OUT[0], IN[0], SAMP[0], CUBE\nEND\n", F,
               ShaderError::Unsupported, 0x90, 6);
  expect_error("array", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D_ARRAY, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D_ARRAY\nEND\n",
               F, ShaderError::Unsupported);
  expect_error("undeclared sampler", "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SVIEW[1], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[1], 2D\nEND\n", F,
               ShaderError::BadArgument);
  expect_error("two point sizes", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], PSIZE\nDCL OUT[2], PSIZE\nMOV OUT[0], IN[0]\nEND\n", V,
               ShaderError::BadArgument);
  expect_error("no position", "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("two positions", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("two generics", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[2]\nDCL OUT[2], GENERIC[2]\nMOV OUT[0], IN[0]\nEND\n", V,
               ShaderError::BadArgument);
  expect_error("generic 32", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[32]\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::Unsupported);
  expect_error("kill in a vertex program", "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nKILL\nMOV OUT[0], IN[0]\nEND\n", V, ShaderError::BadArgument);
  expect_error("const row 32", "VERT\nDCL OUT[0], POSITION\nDCL CONST[0..32]\nMOV OUT[0], CONST[32]\nEND\n", V, ShaderError::TooLarge, 0x90, 4);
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
  // 10 vec4 temporaries live at once plus the sum (44 registers) still fit.
  std::string fits = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..10]\n";
  for (uint32_t k = 0; k < 10; ++k) fits += "MUL TEMP[" + std::to_string(k) + "], IN[0], IN[0].yzwx\n";
  fits += "MOV TEMP[10], IN[0]\n";
  for (uint32_t k = 0; k < 10; ++k) fits += "ADD TEMP[10], TEMP[10], TEMP[" + std::to_string(k) + "]\n";
  fits += "MOV OUT[0], TEMP[10]\nEND\n";
  vertex_case("ten live temporaries", fits.c_str(), 2);

  // Architectures and options.
  {
    Compiled c;
    gpu::ShaderOptions options;
    options.target_revision = 0x80;
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, 0x90, c, options);
    CHECK(c.error == ShaderError::BadArgument);
    options.target_revision = 0xF0;
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, 0x90, c, options);
    CHECK(c.error == ShaderError::BadArgument);
    options.target_revision = 0xE0;
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nSQRT OUT[0], IN[0].xxxx\nEND\n", V, 0x90, c, options);
    CHECK(c.error == ShaderError::None && c.bin.metadata.target[vt::kArchitecture] == 0xE0);
    options.target_revision = 0;
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, 0x80, c, options);
    CHECK(c.error == ShaderError::BadArgument);
    options.max_code_bytes = 64;
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, 0x90, c, options);
    CHECK(c.error == ShaderError::TooLarge);
    options.max_code_bytes = 0;
    options.standalone = false;
    compile("FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", F, 0x90, c, options);
    CHECK(c.error == ShaderError::Unsupported);
    compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", V, 0x90, c, options);
    CHECK(c.error == ShaderError::None);
    // Not standalone: no instruction carries the end flow.
    bool any_end = false;
    for (const uint64_t w : c.words) any_end |= w != 0 && ((w >> 59) & 15) == 15;
    CHECK(!any_end);
  }
  {
    MaliIsaValhallBackend v9(arena, 0x90), v14(arena, 0xE0), bifrost(arena, 0x70), v15(arena, 0xF0);
    CHECK(v9.supports(V) && v9.supports(F) && !v9.supports(ShaderBackendStage::Compute) && !v9.supports(ShaderBackendStage::Geometry));
    CHECK(v14.supports(V) && !bifrost.supports(V) && !v15.supports(F));
    CHECK(strcmp(v9.name(), "Mali Valhall (v9 to v14)") == 0);
  }
}

static std::string program_text(uint8_t arch, const std::vector<uint64_t>& words, size_t count) {
  if (count > words.size()) return std::string();
  std::vector<char> buffer(count * 160 + 64);
  hardware::mali_isa::TextWriter out(::ArrayView<char>(buffer.data(), buffer.size()));
  if (!v::disassemble_program(kValhall, arch, arena, ::ArrayView<const uint64_t>(words.data(), count), out)) return std::string();
  return std::string(out.text().data(), out.text().size());
}

// What a texturing program and a point-size program report: the samplers used, the texture and point-size flags, and the handle pair of tables 3
// and 4 in the MOV_IMMs before TEX_SINGLE.
static void test_texture_and_point_size_metadata() {
  Compiled c;
  compile("FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[1]\nDCL SAMP[3]\nDCL SVIEW[1], 2D, FLOAT\nDCL SVIEW[3], 3D, FLOAT\n"
          "DCL TEMP[0..1]\nTEX TEMP[0], IN[0], SAMP[3], 3D\nTXB TEMP[1], IN[0], SAMP[1], 2D\nADD OUT[0], TEMP[0], TEMP[1]\nEND\n",
          ShaderBackendStage::Fragment, 0xA0, c);
  CHECK(c.error == ShaderError::None);
  CHECK(c.bin.metadata.samplers_used == 0xA);
  CHECK((c.bin.metadata.target[vt::kFlags] & vt::kFlagTextures) != 0);
  CHECK((c.bin.metadata.target[vt::kFlags] & vt::kFlagPointSize) == 0);
  const std::string text = program_text(0xA0, c.words, c.bin.metadata.target[vt::kInstructions]);
  CHECK(text.find("TEX_SINGLE") != std::string::npos && text.find(".computed_bias") != std::string::npos);
  // MOV_IMM of (3 << 24) | n (the sampler) and (4 << 24) | n (the texture), n = 3 and 1, written in decimal by the disassembler
  CHECK(text.find("#50331651") != std::string::npos && text.find("#67108867") != std::string::npos);
  CHECK(text.find("#50331649") != std::string::npos && text.find("#67108865") != std::string::npos);

  Compiled v;
  compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], PSIZE\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[0].wwww\nEND\n", ShaderBackendStage::Vertex,
          0xC0, v);
  CHECK(v.error == ShaderError::None);
  const gpu::ShaderMetadata& md = v.bin.metadata;
  CHECK((md.target[vt::kFlags] & vt::kFlagPointSize) != 0 && (md.target[vt::kFlags] & vt::kFlagTextures) == 0 && md.samplers_used == 0);
  CHECK(md.target[vt::kVaryingProgramOffset] == 0);
  CHECK(md.target[vt::kNoPointSizeProgramOffset] == md.target[vt::kPositionProgramBytes]);
  CHECK(md.target[vt::kNoPointSizeProgramOffset] + md.target[vt::kNoPointSizeInstructions] * 8 <= md.code_bytes);
  CHECK(md.target[vt::kNoPointSizePreloadMask] == md.target[vt::kPreloadMask]);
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
  for (const uint8_t arch : kArches) {
    Compiled c;
    compile(vs, ShaderBackendStage::Vertex, arch, c);
    CHECK(c.error == ShaderError::None);
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.stage == ShaderBackendStage::Vertex);
    CHECK(md.attributes_used == 0x5);                    // IN[1] is never read, IN[3] is r60
    CHECK(md.constant_rows == 6 && md.uniform_count == 24 && c.bin.uniforms.count() == 24);
    for (uint32_t k = 0; k < c.bin.uniforms.count(); ++k) {
      const gpu::ShaderUniform& u = c.bin.uniforms[k];
      CHECK(u.kind == gpu::ShaderUniform::Kind::Constant && u.index == k / 4 && u.component == k % 4);
    }
    CHECK(md.target[vt::kFauSlots] == 12);
    CHECK(md.input_count == 4 && md.output_count == 3);
    CHECK(md.outputs[1].location == 3 && md.outputs[2].location == 32);
    CHECK(md.inputs[0].location == 0 && md.inputs[2].location == 2);
    CHECK(md.target[vt::kVaryingBytes] == 33 * 16);
    // r59 (bit 11), r60, r61 (bits 12, 13) in the position program; the register count per the used mask.
    CHECK((md.target[vt::kPreloadMask] & 0x3800) == 0x3800);
    const uint64_t used = uint64_t{md.target[vt::kRegistersUsed]} | uint64_t{md.target[vt::kRegistersUsedHigh]} << 32;
    CHECK(md.target[vt::kRegisterAllocation] == abi::valhall_register_allocation(used));
    CHECK(md.target[vt::kVaryingProgramOffset] != 0 && md.target[vt::kVaryingProgramOffset] % 128 == 0);
    CHECK(md.target[vt::kVaryingInstructions] != 0);
    CHECK(md.vector_registers == 64u - static_cast<uint32_t>(__builtin_clzll(used)));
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
  for (const uint8_t arch : kArches) {
    Compiled c;
    compile(fs, ShaderBackendStage::Fragment, arch, c);
    CHECK(c.error == ShaderError::None);
    const gpu::ShaderMetadata& md = c.bin.metadata;
    CHECK(md.discards && md.writes_depth && md.color_outputs == 1);
    const uint32_t want = vt::kFlagDiscards | vt::kFlagWritesDepth | vt::kFlagFlatVaryings | vt::kFlagBlend | vt::kFlagFragCoord | vt::kFlagFrontFacing;
    CHECK(md.target[vt::kFlags] == want);
    CHECK(md.inputs[0].flat && md.inputs[0].location == 0);
    // r58 (face) and r59 (pixel position) are preloaded with r60 and r61.
    CHECK((md.target[vt::kPreloadMask] & 0x3C00) == 0x3C00);
    CHECK(md.target[vt::kVaryingBytes] == 16);
  }
  // A varying beyond 256 bytes goes through LD_VAR on v9 and v10 (attribute descriptors), LD_VAR_BUF from v11.
  const char* far = "FRAG\nDCL IN[0], GENERIC[20], PERSPECTIVE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
  for (const uint8_t arch : kArches) {
    Compiled c;
    compile(far, ShaderBackendStage::Fragment, arch, c);
    CHECK(c.error == ShaderError::None);
    CHECK(((c.bin.metadata.target[vt::kFlags] & vt::kFlagAttributeVaryings) != 0) == (arch < 0xB0));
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
DCL TEMP[0..1]
IMM[0] FLT32 { 0.5, 0.0, 0.0, 0.0 }
MUL TEMP[0], IN[0], CONST[1]
IF TEMP[0].xxxx
  KILL_IF -TEMP[0].yyyy
ELSE
  ADD TEMP[0], TEMP[0], IN[1]
ENDIF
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
      MaliIsaValhallBackend backend(arena, 0xB0);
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
  Compiled first, second, again;
  compile(a, ShaderBackendStage::Vertex, 0xC0, first);
  compile(b, ShaderBackendStage::Fragment, 0xC0, second);
  compile(a, ShaderBackendStage::Vertex, 0xC0, again);
  CHECK(first.error == ShaderError::None && again.error == ShaderError::None && first.words == again.words);
  CHECK(second.error == ShaderError::None && second.words != first.words);
}

int main() {
  test_vertex_programs();
  test_fragment_programs();
  test_random_programs();
  test_failures();
  test_metadata();
  test_texture_and_point_size_metadata();
  test_allocation_failures();
  test_reentrant();
  if (g_failed) {
    printf("MaliIsaValhallBackendTest: %d of %d check(s) FAILED\n", g_failed, g_checks);
    return 1;
  }
  printf("MaliIsaValhallBackendTest: all %d checks passed\n", g_checks);
  return 0;
}
