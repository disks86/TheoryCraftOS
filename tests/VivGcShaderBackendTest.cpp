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

// The TGSI backend (VivGcShaderBackend.hpp): programs compiled for five core classes (no HALTI, GC2000-like HALTI0 with SIGN/FLOOR/CEIL and
// SQRT/SIN/COS, a HALTI4 core with immediates and integers, a HALTI5 core with the fast transcendentals and no one-uniform limit, a GC400
// that needs the z fix) and run on the shader-thread model tests/FakeVivGcShaderCore.hpp, which reads the instruction bits itself; the
// results are compared with the host's arithmetic. Also: every emitted instruction decodes strictly; the register allocator under
// pressure and its limit; the uniform, instruction and code-size limits; IF/ELSE nesting and UIF; KILL/KILL_IF; textures and the sampler
// numbering; the vertex/instance id; the fragment inputs (t0, varyings from t1, i0); COLOR[0] to every target; the linkage into
// emit_shader_link; every refusal; allocation failure at every index; every truncated prefix and character change of a program; several
// threads compiling at once.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeVivGcShaderCore.hpp"
#include "FakeVivGcStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIsa.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcShaderBackend.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using drivertest::FakeVivGcShaderCore;
using drivertest::ShaderVec;
using drivertest::vivgc_f;
using drivertest::vivgc_u;
using drivertest::vivgc_vec;
using gpu::ShaderError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Core {
  const char* name;
  VivGc3dCaps caps;
  FakeVivGcShaderCore::Config model;
};

VivGc3dCaps base_caps(uint32_t model, int8_t halti) {
  VivGc3dCaps c;
  c.model = model;
  c.halti = halti;
  c.features.set(MesaFeature::Pipe3d);
  c.instruction_count = 512;
  c.register_max = 64;
  c.vs_uniforms = halti >= 1 ? 256 : 168;
  c.ps_uniforms = halti >= 1 ? 256 : 64;
  c.vs_outputs = 16;
  c.max_varyings = 12;
  c.vertex_elements = 16;
  c.vertex_output_buffer_size = 512;
  c.vertex_cache_size = 16;
  c.shader_core_count = 2;
  return c;
}

Core core_gc880() {   // no HALTI, nothing optional
  Core k{"GC880", base_caps(0x880, -1), {}};
  return k;
}
Core core_gc2000() {   // HALTI0, SIGN/FLOOR/CEIL, SQRT/SIN/COS
  Core k{"GC2000", base_caps(0x2000, 0), {}};
  k.caps.features.set(MesaFeature::HasSignFloorCeil);
  k.caps.features.set(MesaFeature::HasSqrtTrig);
  k.model.sqrt_trig = k.model.sign_floor_ceil = true;
  return k;
}
Core core_halti4() {   // immediates, integers, one-uniform limit, instruction cache
  Core k{"GC3000", base_caps(0x3000, 4), {}};
  k.caps.features.set(MesaFeature::HasSignFloorCeil);
  k.caps.features.set(MesaFeature::HasSqrtTrig);
  k.caps.features.set(MesaFeature::InstructionCache);
  k.model.sqrt_trig = k.model.sign_floor_ceil = true;
  k.model.immediates = k.model.integers = true;
  return k;
}
Core core_halti5() {   // fast transcendentals, no one-uniform limit, unified samplers
  Core k{"GC7000", base_caps(0x7000, 5), {}};
  k.caps.features.set(MesaFeature::HasSignFloorCeil);
  k.caps.features.set(MesaFeature::HasSqrtTrig);
  k.caps.features.set(MesaFeature::HasFastTranscendentals);
  k.caps.features.set(MesaFeature::ShNoOneconstLimit);
  k.caps.features.set(MesaFeature::InstructionCache);
  k.caps.features.set(MesaFeature::UnifiedSamplers);
  k.caps.unified_samplers = true;
  k.model.sqrt_trig = k.model.sign_floor_ceil = k.model.fast_transcendentals = true;
  k.model.immediates = k.model.integers = true;
  k.model.one_const_limit = false;
  return k;
}
Core core_gc400() {   // the z fix, no vertex samplers
  Core k{"GC400", base_caps(0x400, -1), {}};
  return k;
}

struct Compiled {
  ShaderError error = ShaderError::BadArgument;
  std::vector<uint32_t> words;
  gpu::ShaderMetadata md;
  std::vector<gpu::ShaderUniform> uniforms;
  std::string message;
  uint32_t line = 0;
};

Compiled compile(drivertest::DmaArena& arena, const VivGc3dCaps& caps, const std::string& text, gpu::ShaderOptions options = {},
                 gpu::ShaderBackendStage stage = gpu::ShaderBackendStage::Vertex) {
  VivGcShaderBackend backend(arena, caps);
  gpu::ShaderBinary bin(arena);
  gpu::ShaderSource src;
  src.stage = text.rfind("FRAG", 0) == 0 ? gpu::ShaderBackendStage::Fragment : stage;
  src.text = StringView(text.data(), text.size());
  Compiled c;
  c.error = backend.compile(src, options, bin);
  c.message = bin.message;
  c.line = bin.line;
  if (c.error != ShaderError::None) return c;
  const ConstByteView v = bin.code.view();
  CHECK(v.size() % 16 == 0 && v.size() == bin.metadata.code_bytes);
  for (uint64_t i = 0; i + 4 <= v.size(); i += 4)
    c.words.push_back(uint32_t(v[i]) | uint32_t(v[i + 1]) << 8 | uint32_t(v[i + 2]) << 16 | uint32_t(v[i + 3]) << 24);
  c.md = bin.metadata;
  for (const gpu::ShaderUniform& u : bin.uniforms) c.uniforms.push_back(u);
  // Every instruction decodes strictly.
  for (size_t i = 0; i + 4 <= c.words.size(); i += 4) {
    const Optional<VivGcInstruction> d = isa_decode(ArrayView<const uint32_t>(&c.words[i], 4));
    CHECK(d.has_value());
  }
  CHECK(c.md.target[shader_target::kInstructions] * 4 == c.words.size());
  CHECK(c.md.target[shader_target::kTemps] <= caps.register_max);
  CHECK(c.md.code_alignment == 64);
  return c;
}

// Fills the model's uniform file from the binary's list: CONST rows from `consts`, literals as given.
void load_uniforms(FakeVivGcShaderCore& m, const Compiled& c, const std::vector<ShaderVec>& consts) {
  CHECK(c.uniforms.size() % 4 == 0 && c.uniforms.size() == c.md.uniform_count);
  m.uniforms.assign(c.uniforms.size() / 4, ShaderVec{});
  for (size_t i = 0; i < c.uniforms.size(); ++i) {
    const gpu::ShaderUniform& u = c.uniforms[i];
    if (u.kind == gpu::ShaderUniform::Kind::Constant) {
      CHECK(u.index < consts.size() || consts.empty());
      m.uniforms[i / 4].c[i % 4] = u.index < consts.size() ? consts[u.index].c[u.component] : 0;
    } else {
      CHECK(u.kind == gpu::ShaderUniform::Kind::Literal);
      m.uniforms[i / 4].c[i % 4] = u.bits;
    }
  }
}

struct VsRun {
  bool ok = false;
  ShaderVec position;
  std::vector<ShaderVec> outputs;   // by OUT index (POSITION, PSIZE included)
  std::vector<std::string> violations;
};

VsRun run_vs(const Core& core, const Compiled& c, const std::vector<ShaderVec>& inputs, const std::vector<ShaderVec>& consts,
             uint32_t vertex_id = 0, uint32_t instance_id = 0, std::function<ShaderVec(uint32_t, uint32_t, const ShaderVec&)> sample = {}) {
  VsRun r;
  if (c.error != ShaderError::None) {
    printf("  %s: run of a program that did not compile: %s (line %u)\n", core.name, c.message.c_str(), c.line);
    r.outputs.resize(8);
    return r;
  }
  FakeVivGcShaderCore m(core.model);
  for (uint32_t i = 0; i < c.md.input_count && i < inputs.size(); ++i)
    if (c.md.inputs[i].location != gpu::ShaderLink::kNoLocation) m.t[c.md.inputs[i].location] = inputs[i];
  if (c.md.target[shader_target::kIdRegister] != kNoTargetRegister) {
    m.t[c.md.target[shader_target::kIdRegister]].c[0] = vertex_id;
    m.t[c.md.target[shader_target::kIdRegister]].c[1] = instance_id;
  }
  load_uniforms(m, c, consts);
  m.sample = sample;
  r.ok = m.run(c.words);
  r.violations = m.violations;
  for (const std::string& v : m.violations) printf("  model (%s): %s\n", core.name, v.c_str());
  r.outputs.resize(c.md.output_count);
  for (uint32_t o = 0; o < c.md.output_count; ++o) {
    const gpu::ShaderLink& l = c.md.outputs[o];
    uint32_t reg = l.location;
    if (l.semantic == gcn::TgsiSemantic::Position) reg = c.md.target[shader_target::kPositionRegister];
    if (l.semantic == gcn::TgsiSemantic::PointSize) reg = c.md.target[shader_target::kPointSizeRegister];
    CHECK(reg < 128);
    if (reg < 128) r.outputs[o] = m.t[reg];
  }
  if (!r.outputs.empty()) r.position = r.outputs[0];
  return r;
}

bool close(float a, float b, float tolerance) {
  if (isnan(a) || isnan(b)) return false;
  if (isinf(a) || isinf(b)) return a == b;
  const float scale = fabsf(b) > 1.0f ? fabsf(b) : 1.0f;
  return fabsf(a - b) <= tolerance * scale;
}
bool close4(const ShaderVec& got, const float want[4], float tolerance, uint32_t mask = 0xF) {
  bool ok = true;
  for (uint32_t c = 0; c < 4; ++c)
    if ((mask >> c) & 1) ok &= close(vivgc_f(got.c[c]), want[c], tolerance);
  return ok;
}

// --- float programs

const ShaderVec kA = vivgc_vec(0.3f, -1.7f, 2.5f, -0.25f);
const ShaderVec kB = vivgc_vec(1.5f, 0.75f, -3.0f, 2.0f);
const ShaderVec kC = vivgc_vec(-0.5f, 4.0f, 0.125f, 1.0f);
const ShaderVec kK0 = vivgc_vec(0.25f, -2.0f, 3.5f, 1.0f);
const ShaderVec kK1 = vivgc_vec(2.0f, 3.0f, 4.0f, 5.0f);
const ShaderVec kR = vivgc_vec(2.5f, -2.5f, 1.49f, -0.51f);

std::string vs_program(const std::string& body) {
  return "VERT\n"
         "DCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL IN[3]\n"
         "DCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
         "DCL CONST[0..1]\nDCL TEMP[0..3]\n"
         "IMM[0] FLT32 { 0.5000, 2.0000, -1.5000, 0.1000}\n"
         "MOV OUT[0], IN[0]\n" +
         body + "END\n";
}

struct FloatCase {
  const char* body;
  std::function<void(const float* a, const float* b, const float* c, const float* k0, const float* k1, const float* r, float* out)> want;
  float tolerance;
};

float fl(const ShaderVec& v, uint32_t c) { return vivgc_f(v.c[c]); }

void test_float_ops(const Core& core) {
  drivertest::DmaArena arena;
  float a[4], b[4], c[4], k0[4], k1[4], r[4];
  for (uint32_t i = 0; i < 4; ++i) a[i] = fl(kA, i), b[i] = fl(kB, i), c[i] = fl(kC, i), k0[i] = fl(kK0, i), k1[i] = fl(kK1, i), r[i] = fl(kR, i);
  const auto each = [](float* o, const std::function<float(uint32_t)>& f) {
    for (uint32_t i = 0; i < 4; ++i) o[i] = f(i);
  };
  const float eps = 1e-5f, trig = 2.5e-3f;
  const FloatCase cases[] = {
      {"MOV OUT[1], IN[0].wzyx\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[3 - i]; }); }, eps},
      {"ADD OUT[1], IN[0], -IN[1]\n", [&](auto a, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] - b[i]; }); }, eps},
      {"SUB OUT[1], IN[0], CONST[0]\n", [&](auto a, auto, auto, auto k, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] - k[i]; }); }, eps},
      {"MUL OUT[1], IN[0], |IN[1]|\n", [&](auto a, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] * fabsf(b[i]); }); }, eps},
      {"MAD OUT[1], IN[0], IN[1], IN[2]\n", [&](auto a, auto b, auto c, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] * b[i] + c[i]; }); }, eps},
      {"MAD OUT[1], CONST[0], CONST[1], IN[2]\n", [&](auto, auto, auto c, auto k, auto l, auto, float* o) { each(o, [&](uint32_t i) { return k[i] * l[i] + c[i]; }); }, eps},
      {"MAD OUT[1], CONST[0], -CONST[1].yxwz, CONST[0].xxxx\n",
       [&](auto, auto, auto, auto k, auto l, auto, float* o) { const uint32_t s[4] = {1, 0, 3, 2}; each(o, [&](uint32_t i) { return -k[i] * l[s[i]] + k[0]; }); }, eps},
      {"ADD OUT[1], CONST[0], IMM[0]\n", [&](auto, auto, auto, auto k, auto, auto, float* o) { const float m[4] = {0.5f, 2.0f, -1.5f, 0.1f}; each(o, [&](uint32_t i) { return k[i] + m[i]; }); }, eps},
      {"MUL OUT[1], IN[0], IMM[0].yyyy\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] * 2.0f; }); }, eps},
      {"ADD OUT[1], IN[0], -IMM[0].xxxx\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] - 0.5f; }); }, eps},
      {"MUL OUT[1], IN[0], IMM[0].wwww\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] * 0.1f; }); }, eps},
      {"LRP OUT[1], CONST[0].xxxx, IN[0], IN[1]\n", [&](auto a, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return 0.25f * a[i] + 0.75f * b[i]; }); }, eps},
      {"MAX OUT[1], IN[0], IN[1]\n", [&](auto a, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] > b[i] ? a[i] : b[i]; }); }, eps},
      {"MIN OUT[1], IN[0], -IN[1]\n", [&](auto a, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] < -b[i] ? a[i] : -b[i]; }); }, eps},
      {"ABS OUT[1], IN[0]\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return fabsf(a[i]); }); }, eps},
      {"NEG OUT[1], IN[0]\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return -a[i]; }); }, eps},
      {"FRC OUT[1], IN[0]\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] - floorf(a[i]); }); }, eps},
      {"FLR OUT[1], IN[0]\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return floorf(a[i]); }); }, eps},
      {"CEIL OUT[1], IN[0]\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return ceilf(a[i]); }); }, eps},
      {"TRUNC OUT[1], IN[0]\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return truncf(a[i]); }); }, eps},
      {"ROUND OUT[1], IN[3]\n", [&](auto, auto, auto, auto, auto, auto r, float* o) { each(o, [&](uint32_t i) { return roundf(r[i]); }); }, eps},
      {"SSG OUT[1], IN[0]\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] > 0 ? 1.0f : (a[i] < 0 ? -1.0f : 0.0f); }); }, eps},
      {"SSG OUT[1], CONST[0].xyzw\n", [&](auto, auto, auto, auto k, auto, auto, float* o) { each(o, [&](uint32_t i) { return k[i] > 0 ? 1.0f : -1.0f; }); }, eps},
      {"RCP OUT[1], IN[1].yyyy\n", [&](auto, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return 1.0f / b[1]; }); }, eps},
      {"RSQ OUT[1], |IN[0].z|\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return 1.0f / sqrtf(fabsf(a[2])); }); }, eps},
      {"SQRT OUT[1], IN[2].y\n", [&](auto, auto, auto c, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return sqrtf(c[1]); }); }, eps},
      {"EX2 OUT[1], IN[0].x\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return exp2f(a[0]); }); }, eps},
      {"LG2 OUT[1], IN[1].w\n", [&](auto, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return log2f(b[3]); }); }, eps},
      {"LG2 OUT[1], IN[1].x\n", [&](auto, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return log2f(b[0]); }); }, eps},
      {"POW OUT[1], IN[2].y, IN[0].z\n", [&](auto a, auto, auto c, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return powf(c[1], a[2]); }); }, 1e-4f},
      {"SIN OUT[1], IN[0].x\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return sinf(a[0]); }); }, trig},
      {"SIN OUT[1], IN[0].y\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return sinf(a[1]); }); }, trig},
      {"COS OUT[1], IN[0].z\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return cosf(a[2]); }); }, trig},
      {"COS OUT[1], IN[2].y\n", [&](auto, auto, auto c, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return cosf(c[1]); }); }, trig},
      {"SIN OUT[1], CONST[1].w\n", [&](auto, auto, auto, auto, auto l, auto, float* o) { each(o, [&](uint32_t) { return sinf(l[3]); }); }, trig},
      {"DIV OUT[1], IN[0], IN[1]\n", [&](auto a, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] / b[i]; }); }, eps},
      {"DP2 OUT[1], IN[0], IN[1]\n", [&](auto a, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return a[0] * b[0] + a[1] * b[1]; }); }, eps},
      {"DP3 OUT[1], IN[0], IN[1]\n", [&](auto a, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }); }, eps},
      {"DP4 OUT[1], IN[0], CONST[1]\n", [&](auto a, auto, auto, auto, auto l, auto, float* o) { each(o, [&](uint32_t) { return a[0] * l[0] + a[1] * l[1] + a[2] * l[2] + a[3] * l[3]; }); }, eps},
      {"XPD OUT[1], IN[0], IN[1]\n",
       [&](auto a, auto b, auto, auto, auto, auto, float* o) { o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0]; o[3] = 1.0f; }, eps},
      {"CMP OUT[1], IN[0], IN[1], IN[2]\n", [&](auto a, auto b, auto c, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] < 0 ? b[i] : c[i]; }); }, eps},
      {"SLT OUT[1], IN[0], IN[1]\n", [&](auto a, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] < b[i] ? 1.0f : 0.0f; }); }, eps},
      {"SGE OUT[1], IN[0], IN[0].xxzz\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { const uint32_t s[4] = {0, 0, 2, 2}; each(o, [&](uint32_t i) { return a[i] >= a[s[i]] ? 1.0f : 0.0f; }); }, eps},
      {"SEQ OUT[1], IN[0], IN[0].xxzz\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { const uint32_t s[4] = {0, 0, 2, 2}; each(o, [&](uint32_t i) { return a[i] == a[s[i]] ? 1.0f : 0.0f; }); }, eps},
      {"SNE OUT[1], IN[0], IN[0].xxzz\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { const uint32_t s[4] = {0, 0, 2, 2}; each(o, [&](uint32_t i) { return a[i] != a[s[i]] ? 1.0f : 0.0f; }); }, eps},
      {"SGT OUT[1], IN[0], IN[1]\n", [&](auto a, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return a[i] > b[i] ? 1.0f : 0.0f; }); }, eps},
      {"SLE OUT[1], IN[0], IN[0].xxzz\n", [&](auto a, auto, auto, auto, auto, auto, float* o) { const uint32_t s[4] = {0, 0, 2, 2}; each(o, [&](uint32_t i) { return a[i] <= a[s[i]] ? 1.0f : 0.0f; }); }, eps},
      {"MOV_SAT OUT[1], IN[2]\n", [&](auto, auto, auto c, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return c[i] < 0 ? 0.0f : (c[i] > 1 ? 1.0f : c[i]); }); }, eps},
      {"DP3_SAT OUT[1], IN[0], IN[1]\n", [&](auto a, auto b, auto, auto, auto, auto, float* o) { const float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; each(o, [&](uint32_t) { return d < 0 ? 0.0f : (d > 1 ? 1.0f : d); }); }, eps},
      // Partial writes and a destination that is also a source (lowered sequences must not overwrite it early).
      {"MOV TEMP[0], IN[1]\nMOV TEMP[0].xz, IN[0]\nMOV OUT[1], TEMP[0]\n",
       [&](auto a, auto b, auto, auto, auto, auto, float* o) { o[0] = a[0]; o[1] = b[1]; o[2] = a[2]; o[3] = b[3]; }, eps},
      {"MOV TEMP[0], IN[0]\nLRP TEMP[0], CONST[0].xxxx, TEMP[0], IN[1]\nMOV OUT[1], TEMP[0]\n",
       [&](auto a, auto b, auto, auto, auto, auto, float* o) { each(o, [&](uint32_t i) { return 0.25f * a[i] + 0.75f * b[i]; }); }, eps},
      {"MOV TEMP[0], IN[0]\nDIV TEMP[0], TEMP[0].yxwz, IN[1]\nMOV OUT[1], TEMP[0]\n",
       [&](auto a, auto b, auto, auto, auto, auto, float* o) { const uint32_t s[4] = {1, 0, 3, 2}; each(o, [&](uint32_t i) { return a[s[i]] / b[i]; }); }, eps},
      {"MOV TEMP[0], IN[0]\nXPD TEMP[0], TEMP[0], IN[1]\nMOV OUT[1], TEMP[0]\n",
       [&](auto a, auto b, auto, auto, auto, auto, float* o) { o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0]; o[3] = 1.0f; }, eps},
      {"MOV TEMP[1], IN[0]\nSIN TEMP[1].y, TEMP[1].xxxx\nMOV OUT[1], TEMP[1]\n",
       [&](auto a, auto, auto, auto, auto, auto, float* o) { o[0] = a[0]; o[1] = sinf(a[0]); o[2] = a[2]; o[3] = a[3]; }, trig},
  };
  uint32_t n = 0;
  for (const FloatCase& fc : cases) {
    const Compiled prog = compile(arena, core.caps, vs_program(fc.body));
    CHECK(prog.error == ShaderError::None);
    if (prog.error != ShaderError::None) {
      printf("  %s: %s: %s (line %u)\n", core.name, fc.body, prog.message.c_str(), prog.line);
      continue;
    }
    const VsRun run = run_vs(core, prog, {kA, kB, kC, kR}, {kK0, kK1});
    CHECK(run.ok);
    float want[4];
    fc.want(a, b, c, k0, k1, r, want);
    const bool good = run.outputs.size() == 2 && close4(run.outputs[1], want, fc.tolerance);
    CHECK(good);
    if (!good && run.outputs.size() == 2)
      printf("  %s: %s got %g %g %g %g want %g %g %g %g\n", core.name, fc.body, fl(run.outputs[1], 0), fl(run.outputs[1], 1), fl(run.outputs[1], 2),
             fl(run.outputs[1], 3), want[0], want[1], want[2], want[3]);
    CHECK(close4(run.position, a, 0, vs_needs_z_div(core.caps) ? 0xB : 0xF));   // the position passed through (z: see test_vertex_interface)
    ++n;
  }
  CHECK(n == sizeof(cases) / sizeof(cases[0]));
}


// --- integer programs (HALTI2 and later)

struct IntCase {
  const char* body;
  std::function<uint32_t(uint32_t a, uint32_t b, uint32_t c, uint32_t i)> want;   // per component, `i` the component
};

void test_integer_ops(const Core& core) {
  drivertest::DmaArena arena;
  const ShaderVec ia{{7u, 0xFFFFFFF0u /* -16 */, 0x80000001u, 123456789u}};
  const ShaderVec ib{{3u, 5u, 0xFFFFFFFFu, 40u}};
  const ShaderVec ic{{100u, 0u, 1u, 0xDEADBEEFu}};
  const auto s = [](uint32_t v) { return static_cast<int32_t>(v); };
  const IntCase cases[] = {
      {"UADD OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t, uint32_t) { return a + b; }},
      {"UADD OUT[1], IN[0], -IN[1]\n", [](uint32_t a, uint32_t b, uint32_t, uint32_t) { return a - b; }},
      {"UADD OUT[1], |IN[0]|, IMM[1]\n", [&](uint32_t a, uint32_t, uint32_t, uint32_t) { return (s(a) < 0 ? 0u - a : a) + 4042322160u; }},
      {"UADD OUT[1], IN[0], IMM[2].xxxx\n", [](uint32_t a, uint32_t, uint32_t, uint32_t) { return a + 5u; }},
      {"UADD OUT[1], IN[0], IMM[2].yyyy\n", [](uint32_t a, uint32_t, uint32_t, uint32_t) { return a - 3u; }},
      {"UADD OUT[1], IN[0], -IMM[2].xxxx\n", [](uint32_t a, uint32_t, uint32_t, uint32_t) { return a - 5u; }},
      {"UMUL OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t, uint32_t) { return a * b; }},
      {"UMUL_HI OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t, uint32_t) { return uint32_t((uint64_t(a) * b) >> 32); }},
      {"UMAD OUT[1], IN[0], IN[1], IN[2]\n", [](uint32_t a, uint32_t b, uint32_t c, uint32_t) { return a * b + c; }},
      {"INEG OUT[1], IN[0]\n", [](uint32_t a, uint32_t, uint32_t, uint32_t) { return 0u - a; }},
      {"IMAX OUT[1], IN[0], IN[1]\n", [&](uint32_t a, uint32_t b, uint32_t, uint32_t) { return s(a) > s(b) ? a : b; }},
      {"IMIN OUT[1], IN[0], IN[1]\n", [&](uint32_t a, uint32_t b, uint32_t, uint32_t) { return s(a) < s(b) ? a : b; }},
      {"UMAX OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t, uint32_t) { return a > b ? a : b; }},
      {"UMIN OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t, uint32_t) { return a < b ? a : b; }},
      {"AND OUT[1], IN[0], IMM[1]\n", [](uint32_t a, uint32_t, uint32_t, uint32_t) { return a & 4042322160u; }},
      {"OR OUT[1], IN[0], IN[2]\n", [](uint32_t a, uint32_t, uint32_t c, uint32_t) { return a | c; }},
      {"XOR OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t, uint32_t) { return a ^ b; }},
      {"NOT OUT[1], IN[2]\n", [](uint32_t, uint32_t, uint32_t c, uint32_t) { return ~c; }},
      {"SHL OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t, uint32_t) { return a << (b & 31); }},
      {"USHR OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t, uint32_t) { return a >> (b & 31); }},
      {"ISHR OUT[1], IN[0], IN[1]\n", [&](uint32_t a, uint32_t b, uint32_t, uint32_t) { return uint32_t(s(a) >> (b & 31)); }},
      {"USEQ OUT[1], IN[0], IN[0].xxzz\n", [](uint32_t, uint32_t, uint32_t, uint32_t i) { return (i == 0 || i == 2) ? 0xFFFFFFFFu : 0u; }},
      {"USNE OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t, uint32_t) { return a != b ? 0xFFFFFFFFu : 0u; }},
      {"USLT OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t, uint32_t) { return a < b ? 0xFFFFFFFFu : 0u; }},
      {"USGE OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t, uint32_t) { return a >= b ? 0xFFFFFFFFu : 0u; }},
      {"ISLT OUT[1], IN[0], IN[1]\n", [&](uint32_t a, uint32_t b, uint32_t, uint32_t) { return s(a) < s(b) ? 0xFFFFFFFFu : 0u; }},
      {"ISGE OUT[1], IN[0], IN[1]\n", [&](uint32_t a, uint32_t b, uint32_t, uint32_t) { return s(a) >= s(b) ? 0xFFFFFFFFu : 0u; }},
      {"UCMP OUT[1], IN[2], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t c, uint32_t) { return c ? a : b; }},
      {"I2F OUT[1], IN[0]\n", [&](uint32_t a, uint32_t, uint32_t, uint32_t) { return vivgc_u(float(s(a))); }},
      {"U2F OUT[1], IN[1]\n", [](uint32_t, uint32_t b, uint32_t, uint32_t) { return vivgc_u(float(b)); }},
      {"MOV TEMP[0], IMM[0]\nF2I OUT[1], TEMP[0]\n", [](uint32_t, uint32_t, uint32_t, uint32_t i) { const float f[4] = {0.5f, 2.0f, -1.5f, 0.1f}; return uint32_t(int32_t(f[i])); }},
      {"MOV TEMP[0], IMM[0]\nF2U OUT[1], TEMP[0].yyyy\n", [](uint32_t, uint32_t, uint32_t, uint32_t) { return 2u; }},
      {"FSLT OUT[1], IMM[0], IMM[0].yyyy\n", [](uint32_t, uint32_t, uint32_t, uint32_t i) { return i == 1 ? 0u : 0xFFFFFFFFu; }},
      {"FSGE OUT[1], IMM[0], IMM[0].yyyy\n", [](uint32_t, uint32_t, uint32_t, uint32_t i) { return i == 1 ? 0xFFFFFFFFu : 0u; }},
      {"FSEQ OUT[1], IMM[0], IMM[0].yyyy\n", [](uint32_t, uint32_t, uint32_t, uint32_t i) { return i == 1 ? 0xFFFFFFFFu : 0u; }},
      {"FSNE OUT[1], IMM[0], IMM[0].yyyy\n", [](uint32_t, uint32_t, uint32_t, uint32_t i) { return i == 1 ? 0u : 0xFFFFFFFFu; }},
  };
  for (const IntCase& ic_ : cases) {
    const std::string text = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0..1]\n"
                             "IMM[0] FLT32 { 0.5000, 2.0000, -1.5000, 0.1000}\nIMM[1] UINT32 {4042322160, 4042322160, 4042322160, 4042322160}\n"
                             "IMM[2] INT32 {5, -3, 0, 0}\nMOV OUT[0], IN[0]\n" +
                             std::string(ic_.body) + "END\n";
    const Compiled prog = compile(arena, core.caps, text);
    CHECK(prog.error == ShaderError::None);
    if (prog.error != ShaderError::None) {
      printf("  %s: %s: %s\n", core.name, ic_.body, prog.message.c_str());
      continue;
    }
    const VsRun run = run_vs(core, prog, {ia, ib, ic}, {});
    CHECK(run.ok);
    bool good = run.outputs.size() == 2;
    for (uint32_t i = 0; good && i < 4; ++i) good &= run.outputs[1].c[i] == ic_.want(ia.c[i], ib.c[i], ic.c[i], i);
    CHECK(good);
    if (!good && run.outputs.size() == 2)
      printf("  %s: %s got %08x %08x %08x %08x want %08x %08x %08x %08x\n", core.name, ic_.body, run.outputs[1].c[0], run.outputs[1].c[1],
             run.outputs[1].c[2], run.outputs[1].c[3], ic_.want(ia.c[0], ib.c[0], ic.c[0], 0), ic_.want(ia.c[1], ib.c[1], ic.c[1], 1),
             ic_.want(ia.c[2], ib.c[2], ic.c[2], 2), ic_.want(ia.c[3], ib.c[3], ic.c[3], 3));
  }
  // Large shift counts are masked to 5 bits.
  const ShaderVec big{{33u, 64u, 0xFFFFFFE1u, 31u}};
  const Compiled shl = compile(arena, core.caps, "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nSHL OUT[1], IN[0], IN[1]\nEND\n");
  CHECK(shl.error == ShaderError::None);
  const VsRun r = run_vs(core, shl, {ShaderVec{{1, 1, 1, 1}}, big}, {});
  CHECK(r.ok && r.outputs[1].c[0] == 2u && r.outputs[1].c[1] == 1u && r.outputs[1].c[2] == 2u && r.outputs[1].c[3] == 0x80000000u);
}

void test_integers_refused(const Core& core) {
  drivertest::DmaArena arena;
  const Compiled c = compile(arena, core.caps, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nUADD OUT[0], IN[0], IN[0]\nEND\n");
  CHECK(c.error == ShaderError::Unsupported && c.line == 4);
  const Compiled u = compile(arena, core.caps, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nUIF IN[0].xxxx\nMOV OUT[0], IN[0]\nENDIF\nEND\n");
  CHECK(u.error == ShaderError::Unsupported);
}

// --- control flow

void test_control_flow(const Core& core) {
  drivertest::DmaArena arena;
  const std::string text =
      "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0..1]\n"
      "IMM[0] FLT32 { 1.0000, 2.0000, 3.0000, 4.0000}\n"
      "MOV OUT[0], IN[0]\n"
      "MOV TEMP[0], IMM[0].xxxx\n"
      "IF IN[0].xxxx\n"
      "  MOV TEMP[0].y, IMM[0].yyyy\n"
      "  IF IN[0].yyyy\n"
      "    MOV TEMP[0].z, IMM[0].zzzz\n"
      "  ELSE\n"
      "    MOV TEMP[0].z, IMM[0].wwww\n"
      "  ENDIF\n"
      "ELSE\n"
      "  MOV TEMP[0].w, IMM[0].wwww\n"
      "ENDIF\n"
      "MOV OUT[1], TEMP[0]\n"
      "END\n";
  const Compiled c = compile(arena, core.caps, text);
  CHECK(c.error == ShaderError::None);
  struct Want {
    float x, y;
    float out[4];
  };
  const Want wants[] = {{0.0f, 1.0f, {1, 1, 1, 4}}, {-0.0f, 0.0f, {1, 1, 1, 4}}, {2.0f, 1.0f, {1, 2, 3, 1}}, {-3.0f, 0.0f, {1, 2, 4, 1}}};
  for (const Want& w : wants) {
    const VsRun r = run_vs(core, c, {vivgc_vec(w.x, w.y, 0, 0)}, {});
    CHECK(r.ok && close4(r.outputs[1], w.out, 0));
  }
  // An IF ending the program: the branch target is a NOP after the last instruction.
  const Compiled tail = compile(arena, core.caps, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nIF IN[0].xxxx\nMOV OUT[0].x, IN[0].yyyy\nENDIF\nEND\n");
  CHECK(tail.error == ShaderError::None);
  for (const float x : {0.0f, 5.0f}) {
    const VsRun r = run_vs(core, tail, {vivgc_vec(x, 9, 0, 1)}, {});
    CHECK(r.ok && fl(r.outputs[0], 0) == (x != 0 ? 9.0f : 0.0f));
  }
  // An empty program is one NOP.
  const Compiled empty = compile(arena, core.caps, "VERT\nEND\n");
  CHECK(empty.error == ShaderError::None && empty.words.size() == 4 && (empty.words[0] & 0x3F) == 0);
  // Bad nesting.
  CHECK(compile(arena, core.caps, "VERT\nDCL IN[0]\nIF IN[0].xxxx\nEND\n").error == ShaderError::BadArgument);
  CHECK(compile(arena, core.caps, "VERT\nELSE\nEND\n").error == ShaderError::BadArgument);
  CHECK(compile(arena, core.caps, "VERT\nENDIF\nEND\n").error == ShaderError::BadArgument);
  CHECK(compile(arena, core.caps, "VERT\nDCL IN[0]\nIF IN[0].xxxx\nELSE\nELSE\nENDIF\nEND\n").error == ShaderError::BadArgument);
  std::string deep = "VERT\nDCL IN[0]\n";
  for (int i = 0; i < 33; ++i) deep += "IF IN[0].xxxx\n";
  for (int i = 0; i < 33; ++i) deep += "ENDIF\n";
  CHECK(compile(arena, core.caps, deep + "END\n").error == ShaderError::TooLarge);
  if (core.model.integers) {
    const Compiled u = compile(arena, core.caps,
                               "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nIMM[0] FLT32 { 1.0000, 2.0000, 3.0000, 4.0000}\n"
                               "MOV OUT[0], IN[0]\nMOV OUT[1], IMM[0].xxxx\nUIF IN[0].yyyy\nMOV OUT[1], IMM[0].wwww\nENDIF\nEND\n");
    CHECK(u.error == ShaderError::None);
    for (const uint32_t y : {0u, 1u, 0x80000000u}) {
      const VsRun r = run_vs(core, u, {ShaderVec{{0, y, 0, 0}}}, {});
      CHECK(r.ok && fl(r.outputs[1], 0) == (y ? 4.0f : 1.0f));
    }
  }
}

// --- fragment shaders

struct FsRun {
  bool ok = false;
  bool killed = false;
  std::vector<ShaderVec> colours;   // by render target
};

FsRun run_fs(const Core& core, const Compiled& c, const ShaderVec& position, const std::vector<ShaderVec>& varyings, bool front,
             const std::vector<ShaderVec>& consts, std::function<ShaderVec(uint32_t, uint32_t, const ShaderVec&)> sample = {}) {
  FsRun r;
  if (c.error != ShaderError::None) {
    printf("  %s: run of a program that did not compile: %s (line %u)\n", core.name, c.message.c_str(), c.line);
    r.colours.resize(8);
    return r;
  }
  FakeVivGcShaderCore m(core.model);
  m.t[0] = position;
  for (uint32_t v = 0; v < varyings.size(); ++v) m.t[v + 1] = varyings[v];
  m.internal[0] = front ? ShaderVec{{vivgc_u(1.0f), 0, 0, 0}} : ShaderVec{};
  load_uniforms(m, c, consts);
  m.sample = sample;
  r.ok = m.run(c.words);
  for (const std::string& v : m.violations) printf("  model (%s): %s\n", core.name, v.c_str());
  r.killed = m.killed;
  for (uint32_t t = 0; t < 8; ++t) {
    const uint32_t word = c.md.target[t < 4 ? shader_target::kColorRegisters0 : shader_target::kColorRegisters1];
    const uint32_t reg = (word >> (8 * (t % 4))) & 0xFF;
    r.colours.push_back(reg < 128 ? m.t[reg] : ShaderVec{});
  }
  return r;
}

void test_fragment(const Core& core) {
  drivertest::DmaArena arena;
  const std::string text =
      "FRAG\nDCL IN[0], GENERIC[0]\nDCL IN[1], POSITION\nDCL IN[2], GENERIC[1], CONSTANT\nDCL IN[3], FACE\n"
      "DCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL CONST[0]\nDCL TEMP[0]\n"
      "MUL OUT[0], IN[0], CONST[0]\n"
      "MOV OUT[2], IN[3].xxxx\n"
      "ADD TEMP[0], IN[1], IN[2]\n"
      "CMP OUT[1], -IN[3].xxxx, TEMP[0], IN[2]\n"
      "END\n";
  const Compiled c = compile(arena, core.caps, text);
  CHECK(c.error == ShaderError::None);
  CHECK(c.md.stage == gpu::ShaderBackendStage::Fragment && c.md.inputs[0].location == 0 && c.md.inputs[2].location == 1 && c.md.inputs[2].flat);
  CHECK(c.md.inputs[1].location == gpu::ShaderLink::kNoLocation && c.md.inputs[3].location == gpu::ShaderLink::kNoLocation);
  CHECK(c.md.target[shader_target::kVaryings] == 2 && c.md.color_outputs == 0x7);
  CHECK((c.md.target[shader_target::kFlags] & (shader_target::kFlagPositionInput | shader_target::kFlagFaceInput)) ==
        (shader_target::kFlagPositionInput | shader_target::kFlagFaceInput));
  const ShaderVec pos = vivgc_vec(10, 20, 0.5f, 1), v0 = vivgc_vec(1, 2, 3, 4), v1 = vivgc_vec(0.5f, 0.25f, 0.125f, 1);
  for (const bool front : {true, false}) {
    const FsRun r = run_fs(core, c, pos, {v0, v1}, front, {vivgc_vec(2, 3, 4, 5)});
    CHECK(r.ok && !r.killed);
    const float c0[4] = {2, 6, 12, 20};
    CHECK(close4(r.colours[0], c0, 0));
    const float front_c1[4] = {10.5f, 20.25f, 0.625f, 2};
    const float back_c1[4] = {0.5f, 0.25f, 0.125f, 1};
    CHECK(close4(r.colours[1], front ? front_c1 : back_c1, 0));
    const float face[4] = {front ? 1.0f : -1.0f, front ? 1.0f : -1.0f, front ? 1.0f : -1.0f, front ? 1.0f : -1.0f};   // TGSI FACE: +1 / -1
    CHECK(close4(r.colours[2], face, 0));
  }
  // KILL_IF and KILL.
  const Compiled k = compile(arena, core.caps, "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR[0]\nKILL_IF IN[0].xyzz\nMOV OUT[0], IN[0]\nEND\n");
  CHECK(k.error == ShaderError::None && k.md.discards);
  CHECK(!run_fs(core, k, {}, {vivgc_vec(0, 1, 2, -5)}, true, {}).killed);   // .w not tested
  CHECK(run_fs(core, k, {}, {vivgc_vec(0, 1, -2, 5)}, true, {}).killed);
  CHECK(run_fs(core, k, {}, {vivgc_vec(-0.001f, 1, 2, 5)}, true, {}).killed);
  const Compiled k2 = compile(arena, core.caps, "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR[0]\nIF IN[0].xxxx\nKILL\nENDIF\nMOV OUT[0], IN[0]\nEND\n");
  CHECK(k2.error == ShaderError::None);
  CHECK(run_fs(core, k2, {}, {vivgc_vec(1, 0, 0, 0)}, true, {}).killed && !run_fs(core, k2, {}, {vivgc_vec(0, 0, 0, 0)}, true, {}).killed);
  CHECK(compile(arena, core.caps, "VERT\nKILL\nEND\n").error == ShaderError::BadArgument);
  // COLOR[0] to every target.
  gpu::ShaderOptions three;
  three.color_targets = 3;
  const Compiled all = compile(arena, core.caps, "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", three);
  CHECK(all.error == ShaderError::None && all.md.color_outputs == 0x7 && (all.md.target[shader_target::kFlags] & shader_target::kFlagColor0AllTargets));
  CHECK((all.md.target[shader_target::kColorRegisters0] & 0xFF) == ((all.md.target[shader_target::kColorRegisters0] >> 16) & 0xFF));
  // Depth output and other outputs are refused.
  CHECK(compile(arena, core.caps, "FRAG\nDCL OUT[0], POSITION\nEND\n").error == ShaderError::Unsupported);
  CHECK(compile(arena, core.caps, "FRAG\nDCL OUT[0], GENERIC[0]\nEND\n").error == ShaderError::Unsupported);
  gpu::ShaderOptions depth;
  depth.write_depth = true;
  CHECK(compile(arena, core.caps, "FRAG\nDCL OUT[0], COLOR\nEND\n", depth).error == ShaderError::Unsupported);
  // Too many varyings for the core.
  std::string many = "FRAG\n";
  for (uint32_t i = 0; i <= core.caps.max_varyings; ++i) many += "DCL IN[" + std::to_string(i) + "], GENERIC[" + std::to_string(i) + "]\n";
  CHECK(compile(arena, core.caps, many + "DCL OUT[0], COLOR\nEND\n").error == ShaderError::TooLarge);
}

// --- textures

void test_textures(const Core& core) {
  drivertest::DmaArena arena;
  const auto sampler = [](uint32_t id, uint32_t opcode, const ShaderVec& coord) {
    return vivgc_vec(float(id), float(opcode), vivgc_f(coord.c[0]) + vivgc_f(coord.c[1]), vivgc_f(coord.c[3]));
  };
  const Compiled f = compile(arena, core.caps,
                             "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nDCL SAMP[0..3]\n"
                             "TEX OUT[0], IN[0], SAMP[3], 2D\nTXB OUT[1], IN[0], SAMP[1]\nTXL OUT[2].xy, IN[0].yxzw, SAMP[0]\nEND\n");
  CHECK(f.error == ShaderError::None && f.md.samplers_used == 0xB && f.md.target[shader_target::kSamplerBase] == 0);
  const FsRun r = run_fs(core, f, {}, {vivgc_vec(1, 2, 3, 4)}, true, {}, sampler);
  CHECK(r.ok);
  const float t0[4] = {3, 0x18, 3, 4}, t1[4] = {1, 0x19, 3, 4}, t2[4] = {0, 0x1B, 0, 0};
  CHECK(close4(r.colours[0], t0, 0) && close4(r.colours[1], t1, 0) && close4(r.colours[2], t2, 0, 0x3));
  CHECK(fl(r.colours[2], 2) == 0 && fl(r.colours[2], 3) == 0);   // not written
  // Undeclared and out-of-range samplers.
  CHECK(compile(arena, core.caps, "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\nTEX OUT[0], IN[0], SAMP[1]\nEND\n").error == ShaderError::BadArgument);
  const uint32_t fragment_samplers = core.caps.halti_at_least(1) ? 16 : 8;
  if (fragment_samplers < 16) {
    CHECK(compile(arena, core.caps, "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0..8]\nTEX OUT[0], IN[0], SAMP[8]\nEND\n").error ==
          ShaderError::Unsupported);
  }
  // Vertex texturing: the vertex samplers follow the fragment ones unless unified.
  const Compiled v = compile(arena, core.caps, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0..1]\nTXL OUT[0], IN[0], SAMP[1]\nEND\n");
  if (core.caps.model == kModelGc400) {
    CHECK(v.error == ShaderError::Unsupported);
    return;
  }
  CHECK(v.error == ShaderError::None);
  const uint32_t base = core.caps.unified_samplers ? 0 : fragment_samplers;
  CHECK(v.md.target[shader_target::kSamplerBase] == base && v.md.samplers_used == 0x2);
  const VsRun vr = run_vs(core, v, {vivgc_vec(1, 1, 0, 2)}, {}, 0, 0, sampler);
  CHECK(vr.ok && fl(vr.outputs[0], 0) == float(base + 1) && fl(vr.outputs[0], 1) == float(0x1B));
}

// --- vertex shader interface

void test_vertex_interface(const Core& core) {
  drivertest::DmaArena arena;
  const std::string ids = "VERT\nDCL IN[0]\nDCL IN[1], VERTEXID\nDCL IN[2], INSTANCEID\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
                          "MOV OUT[0], IN[0]\nU2F OUT[1].x, IN[1]\nU2F OUT[1].y, IN[2]\nEND\n";
  const Compiled c = compile(arena, core.caps, ids);
  if (!core.caps.halti_at_least(5)) {
    CHECK(c.error == ShaderError::Unsupported || (!core.model.integers && c.error == ShaderError::Unsupported));
  } else {
    CHECK(c.error == ShaderError::None);
    CHECK((c.md.target[shader_target::kFlags] & (shader_target::kFlagVertexId | shader_target::kFlagInstanceId)) ==
          (shader_target::kFlagVertexId | shader_target::kFlagInstanceId));
    CHECK(c.md.target[shader_target::kIdRegister] == 1 && c.md.target[shader_target::kAttributes] == 1);
    const VsRun r = run_vs(core, c, {vivgc_vec(1, 2, 3, 4)}, {}, 77, 5);
    CHECK(r.ok && fl(r.outputs[1], 0) == 77.0f && fl(r.outputs[1], 1) == 5.0f);
  }
  // Point size, attributes in order, an unused attribute keeps its slot.
  const Compiled p = compile(arena, core.caps,
                             "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], PSIZE\nDCL OUT[2], COLOR[0]\n"
                             "MOV OUT[0], IN[2]\nMOV OUT[1], IN[0].wwww\nMOV OUT[2], IN[0]\nEND\n");
  CHECK(p.error == ShaderError::None);
  CHECK(p.md.inputs[0].location == 0 && p.md.inputs[1].location == 1 && p.md.inputs[2].location == 2 && p.md.attributes_used == 0x5);
  CHECK(p.md.target[shader_target::kPointSizeRegister] != kNoTargetRegister);
  const VsRun pr = run_vs(core, p, {vivgc_vec(1, 2, 3, 7), vivgc_vec(9, 9, 9, 9), vivgc_vec(5, 6, 0.5f, 2)}, {});
  CHECK(pr.ok && fl(pr.outputs[1], 0) == 7.0f && fl(pr.outputs[2], 3) == 7.0f);
  // The z fix: z' = (z + w) / 2 on the cores that need it.
  const float z = fl(pr.outputs[0], 2);
  if (vs_needs_z_div(core.caps)) CHECK(z == 1.25f && (p.md.target[shader_target::kFlags] & shader_target::kFlagZFix));
  else CHECK(z == 0.5f && !(p.md.target[shader_target::kFlags] & shader_target::kFlagZFix));
  // Too many attributes or outputs.
  VivGc3dCaps few = core.caps;
  few.vertex_elements = 2;
  CHECK(compile(arena, few, "VERT\nDCL IN[0..2]\nEND\n").error == ShaderError::TooLarge);
  few = core.caps;
  few.vs_outputs = 1;
  CHECK(compile(arena, few, "VERT\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nEND\n").error == ShaderError::TooLarge);
  CHECK(compile(arena, core.caps, "VERT\nDCL OUT[0], FACE\nEND\n").error == ShaderError::BadArgument);
}

// --- resources and limits

void test_registers(const Core& core) {
  drivertest::DmaArena arena;
  // 20 values live at once.
  std::string text = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0..19]\nMOV OUT[0], IN[0]\n";
  for (int i = 0; i < 20; ++i) text += "ADD TEMP[" + std::to_string(i) + "], IN[0], IN[0].yyyy\n";
  text += "MOV TEMP[0].y, IN[0].zzzz\n";
  for (int i = 1; i < 20; ++i) text += "ADD TEMP[0], TEMP[0], TEMP[" + std::to_string(i) + "]\n";
  text += "MOV OUT[1], TEMP[0]\n";
  text += "END\n";
  const Compiled c = compile(arena, core.caps, text);
  CHECK(c.error == ShaderError::None && c.md.target[shader_target::kTemps] >= 20 && c.md.target[shader_target::kTemps] <= 23);
  const VsRun r = run_vs(core, c, {vivgc_vec(1, 2, 3, 4)}, {});
  const float want2[4] = {60, 79, 100, 120};   // 20 x (a + a.y) = 20 x (3, 4, 5, 6), .y: the first term replaced by 3 (19 x 4 + 3)
  CHECK(r.ok && close4(r.outputs[1], want2, 0));
  VivGc3dCaps tight = core.caps;
  tight.register_max = 12;
  CHECK(compile(arena, tight, text).error == ShaderError::TooLarge);
  // Dead values do not hold registers: 100 TEMPs used one after another fit in a handful.
  std::string chain = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..99]\nMOV TEMP[0], IN[0]\n";
  for (int i = 1; i < 100; ++i) chain += "ADD TEMP[" + std::to_string(i) + "], TEMP[" + std::to_string(i - 1) + "], IN[0]\n";
  chain += "MOV OUT[0], TEMP[99]\nEND\n";
  tight.register_max = 4;
  const Compiled ch = compile(arena, tight, chain);
  CHECK(ch.error == ShaderError::None && ch.md.target[shader_target::kTemps] <= 4);
  Core small = core;
  small.caps = tight;
  small.model.register_max = 4;
  const VsRun cr = run_vs(small, ch, {vivgc_vec(1, 2, 3, 4)}, {});
  const float cw[4] = {100, 200, 300, 400};
  CHECK(cr.ok && (vs_needs_z_div(core.caps) || close4(cr.outputs[0], cw, 0)));
}

void test_uniforms_and_limits(const Core& core) {
  drivertest::DmaArena arena;
  // Literal rows follow the CONST rows; scalars are packed and shared.
  const Compiled c = compile(arena, core.caps,
                             "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0..2]\nIMM[0] FLT32 { 0.3000, 0.7000, 1.3000, 2.3000}\n"
                             "MAD OUT[0], IN[0], IMM[0], CONST[1]\nEND\n");
  CHECK(c.error == ShaderError::None && c.md.constant_rows == 2);
  CHECK(c.uniforms.size() >= 16 && c.uniforms[4].kind == gpu::ShaderUniform::Kind::Constant && c.uniforms[4].index == 1 &&
        c.uniforms[4].component == 0 && c.uniforms[12].kind == gpu::ShaderUniform::Kind::Literal && c.uniforms[12].bits == vivgc_u(0.3f));
  const ShaderVec k1 = vivgc_vec(1, 1, 1, 1);
  const VsRun r = run_vs(core, c, {vivgc_vec(1, 2, 3, 4)}, {ShaderVec{}, k1, ShaderVec{}});
  const float want[4] = {1.3f, 2.4f, 4.9f, 10.2f};
  CHECK(r.ok && (vs_needs_z_div(core.caps) || close4(r.outputs[0], want, 1e-6f)));
  // A literal row whose values equal the row single constants are being packed into is not shared with it (the packing fills the
  // rest of that row later): SSG's 1.0 opens a packed row, IMM[1] is all 1.0, then SIN adds more single constants.
  const Compiled packed = compile(arena, core.caps,
                                  "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[1]\nDCL OUT[3], GENERIC[2]\n"
                                  "IMM[0] FLT32 { 0.3000, 0.7000, 1.3000, 2.3000}\nIMM[1] FLT32 { 1.0000, 1.0000, 1.0000, 1.0000}\n"
                                  "MOV OUT[0], IN[0]\nSSG OUT[1], IN[0]\nMUL OUT[2], IN[0], IMM[1]\nSIN OUT[3], IN[0].yyyy\nEND\n");
  CHECK(packed.error == ShaderError::None);
  const VsRun pr = run_vs(core, packed, {vivgc_vec(-1, 2, 3, 4)}, {});
  const float ssg[4] = {-1, 1, 1, 1}, mul[4] = {-1, 2, 3, 4}, sine[4] = {sinf(2), sinf(2), sinf(2), sinf(2)};
  CHECK(pr.ok && close4(pr.outputs[1], ssg, 0) && close4(pr.outputs[2], mul, 0) && close4(pr.outputs[3], sine, 2.5e-3f));
  // Too many uniform rows for the stage.
  VivGc3dCaps few = core.caps;
  few.vs_uniforms = 3;
  CHECK(compile(arena, few, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0..2]\nIMM[0] FLT32 { 0.3000, 0.7000, 1.3000, 2.3000}\n"
                            "MAD OUT[0], IN[0], IMM[0], CONST[1]\nEND\n").error == ShaderError::TooLarge);
  few.vs_uniforms = 4;
  CHECK(compile(arena, few, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0..2]\nIMM[0] FLT32 { 0.3000, 0.7000, 1.3000, 2.3000}\n"
                            "MAD OUT[0], IN[0], IMM[0], CONST[1]\nEND\n").error == (vs_needs_z_div(core.caps) && !core.model.immediates ? ShaderError::TooLarge : ShaderError::None));
  // Instruction memory without an instruction cache, and max_code_bytes.
  std::string longer = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0]\nMOV TEMP[0], IN[0]\n";
  for (int i = 0; i < 40; ++i) longer += "ADD TEMP[0], TEMP[0], IN[0]\n";
  longer += "MOV OUT[0], TEMP[0]\nEND\n";
  VivGc3dCaps tiny = core.caps;
  tiny.instruction_count = 16;
  const ShaderError e = compile(arena, tiny, longer).error;
  CHECK(e == ((tiny.has(MesaFeature::InstructionCache) || tiny.halti_at_least(5)) ? ShaderError::None : ShaderError::TooLarge));
  gpu::ShaderOptions cap;
  cap.max_code_bytes = 16 * 20;
  CHECK(compile(arena, core.caps, longer, cap).error == ShaderError::TooLarge);
  cap.max_code_bytes = 16 * 50;
  CHECK(compile(arena, core.caps, longer, cap).error == ShaderError::None);
  // Undeclared registers and stages.
  CHECK(compile(arena, core.caps, "VERT\nDCL OUT[0], POSITION\nMOV OUT[0], TEMP[0]\nEND\n").error != ShaderError::None);
  VivGcShaderBackend backend(arena, core.caps);
  CHECK(backend.ready() && backend.supports(gpu::ShaderBackendStage::Vertex) && backend.supports(gpu::ShaderBackendStage::Fragment));
  CHECK(!backend.supports(gpu::ShaderBackendStage::Compute));
  gpu::ShaderBinary bin(arena);
  gpu::ShaderSource src;
  src.stage = gpu::ShaderBackendStage::Compute;
  src.text = StringView("COMP\nEND\n");
  CHECK(backend.compile(src, {}, bin) == ShaderError::BadArgument);
  VivGc3dCaps no3d = core.caps;
  no3d.features = MesaFeatureSet{};
  VivGcShaderBackend none(arena, no3d);
  CHECK(!none.supports(gpu::ShaderBackendStage::Vertex));
  // Parse errors carry their line.
  const Compiled bad = compile(arena, core.caps, "VERT\nDCL IN[0]\nFOO OUT[0], IN[0]\nEND\n");
  CHECK(bad.error == ShaderError::Parse && bad.line == 3);
}

// The one-uniform limit: an instruction reading two CONST rows (or a CONST row and a literal) has one moved into a temporary first.
void test_one_uniform(const Core& core) {
  drivertest::DmaArena arena;
  const Compiled c = compile(arena, core.caps,
                             "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..2]\nIMM[0] FLT32 { 0.3000, 0.7000, 1.3000, 2.3000}\n"
                             "DCL TEMP[0]\nMOV OUT[0], IN[0]\nMAD TEMP[0], CONST[0], CONST[1], CONST[2]\nMAD OUT[1], TEMP[0], CONST[2].xxxx, IMM[0]\nEND\n");
  CHECK(c.error == ShaderError::None);
  const VsRun r = run_vs(core, c, {vivgc_vec(1, 2, 3, 4)}, {vivgc_vec(1, 2, 3, 4), vivgc_vec(5, 6, 7, 8), vivgc_vec(-1, -2, -3, -4)});
  const float want[4] = {(5 - 1) * -1 + 0.3f, (12 - 2) * -1 + 0.7f, (21 - 3) * -1 + 1.3f, (32 - 4) * -1 + 2.3f};
  CHECK(r.ok && close4(r.outputs[1], want, 1e-6f));
  // With the limit the model rejects any instruction with two rows (checked inside run()); count the extra MOVs.
  if (core.model.one_const_limit) CHECK(c.md.target[shader_target::kInstructions] >= 4);
}

// --- linkage

void test_link(const Core& core) {
  drivertest::DmaArena arena;
  const Compiled vs = compile(arena, core.caps,
                              "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[3]\nDCL OUT[2], COLOR[0]\nDCL OUT[3], PSIZE\n"
                              "MOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nMOV OUT[2], IN[1].wzyx\nMOV OUT[3], IN[0].xxxx\nEND\n");
  const Compiled ps = compile(arena, core.caps,
                              "FRAG\nDCL IN[0], COLOR[0]\nDCL IN[1], GENERIC[3], CONSTANT\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\n"
                              "MOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n");
  CHECK(vs.error == ShaderError::None && ps.error == ShaderError::None);
  VivGcShaderLink link;
  CHECK(link_shader_interfaces(vs.md, ps.md, 2, &link) == ShaderLinkStatus::Ok);
  CHECK(link.varying_count == 2 && link.vs.input_count == 2 && link.vs.input_registers[1] == 1);
  CHECK(link.vs.position_register == vs.md.target[shader_target::kPositionRegister]);
  CHECK(link.vs.point_size_register == vs.md.target[shader_target::kPointSizeRegister]);
  CHECK(link.varyings[0].vs_register == vs.md.outputs[2].location && link.varyings[0].color);
  CHECK(link.varyings[1].vs_register == vs.md.outputs[1].location && link.varyings[1].interpolation == Interpolation::Flat);
  CHECK(link.ps.render_targets == 2 && link.ps.color_registers[1] == ps.md.outputs[1].location);
  // Running both: the VS output registers carry what the PS reads.
  const VsRun vr = run_vs(core, vs, {vivgc_vec(1, 2, 3, 4), vivgc_vec(5, 6, 7, 8)}, {});
  CHECK(vr.ok);
  const FsRun fr = run_fs(core, ps, {}, {vr.outputs[2], vr.outputs[1]}, true, {});
  const float c0[4] = {8, 7, 6, 5}, c1[4] = {5, 6, 7, 8};
  CHECK(fr.ok && close4(fr.colours[0], c0, 0) && close4(fr.colours[1], c1, 0));
  // Into the link states.
  if (core.caps.halti_at_least(0) && !core.caps.halti_at_least(5)) {
    drivertest::FakeVivGcStream s;
    VivGcCommandWriter w = s.writer();
    const ShaderPlacement placement = core.caps.halti_at_least(1) ? ShaderPlacement::UnifiedStates : ShaderPlacement::SeparateStates;
    CHECK(emit_shader_link(w, core.caps, placement, link.vs, ArrayView<const VivGcVarying>(link.varyings, link.varying_count), link.ps, false));
    CHECK(s.run(w));
    CHECK((s.fe.state[reg::kVsInputCount] & 0xFF) == 2);
  }
  // Refusals.
  CHECK(link_shader_interfaces(ps.md, vs.md, 1, &link) == ShaderLinkStatus::BadStage);
  CHECK(link_shader_interfaces(vs.md, ps.md, 9, &link) == ShaderLinkStatus::TooManyTargets);
  gpu::ShaderMetadata odd = ps.md;
  odd.inputs[1].location = 20;
  CHECK(link_shader_interfaces(vs.md, odd, 1, &link) == ShaderLinkStatus::TooManyVaryings);
  odd = ps.md;
  odd.target[shader_target::kVaryings] = 5;
  CHECK(link_shader_interfaces(vs.md, odd, 1, &link) == ShaderLinkStatus::TooManyVaryings);
  CHECK(strcmp(shader_link_status_name(ShaderLinkStatus::TooManyTargets), "too many targets") == 0);
  CHECK(strcmp(shader_link_status_name(static_cast<ShaderLinkStatus>(9)), "unknown") == 0);
}

// --- robustness

const char* const kBigProgram =
    "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..3]\nDCL TEMP[0..3]\nDCL SAMP[0]\n"
    "IMM[0] FLT32 { 0.3000, 0.7000, 1.3000, 2.3000}\n"
    "MAD TEMP[0], IN[0], CONST[0], CONST[1]\nSIN TEMP[1].x, TEMP[0].xxxx\nCOS TEMP[1].y, TEMP[0].yyyy\nLG2 TEMP[1].z, IMM[0].wwww\n"
    "IF TEMP[1].xxxx\nPOW TEMP[2], TEMP[1].zzzz, IMM[0].xxxx\nELSE\nDIV TEMP[2], IN[1], CONST[2]\nENDIF\n"
    "XPD TEMP[3], TEMP[2], IN[1]\nLRP OUT[1], TEMP[1].xxxx, TEMP[3], CONST[3]\nMOV OUT[0], TEMP[0]\nEND\n";

// Every allocation of the backend failing in turn, on a program parsed beforehand (the backend's own allocations), then with the parse
// included: the shared parser reports some failed allocations as a malformed line (an integration request in the status file), so there a
// Parse result is accepted too.
void test_out_of_memory(const Core& core) {
  drivertest::DmaArena parse_arena;
  gcn::TgsiShader parsed(parse_arena);
  const char* parse_error = nullptr;
  uint32_t parse_line = 0;
  CHECK(gcn::parse_tgsi(parse_arena, StringView(kBigProgram), &parsed, &parse_error, &parse_line));
  for (const bool preparsed : {true, false}) {
    bool succeeded = false;
    for (uint32_t i = 0; i < 400 && !succeeded; ++i) {
      drivertest::DmaArena arena;
      arena.fail_after(i);
      VivGcShaderBackend backend(arena, core.caps);
      gpu::ShaderBinary bin(arena);
      gpu::ShaderSource src;
      src.text = StringView(kBigProgram);
      if (preparsed) src.parsed = &parsed;
      const ShaderError e = backend.compile(src, {}, bin);
      const bool fine = e == ShaderError::None || e == ShaderError::OutOfMemory || (!preparsed && e == ShaderError::Parse);
      CHECK(fine);
      if (!fine) printf("  oom %u: %d %s\n", i, int(e), bin.message);
      succeeded = e == ShaderError::None;
      arena.clear_failures();
    }
    CHECK(succeeded);
  }
}

void test_mutations(const Core& core) {
  drivertest::DmaArena arena;
  VivGcShaderBackend backend(arena, core.caps);
  const std::string text = kBigProgram;
  uint32_t ok = 0;
  const auto attempt = [&](const std::string& t) {
    gpu::ShaderBinary bin(arena);
    gpu::ShaderSource src;
    src.text = StringView(t.data(), t.size());
    const ShaderError e = backend.compile(src, {}, bin);
    if (e == ShaderError::None) {
      ++ok;
      CHECK(bin.code.size() % 16 == 0 && bin.code.size() > 0);
    } else {
      CHECK(bin.message != nullptr && bin.message[0] != 0);
    }
  };
  for (size_t n = 0; n <= text.size(); ++n) attempt(text.substr(0, n));
  const char replacements[] = {'0', '9', ' ', '\n', '[', ']', ',', '.', '-', '|', 'x', 'w', 'Z'};
  for (size_t i = 0; i < text.size(); ++i) {
    for (const char r : replacements) {
      if (text[i] == r) continue;
      std::string m = text;
      m[i] = r;
      attempt(m);
    }
  }
  CHECK(ok > 0);
}

void test_threads(const Core& core) {
  drivertest::DmaArena arena;
  VivGcShaderBackend backend(arena, core.caps);
  std::vector<std::vector<uint8_t>> results(6);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < results.size(); ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 25; ++i) {
        gpu::ShaderBinary bin(arena);
        gpu::ShaderSource src;
        src.text = StringView(kBigProgram);
        if (backend.compile(src, {}, bin) != ShaderError::None) return;
        const ConstByteView v = bin.code.view();
        results[t].assign(v.data(), v.data() + v.size());
      }
    });
  }
  for (std::thread& th : threads) th.join();
  for (const auto& r : results) CHECK(!r.empty() && r == results[0]);
}

}  // namespace

int main() {
  const Core cores[] = {core_gc880(), core_gc2000(), core_halti4(), core_halti5(), core_gc400()};
  for (const Core& core : cores) {
    test_float_ops(core);
    if (core.model.integers) test_integer_ops(core);
    else test_integers_refused(core);
    test_control_flow(core);
    test_fragment(core);
    test_textures(core);
    test_vertex_interface(core);
    test_registers(core);
    test_uniforms_and_limits(core);
    test_one_uniform(core);
    test_link(core);
  }
  test_out_of_memory(core_gc880());
  test_out_of_memory(core_halti5());
  test_mutations(core_halti4());
  test_threads(core_gc2000());
  if (g_failed) {
    printf("VivGcShaderBackendTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcShaderBackendTest: all passed\n");
  return 0;
}
