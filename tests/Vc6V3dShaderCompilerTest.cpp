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

// The V3D 4.2 / 7.1 shader compiler (Vc6V3dShaderCompiler): TGSI programs compiled for both versions and run on the QPU model of
// FakeVc6V3dQpu.hpp (16 lanes, its own decoding of the bit fields, the latencies of the companion), the results compared with the same
// arithmetic on the host. Vertex shaders are checked through the VPM layout of section 11.6 (and their coordinate shader), fragment shaders
// through the TLB writes (specifiers and packed values), the sample mask and the TMU requests; then the failure paths.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "FakeVc6V3dQpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dShaderCompiler.hpp"

using namespace hardware::vc6_v3d;
namespace gpu = hardware::gpu;
using gpu::ShaderError;
using gpu::ShaderUniform;
using vc6test::bitsf;
using vc6test::fbits;
using vc6test::Lanes;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

vc6test::HostAllocator g_alloc;

struct Compiled {
  ShaderError error = ShaderError::None;
  std::unique_ptr<gpu::ShaderBinary> bin;
  std::vector<uint64_t> code;
  std::string message;
};

Compiled compile_text(uint32_t version, const std::string& text, gpu::ShaderOptions options = {}, allocators::IAllocator* allocator = nullptr) {
  allocators::IAllocator& a = allocator ? *allocator : g_alloc;
  Vc6V3dShaderBackend backend(a, version);
  Compiled c;
  c.bin = std::make_unique<gpu::ShaderBinary>(a);
  gpu::ShaderSource src;
  src.stage = text.rfind("FRAG", 0) == 0 ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  src.text = StringView(text.data(), text.size());
  c.error = backend.compile(src, options, *c.bin);
  c.message = c.bin->message ? c.bin->message : "";
  if (c.error == ShaderError::None) {
    const ConstByteView bytes = c.bin->code.view();
    for (uint64_t k = 0; k + 8 <= bytes.size(); k += 8) {
      uint64_t w = 0;
      for (uint32_t b = 0; b < 8; ++b) w |= uint64_t(bytes[k + b]) << (8 * b);
      c.code.push_back(w);
    }
  }
  return c;
}

// The device's side of the uniform stream.
constexpr float kXScale = 1000.0f, kYScale = -500.0f, kZScale = 0.5f, kZOffset = 0.5f;
float g_consts[8][4] = {{0.25f, -2.0f, 3.5f, 1.0f}, {2.0f, 3.0f, 4.0f, 5.0f}};
uint32_t g_iconsts[8][4] = {};
bool g_int_consts = false;

std::vector<uint32_t> uniforms_of(const Compiled& c, uint32_t start, uint32_t count) {
  std::vector<uint32_t> u;
  for (uint32_t k = start; k < start + count; ++k) {
    const ShaderUniform& x = c.bin->uniforms[k];
    switch (x.kind) {
      case ShaderUniform::Kind::Constant: u.push_back(g_int_consts ? g_iconsts[x.index][x.component] : fbits(g_consts[x.index][x.component])); break;
      case ShaderUniform::Kind::Literal: u.push_back(x.bits); break;
      case ShaderUniform::Kind::Target:
        switch (static_cast<Vc6V3dUniform>(x.bits & 0xFF)) {
          case Vc6V3dUniform::ViewportXScale: u.push_back(fbits(kXScale)); break;
          case Vc6V3dUniform::ViewportYScale: u.push_back(fbits(kYScale)); break;
          case Vc6V3dUniform::ViewportZScale: u.push_back(fbits(kZScale)); break;
          case Vc6V3dUniform::ViewportZOffset: u.push_back(fbits(kZOffset)); break;
          case Vc6V3dUniform::TextureP0: u.push_back(0xA0000000u | (x.bits >> 8) << 8 | x.component); break;
          case Vc6V3dUniform::TextureP1: u.push_back(0xB0000000u | (x.bits >> 8) << 8 | x.component); break;
          default: printf("  unknown target uniform %u\n", x.bits); ++g_failed; u.push_back(0);
        }
        break;
    }
  }
  return u;
}

// ---- vertex programs

// Lane l is vertex l. IN[0..2] are the data, IN[3] the position (W never 0).
uint32_t g_in[4][4][16];

void set_float_inputs() {
  static const float base[3][4] = {{0.3f, -1.7f, 2.5f, -0.25f}, {1.5f, 0.75f, -3.0f, 2.0f}, {-0.5f, 4.0f, 0.125f, 1.0f}};
  for (uint32_t l = 0; l < 16; ++l) {
    for (uint32_t a = 0; a < 3; ++a)
      for (uint32_t c = 0; c < 4; ++c) g_in[a][c][l] = fbits(base[a][c] + float(l) * 0.0625f * (c & 1 ? -1.0f : 1.0f));
    const float pos[4] = {-0.9f + float(l) * 0.11f, 0.8f - float(l) * 0.07f, 0.25f * float(l % 5) - 0.5f, 1.0f + float(l) * 0.5f};
    for (uint32_t c = 0; c < 4; ++c) g_in[3][c][l] = fbits(pos[c]);
  }
}
void set_int_inputs() {
  static const uint32_t base[3][4] = {{0x7u, 0xFFFFFFF0u, 0x12345678u, 0x80000001u}, {3u, 5u, 0xFFFF0003u, 31u}, {0u, 1u, 0xDEADBEEFu, 0x7FFFFFFFu}};
  for (uint32_t l = 0; l < 16; ++l)
    for (uint32_t a = 0; a < 3; ++a)
      for (uint32_t c = 0; c < 4; ++c) g_in[a][c][l] = base[a][c] + l * (a == 1 ? 1u : 0x1111u);
}

struct VsResult {
  bool ok = false;
  std::map<uint32_t, Lanes> out;
  vc6test::QpuModel* model = nullptr;
};

// Runs the vertex shader (or with coord the coordinate shader) of c on the model; the VPM input per the layout of the header.
bool run_vertex(const Compiled& c, int version, bool coord, std::map<uint32_t, Lanes>* out, std::string* err, uint32_t* instance = nullptr) {
  vc6test::QpuModel m(version);
  const uint32_t* t = c.bin->metadata.target;
  uint32_t row = 0;
  if (t[qpu_target::kInstanceIdRead]) {
    Lanes v;
    for (uint32_t l = 0; l < 16; ++l) v[l] = instance ? *instance : 0;
    m.vpm_in[row++] = v;
  }
  if (t[qpu_target::kVertexIdRead]) {
    Lanes v;
    for (uint32_t l = 0; l < 16; ++l) v[l] = 100 + l;
    m.vpm_in[row++] = v;
  }
  for (uint32_t a = 0; a < t[qpu_target::kAttributeCount] && a < 4; ++a)
    for (uint32_t comp = 0; comp < 4; ++comp) {
      Lanes v;
      for (uint32_t l = 0; l < 16; ++l) v[l] = g_in[a][comp][l];
      m.vpm_in[row++] = v;
    }
  CHECK(row == t[qpu_target::kVpmInputWords]);
  uint32_t start = 0, ustart = 0, ucount = t[qpu_target::kUniformCount];
  if (coord) {
    start = t[qpu_target::kCoordOffset] / 8;
    ustart = t[qpu_target::kCoordUniformStart];
    ucount = t[qpu_target::kCoordUniformCount];
  }
  m.uniforms = uniforms_of(c, ustart, ucount);
  const bool ok = m.run(c.code, start);
  if (!ok) {
    *err = m.error;
    return false;
  }
  if (m.uniforms_used != m.uniforms.size()) {
    *err = "uniforms left over";
    return false;
  }
  if (version == 42 && !m.vpmwt_seen) {
    *err = "no vpmwt";
    return false;
  }
  *out = m.vpm_out;
  return true;
}

std::string vs_program(const std::string& body, const std::string& decls = "") {
  return "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL IN[3]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..3]\nDCL TEMP[0..3]\n" + decls +
         "IMM[0] FLT32 { 0.5000, 2.0000, -1.5000, 0.1000}\nMOV OUT[0], IN[3]\n" + body + "END\n";
}

using Want = std::function<void(const uint32_t* a, const uint32_t* b, const uint32_t* c, uint32_t* out)>;

struct Case {
  const char* body;
  Want want;
  float tolerance;   // < 0: exact bits
};

float f(const uint32_t* v, uint32_t c) { return bitsf(v[c]); }
void each_f(uint32_t* o, const std::function<float(uint32_t)>& g) {
  for (uint32_t i = 0; i < 4; ++i) o[i] = fbits(g(i));
}
void each_u(uint32_t* o, const std::function<uint32_t(uint32_t)>& g) {
  for (uint32_t i = 0; i < 4; ++i) o[i] = g(i);
}

bool close(uint32_t got, uint32_t want, float tolerance) {
  if (tolerance < 0) return got == want;
  const float g = bitsf(got), w = bitsf(want);
  if (isnan(w)) return isnan(g);
  if (isinf(w)) return g == w;
  return fabsf(g - w) <= tolerance * (1.0f + fabsf(w));
}

// Checks the fixed part of a vertex shader's output: screen X/Y, Z, 1/Wc (rows 0-3).
void check_vertex_header(int version, const std::map<uint32_t, Lanes>& out, bool coord) {
  const uint32_t base = coord ? 4 : 0;
  for (uint32_t l = 0; l < 16; ++l) {
    const float x = bitsf(g_in[3][0][l]), y = bitsf(g_in[3][1][l]), z = bitsf(g_in[3][2][l]), w = bitsf(g_in[3][3][l]);
    const float rcp = 1.0f / w;
    const float sx = x * kXScale * rcp, sy = y * kYScale * rcp;
    const int32_t ex = version == 42 ? int32_t(floorf(sx)) : int32_t(nearbyintf(sx));
    const int32_t ey = version == 42 ? int32_t(floorf(sy)) : int32_t(nearbyintf(sy));
    CHECK(out.count(base) && int32_t(out.at(base)[l]) == ex);
    CHECK(out.count(base + 1) && int32_t(out.at(base + 1)[l]) == ey);
    if (coord) {
      for (uint32_t c = 0; c < 4; ++c) CHECK(out.count(c) && out.at(c)[l] == g_in[3][c][l]);
    } else {
      CHECK(out.count(2) && out.at(2)[l] == fbits(z * kZScale * rcp + kZOffset));
      CHECK(out.count(3) && out.at(3)[l] == fbits(rcp));
    }
  }
}

void run_cases(int version, const Case* cases, size_t n, bool ints) {
  for (size_t k = 0; k < n; ++k) {
    const Case& cs = cases[k];
    if (ints) set_int_inputs();
    else set_float_inputs();
    const Compiled c = compile_text(uint32_t(version), vs_program(cs.body));
    if (c.error != ShaderError::None) {
      printf("FAILED %d: %s: %s (%s)\n", version, cs.body, gpu::shader_error_name(c.error), c.message.c_str());
      ++g_failed;
      continue;
    }
    std::map<uint32_t, Lanes> out;
    std::string err;
    if (!run_vertex(c, version, false, &out, &err)) {
      printf("FAILED %d: %s: the model: %s\n", version, cs.body, err.c_str());
      ++g_failed;
      continue;
    }
    check_vertex_header(version, out, false);
    bool good = true;
    for (uint32_t l = 0; l < 16 && good; ++l) {
      uint32_t a[4], b[4], cc[4], want[4];
      for (uint32_t i = 0; i < 4; ++i) a[i] = g_in[0][i][l], b[i] = g_in[1][i][l], cc[i] = g_in[2][i][l];
      cs.want(a, b, cc, want);
      for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t got = out.count(4 + i) ? out.at(4 + i)[l] : 0xDEADDEADu;
        if (!close(got, want[i], cs.tolerance)) {
          printf("FAILED %d: %s lane %u comp %u: got %08x (%g) want %08x (%g)\n", version, cs.body, l, i, got, bitsf(got), want[i], bitsf(want[i]));
          ++g_failed;
          good = false;
          break;
        }
      }
    }
    // the coordinate shader of the same program
    std::map<uint32_t, Lanes> cout;
    if (!run_vertex(c, version, true, &cout, &err)) {
      printf("FAILED %d: %s: coordinate shader: %s\n", version, cs.body, err.c_str());
      ++g_failed;
      continue;
    }
    check_vertex_header(version, cout, true);
    CHECK(c.bin->metadata.target[qpu_target::kCoordVpmOutputWords] == 6);
    CHECK(c.bin->metadata.target[qpu_target::kVpmOutputWords] == 8);
    CHECK(c.bin->metadata.target[qpu_target::kVaryingWords] == 4);
  }
}

void test_float_ops(int version) {
  const float eps = 1e-6f, sfu = 2e-5f, trig = 1e-4f;
  const Case cases[] = {
      {"MOV OUT[1], IN[0].wzyx\n", [](auto a, auto, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[3 - i]; }); }, -1},
      {"ADD OUT[1], IN[0], -IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) - f(b, i); }); }, eps},
      {"SUB OUT[1], IN[0], CONST[0]\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) - g_consts[0][i]; }); }, eps},
      {"MUL OUT[1], IN[0], |IN[1]|\n", [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) * fabsf(f(b, i)); }); }, eps},
      {"MAD OUT[1], IN[0], IN[1], IN[2]\n", [](auto a, auto b, auto c, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) * f(b, i) + f(c, i); }); }, eps},
      {"MAD OUT[1], CONST[0], -CONST[1].yxwz, CONST[0].xxxx\n",
       [](auto, auto, auto, uint32_t* o) { const uint32_t s[4] = {1, 0, 3, 2}; each_f(o, [&](uint32_t i) { return g_consts[0][i] * -g_consts[1][s[i]] + g_consts[0][0]; }); }, eps},
      {"ADD OUT[1], CONST[0], IMM[0]\n", [](auto, auto, auto, uint32_t* o) { const float m[4] = {0.5f, 2.0f, -1.5f, 0.1f}; each_f(o, [&](uint32_t i) { return g_consts[0][i] + m[i]; }); }, eps},
      {"MUL OUT[1], IN[0], IMM[0].yyyy\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) * 2.0f; }); }, -1},
      {"MUL OUT[1], IN[0], IMM[0].wwww\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) * 0.1f; }); }, eps},
      {"LRP OUT[1], CONST[0].xxxx, IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return 0.25f * (f(a, i) - f(b, i)) + f(b, i); }); }, eps},
      {"MAX OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return fmaxf(f(a, i), f(b, i)); }); }, -1},
      {"MIN OUT[1], IN[0], -IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return fminf(f(a, i), -f(b, i)); }); }, -1},
      {"MIN OUT[1], IN[1], IN[0]\n", [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return fminf(f(a, i), f(b, i)); }); }, -1},
      {"MAX OUT[1], IN[2], IN[0]\n", [](auto a, auto, auto c, uint32_t* o) { each_f(o, [&](uint32_t i) { return fmaxf(f(a, i), f(c, i)); }); }, -1},
      {"ABS OUT[1], IN[0]\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return fabsf(f(a, i)); }); }, -1},
      {"NEG OUT[1], IN[0]\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return -f(a, i); }); }, -1},
      {"FRC OUT[1], IN[0]\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) - floorf(f(a, i)); }); }, eps},
      {"FLR OUT[1], IN[0]\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return floorf(f(a, i)); }); }, -1},
      {"CEIL OUT[1], IN[0]\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return ceilf(f(a, i)); }); }, -1},
      {"TRUNC OUT[1], IN[0]\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return truncf(f(a, i)); }); }, -1},
      {"ROUND OUT[1], IN[2]\n", [](auto, auto, auto c, uint32_t* o) { each_f(o, [&](uint32_t i) { return nearbyintf(f(c, i)); }); }, -1},
      {"SSG OUT[1], IN[0]\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { const float x = f(a, i); return x > 0 ? 1.0f : (x < 0 ? -1.0f : 0.0f); }); }, -1},
      {"SSG OUT[1], CONST[0].xyzw\n", [](auto, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return g_consts[0][i] > 0 ? 1.0f : -1.0f; }); }, -1},
      {"RCP OUT[1], IN[1].yyyy\n", [](auto, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t) { return 1.0f / f(b, 1); }); }, eps},
      {"RSQ OUT[1], IN[0].z\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t) { return 1.0f / sqrtf(fabsf(f(a, 2))); }); }, sfu},
      {"RSQ OUT[1], -IN[0].x\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t) { return 1.0f / sqrtf(fabsf(f(a, 0))); }); }, sfu},
      {"SQRT OUT[1], IN[2].y\n", [](auto, auto, auto c, uint32_t* o) { each_f(o, [&](uint32_t) { return sqrtf(f(c, 1)); }); }, sfu},
      {"EX2 OUT[1], IN[0].x\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t) { return exp2f(f(a, 0)); }); }, sfu},
      {"LG2 OUT[1], IN[1].w\n", [](auto, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t) { return log2f(f(b, 3)); }); }, sfu},
      {"POW OUT[1], IN[2].y, IN[0].z\n", [](auto a, auto, auto c, uint32_t* o) { each_f(o, [&](uint32_t) { return powf(f(c, 1), f(a, 2)); }); }, 1e-4f},
      {"SIN OUT[1], IN[0].x\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t) { return sinf(f(a, 0)); }); }, trig},
      {"SIN OUT[1], IN[0].y\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t) { return sinf(f(a, 1)); }); }, trig},
      {"COS OUT[1], IN[0].z\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t) { return cosf(f(a, 2)); }); }, trig},
      {"COS OUT[1], IN[2].y\n", [](auto, auto, auto c, uint32_t* o) { each_f(o, [&](uint32_t) { return cosf(f(c, 1)); }); }, trig},
      {"SIN OUT[1], CONST[1].w\n", [](auto, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t) { return sinf(g_consts[1][3]); }); }, trig},
      {"DIV OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) / f(b, i); }); }, eps},
      {"DP2 OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t) { return f(a, 0) * f(b, 0) + f(a, 1) * f(b, 1); }); }, eps},
      {"DP3 OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t) { return f(a, 0) * f(b, 0) + f(a, 1) * f(b, 1) + f(a, 2) * f(b, 2); }); }, eps},
      {"DP4 OUT[1], IN[0], IN[1]\n",
       [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t) { return f(a, 0) * f(b, 0) + f(a, 1) * f(b, 1) + f(a, 2) * f(b, 2) + f(a, 3) * f(b, 3); }); }, eps},
      {"XPD OUT[1], IN[0], IN[1]\n",
       [](auto a, auto b, auto, uint32_t* o) {
         o[0] = fbits(f(a, 1) * f(b, 2) - f(a, 2) * f(b, 1));
         o[1] = fbits(f(a, 2) * f(b, 0) - f(a, 0) * f(b, 2));
         o[2] = fbits(f(a, 0) * f(b, 1) - f(a, 1) * f(b, 0));
         o[3] = fbits(1.0f);
       }, eps},
      {"CMP OUT[1], IN[0], IN[1], IN[2]\n", [](auto a, auto b, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return f(a, i) < 0 ? b[i] : c[i]; }); }, -1},
      {"SEQ OUT[1], IN[0], IN[0].xxxx\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) == f(a, 0) ? 1.0f : 0.0f; }); }, -1},
      {"SNE OUT[1], IN[0], IN[0].xxxx\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) != f(a, 0) ? 1.0f : 0.0f; }); }, -1},
      {"SLT OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) < f(b, i) ? 1.0f : 0.0f; }); }, -1},
      {"SGE OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) >= f(b, i) ? 1.0f : 0.0f; }); }, -1},
      {"SGT OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) > f(b, i) ? 1.0f : 0.0f; }); }, -1},
      {"SLE OUT[1], IN[0], IN[0].zzzz\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) <= f(a, 2) ? 1.0f : 0.0f; }); }, -1},
      {"FSLT OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return f(a, i) < f(b, i) ? ~0u : 0u; }); }, -1},
      {"FSGE OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return f(a, i) >= f(b, i) ? ~0u : 0u; }); }, -1},
      {"FSEQ OUT[1], IN[0], IN[0].yyyy\n", [](auto a, auto, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return f(a, i) == f(a, 1) ? ~0u : 0u; }); }, -1},
      {"FSNE OUT[1], IN[0], IN[0].yyyy\n", [](auto a, auto, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return f(a, i) != f(a, 1) ? ~0u : 0u; }); }, -1},
      {"F2I OUT[1], IN[2]\n", [](auto, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return uint32_t(int32_t(truncf(f(c, i)))); }); }, -1},
      {"F2U OUT[1], IN[2]\n", [](auto, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { const float x = f(c, i); return x <= 0 ? 0u : uint32_t(x); }); }, -1},
      {"MOV_SAT OUT[1], IN[0]\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return fminf(fmaxf(f(a, i), 0.0f), 1.0f); }); }, -1},
      {"ADD_SAT OUT[1].xz, IN[0], IN[1]\n",
       [](auto a, auto b, auto, uint32_t* o) {
         each_f(o, [&](uint32_t i) { return (i & 1) ? 0.0f : fminf(fmaxf(f(a, i) + f(b, i), 0.0f), 1.0f); });
       }, eps},
      {"MOV TEMP[0], IN[0]\nMOV TEMP[1], IN[1]\nMUL TEMP[2], TEMP[0], TEMP[1]\nADD TEMP[0], TEMP[2], TEMP[0].wzyx\nMOV OUT[1], TEMP[0]\n",
       [](auto a, auto b, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return f(a, i) * f(b, i) + f(a, 3 - i); }); }, eps},
  };
  run_cases(version, cases, sizeof(cases) / sizeof(cases[0]), false);
}

void test_int_ops(int version) {
  const Case cases[] = {
      {"UADD OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] + b[i]; }); }, -1},
      {"UADD OUT[1], IN[0], -IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] - b[i]; }); }, -1},
      {"UMUL OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] * b[i]; }); }, -1},
      {"UMUL OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] * c[i]; }); }, -1},
      {"UMUL_HI OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return uint32_t((uint64_t(a[i]) * c[i]) >> 32); }); }, -1},
      {"UMAD OUT[1], IN[0], IN[1], IN[2]\n", [](auto a, auto b, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] * b[i] + c[i]; }); }, -1},
      {"INEG OUT[1], IN[0]\n", [](auto a, auto, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return 0u - a[i]; }); }, -1},
      {"IMAX OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return int32_t(a[i]) > int32_t(c[i]) ? a[i] : c[i]; }); }, -1},
      {"IMIN OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return int32_t(a[i]) < int32_t(c[i]) ? a[i] : c[i]; }); }, -1},
      {"UMAX OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] > c[i] ? a[i] : c[i]; }); }, -1},
      {"UMIN OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] < c[i] ? a[i] : c[i]; }); }, -1},
      {"AND OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] & c[i]; }); }, -1},
      {"OR OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] | c[i]; }); }, -1},
      {"XOR OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] ^ c[i]; }); }, -1},
      {"NOT OUT[1], IN[0]\n", [](auto a, auto, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return ~a[i]; }); }, -1},
      {"SHL OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] << (b[i] & 31); }); }, -1},
      {"USHR OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] >> (b[i] & 31); }); }, -1},
      {"ISHR OUT[1], IN[0], IN[1]\n", [](auto a, auto b, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return uint32_t(int32_t(a[i]) >> (b[i] & 31)); }); }, -1},
      {"USEQ OUT[1], IN[0], IN[0].xxxx\n", [](auto a, auto, auto, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] == a[0] ? ~0u : 0u; }); }, -1},
      {"USNE OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] != c[i] ? ~0u : 0u; }); }, -1},
      {"USLT OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] < c[i] ? ~0u : 0u; }); }, -1},
      {"USGE OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return a[i] >= c[i] ? ~0u : 0u; }); }, -1},
      {"ISLT OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return int32_t(a[i]) < int32_t(c[i]) ? ~0u : 0u; }); }, -1},
      {"ISGE OUT[1], IN[0], IN[2]\n", [](auto a, auto, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return int32_t(a[i]) >= int32_t(c[i]) ? ~0u : 0u; }); }, -1},
      {"I2F OUT[1], IN[0]\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return float(int32_t(a[i])); }); }, -1},
      {"U2F OUT[1], IN[0]\n", [](auto a, auto, auto, uint32_t* o) { each_f(o, [&](uint32_t i) { return float(a[i]); }); }, -1},
      {"UCMP OUT[1], IN[2], IN[0], IN[1]\n", [](auto a, auto b, auto c, uint32_t* o) { each_u(o, [&](uint32_t i) { return c[i] ? a[i] : b[i]; }); }, -1},
  };
  run_cases(version, cases, sizeof(cases) / sizeof(cases[0]), true);
}

// IF / ELSE / ENDIF (nested) and UIF as per-lane predication.
void test_control(int version) {
  set_float_inputs();
  const std::string body =
      "MOV TEMP[0], IMM[0].xxxx\n"
      "SLT TEMP[1], IN[0].xxxx, CONST[1].xxxx\n"     // x < 2 (lanes 0-10)
      "IF TEMP[1].xxxx\n"
      "  MOV TEMP[0].y, IMM[0].yyyy\n"
      "  SLT TEMP[2], IN[0].yyyy, CONST[0].yyyy\n"   // y < -2 (lanes 5-15)
      "  IF TEMP[2].xxxx\n"
      "    MOV TEMP[0].z, IMM[0].zzzz\n"
      "  ELSE\n"
      "    MOV TEMP[0].z, IMM[0].wwww\n"
      "  ENDIF\n"
      "ELSE\n"
      "  MOV TEMP[0].w, IMM[0].wwww\n"
      "ENDIF\n"
      "MOV OUT[1], TEMP[0]\n";
  const Case cases[] = {
      {body.c_str(),
       [](auto a, auto, auto, uint32_t* o) {
         float t[4] = {0.5f, 0.5f, 0.5f, 0.5f};
         if (f(a, 0) < 2.0f) {
           t[1] = 2.0f;
           t[2] = f(a, 1) < -2.0f ? -1.5f : 0.1f;
         } else {
           t[3] = 0.1f;
         }
         each_f(o, [&](uint32_t i) { return t[i]; });
       }, -1},
  };
  run_cases(version, cases, 1, false);
  // the same with mask comparisons and UIF, an empty IF side and an IF without ELSE
  const std::string body2 =
      "MOV TEMP[0], IMM[0].xxxx\n"
      "FSLT TEMP[1], IN[0].xxxx, IMM[0].yyyy\n"   // x < 2 (lanes 0-10)
      "UIF TEMP[1].xxxx\n"
      "  MOV TEMP[0].y, IN[0].xxxx\n"
      "  FSLT TEMP[2], IN[0].yyyy, IMM[0].zzzz\n"   // y < -1.5 (y = -1.7 - l/16: all lanes)
      "  UIF TEMP[2].xxxx\n"
      "    MOV TEMP[0].z, IMM[0].zzzz\n"
      "  ENDIF\n"
      "  FSLT TEMP[2], IN[0].xxxx, CONST[0].wwww\n"   // x < 1 (lanes 0-11)
      "  UIF TEMP[2].xxxx\n"
      "  ELSE\n"
      "    MOV TEMP[0].x, CONST[1].wwww\n"
      "  ENDIF\n"
      "ELSE\n"
      "  MOV TEMP[0].w, IMM[0].wwww\n"
      "ENDIF\n"
      "MOV OUT[1], TEMP[0]\n";
  const Case cases2[] = {
      {body2.c_str(),
       [](auto a, auto, auto, uint32_t* o) {
         float t[4] = {0.5f, 0.5f, 0.5f, 0.5f};
         if (f(a, 0) < 2.0f) {
           t[1] = f(a, 0);
           if (f(a, 1) < -1.5f) t[2] = -1.5f;
           if (!(f(a, 0) < 1.0f)) t[0] = 5.0f;
         } else {
           t[3] = 0.1f;
         }
         each_f(o, [&](uint32_t i) { return t[i]; });
       }, -1},
  };
  run_cases(version, cases2, 1, false);
}

void test_vertex_layout(int version) {
  set_float_inputs();
  // point size, several varyings (sorted by semantic and index), a varying never written, the instance and vertex IDs
  const std::string text =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2], INSTANCEID\nDCL IN[3], VERTEXID\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[3]\nDCL OUT[2], PSIZE\n"
      "DCL OUT[3], GENERIC[1]\nDCL OUT[4], COLOR[0]\nDCL TEMP[0]\n"
      "MOV OUT[0], IN[1]\nMOV OUT[1], IN[0]\nMOV OUT[2].x, CONST[0].zzzz\nU2F TEMP[0].x, IN[3].xxxx\nU2F TEMP[0].y, IN[2].xxxx\n"
      "MOV OUT[3], TEMP[0].xyxy\nEND\n";
  // IN[0] data, IN[1] the position: reuse g_in[3] as IN[1]
  for (uint32_t c = 0; c < 4; ++c)
    for (uint32_t l = 0; l < 16; ++l) std::swap(g_in[1][c][l], g_in[3][c][l]);
  const Compiled c = compile_text(uint32_t(version), "VERT\nDCL CONST[0..1]\n" + text.substr(5));
  CHECK(c.error == ShaderError::None);
  if (c.error != ShaderError::None) {
    printf("  %s\n", c.message.c_str());
    return;
  }
  const uint32_t* t = c.bin->metadata.target;
  CHECK(t[qpu_target::kInstanceIdRead] == 1 && t[qpu_target::kVertexIdRead] == 1 && t[qpu_target::kPointSizeWritten] == 1);
  CHECK(t[qpu_target::kAttributeCount] == 2 && t[qpu_target::kVpmInputWords] == 10);
  // varyings: COLOR[0], GENERIC[1], GENERIC[3] (semantic order Color before Generic as the TgsiSemantic values have it)
  CHECK(t[qpu_target::kVaryingWords] == 12 && t[qpu_target::kVpmOutputWords] == 4 + 1 + 12 && t[qpu_target::kCoordVpmOutputWords] == 7);
  std::map<uint32_t, Lanes> out, cout;
  std::string err;
  uint32_t instance = 7;
  // the model's VPM input: iid, vid, then IN[0] and IN[1] (g_in[0], g_in[1])
  const bool ok = run_vertex(c, version, false, &out, &err, &instance);
  CHECK(ok);
  if (!ok) printf("  %s\n", err.c_str());
  // with IN[1] the position, check_vertex_header reads g_in[3]: swap back for the check
  for (uint32_t comp = 0; comp < 4; ++comp)
    for (uint32_t l = 0; l < 16; ++l) std::swap(g_in[1][comp][l], g_in[3][comp][l]);
  if (ok) {
    check_vertex_header(version, out, false);
    // locations by slot: find each output's location in the metadata
    uint32_t loc_g3 = 99, loc_g1 = 99, loc_c0 = 99;
    for (uint32_t o = 0; o < c.bin->metadata.output_count; ++o) {
      const gpu::ShaderLink& l = c.bin->metadata.outputs[o];
      if (l.semantic == gcn::TgsiSemantic::Generic && l.semantic_index == 3) loc_g3 = l.location;
      if (l.semantic == gcn::TgsiSemantic::Generic && l.semantic_index == 1) loc_g1 = l.location;
      if (l.semantic == gcn::TgsiSemantic::Color) loc_c0 = l.location;
    }
    CHECK(loc_g3 < 3 && loc_g1 < 3 && loc_c0 < 3 && loc_g1 < loc_g3);
    for (uint32_t l = 0; l < 16; ++l) {
      CHECK(out.at(4)[l] == fbits(3.5f));   // point size
      for (uint32_t comp = 0; comp < 4; ++comp) {
        CHECK(out.at(5 + loc_g3 * 4 + comp)[l] == g_in[0][comp][l]);
        CHECK(out.at(5 + loc_c0 * 4 + comp)[l] == 0);   // declared, never written: zero
      }
      CHECK(out.at(5 + loc_g1 * 4 + 0)[l] == fbits(float(100 + l)));
      CHECK(out.at(5 + loc_g1 * 4 + 1)[l] == fbits(7.0f));
      CHECK(out.at(5 + loc_g1 * 4 + 2)[l] == fbits(float(100 + l)));
    }
  }
  for (uint32_t comp = 0; comp < 4; ++comp)
    for (uint32_t l = 0; l < 16; ++l) std::swap(g_in[1][comp][l], g_in[3][comp][l]);
  const bool cok = run_vertex(c, version, true, &cout, &err, &instance);
  CHECK(cok);
  for (uint32_t comp = 0; comp < 4; ++comp)
    for (uint32_t l = 0; l < 16; ++l) std::swap(g_in[1][comp][l], g_in[3][comp][l]);
  if (cok) {
    check_vertex_header(version, cout, true);
    for (uint32_t l = 0; l < 16; ++l) CHECK(cout.at(6)[l] == fbits(3.5f));
  }
}

// ---- fragment programs

struct FsRun {
  bool ok = false;
  std::string err;
  std::vector<vc6test::TlbWrite> tlb;
  std::array<uint32_t, 16> msf{};
  std::vector<vc6test::TmuRequest> tmu;
};

// Varying word n of lane l (the interpolated value the test expects) and the C coefficient: smooth = ldvary * W + C.
float varying_value(uint32_t word, uint32_t l) { return float(word) * 0.5f - 3.0f + float(l) * 0.03125f; }
float varying_c(uint32_t word) { return float(word) * 0.25f; }
constexpr float kW = 2.0f;

FsRun run_fragment(const Compiled& c, int version, std::function<void(const vc6test::TmuRequest&, uint32_t (*)[16])> sampler = nullptr) {
  FsRun r;
  vc6test::QpuModel m(version);
  const uint32_t* t = c.bin->metadata.target;
  m.set_payload(kW, kW, 0.75f);
  for (uint32_t w = 0; w < t[qpu_target::kVaryingWords]; ++w) {
    vc6test::QpuModel::Varying v;
    const bool flat = (w < 32 ? t[qpu_target::kFlatMask0] >> w : t[qpu_target::kFlatMask1] >> (w - 32)) & 1;
    for (uint32_t l = 0; l < 16; ++l) {
      if (flat) {
        v.c[l] = varying_value(w, 0);
        v.term[l] = 12345.0f;   // what a flat input must not use
      } else {
        v.c[l] = varying_c(w);
        v.term[l] = (varying_value(w, l) - varying_c(w)) / kW;
      }
    }
    m.varyings.push_back(v);
  }
  for (uint32_t l = 0; l < 16; ++l) m.revf[l] = l & 1;
  m.sampler = sampler;
  m.uniforms = uniforms_of(c, 0, c.bin->metadata.uniform_count);
  r.ok = m.run(c.code);
  r.err = m.error;
  if (r.ok && m.uniforms_used != m.uniforms.size()) {
    r.ok = false;
    r.err = "uniforms left over";
  }
  if (r.ok && m.varyings_used != m.varyings.size()) {
    r.ok = false;
    r.err = "varyings not all read";
  }
  r.tlb = m.tlb;
  r.msf = m.msf_;
  r.tmu = m.tmu_requests;
  return r;
}

uint32_t pack16(float a, float b) { return uint32_t(vc6test::f16(a)) | uint32_t(vc6test::f16(b)) << 16; }

void test_fragment(int version) {
  // smooth and flat varyings, colour to RT0 (float16)
  {
    const std::string text =
        "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], CONSTANT\nDCL OUT[0], COLOR\nDCL TEMP[0]\n"
        "ADD TEMP[0], IN[0], IN[1]\nMOV OUT[0], TEMP[0]\nEND\n";
    const Compiled c = compile_text(uint32_t(version), text);
    CHECK(c.error == ShaderError::None);
    if (c.error == ShaderError::None) {
      const uint32_t* t = c.bin->metadata.target;
      CHECK(t[qpu_target::kVaryingWords] == 8 && t[qpu_target::kFlatMask0] == 0xF0 && t[qpu_target::kFlatMask1] == 0);
      CHECK(t[qpu_target::kWritesZ] == 0 && t[qpu_target::kTlbWrites] == 2);
      const FsRun r = run_fragment(c, version);
      CHECK(r.ok);
      if (!r.ok) printf("  %d: %s\n", version, r.err.c_str());
      CHECK(r.tlb.size() == 2);
      if (r.tlb.size() == 2) {
        CHECK(!r.tlb[0].loaded && r.tlb[0].spec == 0xFF && r.tlb[1].spec == 0xFF);
        for (uint32_t l = 0; l < 16; ++l) {
          float v[4];
          for (uint32_t comp = 0; comp < 4; ++comp) v[comp] = varying_value(comp, l) + varying_value(4 + comp, 0);
          CHECK(r.tlb[0].value[l] == pack16(v[0], v[1]));
          CHECK(r.tlb[1].value[l] == pack16(v[2], v[3]));
        }
      }
    }
  }
  // two render targets (RT1 32-bit float, through the key), an explicit depth, the fragment position and face
  {
    const std::string text =
        "FRAG\nDCL IN[0], POSITION\nDCL IN[1], FACE\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL OUT[2], POSITION\n"
        "MOV OUT[0], IN[0]\nMOV OUT[1], IN[1].xxxx\nMOV OUT[2].z, IMM[0].xxxx\nEND\n";
    const std::string full = "FRAG\nIMM[0] FLT32 { 0.2500, 0.0000, 0.0000, 0.0000}\n" + text.substr(5);
    gcn::TgsiShader program(g_alloc);
    const char* error = "";
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(g_alloc, StringView(full.data(), full.size()), &program, &error, &line));
    Vc6V3dShaderBackend backend(g_alloc, uint32_t(version));
    Vc6V3dShaderKey key;
    key.stage = gpu::ShaderBackendStage::Fragment;
    key.color_targets = 2;
    key.f32_color_targets = 2;
    Compiled c;
    c.bin = std::make_unique<gpu::ShaderBinary>(g_alloc);
    c.error = backend.compile_program(program, key, *c.bin);
    CHECK(c.error == ShaderError::None);
    if (c.error == ShaderError::None) {
      const ConstByteView bytes = c.bin->code.view();
      for (uint64_t k = 0; k + 8 <= bytes.size(); k += 8) {
        uint64_t w = 0;
        for (uint32_t b = 0; b < 8; ++b) w |= uint64_t(bytes[k + b]) << (8 * b);
        c.code.push_back(w);
      }
      const uint32_t* t = c.bin->metadata.target;
      CHECK(t[qpu_target::kWritesZ] == 1 && t[qpu_target::kDisablesEarlyZ] == 1 && t[qpu_target::kTlbWrites] == 1 + 2 + 4);
      CHECK(t[qpu_target::kVaryingWords] == 0);
      const FsRun r = run_fragment(c, version);
      CHECK(r.ok);
      if (!r.ok) printf("  %d: %s\n", version, r.err.c_str());
      CHECK(r.tlb.size() == 7);
      if (r.tlb.size() == 7) {
        CHECK(r.tlb[0].loaded && r.tlb[0].spec == 0x8C);
        CHECK(!r.tlb[1].loaded && r.tlb[1].spec == 0xFF);   // RT0's float16 specifier is the default: a plain tlb write
        CHECK(r.tlb[3].loaded && r.tlb[3].spec == ((6u << 3) | 4u | 3u));
        for (uint32_t l = 0; l < 16; ++l) {
          CHECK(r.tlb[0].value[l] == fbits(0.25f));
          const float x = float(l % 4) + 0.5f, y = float(l / 4) + 0.5f;
          // position: x, y, the payload Z, 1/W
          CHECK(r.tlb[1].value[l] == pack16(x, y));
          CHECK(r.tlb[2].value[l] == pack16(0.75f, 1.0f / kW));
          for (uint32_t comp = 0; comp < 4; ++comp) {
            // face: +1 front (revf 0), -1 back
            const float face = (l & 1) ? -1.0f : 1.0f;
            CHECK(r.tlb[3 + comp].value[l] == fbits(face));
          }
        }
      }
    }
  }
  // KILL_IF: the lanes where any component is below zero leave the sample mask; the depth is written through (rule 7 holds)
  {
    const std::string text =
        "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nKILL_IF IN[0].xyxy\nMOV OUT[0], IN[0]\nEND\n";
    const Compiled c = compile_text(uint32_t(version), text);
    CHECK(c.error == ShaderError::None);
    if (c.error == ShaderError::None) {
      CHECK(c.bin->metadata.target[qpu_target::kWritesZ] == 1 && c.bin->metadata.target[qpu_target::kDisablesEarlyZ] == 1);
      const FsRun r = run_fragment(c, version);
      CHECK(r.ok);
      if (!r.ok) printf("  %d: %s\n", version, r.err.c_str());
      for (uint32_t l = 0; l < 16; ++l) {
        const bool killed = varying_value(0, l) < 0 || varying_value(1, l) < 0;
        CHECK((r.msf[l] != 0) == !killed);
      }
      CHECK(r.tlb.size() == 3 && r.tlb[0].spec == 0x84);
    }
  }
  // KILL inside IF: only the lanes of the branch
  {
    const std::string text =
        "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL TEMP[0]\nIMM[0] FLT32 { -2.5000, 0.0000, 0.0000, 0.0000}\n"
        "FSLT TEMP[0], IN[0].xxxx, IMM[0].xxxx\nUIF TEMP[0].xxxx\nKILL\nENDIF\nMOV OUT[0], IN[0]\nEND\n";
    const Compiled c = compile_text(uint32_t(version), text);
    CHECK(c.error == ShaderError::None);
    if (c.error == ShaderError::None) {
      const FsRun r = run_fragment(c, version);
      CHECK(r.ok);
      if (!r.ok) printf("  %d: %s\n", version, r.err.c_str());
      for (uint32_t l = 0; l < 16; ++l) CHECK((r.msf[l] != 0) == !(varying_value(0, l) < -2.5f));
    }
  }
  // textures: 2D TEX, TXB, TXL (P2), cube (tmuscm), 2D array (tmui with the layer as an integer)
  {
    const std::string text =
        "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SAMP[1]\nDCL SAMP[2]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], CUBE, FLOAT\n"
        "DCL SVIEW[2], 2D_ARRAY, FLOAT\nDCL TEMP[0..3]\n"
        "TEX TEMP[0], IN[0], SAMP[0], 2D\nTXB TEMP[1], IN[0], SAMP[0], 2D\nTXL TEMP[2], IN[0], SAMP[1], CUBE\nTEX TEMP[3], IN[0].xyzw, SAMP[2], 2D_ARRAY\n"
        "ADD TEMP[0], TEMP[0], TEMP[1]\nADD TEMP[0], TEMP[0], TEMP[2]\nADD OUT[0], TEMP[0], TEMP[3]\nEND\n";
    const Compiled c = compile_text(uint32_t(version), text);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) printf("  %s\n", c.message.c_str());
    if (c.error == ShaderError::None) {
      auto sampler = [](const vc6test::TmuRequest& q, uint32_t (*out)[16]) {
        const uint32_t s = q.retire == 40 ? 40 : 33;
        for (uint32_t comp = 0; comp < 4; ++comp)
          for (uint32_t l = 0; l < 16; ++l) out[comp][l] = fbits(bitsf(q.writes.at(s)[l]) + float(comp) + float(q.config.size()));
      };
      const FsRun r = run_fragment(c, version, sampler);
      CHECK(r.ok);
      if (!r.ok) printf("  %d: %s\n", version, r.err.c_str());
      CHECK(r.tmu.size() == 4);
      if (r.tmu.size() == 4) {
        CHECK(r.tmu[0].config.size() == 2 && r.tmu[0].config[0] == (0xA0000000u | 0xF) && r.tmu[0].config[1] == (0xB0000000u | 1));
        CHECK(r.tmu[0].retire == 33 && r.tmu[0].writes.count(34) && !r.tmu[0].writes.count(37));
        CHECK(r.tmu[1].retire == 33 && r.tmu[1].writes.count(37));   // bias in tmub
        CHECK(r.tmu[2].config.size() == 3 && r.tmu[2].config[0] == (0xA0000000u | 1u << 8 | 0xF) && r.tmu[2].config[2] == (15u << 20 | 1u << 1));
        CHECK(r.tmu[2].retire == 40 && r.tmu[2].writes.count(35) && r.tmu[2].writes.count(37));
        CHECK(r.tmu[3].retire == 33 && r.tmu[3].writes.count(36) && !r.tmu[3].writes.count(35));
        for (uint32_t l = 0; l < 16; ++l) {
          const float x = varying_value(0, l), y = varying_value(1, l), z = varying_value(2, l), w = varying_value(3, l);
          CHECK(r.tmu[0].writes.at(34)[l] == fbits(y));
          CHECK(r.tmu[1].writes.at(37)[l] == fbits(w));
          CHECK(r.tmu[2].writes.at(35)[l] == fbits(z));
          CHECK(int32_t(r.tmu[3].writes.at(36)[l]) == int32_t(nearbyintf(z)));
          float sum[4];
          for (uint32_t comp = 0; comp < 4; ++comp) sum[comp] = (x + comp + 2) + (x + comp + 2) + (x + comp + 3) + (x + comp + 2);
          CHECK(r.tlb.size() == 2 && r.tlb[0].value[l] == pack16(sum[0], sum[1]) && r.tlb[1].value[l] == pack16(sum[2], sum[3]));
        }
      }
    }
  }
  // no colour at all: the depth goes through so that the TLB is written once
  {
    const Compiled c = compile_text(uint32_t(version), "FRAG\nDCL IN[0], GENERIC[0]\nEND\n");
    CHECK(c.error == ShaderError::None);
    if (c.error == ShaderError::None) {
      CHECK(c.bin->metadata.target[qpu_target::kTlbWrites] == 1 && c.bin->metadata.target[qpu_target::kVaryingWords] == 0);
      const FsRun r = run_fragment(c, version);
      CHECK(r.ok && r.tlb.size() == 1 && r.tlb[0].spec == 0x84 && r.tlb[0].value[3] == fbits(0.75f));
    }
  }
  // FS_COLOR0_WRITES_ALL_CBUFS to three targets
  {
    gpu::ShaderOptions o;
    o.color_targets = 3;
    const Compiled c = compile_text(uint32_t(version), "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", o);
    CHECK(c.error == ShaderError::None);
    if (c.error == ShaderError::None) {
      const FsRun r = run_fragment(c, version);
      CHECK(r.ok && r.tlb.size() == 6);
      if (r.tlb.size() == 6) {
        CHECK(r.tlb[0].spec == 0xFF && r.tlb[2].loaded && r.tlb[2].spec == (0xC0u | 6u << 3 | 7u) && r.tlb[4].spec == (0xC0u | 5u << 3 | 7u));
        for (uint32_t k = 0; k < 3; ++k) CHECK(r.tlb[2 * k].value[5] == pack16(varying_value(0, 5), varying_value(1, 5)));
      }
    }
  }
}

// ---- failure paths

void test_failures(int version) {
  // a revision the back end does not encode
  {
    Vc6V3dShaderBackend b(g_alloc, 33);
    gpu::ShaderBinary bin(g_alloc);
    gpu::ShaderSource s;
    const std::string text = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
    s.text = StringView(text.data(), text.size());
    CHECK(b.compile(s, {}, bin) == ShaderError::BadArgument);
  }
  gpu::ShaderOptions o;
  o.target_revision = version == 42 ? 71 : 42;
  CHECK(compile_text(uint32_t(version), "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", o).error == ShaderError::BadArgument);
  o.target_revision = uint32_t(version);
  CHECK(compile_text(uint32_t(version), "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", o).error == ShaderError::None);
  // a compute stage, a stage that is not the program's
  {
    Vc6V3dShaderBackend b(g_alloc, uint32_t(version));
    CHECK(!b.supports(gpu::ShaderBackendStage::Compute) && b.supports(gpu::ShaderBackendStage::Fragment));
    gpu::ShaderBinary bin(g_alloc);
    gpu::ShaderSource s;
    const std::string text = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
    s.text = StringView(text.data(), text.size());
    s.stage = gpu::ShaderBackendStage::Compute;
    CHECK(b.compile(s, {}, bin) == ShaderError::BadArgument);
    s.stage = gpu::ShaderBackendStage::Fragment;
    CHECK(b.compile(s, {}, bin) == ShaderError::BadArgument);
  }
  // parse errors carry the line
  {
    const Compiled c = compile_text(uint32_t(version), "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nFOO OUT[0], IN[0]\nEND\n");
    CHECK(c.error == ShaderError::Parse && c.bin->line == 4);
  }
  // no position
  CHECK(compile_text(uint32_t(version), "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nMOV OUT[0], IN[0]\nEND\n").error == ShaderError::Unsupported);
  // KILL in a vertex program
  CHECK(compile_text(uint32_t(version), "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nKILL\nEND\n").error != ShaderError::None);
  // TXB on a cube array
  CHECK(compile_text(uint32_t(version),
                     "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE_ARRAY, FLOAT\nTXB OUT[0], IN[0], SAMP[0], CUBE_ARRAY\nEND\n")
            .error == ShaderError::Unsupported);
  // unbalanced IF / ELSE / ENDIF
  CHECK(compile_text(uint32_t(version), "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nIF IN[0].xxxx\nMOV OUT[0], IN[0]\nEND\n").error != ShaderError::None);
  CHECK(compile_text(uint32_t(version), "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nENDIF\nEND\n").error != ShaderError::None);
  CHECK(compile_text(uint32_t(version), "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nIF IN[0].xxxx\nELSE\nELSE\nENDIF\nMOV OUT[0], IN[0]\nEND\n").error != ShaderError::None);
  // the code limit
  o = {};
  o.max_code_bytes = 64;
  CHECK(compile_text(uint32_t(version), "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", o).error == ShaderError::TooLarge);
  // more live values than registers: 80 temporaries of four components all live at once
  {
    std::string text = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..79]\n";
    for (uint32_t k = 0; k < 80; ++k) text += "ADD TEMP[" + std::to_string(k) + "], IN[0], IN[0]." + "xyzw"[k % 4] + "xyz\n";
    text += "MOV TEMP[0], TEMP[0]\n";
    for (uint32_t k = 1; k < 80; ++k) text += "ADD TEMP[0], TEMP[0], TEMP[" + std::to_string(k) + "]\n";
    text += "MOV OUT[0], TEMP[0]\nEND\n";
    const Compiled c = compile_text(uint32_t(version), text);
    CHECK(c.error == ShaderError::TooLarge);
  }
  // allocation failures at every step of the compiler (the program parsed beforehand, since the shared parser reports its own failures as
  // parse errors): never a crash, always OutOfMemory, until enough allocations pass
  {
    const std::string text = vs_program("MAD OUT[1], IN[0], IN[1], CONST[0]\nSIN OUT[1].x, IN[2].yyyy\n");
    gcn::TgsiShader program(g_alloc);
    const char* error = "";
    uint32_t line = 0;
    CHECK(gcn::parse_tgsi(g_alloc, StringView(text.data(), text.size()), &program, &error, &line));
    vc6test::HostAllocator failing;
    bool succeeded = false;
    for (int64_t n = 0; n < 400 && !succeeded; ++n) {
      failing.fail_after(n);
      Vc6V3dShaderBackend backend(failing, uint32_t(version));
      gpu::ShaderBinary bin(failing);
      Vc6V3dShaderKey key;
      const ShaderError e = backend.compile_program(program, key, bin);
      if (e == ShaderError::None) succeeded = true;
      else {
        CHECK(e == ShaderError::OutOfMemory);
        if (e != ShaderError::OutOfMemory) printf("  after %lld allocations: %s (%s)\n", (long long)n, gpu::shader_error_name(e), bin.message);
      }
    }
    CHECK(succeeded);
  }
  // a fragment program without the thread end (standalone = false) is code for another program to be appended to
  {
    gpu::ShaderOptions part;
    part.standalone = false;
    const Compiled c = compile_text(uint32_t(version), "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", part);
    CHECK(c.error == ShaderError::None);
    bool thrsw = false;
    for (uint64_t w : c.code) thrsw |= ((w >> 53 & 31) == 1);
    CHECK(!thrsw);
  }
}

// The metadata of a simple program: names, revision, threads, uniform list contents.
void test_metadata(int version) {
  set_float_inputs();
  const Compiled c = compile_text(uint32_t(version), vs_program("MUL OUT[1], IN[0], CONST[1].wzyx\n"));
  CHECK(c.error == ShaderError::None);
  if (c.error != ShaderError::None) return;
  const gpu::ShaderMetadata& md = c.bin->metadata;
  CHECK(md.target[qpu_target::kRevision] == uint32_t(version) && md.target[qpu_target::kThreads] == 1 && md.target[qpu_target::kFourThread] == 0);
  CHECK(md.target[qpu_target::kStartInFinalThreadSection] == 1 && md.code_alignment == 8);
  CHECK(md.code_bytes == c.code.size() * 8 && md.target[qpu_target::kCoordOffset] == md.target[qpu_target::kInstructions] * 8);
  CHECK(md.target[qpu_target::kCoordOffset] + md.target[qpu_target::kCoordBytes] == md.code_bytes);
  CHECK(md.uniform_count == c.bin->uniforms.count());
  CHECK(md.target[qpu_target::kUniformCount] + md.target[qpu_target::kCoordUniformCount] == md.uniform_count);
  // the constants of CONST[1] appear in the order the code loads them, and the viewport words are Target uniforms
  uint32_t consts = 0, targets = 0;
  for (uint32_t k = 0; k < md.target[qpu_target::kUniformCount]; ++k) {
    const ShaderUniform& u = c.bin->uniforms[k];
    consts += u.kind == ShaderUniform::Kind::Constant && u.index == 1;
    targets += u.kind == ShaderUniform::Kind::Target;
  }
  CHECK(consts == 4 && targets == 4);
  Vc6V3dShaderBackend b(g_alloc, uint32_t(version));
  CHECK(strcmp(b.name(), version == 42 ? "V3D 4.2 QPU" : "V3D 7.1 QPU") == 0);
  // every program of this file passed qpu::validate inside compile(); validate once more by hand
  hardware::vc6_v3d::qpu::ValidateOptions vo;
  vo.stage = hardware::vc6_v3d::qpu::ProgramStage::Vertex;
  const uint32_t n = md.target[qpu_target::kInstructions];
  const auto r = hardware::vc6_v3d::qpu::validate(version == 42 ? hardware::vc6_v3d::qpu::Version::V42 : hardware::vc6_v3d::qpu::Version::V71,
                                                  ArrayView<const uint64_t>(c.code.data(), n), vo);
  CHECK(r.error == hardware::vc6_v3d::qpu::ValidateError::None);
}

// The model itself catches what it is there to catch: an SFU result read too early, a uniform stream that runs out, a program with no end.
void test_model() {
  namespace q = hardware::vc6_v3d::qpu;
  for (const int version : {42, 71}) {
    const q::Version v = version == 42 ? q::Version::V42 : q::Version::V71;
    auto enc = [&](const q::Instruction& i) {
      uint64_t w = 0;
      CHECK(q::encode(v, i, &w) == q::EncodeError::None);
      return w;
    };
    q::Instruction sfu;
    if (version == 42) {
      sfu.mul.op = q::MulOp::Mov;
      sfu.mul.waddr = q::kWaddrRecip;
      sfu.mul.a = q::Mux::A;
      sfu.raddr[0] = 1;
    } else {
      sfu.add.op = q::AddOp::Recip;
      sfu.add.waddr = 5;
      sfu.add.magic = false;
      sfu.raddr[0] = 1;
    }
    q::Instruction use;
    use.mul.op = q::MulOp::Mov;
    use.mul.waddr = 6;
    use.mul.magic = false;
    use.mul.a = version == 42 ? q::Mux::R4 : q::Mux::A;
    use.raddr[0] = 5;
    use.raddr[2] = 5;
    q::Instruction t;
    t.sig = q::kSigThrsw;
    const q::Instruction nop;
    for (uint32_t gap = 0; gap < 2; ++gap) {
      std::vector<uint64_t> p = {enc(sfu)};
      if (gap) p.push_back(enc(nop));
      p.push_back(enc(use));
      p.push_back(enc(t));
      p.push_back(enc(nop));
      p.push_back(enc(nop));
      vc6test::QpuModel m(version);
      Lanes one;
      one.fill(fbits(4.0f));
      m.set_register(1, one);
      const bool ok = m.run(p);
      CHECK(ok == (gap == 1));
      if (ok) CHECK(m.reg(6)[3] == fbits(0.25f));
    }
    q::Instruction lu;
    lu.sig = q::kSigLdunifrf;
    lu.sig_addr = 3;
    vc6test::QpuModel m(version);
    CHECK(!m.run({enc(lu), enc(t), enc(nop), enc(nop)}) && m.error.find("uniform") != std::string::npos);
    vc6test::QpuModel e(version);
    CHECK(!e.run({enc(nop), enc(nop)}));
  }
}

}  // namespace

int main() {
  test_model();
  for (const int version : {42, 71}) {
    test_float_ops(version);
    test_int_ops(version);
    test_control(version);
    test_vertex_layout(version);
    test_fragment(version);
    test_failures(version);
    test_metadata(version);
  }
  if (g_failed != 0) {
    printf("Vc6V3dShaderCompilerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dShaderCompilerTest: all passed\n");
  return 0;
}
