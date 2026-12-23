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

// The Gen3 fragment program compiler (docs/Hardware/Intel/Gen3.md 11.10, 18.16): every TGSI instruction it accepts compiled and run on
// the program model tests/FakeIntelGen3Fragment.hpp (which decodes the bits itself and rejects every word 11.10 forbids), compared with
// a TGSI interpreter in this file over random pixels, with both readings of TEXKILL (three or four channels). Also: the document's
// minimal program and a texture program word by word; IF/ELSE nesting by if-conversion, KILL and KILL_IF inside branches; literals,
// uniforms and the one-CONST rule; the input mapping (T0 to T7, T8, T9 with W = 1, fog in T10.W, the face as X); the depth output and
// the output swizzles; every limit (64, 32, phases, registers, constants) and every refusal; the shader backend's code, uniforms and
// metadata; allocation failure at every index; truncated and changed programs; several threads compiling at once.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen3Fragment.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Compiler.hpp"

using namespace hardware;
using namespace hardware::intel_gen3;
using drivertest::FakeIntelGen3Fragment;
using gpu::ShaderError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> gen3_code_bytes(const ByteBuffer& b) {
  std::vector<uint8_t> out;
  for (const uint8_t x : b.view()) out.push_back(x);
  return out;
}

uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

// The texture the model and the reference both sample: a fixed function of the sampler, the opcode's bias and the coordinate.
void sample(uint32_t sampler, bool bias, const float* c, float* out) {
  const float b = bias ? c[3] * 0.25f : 0.0f;
  out[0] = c[0] * 0.5f + float(sampler) + b;
  out[1] = c[1] - c[2];
  out[2] = c[2] * c[0];
  out[3] = c[3] + 1.0f;
}

struct Inputs {
  float in[16][4] = {};
  float constants[64][4] = {};
};

struct RefResult {
  float color[4] = {};
  float depth = 0;
  bool killed = false;
  bool color_written = false;
};

// TGSI as Gallium defines it, with IF/ELSE taken for real.
bool reference(const gcn::TgsiShader& s, const Inputs& in, RefResult* out) {
  float temps[128][4] = {};
  float color[4] = {}, depth[4] = {};
  bool killed = false, color_written = false;
  std::vector<bool> active{true};
  std::vector<bool> taken;
  auto fetch = [&](const gcn::TgsiSrc& src, float* v) {
    const float* base = nullptr;
    float imm[4];
    switch (src.file) {
      case gcn::TgsiFile::Temp: base = temps[src.index]; break;
      case gcn::TgsiFile::In: base = in.in[src.index]; break;
      case gcn::TgsiFile::Const: base = in.constants[src.index]; break;
      case gcn::TgsiFile::Imm:
        for (uint32_t c = 0; c < 4; ++c) imm[c] = s.immediates[src.index].value[c];
        base = imm;
        break;
      default: return false;
    }
    for (uint32_t c = 0; c < 4; ++c) {
      float x = base[src.swizzle[c]];
      if (src.absolute) x = fabsf(x);
      if (src.negate) x = -x;
      v[c] = x;
    }
    return true;
  };
  for (uint64_t i = 0; i < s.instructions.count(); ++i) {
    const gcn::TgsiInst& inst = s.instructions[i];
    float a[3][4] = {};
    for (uint32_t k = 0; k < inst.src_count; ++k)
      if (!fetch(inst.src[k], a[k])) return false;
    const bool on = active.back();
    float r[4] = {};
    bool write = true;
    switch (inst.op) {
      case gcn::TgsiOp::End: i = s.instructions.count(); write = false; break;
      case gcn::TgsiOp::If:
        taken.push_back(a[0][0] != 0.0f);
        active.push_back(on && taken.back());
        write = false;
        break;
      case gcn::TgsiOp::Else:
        active.pop_back();
        active.push_back(active.back() && !taken.back());
        write = false;
        break;
      case gcn::TgsiOp::EndIf:
        active.pop_back();
        taken.pop_back();
        write = false;
        break;
      case gcn::TgsiOp::Kill: killed = killed || on; write = false; break;
      case gcn::TgsiOp::KillIf:
        killed = killed || (on && (a[0][0] < 0 || a[0][1] < 0 || a[0][2] < 0 || a[0][3] < 0));
        write = false;
        break;
      case gcn::TgsiOp::Tex: sample(inst.sampler, false, a[0], r); break;
      case gcn::TgsiOp::Txb: sample(inst.sampler, true, a[0], r); break;
      default:
        for (uint32_t c = 0; c < 4; ++c) {
          const float x = a[0][c], y = a[1][c], z = a[2][c];
          float v = 0;
          switch (inst.op) {
            case gcn::TgsiOp::Mov: v = x; break;
            case gcn::TgsiOp::Neg: v = -x; break;
            case gcn::TgsiOp::Abs: v = fabsf(x); break;
            case gcn::TgsiOp::Add: v = x + y; break;
            case gcn::TgsiOp::Sub: v = x - y; break;
            case gcn::TgsiOp::Mul: v = x * y; break;
            case gcn::TgsiOp::Mad: v = x * y + z; break;
            case gcn::TgsiOp::Div: v = x / y; break;
            case gcn::TgsiOp::Lrp: v = x * y + (1 - x) * z; break;
            case gcn::TgsiOp::Max: v = fmaxf(x, y); break;
            case gcn::TgsiOp::Min: v = fminf(x, y); break;
            case gcn::TgsiOp::Frc: v = x - floorf(x); break;
            case gcn::TgsiOp::Flr: v = floorf(x); break;
            case gcn::TgsiOp::Ceil: v = ceilf(x); break;
            case gcn::TgsiOp::Trunc: v = truncf(x); break;
            case gcn::TgsiOp::Round: v = floorf(x + 0.5f); break;
            case gcn::TgsiOp::Ssg: v = x > 0 ? 1.0f : x < 0 ? -1.0f : 0.0f; break;
            case gcn::TgsiOp::Rcp: v = 1.0f / a[0][0]; break;
            case gcn::TgsiOp::Rsq: v = 1.0f / sqrtf(fabsf(a[0][0])); break;
            case gcn::TgsiOp::Sqrt: v = sqrtf(a[0][0]); break;
            case gcn::TgsiOp::Ex2: v = exp2f(a[0][0]); break;
            case gcn::TgsiOp::Lg2: v = log2f(a[0][0]); break;
            case gcn::TgsiOp::Pow: v = powf(a[0][0], a[1][0]); break;
            case gcn::TgsiOp::Sin: v = sinf(a[0][0]); break;
            case gcn::TgsiOp::Cos: v = cosf(a[0][0]); break;
            case gcn::TgsiOp::Dp2: v = a[0][0] * a[1][0] + a[0][1] * a[1][1]; break;
            case gcn::TgsiOp::Dp3: v = a[0][0] * a[1][0] + a[0][1] * a[1][1] + a[0][2] * a[1][2]; break;
            case gcn::TgsiOp::Dp4: v = a[0][0] * a[1][0] + a[0][1] * a[1][1] + a[0][2] * a[1][2] + a[0][3] * a[1][3]; break;
            case gcn::TgsiOp::Xpd: {
              const float cx = a[0][1] * a[1][2] - a[0][2] * a[1][1], cy = a[0][2] * a[1][0] - a[0][0] * a[1][2], cz = a[0][0] * a[1][1] - a[0][1] * a[1][0];
              v = c == 0 ? cx : c == 1 ? cy : c == 2 ? cz : 1.0f;
              break;
            }
            case gcn::TgsiOp::Cmp: v = x < 0 ? y : z; break;
            case gcn::TgsiOp::Seq: v = x == y; break;
            case gcn::TgsiOp::Sne: v = x != y; break;
            case gcn::TgsiOp::Sge: v = x >= y; break;
            case gcn::TgsiOp::Slt: v = x < y; break;
            case gcn::TgsiOp::Sgt: v = x > y; break;
            case gcn::TgsiOp::Sle: v = x <= y; break;
            default: return false;
          }
          r[c] = v;
        }
    }
    if (!write || !on) continue;
    float* d = nullptr;
    if (inst.dst.file == gcn::TgsiFile::Temp) d = temps[inst.dst.index];
    else if (s.output_semantic[inst.dst.index] == gcn::TgsiSemantic::Color) d = color, color_written = true;
    else d = depth;
    for (uint32_t c = 0; c < 4; ++c) {
      if (!(inst.dst.mask & (1u << c))) continue;
      float v = r[c];
      if (inst.dst.saturate) v = v < 0 ? 0.0f : v > 1 ? 1.0f : v;
      d[c] = v;
    }
  }
  for (uint32_t c = 0; c < 4; ++c) out->color[c] = color[c];
  out->depth = depth[2];
  out->killed = killed;
  out->color_written = color_written;
  return true;
}

struct Program {
  drivertest::DmaArena arena{1 << 20};
  gcn::TgsiShader shader{arena};
  CompiledFragment compiled;
  ShaderError error = ShaderError::BadArgument;
  const char* message = "";
  uint32_t line = 0;
  bool parsed = false;
};

bool build(Program& p, const std::string& text, FragmentCompileOptions options = {}) {
  const char* err = nullptr;
  uint32_t line = 0;
  p.parsed = gcn::parse_tgsi(p.arena, StringView(text.c_str()), &p.shader, &err, &line);
  if (!p.parsed) {
    printf("  parse failed: %s (line %u)\n", err ? err : "?", line);
    return false;
  }
  p.error = compile_fragment(p.arena, p.shader, options, &p.compiled, &p.message, &p.line);
  return p.error == ShaderError::None;
}

// The model's T registers from the TGSI inputs, by the compiler's mapping and the fixed channel layouts of 11.10.
void load_inputs(const CompiledFragment& c, const Inputs& in, FakeIntelGen3Fragment::Pixel* px) {
  for (uint32_t i = 0; i < c.input_count; ++i) {
    const FragmentInput& f = c.inputs[i];
    if (f.t == kNoTRegister) continue;
    float* t = px->t[f.t];
    switch (f.semantic) {
      case gcn::TgsiSemantic::Fog: t[3] = in.in[i][0]; break;
      case gcn::TgsiSemantic::Face: t[0] = in.in[i][0]; break;
      case gcn::TgsiSemantic::Color:
        for (uint32_t k = 0; k < (f.semantic_index == 1 ? 3u : 4u); ++k) t[k] = in.in[i][k];
        break;
      default:
        for (uint32_t k = 0; k < 4; ++k) t[k] = in.in[i][k];
    }
  }
}

// TGSI's own view of the fixed channels: the fog vector (f, 0, 0, 1), COLOR[1].w = 1, the face (f, 0, 0, 1).
void normalise_inputs(const gcn::TgsiShader& s, Inputs* in) {
  for (uint32_t i = 0; i < s.inputs; ++i) {
    const gcn::TgsiSemantic sem = s.input_semantic[i];
    if (sem == gcn::TgsiSemantic::Fog || sem == gcn::TgsiSemantic::Face) {
      in->in[i][1] = in->in[i][2] = 0;
      in->in[i][3] = 1;
    }
    if (sem == gcn::TgsiSemantic::Color && s.input_semantic_index[i] == 1) in->in[i][3] = 1;
  }
}

bool close(float a, float b, float tolerance) {
  if (isnan(a) || isnan(b)) return isnan(a) && isnan(b);
  if (isinf(a) || isinf(b)) return a == b;
  return fabsf(a - b) <= tolerance * (1.0f + fabsf(b));
}

struct RunStats {
  uint32_t pixels = 0, mismatches = 0;
};

// Runs `p` on the model for `pixels` random inputs (in [lo, hi]) and compares with the reference.
bool run_compare(Program& p, uint32_t pixels, float lo, float hi, float tolerance, uint32_t seed, bool kill_w) {
  std::vector<uint32_t> words(p.compiled.program.words, p.compiled.program.words + 3 * p.compiled.program.instructions);
  FakeIntelGen3Fragment::Config config;
  config.kill_tests_w = kill_w;
  FakeIntelGen3Fragment model(config);
  if (!model.load(words.data(), uint32_t(words.size()))) {
    for (const std::string& v : model.violations()) printf("  model: %s\n", v.c_str());
    return false;
  }
  std::mt19937 rng(seed);
  std::uniform_real_distribution<float> dist(lo, hi);
  bool good = true;
  for (uint32_t n = 0; n < pixels; ++n) {
    Inputs in;
    for (auto& v : in.in) for (float& c : v) c = dist(rng);
    for (auto& v : in.constants) for (float& c : v) c = dist(rng);
    // Some exact zeros, ones and repeated values, so comparisons and branches see both outcomes.
    if (n % 4 == 1) for (auto& v : in.in) v[0] = 0.0f;
    if (n % 4 == 2) for (auto& v : in.in) v[1] = v[0];
    normalise_inputs(p.shader, &in);
    RefResult ref;
    if (!reference(p.shader, in, &ref)) return false;
    FakeIntelGen3Fragment::Pixel px;
    load_inputs(p.compiled, in, &px);
    std::vector<uint32_t> rows(64 * 4);
    for (uint32_t r = 0; r < 64; ++r)
      for (uint32_t c = 0; c < 4; ++c) rows[4 * r + c] = fbits(in.constants[r][c]);
    FragmentProgram program = p.compiled.program;
    if (fill_fragment_constants(p.compiled, ArrayView<const uint32_t>(rows.data(), rows.size()), &program) != Status::Ok) return false;
    for (uint32_t r = 0; r < 32; ++r)
      for (uint32_t c = 0; c < 4; ++c) memcpy(&px.constants[r][c], &program.constants[r][c], 4);
    px.sample = [](uint32_t s, uint32_t op, const float* c, float* o) { sample(s, op == 0x17, c, o); };
    FakeIntelGen3Fragment::Result res;
    model.run(px, &res);
    bool same = res.killed == ref.killed;
    if (!ref.killed) {
      for (uint32_t c = 0; c < 4 && ref.color_written; ++c) same = same && close(res.oc[c], ref.color[c], tolerance);
      if (p.compiled.writes_depth) same = same && close(res.od[3], ref.depth, tolerance);
    }
    if (!same) {
      if (good)
        printf("  pixel %u: model (%g %g %g %g | %g, kill %d) reference (%g %g %g %g | %g, kill %d)\n", n, res.oc[0], res.oc[1], res.oc[2], res.oc[3],
               res.od[3], res.killed, ref.color[0], ref.color[1], ref.color[2], ref.color[3], ref.depth, ref.killed);
      good = false;
    }
  }
  return good;
}

std::string frag(const std::string& body, const std::string& decls = "DCL IN[0], GENERIC[0]\nDCL IN[1], GENERIC[1]\nDCL IN[2], GENERIC[2]\nDCL OUT[0], COLOR\nDCL TEMP[0..7]\n") {
  return "FRAG\n" + decls + body + "END\n";
}

bool check_program(const std::string& text, float lo = -2.0f, float hi = 2.0f, float tolerance = 1e-5f, FragmentCompileOptions options = {}) {
  Program p;
  if (!build(p, text, options)) {
    printf("  compile failed: %s (line %u)\n", p.message, p.line);
    return false;
  }
  return run_compare(p, 200, lo, hi, tolerance, 7, false) && run_compare(p, 200, lo, hi, tolerance, 11, true);
}

void test_minimal_and_golden() {
  {
    Program p;
    CHECK(build(p, "FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 {1.0, 0.0, 0.0, 1.0}\nMOV OUT[0], IMM[0]\nEND\n"));
    // 11.10's minimal program: MOV to OC, all channels, selects 5, 4, 4, 5; one instruction, no constants.
    CHECK(p.compiled.program.instructions == 1);
    CHECK(p.compiled.program.words[0] == 0x02203c00u);
    CHECK(p.compiled.program.words[1] == 0x54450000u);
    CHECK(p.compiled.program.words[2] == 0);
    CHECK(p.compiled.program.constant_mask == 0);
    CHECK(p.compiled.writes_color && !p.compiled.writes_depth && !p.compiled.discards);
  }
  {
    Program p;
    CHECK(build(p, "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D\nEND\n"));
    const uint32_t expected[] = {0x19083c00u, 0, 0, 0x19180000u, 0, 0, 0x15200000u, 0x01000000u, 0};
    CHECK(p.compiled.program.instructions == 3);
    CHECK(memcmp(p.compiled.program.words, expected, sizeof(expected)) == 0);
    CHECK(p.compiled.program.phases == 2);   // the texture write to OC starts phase 2
    CHECK(p.compiled.samplers_used == 1 && p.compiled.sampler_type[0] == SamplerType::Tex2D);
    CHECK(p.compiled.texcoord_sets == 1 && p.compiled.inputs[0].t == 0 && p.compiled.inputs[0].mask == kMaskAll);
  }
  {
    // A program that writes nothing still gets an instruction (an empty program is rejected by the hardware): OC = 0.
    Program p;
    CHECK(build(p, "FRAG\nDCL OUT[0], COLOR\nEND\n"));
    CHECK(p.compiled.program.instructions == 1 && p.compiled.program.words[1] == 0x44440000u);
  }
}

void test_operations() {
  struct Case {
    const char* name;
    std::string body;
    float lo, hi, tolerance;
  };
  const std::vector<Case> cases = {
      {"MOV", "MOV OUT[0], IN[0].wzyx\n", -2, 2, 1e-6f},
      {"MOV_SAT", "MOV_SAT OUT[0], IN[0]\n", -2, 2, 1e-6f},
      {"NEG ABS", "NEG TEMP[0], IN[0]\nABS TEMP[1], IN[1]\nADD OUT[0], TEMP[0], TEMP[1]\n", -2, 2, 1e-6f},
      {"|x| -|x| modifiers", "ADD OUT[0], |IN[0]|, -|IN[1].yxzw|\n", -2, 2, 1e-6f},
      {"ADD SUB MUL MAD", "ADD TEMP[0], IN[0], IN[1]\nSUB TEMP[1], TEMP[0], IN[2].x\nMUL TEMP[2], TEMP[1], IN[0]\nMAD OUT[0], TEMP[2], IN[1], -IN[2]\n", -2, 2, 1e-5f},
      {"partial masks", "MOV TEMP[0], IN[0]\nMOV TEMP[0].xz, IN[1].yyww\nMUL TEMP[0].w, TEMP[0].x, IN[2].z\nMOV OUT[0], TEMP[0]\n", -2, 2, 1e-6f},
      {"DIV", "DIV OUT[0], IN[0], IN[1].xyxw\n", 0.25f, 2, 1e-5f},
      {"DIV partial", "MOV TEMP[0], IN[2]\nDIV TEMP[0].yw, IN[0], IN[1]\nMOV OUT[0], TEMP[0]\n", 0.25f, 2, 1e-5f},
      {"LRP", "LRP OUT[0], IN[0], IN[1], IN[2]\n", -2, 2, 1e-5f},
      {"MAX MIN", "MAX TEMP[0], IN[0], IN[1]\nMIN OUT[0], TEMP[0], IN[2]\n", -2, 2, 1e-6f},
      {"FRC FLR", "FRC TEMP[0], IN[0]\nFLR TEMP[1], IN[1]\nADD OUT[0], TEMP[0], TEMP[1]\n", -5, 5, 1e-5f},
      {"CEIL TRUNC", "CEIL TEMP[0], IN[0]\nTRUNC TEMP[1], IN[1]\nMAD OUT[0], TEMP[0], IN[2], TEMP[1]\n", -5, 5, 1e-5f},
      {"ROUND", "ROUND OUT[0], IN[0]\n", -5.3f, 5.3f, 1e-6f},
      {"SSG", "SSG OUT[0], IN[0]\n", -2, 2, 1e-6f},
      {"RCP RSQ", "RCP TEMP[0].x, IN[0].y\nRSQ TEMP[0].y, IN[1].z\nMOV TEMP[0].zw, IN[2]\nMOV OUT[0], TEMP[0]\n", 0.5f, 3, 1e-5f},
      {"SQRT", "SQRT OUT[0], IN[0].z\n", 0, 4, 1e-5f},
      {"EX2 LG2", "EX2 TEMP[0], IN[0].x\nLG2 TEMP[1], IN[1].w\nMOV TEMP[0].y, TEMP[1].x\nMOV OUT[0], TEMP[0]\n", 0.25f, 3, 1e-5f},
      {"POW", "POW OUT[0], IN[0].x, IN[1].y\n", 0.25f, 3, 1e-4f},
      {"SIN", "SIN OUT[0], IN[0].x\n", -20, 20, 2e-5f},
      {"COS", "COS OUT[0], IN[0].y\n", -20, 20, 2e-5f},
      {"SIN COS small", "SIN TEMP[0], IN[0].x\nCOS TEMP[1], IN[0].x\nMOV TEMP[0].y, TEMP[1].x\nMOV OUT[0], TEMP[0]\n", -3.2f, 3.2f, 2e-5f},
      {"DP2 DP3 DP4", "DP2 TEMP[0].x, IN[0], IN[1]\nDP3 TEMP[0].y, IN[0], IN[2]\nDP4 TEMP[0].zw, IN[1], IN[2]\nMOV OUT[0], TEMP[0]\n", -2, 2, 1e-5f},
      {"XPD", "XPD OUT[0], IN[0], IN[1]\n", -2, 2, 1e-5f},
      {"XPD swizzled partial", "MOV TEMP[0], IN[2]\nXPD TEMP[0].xz, IN[0].wzyx, IN[1].yyzx\nMOV OUT[0], TEMP[0]\n", -2, 2, 1e-5f},
      {"CMP", "CMP OUT[0], IN[0], IN[1], IN[2]\n", -2, 2, 1e-6f},
      {"SEQ SNE", "SEQ TEMP[0], IN[0], IN[1]\nSNE TEMP[1], IN[0], IN[1]\nMAD OUT[0], TEMP[0], IN[2], TEMP[1]\n", -2, 2, 1e-6f},
      {"SGE SLT SGT SLE", "SGE TEMP[0].x, IN[0], IN[1]\nSLT TEMP[0].y, IN[0], IN[1]\nSGT TEMP[0].z, IN[0], IN[1]\nSLE TEMP[0].w, IN[0], IN[1]\nMOV OUT[0], TEMP[0]\n", -2, 2, 1e-6f},
      {"literals", "IMM[0] FLT32 {0.5, -1.0, 2.5, 0.0}\nIMM[1] FLT32 {-0.5, 3.0, 1.0, -2.5}\nMAD TEMP[0], IN[0], IMM[0], IMM[1]\nMAD OUT[0], TEMP[0], IMM[1].wzyx, IMM[0].zzxy\n", -2, 2, 1e-5f},
      {"constants", "DCL CONST[0..5]\nMAD TEMP[0], CONST[0], CONST[1], CONST[2]\nMAD TEMP[1], IN[0], CONST[3].yxwz, CONST[4]\nADD TEMP[0], TEMP[0], CONST[5]\nADD OUT[0], TEMP[0], TEMP[1]\n", -2, 2, 1e-5f},
      {"TEX", "DCL SAMP[0]\nDCL SAMP[3]\nTEX TEMP[0], IN[0], SAMP[0], 2D\nMOV TEMP[1], IN[2]\nTEX TEMP[1].yw, IN[1].wzyx, SAMP[3], 2D\nADD OUT[0], TEMP[0], TEMP[1]\n", -2, 2, 1e-5f},
      {"TXB TEX_SAT", "DCL SAMP[1]\nTXB_SAT TEMP[0], IN[0], SAMP[1], 2D\nMOV OUT[0], TEMP[0]\n", -2, 2, 1e-5f},
      {"dependent read", "DCL SAMP[0]\nMUL TEMP[0], IN[0], IN[1]\nTEX TEMP[1], TEMP[0], SAMP[0], 2D\nTEX OUT[0], TEMP[1], SAMP[0], 2D\n", -2, 2, 1e-5f},
      {"constant coordinate", "DCL CONST[0]\nDCL SAMP[0]\nTEX OUT[0], CONST[0], SAMP[0], 2D\n", -2, 2, 1e-5f},
      {"KILL_IF", "KILL_IF IN[0]\nMOV OUT[0], IN[1]\n", -0.5f, 2, 1e-6f},
      {"KILL_IF swizzled", "KILL_IF -IN[0].wwzy\nMOV OUT[0], IN[1]\n", -2, 0.5f, 1e-6f},
      {"KILL", "MOV OUT[0], IN[1]\nKILL\n", -2, 2, 1e-6f},
      {"IF", "MOV TEMP[0], IN[1]\nIF IN[0].xxxx\nMUL TEMP[0], IN[1], IN[2]\nENDIF\nMOV OUT[0], TEMP[0]\n", -2, 2, 1e-5f},
      {"IF ELSE", "SLT TEMP[1], IN[0], IN[1]\nIF TEMP[1].yyyy\nMOV OUT[0], IN[1]\nELSE\nMOV OUT[0], IN[2]\nMOV OUT[0].x, IN[0].y\nENDIF\n", -2, 2, 1e-6f},
      {"nested IF", "MOV TEMP[0], IN[2]\nSGE TEMP[1], IN[0], IN[1]\nIF TEMP[1].xxxx\nIF TEMP[1].zzzz\nADD TEMP[0], TEMP[0], IN[0]\nELSE\nSUB TEMP[0].yz, TEMP[0], IN[1]\nENDIF\nMUL TEMP[0].w, TEMP[0].w, IN[1].x\nELSE\nIF TEMP[1].wwww\nMOV TEMP[0].x, IN[1].z\nENDIF\nENDIF\nMOV OUT[0], TEMP[0]\n", -2, 2, 1e-5f},
      {"KILL in IF", "SLT TEMP[1], IN[0], IN[1]\nIF TEMP[1].xxxx\nKILL\nENDIF\nMOV OUT[0], IN[2]\n", -2, 2, 1e-6f},
      {"KILL_IF in ELSE", "SLT TEMP[1], IN[0], IN[1]\nIF TEMP[1].xxxx\nMOV OUT[0], IN[2]\nELSE\nKILL_IF IN[2]\nMOV OUT[0], IN[1]\nENDIF\n", -2, 2, 1e-6f},
      {"TEX in IF", "DCL SAMP[0]\nMOV TEMP[0], IN[2]\nIF IN[0].xxxx\nTEX TEMP[0], IN[1], SAMP[0], 2D\nENDIF\nMOV OUT[0], TEMP[0]\n", -2, 2, 1e-5f},
  };
  for (const Case& c : cases) {
    const bool good = check_program(frag(c.body), c.lo, c.hi, c.tolerance);
    if (!good) printf("  case %s\n", c.name);
    CHECK(good);
  }
}

void test_inputs() {
  const std::string decls =
      "DCL IN[0], COLOR\nDCL IN[1], COLOR[1]\nDCL IN[2], FOG\nDCL IN[3], GENERIC[4]\nDCL IN[4], POSITION\nDCL IN[5], FACE\nDCL IN[6], GENERIC[0], CONSTANT\nDCL OUT[0], COLOR\nDCL TEMP[0..3]\n";
  const std::string body =
      "MAD TEMP[0], IN[0], IN[1], IN[2]\nMAD TEMP[1], IN[3], IN[4].wzyx, IN[5]\nADD TEMP[0], TEMP[0], IN[6]\nMAD OUT[0], TEMP[0], TEMP[1], IN[1].wwww\n";
  Program p;
  CHECK(build(p, frag(body, decls)));
  const CompiledFragment& c = p.compiled;
  CHECK(c.inputs[0].t == kTDiffuse && c.inputs[0].mask == kMaskAll);
  CHECK(c.inputs[1].t == kTSpecular && c.inputs[1].mask == kMaskXyz);
  CHECK(c.inputs[2].t == kTFogW && c.inputs[2].mask == kMaskW);
  CHECK(c.inputs[3].t == 0 && c.inputs[4].t == 1 && c.inputs[5].t == 2 && c.inputs[6].t == 3);
  CHECK(c.inputs[5].mask == kMaskX && c.inputs[6].flat);
  CHECK(c.texcoord_sets == 0x0f && c.diffuse && c.specular && c.fog);
  CHECK(check_program(frag(body, decls)));
  // An input that is declared but never read takes no T register.
  Program q;
  CHECK(build(q, frag("MOV OUT[0], IN[1]\n")));
  CHECK(q.compiled.inputs[0].t == kNoTRegister && q.compiled.inputs[1].t == 0 && q.compiled.texcoord_sets == 1);
  // Nine coordinate sets do not fit T0 to T7.
  std::string many = "FRAG\n";
  for (int i = 0; i < 9; ++i) many += "DCL IN[" + std::to_string(i) + "], GENERIC[" + std::to_string(i) + "]\n";
  many += "DCL OUT[0], COLOR\nDCL TEMP[0]\nMOV TEMP[0], IN[0]\n";
  for (int i = 1; i < 9; ++i) many += "ADD TEMP[0], TEMP[0], IN[" + std::to_string(i) + "]\n";
  many += "MOV OUT[0], TEMP[0]\nEND\n";
  Program r;
  CHECK(!build(r, many) && r.error == ShaderError::TooLarge);
  Program s;
  CHECK(!build(s, "FRAG\nDCL IN[0], INSTANCEID\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n") && s.error == ShaderError::Unsupported);
  Program t;
  CHECK(!build(t, "FRAG\nDCL IN[0], COLOR[2]\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n") && t.error == ShaderError::Unsupported);
}

void test_outputs() {
  // Depth: computed in a temporary and moved into OD with Z replicated (the hardware reads W).
  const std::string decls = "DCL IN[0], GENERIC[0]\nDCL IN[1], GENERIC[1]\nDCL OUT[0], COLOR\nDCL OUT[1], POSITION\nDCL TEMP[0]\n";
  Program p;
  CHECK(build(p, frag("MUL OUT[1].z, IN[0].x, IN[1].y\nMOV OUT[0], IN[1]\n", decls)));
  CHECK(p.compiled.writes_depth && p.compiled.program.writes_depth);
  CHECK(check_program(frag("MUL OUT[1].z, IN[0].x, IN[1].y\nMOV OUT[0], IN[1]\n", decls)));
  CHECK(check_program(frag("MOV OUT[0], IN[1]\nIF IN[0].xxxx\nMOV OUT[1].z, IN[1].w\nENDIF\n", decls)));
  // The output swizzles of 11.10: the last instruction is MOV OC, OC with the swizzle.
  struct Swz {
    OutputSwizzle s;
    uint32_t a1;
  };
  const Swz swizzles[] = {{OutputSwizzle::Rgba, 0x21030000u}, {OutputSwizzle::Luminance, 0x00030000u}, {OutputSwizzle::Alpha, 0x33330000u}};
  for (const Swz& w : swizzles) {
    Program q;
    FragmentCompileOptions o;
    o.swizzle = w.s;
    CHECK(build(q, frag("MOV OUT[0], IN[0]\n"), o));
    const uint32_t k = q.compiled.program.instructions;
    const uint32_t* last = q.compiled.program.words + 3 * (k - 1);
    CHECK(last[0] == (0x02203c00u | (4u << 7)) && last[1] == w.a1 && last[2] == 0);
    std::vector<uint32_t> words(q.compiled.program.words, q.compiled.program.words + 3 * k);
    FakeIntelGen3Fragment model;
    CHECK(model.load(words.data(), uint32_t(words.size())));
    FakeIntelGen3Fragment::Pixel px;
    px.t[0][0] = 0.1f, px.t[0][1] = 0.2f, px.t[0][2] = 0.3f, px.t[0][3] = 0.4f;
    FakeIntelGen3Fragment::Result res;
    model.run(px, &res);
    const float expect[3][4] = {{0.3f, 0.2f, 0.1f, 0.4f}, {0.1f, 0.1f, 0.1f, 0.4f}, {0.4f, 0.4f, 0.4f, 0.4f}};
    const float* e = expect[&w - swizzles];
    CHECK(res.oc[0] == e[0] && res.oc[1] == e[1] && res.oc[2] == e[2] && res.oc[3] == e[3]);
  }
  Program r;
  CHECK(!build(r, frag("MOV OUT[1], IN[0]\n", "DCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\n")) && r.error == ShaderError::Unsupported);
}

void test_constants() {
  // Uniform rows map to whole registers; literals pack four to a register and are shared, negated or not.
  Program p;
  CHECK(build(p, frag("DCL CONST[0..3]\nIMM[0] FLT32 {0.5, 2.5, -0.5, 7.0}\nIMM[1] FLT32 {-2.5, 7.0, 0.5, 1.0}\nMAD TEMP[0], IN[0], IMM[0], CONST[3]\nMAD OUT[0], TEMP[0], IMM[1], CONST[1]\n")));
  const CompiledFragment& c = p.compiled;
  uint32_t uniforms = 0, literals = 0;
  for (uint32_t r = 0; r < 32; ++r) {
    if (!(c.program.constant_mask & (1u << r))) continue;
    const bool u = c.constants[r][0].kind == ConstantSource::Kind::Uniform;
    uniforms += u;
    literals += !u;
  }
  CHECK(uniforms == 2 && literals == 1);   // 0.5, 2.5, 7.0 share one register (-0.5 and -2.5 by negation)
  CHECK(c.uniform_rows == 4);
  std::vector<uint32_t> rows(4 * 4, 0);
  FragmentProgram program = c.program;
  CHECK(fill_fragment_constants(c, ArrayView<const uint32_t>(rows.data(), 15), &program) == Status::BadArgument);
  CHECK(fill_fragment_constants(c, ArrayView<const uint32_t>(rows.data(), 16), &program) == Status::Ok);
  // Three distinct constant registers in one MAD: two are copied first; the model checks the one-CONST rule on every word.
  CHECK(check_program(frag("DCL CONST[0..2]\nMAD OUT[0], CONST[0], CONST[1].yxwz, CONST[2]\n")));
  // A literal and a uniform in one instruction, and a literal register that is full.
  CHECK(check_program(frag("DCL CONST[0]\nIMM[0] FLT32 {0.3, 0.7, 1.3, 1.7}\nIMM[1] FLT32 {2.3, 2.7, 3.3, 3.7}\nMAD TEMP[0], IN[0], IMM[0], CONST[0]\nMAD OUT[0], TEMP[0], IMM[1], IMM[0].wzyx\n")));
  // 33 constant registers do not fit.
  std::string many = "DCL CONST[0..32]\nMOV TEMP[0], CONST[0]\n";
  for (int i = 1; i < 33; ++i) many += "ADD TEMP[0], TEMP[0], CONST[" + std::to_string(i) + "]\n";
  many += "MOV OUT[0], TEMP[0]\n";
  Program q;
  CHECK(!build(q, frag(many)) && q.error == ShaderError::TooLarge);
}

void test_limits() {
  // 64 arithmetic instructions fit, 65 do not.
  for (int n : {63, 64}) {
    std::string body = "MOV TEMP[0], IN[0]\n";
    for (int i = 1; i < n - 1; ++i) body += "ADD TEMP[0], TEMP[0], IN[1]\n";
    body += "MOV OUT[0], TEMP[0]\n";
    Program p;
    const bool built = build(p, frag(body));
    CHECK(built == (n <= 64));
    if (built) CHECK(p.compiled.program.alu == uint32_t(n));
  }
  {
    std::string body = "MOV TEMP[0], IN[0]\n";
    for (int i = 1; i < 64; ++i) body += "ADD TEMP[0], TEMP[0], IN[1]\n";
    body += "MOV OUT[0], TEMP[0]\n";
    Program p;
    CHECK(!build(p, frag(body)) && p.error == ShaderError::TooLarge);
  }
  // 32 texture instructions fit, 33 do not.
  for (int n : {32, 33}) {
    std::string body = "DCL SAMP[0]\nMOV TEMP[0], IN[1]\n";
    for (int i = 0; i < n; ++i) body += "TEX TEMP[1], IN[0], SAMP[0], 2D\nADD TEMP[0], TEMP[0], TEMP[1]\n";
    body += "MOV OUT[0], TEMP[0]\n";
    Program p;
    CHECK(build(p, frag(body)) == (n <= 32));
    if (n > 32) CHECK(p.error == ShaderError::TooLarge);
  }
  // Phases: three dependent reads ending in OC make 4 phases; a fourth link makes too many.
  {
    Program p;
    CHECK(build(p, frag("DCL SAMP[0]\nTEX TEMP[0], IN[0], SAMP[0], 2D\nTEX TEMP[1], TEMP[0], SAMP[0], 2D\nTEX OUT[0], TEMP[1], SAMP[0], 2D\n")));
    CHECK(p.compiled.program.phases == 4);
    CHECK(check_program(frag("DCL SAMP[0]\nTEX TEMP[0], IN[0], SAMP[0], 2D\nTEX TEMP[1], TEMP[0], SAMP[0], 2D\nTEX OUT[0], TEMP[1], SAMP[0], 2D\n")));
    Program q;
    CHECK(!build(q, frag("DCL SAMP[0]\nTEX TEMP[0], IN[0], SAMP[0], 2D\nTEX TEMP[1], TEMP[0], SAMP[0], 2D\nTEX TEMP[2], TEMP[1], SAMP[0], 2D\nTEX OUT[0], TEMP[2], SAMP[0], 2D\n")));
    CHECK(q.error == ShaderError::TooLarge);
  }
  // Registers: 19 values live at once fit (16 R and 3 U), 20 do not.
  for (int n : {19, 20}) {
    std::string body;
    std::string decls = "DCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL TEMP[0.." + std::to_string(n) + "]\n";
    for (int i = 0; i < n; ++i) body += "MUL TEMP[" + std::to_string(i) + "], IN[0], IN[0]." + std::string(1, "xyzw"[i % 4]) + "\n";
    for (int i = 1; i < n; ++i) body += "ADD TEMP[0], TEMP[0], TEMP[" + std::to_string(i) + "]\n";
    body += "MOV OUT[0], TEMP[0]\n";
    Program p;
    const bool built = build(p, frag(body, decls));
    CHECK(built == (n <= 19));
    if (built) CHECK(check_program(frag(body, decls)));
    else CHECK(p.error == ShaderError::TooLarge);
  }
  // IF nesting deeper than 16.
  {
    std::string body;
    for (int i = 0; i < 17; ++i) body += "IF IN[0].xxxx\n";
    body += "MOV OUT[0], IN[1]\n";
    for (int i = 0; i < 17; ++i) body += "ENDIF\n";
    Program p;
    CHECK(!build(p, frag(body)) && p.error == ShaderError::TooLarge);
  }
}

void test_refusals() {
  struct Case {
    std::string text;
    ShaderError error;
  };
  const std::vector<Case> cases = {
      {frag("UADD OUT[0], IN[0], IN[1]\n"), ShaderError::Unsupported},
      {frag("FSLT TEMP[0], IN[0], IN[1]\nUIF TEMP[0].xxxx\nMOV OUT[0], IN[0]\nENDIF\n"), ShaderError::Unsupported},
      {frag("DCL SAMP[0]\nTXL OUT[0], IN[0], SAMP[0], 2D\n"), ShaderError::Unsupported},
      {frag("DCL SAMP[0]\nDCL SVIEW[0], 2D_ARRAY, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D_ARRAY\n"), ShaderError::Unsupported},
      {frag("ELSE\nMOV OUT[0], IN[0]\n"), ShaderError::Parse},
      {frag("ENDIF\nMOV OUT[0], IN[0]\n"), ShaderError::Parse},
      {frag("IF IN[0].xxxx\nMOV OUT[0], IN[0]\n"), ShaderError::Parse},
      {frag("IF IN[0].xxxx\nELSE\nELSE\nENDIF\nMOV OUT[0], IN[0]\n"), ShaderError::Parse},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", ShaderError::BadArgument},
  };
  for (const Case& c : cases) {
    Program p;
    const bool built = build(p, c.text);
    CHECK(!built && p.parsed);
    CHECK(p.error == c.error);
    CHECK(p.message && *p.message);
    if (p.error != c.error) printf("  got %s (%s) for:\n%s", gpu::shader_error_name(p.error), p.message, c.text.c_str());
  }
  // Volume and cube samplers are declared with their types.
  Program q;
  CHECK(build(q, frag("DCL SAMP[2]\nDCL SAMP[5]\nDCL SVIEW[2], 3D, FLOAT\nDCL SVIEW[5], CUBE, FLOAT\nTEX TEMP[0], IN[0], SAMP[2], 3D\nTEX TEMP[1], IN[1], SAMP[5], CUBE\nADD OUT[0], TEMP[0], TEMP[1]\n")));
  CHECK(q.compiled.sampler_type[2] == SamplerType::Volume && q.compiled.sampler_type[5] == SamplerType::Cube && q.compiled.samplers_used == 0x24);
  std::vector<uint32_t> words(q.compiled.program.words, q.compiled.program.words + 3 * q.compiled.program.instructions);
  FakeIntelGen3Fragment model;
  CHECK(model.load(words.data(), uint32_t(words.size())));
  CHECK(model.sampler_type(2) == 2 && model.sampler_type(5) == 1 && model.declared_samplers() == 0x24);
}

const char* kBackendProgram =
    "FRAG\nDCL IN[0], GENERIC[0]\nDCL IN[1], COLOR\nDCL OUT[0], COLOR\nDCL CONST[0..1]\nDCL SAMP[0]\nDCL TEMP[0..1]\nIMM[0] FLT32 {0.5, 0.25, 0.0, 1.0}\n"
    "TEX TEMP[0], IN[0], SAMP[0], 2D\nMAD TEMP[1], TEMP[0], CONST[1], IMM[0].xyxy\nMUL OUT[0], TEMP[1], IN[1]\nEND\n";

void test_backend() {
  drivertest::DmaArena arena(1 << 20);
  IntelGen3ShaderBackend backend(arena);
  CHECK(backend.supports(gpu::ShaderBackendStage::Fragment) && !backend.supports(gpu::ShaderBackendStage::Vertex));
  {
    gpu::ShaderBinary bin(arena);
    gpu::ShaderSource src;
    src.stage = gpu::ShaderBackendStage::Fragment;
    src.text = StringView(kBackendProgram);
    CHECK(backend.compile(src, {}, bin) == ShaderError::None);
    const gpu::ShaderMetadata& m = bin.metadata;
    const uint32_t k = m.target[shader_target::kInstructions];
    CHECK(bin.code.size() == 12ull * k && m.code_bytes == 12 * k);
    CHECK(m.target[shader_target::kDeclarations] == 3 && m.target[shader_target::kTexture] == 1);
    CHECK(m.target[shader_target::kArithmetic] + m.target[shader_target::kTexture] + m.target[shader_target::kDeclarations] == k);
    CHECK(m.target[shader_target::kTMasksLow] == 0xf && m.target[shader_target::kTMasksHigh] == 0xf);
    CHECK(m.inputs[0].location == 0 && m.inputs[1].location == kTDiffuse);
    CHECK(m.samplers_used == 1 && m.constant_rows == 2 && m.color_outputs == 1 && !m.discards && !m.writes_depth);
    CHECK(m.uniform_count == 4u * __builtin_popcount(m.target[shader_target::kConstantMask]) && bin.uniforms.count() == m.uniform_count);
    CHECK(m.outputs[0].location == 0);
    bool found_uniform = false;
    for (uint64_t i = 0; i < bin.uniforms.count(); ++i)
      found_uniform |= bin.uniforms[i].kind == gpu::ShaderUniform::Kind::Constant && bin.uniforms[i].index == 1;
    CHECK(found_uniform);
    // The code is the program as the model reads it.
    std::vector<uint32_t> words(k * 3);
    const std::vector<uint8_t> code = gen3_code_bytes(bin.code);
    memcpy(words.data(), code.data(), 12 * k);
    FakeIntelGen3Fragment model;
    CHECK(model.load(words.data(), uint32_t(words.size())));
    gpu::ShaderOptions small;
    small.max_code_bytes = 12 * k - 4;
    CHECK(backend.compile(src, small, bin) == ShaderError::TooLarge);
    gpu::ShaderOptions two;
    two.color_targets = 2;
    CHECK(backend.compile(src, two, bin) == ShaderError::Unsupported);
    gpu::ShaderSource vs = src;
    vs.stage = gpu::ShaderBackendStage::Vertex;
    CHECK(backend.compile(vs, {}, bin) == ShaderError::BadArgument);
    gpu::ShaderSource bad = src;
    bad.text = StringView("FRAG\nBOGUS\nEND\n");
    CHECK(backend.compile(bad, {}, bin) == ShaderError::Parse && bin.line == 2);
  }
  CHECK(arena.live_heap_allocations() == 0);
  // Memory running out at every allocation: OutOfMemory, nothing left allocated.
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 64; ++n) {
    gpu::ShaderSource src;
    src.stage = gpu::ShaderBackendStage::Fragment;
    src.text = StringView(kBackendProgram);
    ShaderError e;
    {
      gpu::ShaderBinary bin(arena);
      arena.fail_after(n);
      e = backend.compile(src, {}, bin);
      arena.clear_failures();
    }
    CHECK(arena.live_heap_allocations() == 0);
    if (e == ShaderError::None) break;
    CHECK(e == ShaderError::OutOfMemory || e == ShaderError::Parse);
    ++failures;
  }
  CHECK(failures > 0);
}

void test_mutations() {
  // Every prefix and every single-character change of a program: no crash, and whatever compiles is valid for the model.
  const std::string base = frag("DCL SAMP[0]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.25}\nSLT TEMP[1], IN[0], IN[1]\nIF TEMP[1].xxxx\nTEX TEMP[0], IN[2].yxzw, SAMP[0], 2D\nKILL_IF TEMP[0]\nELSE\nSIN TEMP[0], IN[0].x\nENDIF\nMAD OUT[0], TEMP[0], IMM[0], IN[1]\n");
  const char replacements[] = {'0', '1', 'x', 'w', '-', '|', ',', ' ', '\n', '9'};
  uint32_t compiled = 0, tried = 0;
  auto attempt = [&](const std::string& text) {
    drivertest::DmaArena arena(1 << 20);
    gcn::TgsiShader shader(arena);
    const char* err = nullptr;
    uint32_t line = 0;
    if (!gcn::parse_tgsi(arena, StringView(text.c_str()), &shader, &err, &line)) return;
    ++tried;
    CompiledFragment out;
    const char* message = nullptr;
    if (compile_fragment(arena, shader, {}, &out, &message, &line) != ShaderError::None) {
      CHECK(message && *message);
      return;
    }
    ++compiled;
    FakeIntelGen3Fragment model;
    const bool loaded = model.load(out.program.words, 3 * out.program.instructions);
    if (!loaded) for (const std::string& v : model.violations()) printf("  model: %s\n", v.c_str());
    CHECK(loaded);
  };
  for (size_t n = 0; n <= base.size(); ++n) attempt(base.substr(0, n));
  for (size_t i = 0; i < base.size(); ++i)
    for (char r : replacements) {
      std::string t = base;
      t[i] = r;
      attempt(t);
    }
  CHECK(compiled > 100 && tried > compiled);
}

void test_threads() {
  drivertest::DmaArena arena(8 << 20);
  IntelGen3ShaderBackend backend(arena);
  std::vector<uint8_t> first;
  {
    gpu::ShaderBinary bin(arena);
    gpu::ShaderSource src;
    src.stage = gpu::ShaderBackendStage::Fragment;
    src.text = StringView(kBackendProgram);
    CHECK(backend.compile(src, {}, bin) == ShaderError::None);
    first = gen3_code_bytes(bin.code);
  }
  std::vector<std::thread> threads;
  std::vector<int> good(6, 0);
  for (int t = 0; t < 6; ++t)
    threads.emplace_back([&, t] {
      for (int i = 0; i < 50; ++i) {
        gpu::ShaderBinary bin(arena);
        gpu::ShaderSource src;
        src.stage = gpu::ShaderBackendStage::Fragment;
        src.text = StringView(kBackendProgram);
        if (backend.compile(src, {}, bin) == ShaderError::None && gen3_code_bytes(bin.code) == first)
          ++good[t];
      }
    });
  for (std::thread& t : threads) t.join();
  for (int g : good) CHECK(g == 50);
}

}  // namespace

int main() {
  test_minimal_and_golden();
  test_operations();
  test_inputs();
  test_outputs();
  test_constants();
  test_limits();
  test_refusals();
  test_backend();
  test_mutations();
  test_threads();
  if (g_failed) {
    printf("IntelGen3CompilerTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3CompilerTest: all checks passed\n");
  return 0;
}
