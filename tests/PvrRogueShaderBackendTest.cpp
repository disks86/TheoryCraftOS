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

// The PowerVR Rogue USC shader backend (PvrRogueShaderBackend): TGSI vertex and fragment programs compiled, then decoded and run on the
// USC instance model (FakePvrRogueUsc.hpp), whose results are compared with the TGSI operations computed on the host: every float,
// comparison, integer and conversion opcode the backend translates, source modifiers and swizzles, destinations that are also sources,
// operands in the shared bank in every slot, saturation; the vertex output layout (position, varying slots, point size) with the last
// write ending the task; fragment varyings through FITR / FITRP and WDF, colour outputs to the pixel output registers, COLOR0 to every
// target, a program without outputs; metadata, uniforms and target words; the refusals (opcodes not translated, stages, limits, the
// code-size limit, parse errors, a parsed program of the other stage); and an allocation failure at every point.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <array>
#include <functional>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakePvrRogueUsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueShaderBackend.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using gpu::ShaderBackendStage;
using gpu::ShaderError;
using pvrroguetest::bitsf;
using pvrroguetest::fbits;
using pvrroguetest::UscMachine;
using pvrroguetest::UscModel;

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(cond)                                                     \
  do {                                                                  \
    ++g_checks;                                                         \
    if (!(cond)) {                                                      \
      ++g_failed;                                                       \
      printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
    }                                                                   \
  } while (0)

namespace {

drivertest::DmaArena g_arena;

ShaderError compile(const std::string& text, ShaderBackendStage stage, gpu::ShaderBinary& out, gpu::ShaderOptions options = {}) {
  PvrRogueShaderBackend backend(g_arena);
  gpu::ShaderSource source;
  source.stage = stage;
  source.text = StringView(text.c_str(), text.size());
  return backend.compile(source, options, out);
}

// Fills the shared registers from the uniform list (constants from `consts`, four per row).
void load_shared(UscMachine& m, const gpu::ShaderBinary& bin, const std::vector<uint32_t>& consts) {
  uint32_t k = 0;
  for (const gpu::ShaderUniform& u : bin.uniforms) {
    uint32_t v = u.bits;
    if (u.kind == gpu::ShaderUniform::Kind::Constant) {
      const size_t i = static_cast<size_t>(u.index) * 4 + u.component;
      v = i < consts.size() ? consts[i] : 0;
    }
    m.shared[k++] = v;
  }
}

bool run(UscMachine& m, const gpu::ShaderBinary& bin) {
  UscModel model(m);
  const bool ok = model.run(bin.code.view().data(), static_cast<uint32_t>(bin.code.size()));
  if (!ok) printf("  model: %s\n", m.error.c_str());
  return ok;
}

bool close(float got, float want, float tol) {
  if (isnan(want)) return isnan(got);
  if (isinf(want)) return got == want;
  const float scale = fabsf(want) > 1 ? fabsf(want) : 1.0f;
  return fabsf(got - want) <= tol * scale;
}

const char* kVertexHeader = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0..1]\n";

// Runs `body` (which writes OUT[1]) with IN[0..2] = a, b, c and returns OUT[1] (UVS dwords 4..7).
bool run_vertex_body(const std::string& body, const uint32_t a[4], const uint32_t b[4], const uint32_t c[4], uint32_t out[4],
                     const std::vector<uint32_t>& consts = {}, const char* extra_decl = "") {
  const std::string text = std::string(kVertexHeader) + extra_decl + "MOV OUT[0], IN[0]\n" + body + "END\n";
  gpu::ShaderBinary bin(g_arena);
  const ShaderError e = compile(text, ShaderBackendStage::Vertex, bin);
  if (e != ShaderError::None) {
    printf("  compile of '%s' failed: %s (%s)\n", body.c_str(), gpu::shader_error_name(e), bin.message);
    return false;
  }
  UscMachine m;
  for (uint32_t i = 0; i < 4; ++i) {
    m.vtxin[i] = a[i];
    m.vtxin[4 + i] = b[i];
    m.vtxin[8 + i] = c[i];
  }
  load_shared(m, bin, consts);
  if (!run(m, bin)) {
    printf("  while running '%s'\n", body.c_str());
    return false;
  }
  bool ok = m.endtask && m.vo_written[4] && m.vo_written[5] && m.vo_written[6] && m.vo_written[7];
  for (uint32_t i = 0; i < 4; ++i) {
    ok = ok && m.vo[i] == a[i];
    out[i] = m.vo[4 + i];
  }
  if (!ok) printf("  '%s': the position or the task end is wrong\n", body.c_str());
  return ok;
}

struct FloatCase {
  const char* body;
  std::function<float(float, float, float, int)> f;   // per component (the last argument)
  float tol;
};

void test_float_ops() {
  const float A[4] = {1.5f, -2.25f, 0.0f, 7.0f}, B[4] = {0.5f, 3.0f, -1.0f, -7.0f}, C[4] = {2.0f, -0.5f, 4.0f, 1.0f};
  const float P[4] = {2.0f, 0.25f, 9.0f, 1.0f};   // positive values for log / sqrt / rsq / pow
  const auto x = [](const float* v) { return v[0]; };
  std::vector<FloatCase> cases = {
      {"MOV OUT[1], IN[1]\n", [&](float, float b, float, int) { return b; }, 0},
      {"ADD OUT[1], IN[0], IN[1]\n", [&](float a, float b, float, int) { return a + b; }, 0},
      {"ADD OUT[1], -IN[0], IN[1]\n", [&](float a, float b, float, int) { return -a + b; }, 0},
      {"ADD OUT[1], IN[0], -IN[1]\n", [&](float a, float b, float, int) { return a - b; }, 0},
      {"ADD OUT[1], -IN[0], -|IN[1]|\n", [&](float a, float b, float, int) { return -a - fabsf(b); }, 0},
      {"SUB OUT[1], IN[0], IN[2]\n", [&](float a, float, float c, int) { return a - c; }, 0},
      {"MUL OUT[1], IN[0], -IN[1]\n", [&](float a, float b, float, int) { return a * -b; }, 0},
      {"MUL OUT[1], -|IN[0]|, -IN[1]\n", [&](float a, float b, float, int) { return -fabsf(a) * -b; }, 0},
      {"MAD OUT[1], IN[0], IN[1], IN[2]\n", [&](float a, float b, float c, int) { return a * b + c; }, 1e-6f},
      {"MAD OUT[1], -IN[0], -|IN[1]|, -IN[2]\n", [&](float a, float b, float c, int) { return -a * -fabsf(b) - c; }, 1e-6f},
      {"DIV OUT[1], IN[0], IN[2]\n", [&](float a, float, float c, int) { return a / c; }, 1e-6f},
      {"LRP OUT[1], IN[0], IN[1], IN[2]\n", [&](float a, float b, float c, int) { return a * b + (1 - a) * c; }, 1e-5f},
      {"MAX OUT[1], IN[0], IN[1]\n", [&](float a, float b, float, int) { return a > b ? a : b; }, 0},
      {"MIN OUT[1], -IN[0], IN[1]\n", [&](float a, float b, float, int) { return -a < b ? -a : b; }, 0},
      {"ABS OUT[1], IN[1]\n", [&](float, float b, float, int) { return fabsf(b); }, 0},
      {"NEG OUT[1], IN[1]\n", [&](float, float b, float, int) { return -b; }, 0},
      {"FRC OUT[1], IN[1]\n", [&](float, float b, float, int) { return b - floorf(b); }, 0},
      {"FRC OUT[1], -IN[0]\n", [&](float a, float, float, int) { return -a - floorf(-a); }, 0},
      {"FLR OUT[1], IN[0]\n", [&](float a, float, float, int) { return floorf(a); }, 0},
      {"FLR OUT[1], -|IN[0]|\n", [&](float a, float, float, int) { return floorf(-fabsf(a)); }, 0},
      {"CEIL OUT[1], IN[0]\n", [&](float a, float, float, int) { return ceilf(a); }, 0},
      {"CEIL OUT[1], -IN[2]\n", [&](float, float, float c, int) { return ceilf(-c); }, 0},
      {"TRUNC OUT[1], IN[0]\n", [&](float a, float, float, int) { return truncf(a); }, 0},
      {"SSG OUT[1], IN[1]\n", [&](float, float b, float, int) { return b > 0 ? 1.0f : b < 0 ? -1.0f : 0.0f; }, 0},
      {"SSG OUT[1], IN[0]\n", [&](float a, float, float, int) { return a > 0 ? 1.0f : a < 0 ? -1.0f : 0.0f; }, 0},
      {"RCP OUT[1], IN[1].yyyy\n", [&](float, float, float, int) { return 1.0f / B[1]; }, 1e-6f},
      {"RSQ OUT[1], IN[2].zzzz\n", [&](float, float, float, int) { return 1.0f / sqrtf(C[2]); }, 1e-6f},
      {"SQRT OUT[1], IN[2].zzzz\n", [&](float, float, float, int) { return sqrtf(C[2]); }, 1e-6f},
      {"EX2 OUT[1], IN[1]\n", [&](float, float, float, int) { return exp2f(x(B)); }, 1e-6f},
      {"LG2 OUT[1], IN[2]\n", [&](float, float, float, int) { return log2f(x(C)); }, 1e-6f},
      {"POW OUT[1], IN[2], IN[0]\n", [&](float, float, float, int) { return powf(x(C), x(A)); }, 1e-5f},
      {"DP2 OUT[1], IN[0], IN[1]\n", [&](float, float, float, int) { return A[0] * B[0] + A[1] * B[1]; }, 1e-6f},
      {"DP3 OUT[1], IN[0], IN[1]\n", [&](float, float, float, int) { return A[0] * B[0] + A[1] * B[1] + A[2] * B[2]; }, 1e-6f},
      {"DP4 OUT[1], IN[0], -IN[1]\n", [&](float, float, float, int) { return -(A[0] * B[0] + A[1] * B[1] + A[2] * B[2] + A[3] * B[3]); }, 1e-6f},
      {"XPD OUT[1], IN[0], IN[1]\n", [&](float, float, float, int c) {
         const float r[4] = {A[1] * B[2] - A[2] * B[1], A[2] * B[0] - A[0] * B[2], A[0] * B[1] - A[1] * B[0], 1.0f};
         return r[c];
       }, 1e-6f},
      {"CMP OUT[1], IN[0], IN[1], IN[2]\n", [&](float a, float b, float c, int) { return a < 0 ? b : c; }, 0},
      {"CMP OUT[1], -IN[1], IN[0], IN[2]\n", [&](float a, float b, float c, int) { return -b < 0 ? a : c; }, 0},
      {"SEQ OUT[1], IN[0], IN[0].xxxx\n", [&](float a, float, float, int) { return a == A[0] ? 1.0f : 0.0f; }, 0},
      {"SNE OUT[1], IN[0], IN[1]\n", [&](float a, float b, float, int) { return a != b ? 1.0f : 0.0f; }, 0},
      {"SGE OUT[1], IN[0], IN[1]\n", [&](float a, float b, float, int) { return a >= b ? 1.0f : 0.0f; }, 0},
      {"SLT OUT[1], IN[0], IN[1]\n", [&](float a, float b, float, int) { return a < b ? 1.0f : 0.0f; }, 0},
      {"SGT OUT[1], IN[0], IN[1]\n", [&](float a, float b, float, int) { return a > b ? 1.0f : 0.0f; }, 0},
      {"SLE OUT[1], IN[0], -IN[1]\n", [&](float a, float b, float, int) { return a <= -b ? 1.0f : 0.0f; }, 0},
      {"MOV_SAT OUT[1], IN[0]\n", [&](float a, float, float, int) { return a < 0 ? 0.0f : a > 1 ? 1.0f : a; }, 0},
      {"ADD_SAT OUT[1], IN[0], IN[2]\n", [&](float a, float, float c, int) { float r = a + c; return r < 0 ? 0.0f : r > 1 ? 1.0f : r; }, 0},
      {"RCP_SAT OUT[1], IN[0].xxxx\n", [&](float, float, float, int) { return 1.0f / A[0]; }, 1e-6f},
  };
  for (const FloatCase& fc : cases) {
    uint32_t a[4], b[4], c[4], out[4];
    for (int i = 0; i < 4; ++i) {
      a[i] = fbits(A[i]);
      b[i] = fbits(B[i]);
      c[i] = fbits(C[i]);
    }
    const bool positive = strstr(fc.body, "LG2") || strstr(fc.body, "POW");
    if (positive) {
      for (int i = 0; i < 4; ++i) c[i] = fbits(P[i]);
    }
    const bool ok = run_vertex_body(fc.body, a, b, c, out);
    CHECK(ok);
    if (!ok) continue;
    for (int i = 0; i < 4; ++i) {
      const float want = positive ? (strstr(fc.body, "LG2") ? log2f(P[0]) : powf(P[0], A[0])) : fc.f(A[i], B[i], C[i], i);
      const bool good = close(bitsf(out[i]), want, fc.tol);
      if (!good) printf("  %s component %d: got %.9g want %.9g\n", fc.body, i, bitsf(out[i]), want);
      CHECK(good);
    }
  }
  // Signed zeros and exactness: FLR keeps -0, ABS of -0 is +0, NEG flips the sign bit.
  {
    uint32_t a[4] = {0x80000000u, fbits(-0.5f), fbits(3.0f), fbits(-3.0f)}, z[4] = {}, out[4];
    CHECK(run_vertex_body("FLR OUT[1], IN[0]\n", a, z, z, out) && out[0] == 0x80000000u && out[1] == fbits(-1.0f) && out[2] == fbits(3.0f) &&
          out[3] == fbits(-3.0f));
    CHECK(run_vertex_body("ABS OUT[1], IN[0]\n", a, z, z, out) && out[0] == 0 && out[1] == fbits(0.5f));
    CHECK(run_vertex_body("NEG OUT[1], IN[0]\n", a, z, z, out) && out[0] == 0 && out[2] == fbits(-3.0f));
  }
}

void test_round_trunc_trig() {
  // ROUND to nearest even, with the ties, the x + 0.5 rounding case and the range where every float is an integer.
  const float cases[][4] = {{2.5f, -1.5f, 0.49999997f, 3.5f}, {-0.5f, 8388609.0f, 1.4f, -2.6f}, {-2.5f, 0.5f, 1e30f, -8388607.5f}};
  for (const auto& v : cases) {
    uint32_t a[4], z[4] = {}, out[4];
    for (int i = 0; i < 4; ++i) a[i] = fbits(v[i]);
    CHECK(run_vertex_body("ROUND OUT[1], IN[0]\n", a, z, z, out));
    for (int i = 0; i < 4; ++i) {
      const float want = nearbyintf(v[i]);
      if (bitsf(out[i]) != want) printf("  ROUND(%.9g): got %.9g want %.9g\n", v[i], bitsf(out[i]), want);
      CHECK(bitsf(out[i]) == want);
    }
    CHECK(run_vertex_body("TRUNC OUT[1], IN[0]\n", a, z, z, out));
    for (int i = 0; i < 4; ++i) CHECK(bitsf(out[i]) == truncf(v[i]));
  }
  // SIN and COS over several turns.
  const float angles[] = {0.0f, 0.5f, -1.0f, 3.14159265f, -2.5f, 6.0f, 10.0f, -100.0f, 1000.0f, 1.5707963f};
  for (float t : angles) {
    uint32_t a[4] = {fbits(t), 0, 0, 0}, z[4] = {}, out[4];
    CHECK(run_vertex_body("SIN OUT[1], IN[0].xxxx\n", a, z, z, out));
    const float tol = fabsf(t) > 50 ? 4e-5f : 2e-6f;
    if (fabsf(bitsf(out[0]) - sinf(t)) > tol) printf("  SIN(%g) = %.9g want %.9g\n", t, bitsf(out[0]), sinf(t));
    CHECK(fabsf(bitsf(out[0]) - sinf(t)) <= tol && out[1] == out[0] && out[3] == out[0]);
    CHECK(run_vertex_body("COS OUT[1], IN[0].xxxx\n", a, z, z, out));
    if (fabsf(bitsf(out[2]) - cosf(t)) > tol) printf("  COS(%g) = %.9g want %.9g\n", t, bitsf(out[2]), cosf(t));
    CHECK(fabsf(bitsf(out[2]) - cosf(t)) <= tol);
  }
}

void test_integer_ops() {
  const uint32_t A[4] = {7, 0xFFFFFFF0u, 0x80000000u, 123456789u}, B[4] = {5, 3, 0x7FFFFFFFu, 0xFFFFFFFFu}, C[4] = {1, 100, 2, 0};
  struct IntCase {
    const char* body;
    std::function<uint32_t(uint32_t, uint32_t, uint32_t)> f;
  };
  const auto mask = [](bool v) { return v ? 0xFFFFFFFFu : 0u; };
  const std::vector<IntCase> cases = {
      {"UADD OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t) { return a + b; }},
      {"UMUL OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t) { return a * b; }},
      {"UMAD OUT[1], IN[0], IN[1], IN[2]\n", [](uint32_t a, uint32_t b, uint32_t c) { return a * b + c; }},
      {"INEG OUT[1], IN[0]\n", [](uint32_t a, uint32_t, uint32_t) { return 0u - a; }},
      {"IMAX OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t) { return static_cast<int32_t>(a) > static_cast<int32_t>(b) ? a : b; }},
      {"IMIN OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t) { return static_cast<int32_t>(a) < static_cast<int32_t>(b) ? a : b; }},
      {"UMAX OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t) { return a > b ? a : b; }},
      {"UMIN OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t) { return a < b ? a : b; }},
      {"USEQ OUT[1], IN[0], IN[0].xxxx\n", [&](uint32_t a, uint32_t, uint32_t) { return mask(a == A[0]); }},
      {"USNE OUT[1], IN[0], IN[1]\n", [&](uint32_t a, uint32_t b, uint32_t) { return mask(a != b); }},
      {"USLT OUT[1], IN[0], IN[1]\n", [&](uint32_t a, uint32_t b, uint32_t) { return mask(a < b); }},
      {"USGE OUT[1], IN[0], IN[1]\n", [&](uint32_t a, uint32_t b, uint32_t) { return mask(a >= b); }},
      {"ISLT OUT[1], IN[0], IN[1]\n", [&](uint32_t a, uint32_t b, uint32_t) { return mask(static_cast<int32_t>(a) < static_cast<int32_t>(b)); }},
      {"ISGE OUT[1], IN[0], IN[1]\n", [&](uint32_t a, uint32_t b, uint32_t) { return mask(static_cast<int32_t>(a) >= static_cast<int32_t>(b)); }},
      {"UCMP OUT[1], IN[2], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t c) { (void)a; return 0u; }},
      {"UMUL_HI OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t) { return static_cast<uint32_t>((uint64_t{a} * b) >> 32); }},
      {"AND OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t) { return a & b; }},
      {"OR OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t) { return a | b; }},
      {"XOR OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t) { return a ^ b; }},
      {"NOT OUT[1], IN[0]\n", [](uint32_t a, uint32_t, uint32_t) { return ~a; }},
      {"SHL OUT[1], IN[0], IN[2]\n", [](uint32_t a, uint32_t, uint32_t c) { return a << (c & 31); }},
      {"USHR OUT[1], IN[0], IN[2]\n", [](uint32_t a, uint32_t, uint32_t c) { return a >> (c & 31); }},
      {"ISHR OUT[1], IN[0], IN[2]\n", [](uint32_t a, uint32_t, uint32_t c) { return static_cast<uint32_t>(static_cast<int32_t>(a) >> (c & 31)); }},
      {"SHL OUT[1], IN[0], IN[1]\n", [](uint32_t a, uint32_t b, uint32_t) { return a << (b & 31); }},
      {"ISHR OUT[1], IN[1], IN[0]\n", [](uint32_t a, uint32_t b, uint32_t) { return static_cast<uint32_t>(static_cast<int32_t>(b) >> (a & 31)); }},
      {"AND OUT[1], IN[0], -IN[1]\n", [](uint32_t a, uint32_t b, uint32_t) { return a & (0u - b); }},
      {"XOR TEMP[0], IN[0], IN[1]\nXOR OUT[1], TEMP[0].yxwz, TEMP[0]\n", [](uint32_t, uint32_t, uint32_t) { return 0u; }},
  };
  for (const IntCase& ic : cases) {
    uint32_t out[4];
    const bool ok = run_vertex_body(ic.body, A, B, C, out);
    CHECK(ok);
    if (!ok) continue;
    for (int i = 0; i < 4; ++i) {
      uint32_t want = ic.f(A[i], B[i], C[i]);
      if (strstr(ic.body, "UCMP")) want = C[i] != 0 ? A[i] : B[i];
      if (strstr(ic.body, "TEMP[0].yxwz")) want = (A[i] ^ B[i]) ^ (A[i ^ 1] ^ B[i ^ 1]);
      if (out[i] != want) printf("  %s component %d: got %08x want %08x\n", ic.body, i, out[i], want);
      CHECK(out[i] == want);
    }
  }
  // Conversions.
  {
    const float F[4] = {3.75f, -2.5f, 1e10f, -0.0f};
    uint32_t a[4], z[4] = {}, out[4];
    for (int i = 0; i < 4; ++i) a[i] = fbits(F[i]);
    CHECK(run_vertex_body("F2I OUT[1], IN[0]\n", a, z, z, out) && out[0] == 3 && out[1] == static_cast<uint32_t>(-2) && out[2] == 0x7FFFFFFFu && out[3] == 0);
    CHECK(run_vertex_body("F2U OUT[1], IN[0]\n", a, z, z, out) && out[0] == 3 && out[1] == 0 && out[2] == 0xFFFFFFFFu);
    CHECK(run_vertex_body("F2I OUT[1], -IN[0]\n", a, z, z, out) && out[0] == static_cast<uint32_t>(-3) && out[1] == 2);
    const uint32_t I[4] = {static_cast<uint32_t>(-7), 0x80000000u, 16777217u, 0};
    CHECK(run_vertex_body("I2F OUT[1], IN[0]\n", I, z, z, out) && bitsf(out[0]) == -7.0f && bitsf(out[1]) == -2147483648.0f &&
          bitsf(out[2]) == 16777216.0f && out[3] == 0);
    CHECK(run_vertex_body("U2F OUT[1], IN[0]\n", I, z, z, out) && bitsf(out[0]) == 4294967289.0f && bitsf(out[1]) == 2147483648.0f);
  }
}

void test_operands() {
  const float A[4] = {1.0f, 2.0f, 3.0f, 4.0f}, B[4] = {-1.0f, 0.5f, 8.0f, -2.0f};
  uint32_t a[4], b[4], z[4] = {}, out[4];
  for (int i = 0; i < 4; ++i) {
    a[i] = fbits(A[i]);
    b[i] = fbits(B[i]);
  }
  // A destination that is also a source, with a swizzle: every component is read before any is written.
  CHECK(run_vertex_body("MOV TEMP[0], IN[0]\nADD TEMP[0], TEMP[0].yxwz, TEMP[0]\nMOV OUT[1], TEMP[0]\n", a, b, z, out) &&
        bitsf(out[0]) == 3 && bitsf(out[1]) == 3 && bitsf(out[2]) == 7 && bitsf(out[3]) == 7);
  CHECK(run_vertex_body("MOV TEMP[0], IN[0]\nXPD TEMP[0], TEMP[0], IN[1]\nMOV OUT[1], TEMP[0]\n", a, b, z, out) &&
        bitsf(out[0]) == A[1] * B[2] - A[2] * B[1] && bitsf(out[1]) == A[2] * B[0] - A[0] * B[2] && bitsf(out[3]) == 1.0f);
  // A write mask: the other components keep their value.
  CHECK(run_vertex_body("MOV TEMP[0], IN[1]\nMOV TEMP[0].xz, IN[0].wwww\nMOV OUT[1], TEMP[0]\n", a, b, z, out) && bitsf(out[0]) == 4 &&
        bitsf(out[1]) == 0.5f && bitsf(out[2]) == 4 && bitsf(out[3]) == -2);
  // Constants and immediates in every slot (the shared bank cannot be read through S1).
  const std::vector<uint32_t> consts = {fbits(2.0f), fbits(3.0f), fbits(-4.0f), fbits(0.5f), fbits(10.0f), fbits(20.0f), fbits(30.0f), fbits(40.0f),
                                        fbits(-1.0f), fbits(1.0f), fbits(-1.0f), fbits(1.0f)};
  const char* cdecl = "DCL CONST[0..2]\nIMM[0] FLT32 { 0.25, -8.0, 100.0, 1.5 }\n";
  CHECK(run_vertex_body("MUL OUT[1], CONST[0], CONST[1]\n", a, b, z, out, consts, cdecl) && bitsf(out[0]) == 20 && bitsf(out[1]) == 60 &&
        bitsf(out[2]) == -120 && bitsf(out[3]) == 20);
  CHECK(run_vertex_body("MAD OUT[1], CONST[0], CONST[1], IMM[0]\n", a, b, z, out, consts, cdecl) && bitsf(out[0]) == 20.25f &&
        bitsf(out[1]) == 52 && bitsf(out[2]) == -20 && bitsf(out[3]) == 21.5f);
  CHECK(run_vertex_body("ADD OUT[1], CONST[0], -CONST[1]\n", a, b, z, out, consts, cdecl) && bitsf(out[0]) == -8 && bitsf(out[3]) == -39.5f);
  CHECK(run_vertex_body("ADD OUT[1], -IMM[0], -CONST[0]\n", a, b, z, out, consts, cdecl) && bitsf(out[0]) == -2.25f && bitsf(out[1]) == 5.0f);
  CHECK(run_vertex_body("CMP OUT[1], CONST[2], CONST[0], IMM[0]\n", a, b, z, out, consts, cdecl) && bitsf(out[0]) == 2 && bitsf(out[1]) == -8 &&
        bitsf(out[2]) == -4 && bitsf(out[3]) == 1.5f);
  CHECK(run_vertex_body("MAX OUT[1], CONST[0], IMM[0]\n", a, b, z, out, consts, cdecl) && bitsf(out[0]) == 2 && bitsf(out[1]) == 3 &&
        bitsf(out[2]) == 100 && bitsf(out[3]) == 1.5f);
  CHECK(run_vertex_body("SLT OUT[1], IMM[0], CONST[0]\n", a, b, z, out, consts, cdecl) && bitsf(out[0]) == 1 && bitsf(out[2]) == 0);
  CHECK(run_vertex_body("FLR OUT[1], IMM[0].wwww\n", a, b, z, out, consts, cdecl) && bitsf(out[0]) == 1.0f);
  CHECK(run_vertex_body("SIN OUT[1], IMM[0].zzzz\n", a, b, z, out, consts, cdecl) && fabsf(bitsf(out[0]) - sinf(100.0f)) < 1e-5f);
  const std::vector<uint32_t> iconsts = {6, 7, 8, 9, 3, 3, 3, 3, 0, 0, 0, 0};
  CHECK(run_vertex_body("UMUL OUT[1], CONST[0], CONST[1]\n", a, b, z, out, iconsts, "DCL CONST[0..2]\n") && out[0] == 18 && out[3] == 27);
  CHECK(run_vertex_body("UMAD OUT[1], CONST[0], CONST[1], CONST[0]\n", a, b, z, out, iconsts, "DCL CONST[0..2]\n") && out[0] == 24);
  CHECK(run_vertex_body("UADD OUT[1], CONST[0], CONST[1]\n", a, b, z, out, iconsts, "DCL CONST[0..2]\n") && out[1] == 10);
  CHECK(run_vertex_body("F2I OUT[1], CONST[1]\n", a, b, z, out, consts, "DCL CONST[0..2]\n") && out[0] == 10);
  // Bitwise and 64-bit operations on the shared bank (S2, S3 and the S4 count, which goes through a temporary).
  CHECK(run_vertex_body("AND OUT[1], CONST[0], CONST[1]\n", a, b, z, out, iconsts, "DCL CONST[0..2]\n") && out[0] == 2 && out[1] == 3);
  CHECK(run_vertex_body("SHL OUT[1], CONST[0], CONST[1]\n", a, b, z, out, iconsts, "DCL CONST[0..2]\n") && out[0] == 48 && out[3] == 72);
  CHECK(run_vertex_body("USHR OUT[1], CONST[1], CONST[2]\n", a, b, z, out, iconsts, "DCL CONST[0..2]\n") && out[0] == 3 && out[3] == 3);
  CHECK(run_vertex_body("UMUL_HI OUT[1], CONST[0], CONST[1]\n", a, b, z, out, iconsts, "DCL CONST[0..2]\n") && out[0] == 0);
  const char* idecl = "DCL CONST[0..2]\nIMM[0] UINT32 { 4294967295, 2147483648, 33, 65536 }\n";
  CHECK(run_vertex_body("UMUL_HI OUT[1], IMM[0], IMM[0].wwww\n", a, b, z, out, iconsts, idecl) && out[0] == 0xFFFFu && out[1] == 0x8000u &&
        out[2] == 0 && out[3] == 1);
  CHECK(run_vertex_body("SHL OUT[1], IMM[0].wwww, IMM[0].zzzz\n", a, b, z, out, iconsts, idecl) && out[0] == 0x20000u);
  CHECK(run_vertex_body("ISHR OUT[1], IMM[0].yyyy, IMM[0].zzzz\n", a, b, z, out, iconsts, idecl) && out[0] == 0xC0000000u);
  CHECK(run_vertex_body("NOT OUT[1], IMM[0]\n", a, b, z, out, iconsts, idecl) && out[0] == 0 && out[1] == 0x7FFFFFFFu && out[2] == ~33u);
}

void test_vertex_layout() {
  const std::string text = R"(VERT
DCL IN[0]
DCL IN[1]
DCL IN[3]
DCL OUT[0], GENERIC[0]
DCL OUT[1], PSIZE
DCL OUT[2], POSITION
DCL OUT[3], COLOR[1]
DCL CONST[0..1]
IMM[0] FLT32 { 1.0, 0.5, 2.0, -3.0 }
MOV OUT[2], IN[0]
MUL OUT[0], IN[1], CONST[1]
MOV OUT[1], IMM[0].wwww
ADD OUT[3], IN[3], IMM[0]
END
)";
  gpu::ShaderBinary bin(g_arena);
  CHECK(compile(text, ShaderBackendStage::Vertex, bin) == ShaderError::None);
  const gpu::ShaderMetadata& m = bin.metadata;
  CHECK(m.stage == ShaderBackendStage::Vertex && m.code_bytes == bin.code.size() && m.code_bytes % 8 == 0 && m.code_alignment == 8);
  CHECK(m.attributes_used == 0b1011 && m.input_count == 4 && m.output_count == 4 && m.constant_rows == 2);
  CHECK(m.outputs[0].location == 0 && m.outputs[3].location == 1 && m.outputs[2].location == gpu::ShaderLink::kNoLocation &&
        m.outputs[1].location == gpu::ShaderLink::kNoLocation && m.outputs[3].semantic == gcn::TgsiSemantic::Color && m.outputs[3].semantic_index == 1);
  CHECK(m.inputs[3].location == 3);
  CHECK(m.uniform_count == 12 && bin.uniforms.count() == 12 && bin.uniforms[4].kind == gpu::ShaderUniform::Kind::Constant && bin.uniforms[4].index == 1 &&
        bin.uniforms[4].component == 0 && bin.uniforms[8].kind == gpu::ShaderUniform::Kind::Literal && bin.uniforms[11].bits == fbits(-3.0f));
  CHECK(m.target[usc_target::kVertexOutputs] == 13 && m.target[usc_target::kPointSizeOffset] == 12 && m.target[usc_target::kVaryingSlots] == 2);
  CHECK(m.target[usc_target::kVertexInputs] == 16 && m.target[usc_target::kSharedRegisters] == 12 && m.target[usc_target::kTemporaries] <= kUscTemporaryRegisters);
  CHECK(m.target[usc_target::kCoefficients] == 0 && m.target[usc_target::kPixelOutputs] == 0);

  UscMachine mach;
  for (uint32_t i = 0; i < 16; ++i) mach.vtxin[i] = fbits(static_cast<float>(i + 1));
  const std::vector<uint32_t> consts = {0, 0, 0, 0, fbits(2.0f), fbits(3.0f), fbits(4.0f), fbits(5.0f)};
  load_shared(mach, bin, consts);
  CHECK(run(mach, bin));
  CHECK(mach.endtask && mach.groups == m.target[usc_target::kGroups] && mach.uvsw_groups == 13);
  for (uint32_t i = 0; i < 4; ++i) CHECK(mach.vo[i] == fbits(static_cast<float>(i + 1)));                       // position
  CHECK(bitsf(mach.vo[4]) == 10 && bitsf(mach.vo[5]) == 18 && bitsf(mach.vo[6]) == 28 && bitsf(mach.vo[7]) == 40);   // GENERIC[0]
  CHECK(bitsf(mach.vo[8]) == 14 && bitsf(mach.vo[9]) == 14.5f && bitsf(mach.vo[10]) == 17 && bitsf(mach.vo[11]) == 13);   // COLOR[1]
  CHECK(bitsf(mach.vo[12]) == -3.0f && !mach.vo_written[13]);                                                       // point size

  // A vertex program without outputs ends its task with UVSW EMIT ENDTASK; one that is not standalone has no end.
  gpu::ShaderBinary none(g_arena);
  CHECK(compile("VERT\nDCL IN[0]\nDCL TEMP[0]\nMOV TEMP[0], IN[0]\nEND\n", ShaderBackendStage::Vertex, none) == ShaderError::None);
  UscMachine m2;
  CHECK(run(m2, none) && m2.endtask && m2.uvsw_groups == 0);
  gpu::ShaderOptions piece;
  piece.standalone = false;
  gpu::ShaderBinary part(g_arena);
  CHECK(compile(text, ShaderBackendStage::Vertex, part, piece) == ShaderError::None);
  UscMachine m3;
  load_shared(m3, part, consts);
  UscModel model(m3);
  CHECK(!model.run(part.code.view().data(), static_cast<uint32_t>(part.code.size())) && !m3.endtask && m3.uvsw_groups == 13);
  // Compiling is deterministic and keeps no state.
  gpu::ShaderBinary again(g_arena);
  CHECK(compile(text, ShaderBackendStage::Vertex, again) == ShaderError::None && again.code.size() == bin.code.size() &&
        memcmp(again.code.view().data(), bin.code.view().data(), bin.code.size()) == 0);
}

// Coefficients of a plane A x + B y + C at set k.
void set_plane(UscMachine& m, uint32_t set, float a, float b, float c) {
  m.coeff[4 * set] = fbits(a);
  m.coeff[4 * set + 1] = fbits(b);
  m.coeff[4 * set + 2] = fbits(c);
}

void test_fragment() {
  const std::string text = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL IN[1], GENERIC[3], CONSTANT
DCL OUT[0], COLOR
DCL TEMP[0]
IMM[0] FLT32 { 0.5, 0.25, 2.0, 1.0 }
MUL TEMP[0], IN[0], IMM[0]
ADD OUT[0], TEMP[0], IN[1]
END
)";
  gpu::ShaderBinary bin(g_arena);
  CHECK(compile(text, ShaderBackendStage::Fragment, bin) == ShaderError::None);
  const gpu::ShaderMetadata& md = bin.metadata;
  CHECK(md.stage == ShaderBackendStage::Fragment && md.color_outputs == 1 && md.attributes_used == 0 && md.discards == false);
  CHECK(md.inputs[0].location == 0 && md.inputs[1].location == 1 && md.inputs[1].flat && !md.inputs[0].flat && md.inputs[1].semantic_index == 3);
  CHECK(md.target[usc_target::kCoefficients] == 4 * 9 && md.target[usc_target::kCoefficientW] == 0 && md.target[usc_target::kPixelOutputs] == 4 &&
        md.target[usc_target::kVaryingSlots] == 2 && md.target[usc_target::kPixelOutputFormat] == 0);
  UscMachine m;
  m.x = 3;
  m.y = 5;
  set_plane(m, 0, 0.125f, 0.0625f, 1.0f);   // W = 0.375 + 0.3125 + 1 = 1.6875
  const float w = 0.125f * 3 + 0.0625f * 5 + 1.0f;
  for (uint32_t c = 0; c < 4; ++c) {
    set_plane(m, 1 + c, 1.0f + c, -0.5f, 2.0f);   // slot 0 (perspective)
    set_plane(m, 5 + c, 0.0f, 0.0f, 10.0f * (c + 1));   // slot 1 (flat)
  }
  load_shared(m, bin, {});
  CHECK(run(m, bin));
  CHECK(m.fitr_groups == 2 && m.wdf_groups == 1 && m.ended);
  const float scale[4] = {0.5f, 0.25f, 2.0f, 1.0f};
  for (uint32_t c = 0; c < 4; ++c) {
    const float in0 = ((1.0f + c) * 3 - 0.5f * 5 + 2.0f) / w;
    const float want = in0 * scale[c] + 10.0f * (c + 1);
    CHECK(m.pixout_written[c] && close(bitsf(m.pixout[c]), want, 1e-6f));
  }
  CHECK(!m.pixout_written[4]);

  // COLOR0 to every colour target: two targets, eight pixel outputs.
  const std::string all = "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], COLOR, LINEAR\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0].wzyx\nEND\n";
  gpu::ShaderOptions two;
  two.color_targets = 2;
  gpu::ShaderBinary b2(g_arena);
  CHECK(compile(all, ShaderBackendStage::Fragment, b2, two) == ShaderError::None);
  CHECK(b2.metadata.color_outputs == 3 && b2.metadata.target[usc_target::kPixelOutputs] == 8);
  UscMachine m2;
  set_plane(m2, 0, 0, 0, 1.0f);
  for (uint32_t c = 0; c < 4; ++c) set_plane(m2, 1 + c, 0, 0, 0.1f * (c + 1));
  CHECK(run(m2, b2));
  for (uint32_t t = 0; t < 2; ++t) {
    for (uint32_t c = 0; c < 4; ++c) CHECK(m2.pixout_written[4 * t + c] && close(bitsf(m2.pixout[4 * t + c]), 0.1f * (4 - c), 1e-6f));
  }
  // Three targets do not fit eight pixel output registers at four F32 values each.
  gpu::ShaderOptions three;
  three.color_targets = 3;
  gpu::ShaderBinary b3(g_arena);
  CHECK(compile(all, ShaderBackendStage::Fragment, b3, three) == ShaderError::TooLarge);
  // COLOR[1] with one target bound writes nothing; a program without colour writes ends with NOP.
  gpu::ShaderBinary b4(g_arena);
  CHECK(compile("FRAG\nDCL OUT[0], COLOR[1]\nIMM[0] FLT32 { 1.0, 0.0, 0.0, 1.0 }\nMOV OUT[0], IMM[0]\nEND\n", ShaderBackendStage::Fragment, b4) ==
        ShaderError::None);
  UscMachine m4;
  load_shared(m4, b4, {});
  CHECK(run(m4, b4) && m4.ended && !m4.pixout_written[0] && b4.metadata.color_outputs == 0 && m4.fitr_groups == 0 && m4.wdf_groups == 0);
  CHECK(b4.metadata.target[usc_target::kCoefficientW] == 0xFFFFFFFFu);
}

// A fragment depth output (OUT[POSITION].z): fed back through DEPTHF (UscSemantics section 10) before the colours, ending the program when
// no colour follows; writes_depth, the depth-feedback target word, the output's location; without one, no DEPTHF and the word is 0.
void test_depth_output() {
  const std::string text = R"(FRAG
DCL IN[0], GENERIC[0], LINEAR
DCL OUT[0], COLOR
DCL OUT[1], POSITION
IMM[0] FLT32 { 0.5, 0.25, 0.75, 1.0 }
MOV OUT[0], IN[0]
MUL OUT[1].z, IN[0].xxxx, IMM[0].yyyy
END
)";
  gpu::ShaderBinary bin(g_arena);
  CHECK(compile(text, ShaderBackendStage::Fragment, bin) == ShaderError::None);
  CHECK(bin.metadata.writes_depth && bin.metadata.target[usc_target::kDepthFeedback] == 1 && bin.metadata.color_outputs == 1);
  CHECK(bin.metadata.outputs[1].location == gpu::ShaderLink::kNoLocation && bin.metadata.outputs[0].location == 0);
  for (float x : {0.0f, 1.0f, 3.5f}) {
    UscMachine m;
    m.x = x;
    m.y = 2;
    set_plane(m, 0, 0, 0, 1.0f);
    for (uint32_t c = 0; c < 4; ++c) set_plane(m, 1 + c, 0.125f * (c + 1), 0.0625f, 0.5f);
    load_shared(m, bin, {});
    CHECK(run(m, bin));
    const float in0x = 0.125f * x + 0.0625f * 2 + 0.5f;
    CHECK(m.depthf_groups == 1 && close(bitsf(m.depth), in0x * 0.25f, 1e-6f) && m.ended);
    for (uint32_t c = 0; c < 4; ++c) CHECK(m.pixout_written[c] && close(bitsf(m.pixout[c]), 0.125f * (c + 1) * x + 0.0625f * 2 + 0.5f, 1e-6f));
  }
  // Depth alone: DEPTHF carries the end flag, no NOP follows, no pixel output is written.
  gpu::ShaderBinary only(g_arena);
  CHECK(compile("FRAG\nDCL OUT[0], POSITION\nIMM[0] FLT32 { 0.5, 0.25, 0.75, 1.0 }\nMOV OUT[0], IMM[0]\nEND\n", ShaderBackendStage::Fragment, only) ==
        ShaderError::None);
  CHECK(only.metadata.writes_depth && only.metadata.color_outputs == 0 && only.metadata.target[usc_target::kPixelOutputs] == 0);
  UscMachine m1;
  load_shared(m1, only, {});
  CHECK(run(m1, only) && m1.ended && m1.depthf_groups == 1 && m1.depth == fbits(0.75f) && !m1.pixout_written[0]);
  // A cut program (the end flag lost) and flipped bits in the DEPTHF group are caught or still run, never read out of bounds.
  std::vector<uint8_t> code(only.code.view().data(), only.code.view().data() + only.code.size());
  for (size_t byte = 0; byte < code.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = code;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      UscMachine m;
      load_shared(m, only, {});
      UscModel model(m);
      (void)model.run(flipped.data(), static_cast<uint32_t>(flipped.size()), 100);
    }
  }
  {
    UscMachine m;
    UscModel model(m);
    CHECK(!model.run(code.data(), static_cast<uint32_t>(code.size() / 2)));
  }
  // Not standalone: the depth group has no end flag.
  gpu::ShaderOptions piece;
  piece.standalone = false;
  gpu::ShaderBinary part(g_arena);
  CHECK(compile("FRAG\nDCL OUT[0], POSITION\nIMM[0] FLT32 { 0.5, 0.25, 0.75, 1.0 }\nMOV OUT[0], IMM[0]\nEND\n", ShaderBackendStage::Fragment, part,
                piece) == ShaderError::None);
  UscMachine mp;
  load_shared(mp, part, {});
  UscModel piece_model(mp);
  CHECK(!piece_model.run(part.code.view().data(), static_cast<uint32_t>(part.code.size())) && !mp.ended && mp.depthf_groups == 1 &&
        mp.error == "ran past the end of the code without an end flag");
  CHECK(part.metadata.target[usc_target::kGroups] == only.metadata.target[usc_target::kGroups]);
  // No depth output: no DEPTHF, the word is 0.
  gpu::ShaderBinary none(g_arena);
  CHECK(compile("FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 { 1.0, 0.0, 0.0, 1.0 }\nMOV OUT[0], IMM[0]\nEND\n", ShaderBackendStage::Fragment, none) ==
        ShaderError::None);
  CHECK(!none.metadata.writes_depth && none.metadata.target[usc_target::kDepthFeedback] == 0);
  UscMachine mn;
  load_shared(mn, none, {});
  CHECK(run(mn, none) && mn.depthf_groups == 0);
}

// The fragment position input (IN[POSITION]): x and y from x_p / y_p, z iterated from the set after the varyings, w from the W set 0 (1D,
// without perspective); only the components a swizzle names are iterated; the target words; with a perspective varying, w is the same set.
void test_fragment_position() {
  const std::string xy = "FRAG\nDCL IN[0], POSITION, LINEAR\nDCL OUT[0], COLOR\nIMM[0] FLT32 { 0.5, 0.25, 0.0, 1.0 }\n"
                         "MUL OUT[0].xy, IN[0].xyyy, IMM[0].xyyy\nMOV OUT[0].zw, IMM[0].zzzw\nEND\n";
  gpu::ShaderBinary bin(g_arena);
  CHECK(compile(xy, ShaderBackendStage::Fragment, bin) == ShaderError::None);
  CHECK(bin.metadata.inputs[0].location == gpu::ShaderLink::kNoLocation && bin.metadata.inputs[0].semantic == gcn::TgsiSemantic::Position);
  CHECK(bin.metadata.target[usc_target::kCoefficients] == 0 && bin.metadata.target[usc_target::kCoefficientW] == 0xFFFFFFFFu &&
        bin.metadata.target[usc_target::kCoefficientZ] == 0xFFFFFFFFu && bin.metadata.target[usc_target::kVaryingSlots] == 0);
  for (float x : {0.5f, 3.5f, 1023.5f}) {
    UscMachine m;
    m.x = x;
    m.y = 7.5f;
    load_shared(m, bin, {});
    CHECK(run(m, bin) && m.fitr_groups == 0 && m.wdf_groups == 0);
    CHECK(bitsf(m.pixout[0]) == x * 0.5f && bitsf(m.pixout[1]) == 7.5f * 0.25f && bitsf(m.pixout[2]) == 0.0f && bitsf(m.pixout[3]) == 1.0f);
  }
  // z and w, with a perspective varying and a flat one: z after the two varyings' sets (1 + 4 * 2 = 9), w the varyings' W set 0.
  const std::string all = R"(FRAG
DCL IN[0], GENERIC[0], PERSPECTIVE
DCL IN[1], POSITION, LINEAR
DCL IN[2], GENERIC[1], CONSTANT
DCL OUT[0], COLOR
DCL TEMP[0]
ADD TEMP[0], IN[1], IN[0]
ADD OUT[0], TEMP[0], IN[2]
END
)";
  gpu::ShaderBinary b2(g_arena);
  CHECK(compile(all, ShaderBackendStage::Fragment, b2) == ShaderError::None);
  CHECK(b2.metadata.target[usc_target::kCoefficientZ] == 9 && b2.metadata.target[usc_target::kCoefficientW] == 0 &&
        b2.metadata.target[usc_target::kCoefficients] == 4 * 10 && b2.metadata.inputs[0].location == 0 && b2.metadata.inputs[2].location == 1 &&
        b2.metadata.inputs[1].location == gpu::ShaderLink::kNoLocation);
  {
    UscMachine m;
    m.x = 2.5f;
    m.y = 4.5f;
    set_plane(m, 0, 0.125f, -0.0625f, 1.0f);
    const float w = 0.125f * 2.5f - 0.0625f * 4.5f + 1.0f;
    for (uint32_t c = 0; c < 4; ++c) {
      set_plane(m, 1 + c, 0.5f * c, 0.25f, 1.0f);
      set_plane(m, 5 + c, 0, 0, 100.0f * c);
    }
    set_plane(m, 9, 0.001f, 0.002f, 0.25f);
    load_shared(m, b2, {});
    CHECK(run(m, b2) && m.fitr_groups == 4 && m.wdf_groups == 1);
    const float pos[4] = {2.5f, 4.5f, 0.001f * 2.5f + 0.002f * 4.5f + 0.25f, w};
    for (uint32_t c = 0; c < 4; ++c) {
      const float varying = (0.5f * c * 2.5f + 0.25f * 4.5f + 1.0f) / w;
      CHECK(close(bitsf(m.pixout[c]), pos[c] + varying + 100.0f * c, 1e-6f));
    }
  }
  // w alone: set 0 only, no perspective varying needed; z alone: set 0 is not read, z goes to set 1 (no varyings).
  gpu::ShaderBinary bw(g_arena), bz(g_arena);
  CHECK(compile("FRAG\nDCL IN[0], POSITION, LINEAR\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0].wwww\nEND\n", ShaderBackendStage::Fragment, bw) == ShaderError::None);
  CHECK(bw.metadata.target[usc_target::kCoefficientW] == 0 && bw.metadata.target[usc_target::kCoefficients] == 4 &&
        bw.metadata.target[usc_target::kCoefficientZ] == 0xFFFFFFFFu);
  CHECK(compile("FRAG\nDCL IN[0], POSITION, LINEAR\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0].zzzz\nEND\n", ShaderBackendStage::Fragment, bz) == ShaderError::None);
  CHECK(bz.metadata.target[usc_target::kCoefficientW] == 0xFFFFFFFFu && bz.metadata.target[usc_target::kCoefficients] == 8 &&
        bz.metadata.target[usc_target::kCoefficientZ] == 1);
  {
    UscMachine m;
    set_plane(m, 0, 0, 0, 0.5f);
    m.x = 1.5f;
    load_shared(m, bw, {});
    CHECK(run(m, bw) && m.fitr_groups == 1 && bitsf(m.pixout[0]) == 0.5f && bitsf(m.pixout[3]) == 0.5f);
    UscMachine mz;
    set_plane(mz, 1, 0.25f, 0, 0.125f);
    mz.x = 2.0f;
    load_shared(mz, bz, {});
    CHECK(run(mz, bz) && mz.fitr_groups == 1 && bitsf(mz.pixout[2]) == 0.625f);
  }
  // Flipped bits and a cut program are caught or still run, never read out of bounds.
  std::vector<uint8_t> code(b2.code.view().data(), b2.code.view().data() + b2.code.size());
  for (size_t byte = 0; byte < code.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = code;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      UscMachine m;
      load_shared(m, b2, {});
      UscModel model(m);
      (void)model.run(flipped.data(), static_cast<uint32_t>(flipped.size()), 100);
    }
  }
  UscMachine mc;
  UscModel cut(mc);
  CHECK(!cut.run(code.data(), static_cast<uint32_t>(code.size() / 2)));
}

void test_refusals() {
  gpu::ShaderBinary bin(g_arena);
  struct Refused { const char* text; ShaderBackendStage stage; ShaderError error; };
  const Refused cases[] = {
      {"FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[1]\nEND\n",
       ShaderBackendStage::Fragment, ShaderError::Parse},
      {"FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE_ARRAY, FLOAT\nTXB OUT[0], IN[0], SAMP[0], CUBE_ARRAY\nEND\n",
       ShaderBackendStage::Fragment, ShaderError::Unsupported},
      {"FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nKILL_IF IN[0]\nEND\n", ShaderBackendStage::Fragment, ShaderError::Unsupported},
      {"FRAG\nDCL OUT[0], COLOR\nKILL\nEND\n", ShaderBackendStage::Fragment, ShaderError::Unsupported},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nELSE\nMOV OUT[0], IN[0]\nEND\n", ShaderBackendStage::Vertex, ShaderError::Parse},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nENDIF\nEND\n", ShaderBackendStage::Vertex, ShaderError::Parse},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nIF IN[0].xxxx\nMOV OUT[0], IN[0]\nEND\n", ShaderBackendStage::Vertex, ShaderError::Parse},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nUIF IN[0].xxxx\nMOV OUT[0], IN[0]\n", ShaderBackendStage::Vertex, ShaderError::Parse},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nIF IN[0].xxxx\nELSE\nELSE\nENDIF\nMOV OUT[0], IN[0]\nEND\n", ShaderBackendStage::Vertex, ShaderError::Parse},
      {"FRAG\nDCL IN[0], FACE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", ShaderBackendStage::Fragment, ShaderError::Unsupported},
      {"FRAG\nDCL IN[0], POSITION\nDCL IN[1], POSITION\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", ShaderBackendStage::Fragment, ShaderError::Parse},
      {"FRAG\nDCL OUT[0], GENERIC[0]\nDCL OUT[1], COLOR\nEND\n", ShaderBackendStage::Fragment, ShaderError::Unsupported},
      {"FRAG\nDCL OUT[0], POSITION\nDCL OUT[1], POSITION\nEND\n", ShaderBackendStage::Fragment, ShaderError::Parse},
      {"VERT\nDCL TEMP[0..63]\nDCL OUT[0], POSITION\nEND\n", ShaderBackendStage::Vertex, ShaderError::TooLarge},
      {"VERT\nDCL OUT[0], POSITION\nBOGUS OUT[0]\nEND\n", ShaderBackendStage::Vertex, ShaderError::Parse},
      {"VERT\nDCL OUT[0], POSITION\nEND\n", ShaderBackendStage::Compute, ShaderError::BadArgument},
      {"VERT\nDCL OUT[0], POSITION\nEND\n", ShaderBackendStage::Fragment, ShaderError::BadArgument},
      {"", ShaderBackendStage::Vertex, ShaderError::BadArgument},
  };
  for (const Refused& r : cases) {
    const ShaderError e = compile(r.text, r.stage, bin);
    if (e != r.error) printf("  '%s': %s (%s)\n", r.text, gpu::shader_error_name(e), bin.message);
    CHECK(e == r.error);
    CHECK(bin.message != nullptr && bin.message[0] != 0);
  }
  // The TGSI line of an opcode that is not translated.
  CHECK(compile("FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 { 1.0, 0.0, 0.0, 1.0 }\nMOV OUT[0], IMM[0]\nKILL\nEND\n", ShaderBackendStage::Fragment, bin) ==
            ShaderError::Unsupported && bin.line == 5);
  // The line of a misplaced ELSE.
  CHECK(compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nELSE\nEND\n", ShaderBackendStage::Vertex, bin) == ShaderError::Parse &&
        bin.line == 5);
  // Nesting deeper than the backend tracks (64 levels) is refused; 64 levels compile.
  for (uint32_t levels : {64u, 65u}) {
    std::string deep = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\n";
    for (uint32_t i = 0; i < levels; ++i) deep += "IF IN[0].xxxx\n";
    for (uint32_t i = 0; i < levels; ++i) deep += "ENDIF\n";
    deep += "END\n";
    CHECK(compile(deep, ShaderBackendStage::Vertex, bin) == (levels == 64 ? ShaderError::None : ShaderError::TooLarge));
  }
  // The code-size limit.
  gpu::ShaderOptions small;
  small.max_code_bytes = 16;
  CHECK(compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n", ShaderBackendStage::Vertex, bin, small) == ShaderError::TooLarge);
  // The stages the backend has.
  PvrRogueShaderBackend backend(g_arena);
  CHECK(backend.supports(ShaderBackendStage::Vertex) && backend.supports(ShaderBackendStage::Fragment) && !backend.supports(ShaderBackendStage::Compute) &&
        !backend.supports(ShaderBackendStage::Geometry) && strcmp(backend.name(), "PowerVR Rogue USC") == 0);
}

// IF / UIF / ELSE / ENDIF (UscSemantics section 9): run on the model with the execute flag and the mask count, against the branches taken on
// the host, for single blocks, ELSE, nesting three deep, blocks not entered, and the condition values at the edges (-0.0, NaN, the integer
// 0x80000000 under an integer negate); the CND groups and the skipped groups counted; a fragment program choosing its colour per pixel.
void test_flow_control() {
  const uint32_t one = fbits(1.0f), zero = 0, nzero = 0x80000000u, nan = 0x7FC00000u;
  const uint32_t b[4] = {fbits(10.0f), fbits(11.0f), fbits(12.0f), fbits(13.0f)}, c[4] = {fbits(20.0f), fbits(21.0f), fbits(22.0f), fbits(23.0f)};
  // IF / ELSE / ENDIF on a float: entered when x != 0.0.
  const char* if_else = "IF IN[0].xxxx\nMOV OUT[1], IN[1]\nELSE\nMOV OUT[1], IN[2]\nENDIF\n";
  for (uint32_t x : {one, zero, nzero, nan, fbits(-3.5f)}) {
    const uint32_t a[4] = {x, 0, 0, 0};
    uint32_t out[4] = {};
    const bool taken = !(bitsf(x) == 0.0f);   // NaN enters, -0.0 does not
    CHECK(run_vertex_body(if_else, a, b, c, out));
    for (uint32_t i = 0; i < 4; ++i) CHECK(out[i] == (taken ? b[i] : c[i]));
  }
  // IF without ELSE: the value before the block stays when it is not entered.
  for (uint32_t x : {one, zero}) {
    const uint32_t a[4] = {x, 0, 0, 0};
    uint32_t out[4] = {};
    CHECK(run_vertex_body("MOV OUT[1], IN[2]\nIF IN[0].xxxx\nADD OUT[1], IN[1], IN[1]\nENDIF\n", a, b, c, out));
    for (uint32_t i = 0; i < 4; ++i) CHECK(out[i] == (x == one ? fbits(2 * bitsf(b[i])) : c[i]));
  }
  // UIF on the 32 bits, with an integer negate (0x80000000 stays non-zero; a float sign flip would make it zero) and swizzles.
  for (uint32_t x : {0u, 1u, 0x80000000u, 0xFFFFFFFFu}) {
    const uint32_t a[4] = {7, x, 0, 0};
    uint32_t out[4] = {};
    CHECK(run_vertex_body("UIF -IN[0].yyyy\nMOV OUT[1], IN[1]\nELSE\nMOV OUT[1], IN[2]\nENDIF\n", a, b, c, out));
    CHECK(out[0] == (x != 0 ? b[0] : c[0]));
  }
  // Nesting: IF x { IF y { b } ELSE { c } ADD } ELSE { IF z { 2b } MOV 3 } with every x, y, z.
  const std::string nested =
      "MOV TEMP[0], IN[0].wwww\n"
      "IF IN[0].xxxx\n"
      "  IF IN[0].yyyy\n    MOV TEMP[0], IN[1]\n  ELSE\n    MOV TEMP[0], IN[2]\n  ENDIF\n"
      "  ADD TEMP[0], TEMP[0], IN[0].xxxx\n"
      "ELSE\n"
      "  IF IN[0].zzzz\n    ADD TEMP[0], IN[1], IN[1]\n  ENDIF\n"
      "  ADD TEMP[0].x, TEMP[0], IN[0].wwww\n"
      "ENDIF\n"
      "MOV OUT[1], TEMP[0]\n";
  for (uint32_t bits = 0; bits < 8; ++bits) {
    const float x = (bits & 1) ? 1.0f : 0.0f, y = (bits & 2) ? 1.0f : 0.0f, z = (bits & 4) ? 1.0f : 0.0f, w = 100.0f;
    const uint32_t a[4] = {fbits(x), fbits(y), fbits(z), fbits(w)};
    float want[4];
    for (uint32_t i = 0; i < 4; ++i) {
      float t = w;
      if (x != 0) {
        t = y != 0 ? bitsf(b[i]) : bitsf(c[i]);
        t = t + x;
      } else {
        if (z != 0) t = bitsf(b[i]) + bitsf(b[i]);
        if (i == 0) t = t + w;
      }
      want[i] = t;
    }
    uint32_t out[4] = {};
    CHECK(run_vertex_body(nested, a, b, c, out));
    for (uint32_t i = 0; i < 4; ++i) {
      if (out[i] != fbits(want[i])) printf("  nested x=%g y=%g z=%g component %u: %g, want %g\n", x, y, z, i, bitsf(out[i]), want[i]);
      CHECK(out[i] == fbits(want[i]));
    }
  }
  // The groups: one CND per IF, ELSE and ENDIF (ignorepe), the skipped groups change nothing, and the mask register is counted in the
  // temporaries.
  gpu::ShaderBinary bin(g_arena), plain(g_arena);
  CHECK(compile(std::string(kVertexHeader) + "MOV OUT[0], IN[0]\n" + if_else + "END\n", ShaderBackendStage::Vertex, bin) == ShaderError::None);
  CHECK(compile(std::string(kVertexHeader) + "MOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n", ShaderBackendStage::Vertex, plain) == ShaderError::None);
  CHECK(bin.metadata.target[usc_target::kTemporaries] == plain.metadata.target[usc_target::kTemporaries] + 1);
  {
    UscMachine m;
    m.vtxin[0] = 0;
    for (uint32_t i = 0; i < 4; ++i) { m.vtxin[4 + i] = b[i]; m.vtxin[8 + i] = c[i]; }
    CHECK(run(m, bin));
    CHECK(m.cnd_groups == 3 && m.skipped_groups == 4 && m.pe);
  }
  // A fragment program: the colour chosen per pixel by a varying.
  const std::string frag =
      "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nIMM[0] FLT32 { 1.0, 0.0, 0.5, 1.0 }\nIMM[1] FLT32 { 0.0, 1.0, 0.25, 1.0 }\n"
      "DCL TEMP[0]\nSLT TEMP[0].x, IN[0].xxxx, IMM[0].zzzz\nIF TEMP[0].xxxx\nMOV OUT[0], IMM[0]\nELSE\nMOV OUT[0], IMM[1]\nENDIF\nEND\n";
  gpu::ShaderBinary fb(g_arena);
  CHECK(compile(frag, ShaderBackendStage::Fragment, fb) == ShaderError::None);
  for (float px : {0.25f, 0.75f}) {
    UscMachine m;
    m.x = px;
    m.y = 0;
    set_plane(m, 0, 0, 0, 1);                          // W = 1
    for (uint32_t k = 0; k < 4; ++k) set_plane(m, 1 + k, 1, 0, 0);   // IN[0] = x
    load_shared(m, fb, {});
    CHECK(run(m, fb));
    const bool left = px < 0.5f;
    CHECK(m.pixout_written[0] && m.pixout[0] == fbits(left ? 1.0f : 0.0f) && m.pixout[1] == fbits(left ? 0.0f : 1.0f) &&
          m.pixout[2] == fbits(left ? 0.5f : 0.25f));
  }
}

// An allocation failure at every point: the backend reports OutOfMemory and never crashes or leaks (the parsed program is given, so
// every allocation is the backend's).
void test_allocation_failures() {
  const std::string text = std::string(kVertexHeader) + "DCL CONST[0..1]\nIMM[0] FLT32 { 0.25, -8.0, 100.0, 1.5 }\nMOV OUT[0], IN[0]\n" +
                           "SIN TEMP[0], IN[0].xxxx\nROUND TEMP[1], IN[1]\nMAD OUT[1], TEMP[0], CONST[1], TEMP[1]\nEND\n";
  gcn::TgsiShader parsed(g_arena);
  const char* error = nullptr;
  uint32_t line = 0;
  CHECK(gcn::parse_tgsi(g_arena, StringView(text.c_str(), text.size()), &parsed, &error, &line));
  PvrRogueShaderBackend backend(g_arena);
  gpu::ShaderSource source;
  source.stage = ShaderBackendStage::Vertex;
  source.parsed = &parsed;
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 200; ++n) {
    gpu::ShaderBinary bin(g_arena);
    g_arena.fail_after(n);
    const ShaderError e = backend.compile(source, gpu::ShaderOptions{}, bin);
    g_arena.clear_failures();
    if (e != ShaderError::None && e != ShaderError::OutOfMemory) printf("  allocation failure %u: %s (%s)\n", n, gpu::shader_error_name(e), bin.message);
    CHECK(e == ShaderError::None || e == ShaderError::OutOfMemory);
    if (e == ShaderError::None) break;
    ++failures;
  }
  CHECK(failures > 2);
  gpu::ShaderBinary ok(g_arena);
  CHECK(backend.compile(source, gpu::ShaderOptions{}, ok) == ShaderError::None);
}


// The model is strict: a wrong length nibble, a cut program or flipped bits are reported (or still run), never read out of bounds.
void test_model_strictness() {
  // A main-ALU program, and one with bitwise groups (pass, logical, second shift) and the 64-bit multiply-add.
  for (const char* body : {"MAD OUT[1], IN[0], IN[1], IN[2]\n", "IF IN[0].xxxx\nMOV OUT[1], IN[1]\nELSE\nMOV OUT[1], IN[2]\nENDIF\n", "SHL TEMP[0], IN[0], IN[1]\nXOR TEMP[0].x, TEMP[0], IN[2]\nUMUL_HI TEMP[0].y, IN[0], IN[1]\nMOV OUT[1], TEMP[0]\n"}) {
  gpu::ShaderBinary bin(g_arena);
  const ShaderError e = compile(std::string(kVertexHeader) + "MOV OUT[0], IN[0]\n" + body + "END\n", ShaderBackendStage::Vertex, bin);
  if (e != ShaderError::None) printf("  '%s': %s (%s)\n", body, gpu::shader_error_name(e), bin.message);
  CHECK(e == ShaderError::None);
  if (e != ShaderError::None) continue;
  std::vector<uint8_t> code(bin.code.view().data(), bin.code.view().data() + bin.code.size());
  {
    std::vector<uint8_t> bad = code;
    bad[0] = static_cast<uint8_t>((bad[0] & 0xF0) | ((bad[0] + 1) & 0x0F));
    UscMachine m;
    UscModel model(m);
    CHECK(!model.run(bad.data(), static_cast<uint32_t>(bad.size())) && !m.error.empty());
  }
  {
    UscMachine m;
    UscModel model(m);
    CHECK(!model.run(code.data(), static_cast<uint32_t>(code.size() - 8)));
  }
  uint32_t rejected = 0;
  for (size_t byte = 0; byte < code.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = code;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      UscMachine m;
      UscModel model(m);
      if (!model.run(flipped.data(), static_cast<uint32_t>(flipped.size()), 1000)) ++rejected;
    }
  }
  CHECK(rejected > code.size());   // most flips are caught; none crashes (ASan)
  }
}

}  // namespace

// ---- texture sampling ------------------------------------------------------------------------------------------------------------------------

// A texture in the TPU model's layout (FakePvrRogueUsc.hpp: linear, level after level) and the state words that describe it.
struct TexDesc {
  uint32_t textype = 1, format = 12, width = 1, height = 1, depth = 1, levels = 1;
  uint32_t swiz[4] = {0, 1, 2, 3};
  uint32_t mag = 0, min = 0;   // FILTER: POINT 0, LINEAR 1
  bool mipfilter = false;
  uint32_t addr[3] = {2, 2, 2};   // CLAMP_TO_EDGE
  uint32_t minlod = 0, maxlod = 959, dadjust = 4095;
};

void state_words(const TexDesc& t, uint64_t address, uint32_t words[8]) {
  const uint64_t w0 = uint64_t{t.textype} | uint64_t{t.swiz[3]} << 5 | uint64_t{t.swiz[2]} << 8 | uint64_t{t.swiz[1]} << 11 | uint64_t{t.swiz[0]} << 14 |
                      uint64_t{t.format} << 27 | uint64_t{t.width - 1} << 34 | uint64_t{t.height - 1} << 48;
  const uint64_t w1 = uint64_t{t.levels > 1 ? t.levels : 0u} | uint64_t{t.depth - 1} << 4 | uint64_t{t.levels > 1 ? 1u : 0u} << 15 | (address >> 2) << 16;
  const uint64_t s0 = uint64_t{t.dadjust} | uint64_t{t.minlod} << 13 | uint64_t{t.maxlod} << 23 | uint64_t{t.mag} << 36 | uint64_t{t.min} << 38 |
                      uint64_t{t.mipfilter ? 1u : 0u} << 40 | uint64_t{t.addr[0]} << 41 | uint64_t{t.addr[1]} << 44 | uint64_t{t.addr[2]} << 56;
  const uint64_t v[4] = {w0, w1, s0, 0};
  for (uint32_t k = 0; k < 4; ++k) {
    words[2 * k] = static_cast<uint32_t>(v[k]);
    words[2 * k + 1] = static_cast<uint32_t>(v[k] >> 32);
  }
}

constexpr uint64_t kTexBase = 0x10000;

struct TexWorld {
  std::vector<uint8_t> memory;
  std::vector<std::vector<uint32_t>> states;   // per SAMP index: eight words (empty: none)
  uint64_t add(const TexDesc& t, const std::vector<uint8_t>& bytes, uint32_t sampler) {
    while (memory.size() % 64) memory.push_back(0);
    const uint64_t address = kTexBase + memory.size();
    memory.insert(memory.end(), bytes.begin(), bytes.end());
    if (states.size() <= sampler) states.resize(sampler + 1);
    states[sampler].assign(8, 0);
    state_words(t, address, states[sampler].data());
    return address;
  }
  void attach(UscMachine& m) const {
    m.memory = memory.data();
    m.memory_base = kTexBase;
    m.memory_size = memory.size();
  }
};

// Shared registers from the uniforms: constants from `consts`, texture words from the world's states.
void load_shared_tex(UscMachine& m, const gpu::ShaderBinary& bin, const TexWorld& w, const std::vector<uint32_t>& consts = {}) {
  uint32_t k = 0;
  for (const gpu::ShaderUniform& u : bin.uniforms) {
    uint32_t v = u.bits;
    if (u.kind == gpu::ShaderUniform::Kind::Constant) {
      const size_t i = static_cast<size_t>(u.index) * 4 + u.component;
      v = i < consts.size() ? consts[i] : 0;
    } else if (u.kind == gpu::ShaderUniform::Kind::Target) {
      const uint32_t smp = usc_uniform::texture_word_sampler(u.bits), word = usc_uniform::texture_word_index(u.bits);
      v = smp < w.states.size() && !w.states[smp].empty() ? w.states[smp][word] : 0;
    }
    m.shared[k++] = v;
  }
  w.attach(m);
}

void put_f32(std::vector<uint8_t>& b, float f) {
  const uint32_t u = fbits(f);
  for (uint32_t k = 0; k < 4; ++k) b.push_back(static_cast<uint8_t>(u >> (8 * k)));
}

// Level l of the 4x4 U8888 texture: texel (x, y) = (60x + 5l, 60y, 100l, 255).
std::vector<uint8_t> mip_texture() {
  std::vector<uint8_t> b;
  for (uint32_t l = 0; l < 3; ++l) {
    const uint32_t n = 4 >> l;
    for (uint32_t y = 0; y < n; ++y) {
      for (uint32_t x = 0; x < n; ++x) {
        b.push_back(static_cast<uint8_t>(60 * x + 5 * l));
        b.push_back(static_cast<uint8_t>(60 * y));
        b.push_back(static_cast<uint8_t>(100 * l));
        b.push_back(255);
      }
    }
  }
  return b;
}
bool mip_texel(const float got[4], uint32_t x, uint32_t y, uint32_t l) {
  const float want[4] = {(60.0f * x + 5.0f * l) / 255.0f, 60.0f * y / 255.0f, 100.0f * l / 255.0f, 1.0f};
  bool ok = true;
  for (uint32_t c = 0; c < 4; ++c) ok = ok && close(got[c], want[c], 1e-6f);
  if (!ok) printf("  texel (%u, %u) level %u: got %g %g %g %g\n", x, y, l, got[0], got[1], got[2], got[3]);
  return ok;
}

// A vertex program sampling: declarations `decl`, `body` writing OUT[1] from IN[0] (and IN[1]); OUT[1] back as floats.
bool run_vertex_tex(const std::string& decl, const std::string& body, const float in0[4], const TexWorld& world, float out[4], UscMachine* keep = nullptr,
                    const float in1[4] = nullptr) {
  const std::string text = std::string(kVertexHeader) + decl + "MOV OUT[0], IN[0]\n" + body + "END\n";
  gpu::ShaderBinary bin(g_arena);
  const ShaderError e = compile(text, ShaderBackendStage::Vertex, bin);
  if (e != ShaderError::None) {
    printf("  compile of '%s' failed: %s (%s)\n", body.c_str(), gpu::shader_error_name(e), bin.message);
    return false;
  }
  UscMachine local;
  UscMachine& m = keep ? *keep : local;
  for (uint32_t i = 0; i < 4; ++i) {
    m.vtxin[i] = fbits(in0[i]);
    m.vtxin[4 + i] = fbits(in1 ? in1[i] : 0.0f);
    m.vtxin[8 + i] = 0;
  }
  load_shared_tex(m, bin, world);
  if (!run(m, bin)) {
    printf("  while running '%s'\n", body.c_str());
    return false;
  }
  for (uint32_t i = 0; i < 4; ++i) out[i] = bitsf(m.vo[4 + i]);
  return m.endtask && m.vo_written[4] && m.vo_written[7];
}

const char* kSamp2D = "DCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n";

void test_texture_2d() {
  TexWorld w;
  TexDesc t;
  t.width = t.height = 4;
  t.levels = 3;
  w.add(t, mip_texture(), 0);
  // TEX in a vertex program: the LOD is replaced by 0 (no derivatives): level 0, texel centres.
  for (uint32_t y = 0; y < 4; ++y) {
    for (uint32_t x = 0; x < 4; ++x) {
      const float in0[4] = {(x + 0.5f) / 4, (y + 0.5f) / 4, 0, 1};
      float out[4];
      UscMachine m;
      CHECK(run_vertex_tex(kSamp2D, "TEX OUT[1], IN[0], SAMP[0], 2D\n", in0, w, out, &m));
      CHECK(mip_texel(out, x, y, 0));
      CHECK(m.smp_groups == 1 && m.smp_dmn == 2 && m.smp_lodm == static_cast<uint32_t>(usc_isa::Lodm::kReplace) && m.smp_pplod && !m.smp_array &&
            m.wdf_groups == 1);
    }
  }
  // TXL: the level from .w, nearest level (0.4 -> 0, 0.6 -> 1, 1 -> 1, 2 -> 2), clamped to the last level and to minlod.
  struct Lod { float lod; uint32_t level; };
  for (const Lod& l : {Lod{0.0f, 0}, Lod{0.4f, 0}, Lod{0.6f, 1}, Lod{1.0f, 1}, Lod{2.0f, 2}, Lod{7.0f, 2}, Lod{-3.0f, 0}}) {
    const float in0[4] = {0.8f, 0.3f, 0, l.lod};
    float out[4];
    CHECK(run_vertex_tex(kSamp2D, "TXL OUT[1], IN[0], SAMP[0], 2D\n", in0, w, out));
    const uint32_t n = 4 >> l.level;
    CHECK(mip_texel(out, static_cast<uint32_t>(0.8f * n), static_cast<uint32_t>(0.3f * n), l.level));
  }
  // The LOD from a swizzled, negated register: -(-1.0) = level 1.
  {
    const float in0[4] = {0.1f, 0.9f, 0, 0}, in1[4] = {-1.0f, 0, 0, 0};
    float out[4];
    CHECK(run_vertex_tex(kSamp2D + std::string("DCL TEMP[2]\n"), "MOV TEMP[2], IN[0]\nMOV TEMP[2].w, -IN[1].xxxx\nTXL OUT[1], TEMP[2], SAMP[0], 2D\n", in0, w,
                         out, nullptr, in1));
    CHECK(mip_texel(out, 0, 1, 1));
  }
  // The sampler's own bias (dadjust 1.0 = 4095 + 256) and maxlod (1.0 = 64 in 4.6) apply after the shader's LOD.
  {
    TexWorld w2;
    TexDesc t2 = t;
    t2.dadjust = 4095 + 256;
    t2.maxlod = 64;
    w2.add(t2, mip_texture(), 0);
    const float in0[4] = {0.6f, 0.6f, 0, 0};
    float out[4];
    CHECK(run_vertex_tex(kSamp2D, "TEX OUT[1], IN[0], SAMP[0], 2D\n", in0, w2, out));
    CHECK(mip_texel(out, 1, 1, 1));
    const float in2[4] = {0.6f, 0.6f, 0, 2.0f};
    CHECK(run_vertex_tex(kSamp2D, "TXL OUT[1], IN[0], SAMP[0], 2D\n", in2, w2, out));
    CHECK(mip_texel(out, 1, 1, 1));   // 3.0 clamped to maxlod 1
  }
  // Bilinear: halfway between texels 1 and 2 in x on row 0 (level 0).
  {
    TexWorld w2;
    TexDesc t2 = t;
    t2.mag = t2.min = 1;
    w2.add(t2, mip_texture(), 0);
    const float in0[4] = {0.5f, 0.125f, 0, 1};
    float out[4];
    CHECK(run_vertex_tex(kSamp2D, "TEX OUT[1], IN[0], SAMP[0], 2D\n", in0, w2, out));
    CHECK(close(out[0], 90.0f / 255.0f, 1e-6f) && close(out[1], 0, 1e-6f) && close(out[3], 1, 1e-6f));
  }
  // The image's swizzle (B, G, R, 0), and the address modes past the edge: CLAMP_TO_EDGE, REPEAT, FLIP.
  {
    TexWorld w2;
    TexDesc t2 = t;
    t2.swiz[0] = 2;
    t2.swiz[1] = 1;
    t2.swiz[2] = 0;
    t2.swiz[3] = 5;
    w2.add(t2, mip_texture(), 0);
    const float in0[4] = {0.375f, 0.625f, 0, 1};
    float out[4];
    CHECK(run_vertex_tex(kSamp2D, "TEX OUT[1], IN[0], SAMP[0], 2D\n", in0, w2, out));
    CHECK(close(out[0], 0, 1e-6f) && close(out[1], 120.0f / 255, 1e-6f) && close(out[2], 60.0f / 255, 1e-6f) && out[3] == 0.0f);
  }
  struct Wrap { uint32_t mode; uint32_t x; };
  for (const Wrap& wr : {Wrap{2, 3}, Wrap{0, 0}, Wrap{1, 3}}) {   // u = 1.125: clamp to texel 3, repeat to 0, flip to 3
    TexWorld w2;
    TexDesc t2 = t;
    t2.addr[0] = wr.mode;
    w2.add(t2, mip_texture(), 0);
    const float in0[4] = {1.125f, 0.125f, 0, 1};
    float out[4];
    CHECK(run_vertex_tex(kSamp2D, "TEX OUT[1], IN[0], SAMP[0], 2D\n", in0, w2, out));
    CHECK(mip_texel(out, wr.x, 0, 0));
  }
  // The write mask, _SAT on F32 texels, and a destination that is also the coordinate register.
  {
    TexWorld w2;
    TexDesc t2;
    t2.format = 61;
    t2.width = 2;
    std::vector<uint8_t> b;
    for (float f : {2.5f, -1.0f, 0.25f, 7.0f, 0.5f, 0.5f, 0.5f, 0.5f}) put_f32(b, f);
    w2.add(t2, b, 0);
    const float in0[4] = {0.25f, 0.5f, 0, 1};
    float out[4];
    CHECK(run_vertex_tex(kSamp2D + std::string("DCL TEMP[2]\n"),
                         "MOV TEMP[2], IN[1]\nMOV TEMP[1], IN[0]\nTEX_SAT TEMP[2].xyw, TEMP[1], SAMP[0], 2D\nTEX TEMP[1], TEMP[1], SAMP[0], 2D\n"
                         "ADD TEMP[2].z, TEMP[1].wwww, TEMP[1].zzzz\nMOV OUT[1], TEMP[2]\n",
                         in0, w2, out, nullptr, in0));
    CHECK(out[0] == 1.0f && out[1] == 0.0f && close(out[2], 7.25f, 1e-6f) && out[3] == 1.0f);
  }
}

void test_texture_targets() {
  // 1D F32F32F32F32, eight texels of value i.
  {
    TexWorld w;
    TexDesc t;
    t.textype = 0;
    t.format = 61;
    t.width = 8;
    std::vector<uint8_t> b;
    for (uint32_t i = 0; i < 8; ++i) for (uint32_t c = 0; c < 4; ++c) put_f32(b, static_cast<float>(i) + 0.25f * c);
    w.add(t, b, 0);
    for (uint32_t i = 0; i < 8; ++i) {
      const float in0[4] = {(i + 0.5f) / 8, 99.0f, 99.0f, 1};
      float out[4];
      UscMachine m;
      CHECK(run_vertex_tex("DCL SAMP[0]\nDCL SVIEW[0], 1D, FLOAT\n", "TEX OUT[1], IN[0], SAMP[0], 1D\n", in0, w, out, &m));
      CHECK(out[0] == static_cast<float>(i) && out[3] == static_cast<float>(i) + 0.75f && m.smp_dmn == 1);
    }
  }
  // 3D F32 2x2x2: voxel (x, y, z) = x + 2y + 4z; and a 2D array of three 2x2 layers (layer = round(z), clamped).
  {
    TexWorld w;
    TexDesc t;
    t.textype = 2;
    t.format = 18;
    t.width = t.height = t.depth = 2;
    std::vector<uint8_t> b;
    for (uint32_t i = 0; i < 8; ++i) put_f32(b, static_cast<float>(i));
    w.add(t, b, 0);
    for (uint32_t i = 0; i < 8; ++i) {
      const float in0[4] = {(i & 1) ? 0.75f : 0.25f, (i & 2) ? 0.75f : 0.25f, (i & 4) ? 0.75f : 0.25f, 1};
      float out[4];
      UscMachine m;
      CHECK(run_vertex_tex("DCL SAMP[0]\nDCL SVIEW[0], 3D, FLOAT\n", "TEX OUT[1], IN[0], SAMP[0], 3D\n", in0, w, out, &m));
      CHECK(out[0] == static_cast<float>(i) && out[1] == 0.0f && out[3] == 1.0f && m.smp_dmn == 3);
    }
  }
  {
    TexWorld w;
    TexDesc t;
    t.format = 18;
    t.width = t.height = 2;
    t.depth = 3;
    std::vector<uint8_t> b;
    for (uint32_t l = 0; l < 3; ++l) for (uint32_t i = 0; i < 4; ++i) put_f32(b, static_cast<float>(10 * l + i));
    w.add(t, b, 0);
    struct Case { float layer; uint32_t want; };
    for (const Case& c : {Case{0.0f, 0}, Case{1.2f, 1}, Case{1.6f, 2}, Case{2.6f, 2}, Case{-4.0f, 0}}) {
      const float in0[4] = {0.75f, 0.25f, c.layer, 1};
      float out[4];
      UscMachine m;
      CHECK(run_vertex_tex("DCL SAMP[0]\nDCL SVIEW[0], 2D_ARRAY, FLOAT\n", "TEX OUT[1], IN[0], SAMP[0], 2D_ARRAY\n", in0, w, out, &m));
      CHECK(out[0] == static_cast<float>(10 * c.want + 1) && m.smp_array && m.smp_dmn == 2);
    }
    // TXL on an array: the LOD from .w, the layer from .z.
    const float in0[4] = {0.25f, 0.75f, 2.0f, 0.0f};
    float out[4];
    CHECK(run_vertex_tex("DCL SAMP[0]\nDCL SVIEW[0], 2D_ARRAY, FLOAT\n", "TXL OUT[1], IN[0], SAMP[0], 2D_ARRAY\n", in0, w, out));
    CHECK(out[0] == 22.0f);
  }
  // 1D array: layer from .y.
  {
    TexWorld w;
    TexDesc t;
    t.textype = 0;
    t.format = 18;
    t.width = 2;
    t.depth = 2;
    std::vector<uint8_t> b;
    for (float f : {1.0f, 2.0f, 3.0f, 4.0f}) put_f32(b, f);
    w.add(t, b, 0);
    const float in0[4] = {0.75f, 1.0f, 0, 1};
    float out[4];
    CHECK(run_vertex_tex("DCL SAMP[0]\nDCL SVIEW[0], 1D_ARRAY, FLOAT\n", "TEX OUT[1], IN[0], SAMP[0], 1D_ARRAY\n", in0, w, out));
    CHECK(out[0] == 4.0f);
  }
  // Cube map 1x1 per face, face k holding k; and a cube array of two such cubes (layer from .w).
  {
    TexWorld w;
    TexDesc t;
    t.textype = 3;
    t.format = 18;
    std::vector<uint8_t> b;
    for (uint32_t f = 0; f < 12; ++f) put_f32(b, static_cast<float>(f));
    TexDesc one = t;
    w.add(one, b, 0);
    TexDesc two = t;
    two.depth = 2;
    w.add(two, b, 1);
    const float dirs[6][3] = {{1, 0.2f, -0.3f}, {-1, 0.5f, 0.1f}, {0.1f, 2, 0.4f}, {0.3f, -3, -0.2f}, {0.2f, 0.1f, 1}, {-0.4f, 0.3f, -1}};
    for (uint32_t f = 0; f < 6; ++f) {
      const float in0[4] = {dirs[f][0], dirs[f][1], dirs[f][2], 1};
      float out[4];
      CHECK(run_vertex_tex("DCL SAMP[0]\nDCL SVIEW[0], CUBE, FLOAT\n", "TEX OUT[1], IN[0], SAMP[0], CUBE\n", in0, w, out));
      CHECK(out[0] == static_cast<float>(f));
      UscMachine m;
      CHECK(run_vertex_tex("DCL SAMP[0..1]\nDCL SVIEW[0], CUBE, FLOAT\nDCL SVIEW[1], CUBE_ARRAY, FLOAT\n", "TEX OUT[1], IN[0], SAMP[1], CUBE_ARRAY\n", in0,
                           w, out, &m));
      CHECK(out[0] == static_cast<float>(6 + f) && m.smp_array && m.smp_dmn == 3);
    }
  }
}

// TEXTYPE STRIDE (the graphics device's sampled images): a 2D image of one level whose rows are `stride` + 1 texels apart, sampled with SMP2D
// like a 2D image; the model refuses a STRIDE image with mip levels and rows shorter than its width.
void test_texture_stride() {
  // A 3x2 U8888 image with rows 4 texels apart; the padding texel holds 0xEE bytes that a wrong stride would read.
  std::vector<uint8_t> bytes;
  for (uint32_t y = 0; y < 2; ++y) {
    for (uint32_t x = 0; x < 4; ++x) {
      const uint8_t v[4] = {static_cast<uint8_t>(x < 3 ? 50 * x + 10 : 0xEE), static_cast<uint8_t>(x < 3 ? 100 * y + 20 : 0xEE),
                            static_cast<uint8_t>(x < 3 ? 7 : 0xEE), 255};
      bytes.insert(bytes.end(), v, v + 4);
    }
  }
  TexWorld w;
  TexDesc t;
  t.width = 3;
  t.height = 2;
  const uint64_t address = w.add(t, bytes, 0);
  // IMAGE_WORD0 with TEXTYPE STRIDE, STRIDE_IMAGE_WORD1: stride 3 (four texels), num_mip_levels 1, texaddr.
  auto set_stride_words = [&](uint32_t stride_minus_one, uint32_t levels, bool mipmaps) {
    std::vector<uint32_t>& st = w.states[0];
    st[0] = (st[0] & ~7u) | 4u;
    const uint64_t w1 = uint64_t{stride_minus_one} | uint64_t{mipmaps ? 1u : 0u} << 15 | (address >> 2) << 16 | uint64_t{levels} << 60;
    st[2] = static_cast<uint32_t>(w1);
    st[3] = static_cast<uint32_t>(w1 >> 32);
  };
  set_stride_words(3, 1, false);
  const char* decl = "DCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n";
  for (uint32_t y = 0; y < 2; ++y) {
    for (uint32_t x = 0; x < 3; ++x) {
      const float in[4] = {(x + 0.5f) / 3.0f, (y + 0.5f) / 2.0f, 0, 0};
      float out[4];
      CHECK(run_vertex_tex(decl, "TXL OUT[1], IN[0], SAMP[0], 2D\n", in, w, out));
      CHECK(close(out[0], (50.0f * x + 10) / 255.0f, 1e-6f) && close(out[1], (100.0f * y + 20) / 255.0f, 1e-6f) && close(out[2], 7 / 255.0f, 1e-6f) &&
            close(out[3], 1.0f, 1e-6f));
    }
  }
  // Refused by the model: mip levels on a STRIDE image, rows shorter than the width.
  const float in[4] = {0.5f, 0.5f, 0, 0};
  float out[4];
  set_stride_words(3, 2, true);
  CHECK(!run_vertex_tex(decl, "TXL OUT[1], IN[0], SAMP[0], 2D\n", in, w, out));
  set_stride_words(1, 1, false);
  CHECK(!run_vertex_tex(decl, "TXL OUT[1], IN[0], SAMP[0], 2D\n", in, w, out));
}

// Fragment programs: TEX with the LOD the TPU derives (normal), TXB adding the bias to it; the coordinates from a varying.
void test_texture_fragment() {
  TexWorld w;
  TexDesc t;
  t.width = t.height = 4;
  t.levels = 3;
  w.add(t, mip_texture(), 0);
  auto frag = [&](const char* op, float implicit_lod, float bias, uint32_t level) {
    const std::string text = std::string("FRAG\nDCL IN[0], GENERIC[0], LINEAR\nDCL OUT[0], COLOR\n") + kSamp2D + op + " OUT[0], IN[0], SAMP[0], 2D\nEND\n";
    gpu::ShaderBinary bin(g_arena);
    CHECK(compile(text, ShaderBackendStage::Fragment, bin) == ShaderError::None);
    UscMachine m;
    m.x = 0;
    m.y = 0;
    set_plane(m, 0, 0, 0, 1);   // W = 1
    const float in[4] = {0.9f, 0.1f, 0, bias};
    for (uint32_t c = 0; c < 4; ++c) set_plane(m, 1 + c, 0, 0, in[c]);
    m.implicit_lod = implicit_lod;
    load_shared_tex(m, bin, w);
    CHECK(run(m, bin));
    float got[4];
    for (uint32_t c = 0; c < 4; ++c) got[c] = bitsf(m.pixout[c]);
    const uint32_t n = 4 >> level;
    CHECK(mip_texel(got, static_cast<uint32_t>(0.9f * n), static_cast<uint32_t>(0.1f * n), level));
    CHECK(m.smp_groups == 1 && m.wdf_groups == 2 && m.smp_lodm == static_cast<uint32_t>(std::string(op) == "TEX" ? usc_isa::Lodm::kNormal : usc_isa::Lodm::kBias));
    CHECK(m.smp_pplod == (std::string(op) != "TEX"));
    CHECK(bin.metadata.samplers_used == 1);
  };
  frag("TEX", 0.0f, 0, 0);
  frag("TEX", 1.0f, 0, 1);
  frag("TEX", 5.0f, 0, 2);
  frag("TXB", 0.0f, 1.0f, 1);
  frag("TXB", 2.0f, -1.0f, 1);
  frag("TXB", 0.0f, 2.0f, 2);
  // TEX inside IF: an instance that does not enter does not sample.
  const std::string cond = std::string("FRAG\nDCL IN[0], GENERIC[0], LINEAR\nDCL OUT[0], COLOR\n") + kSamp2D +
                           "IMM[0] FLT32 { 0.0, 0.0, 0.0, 0.0 }\nMOV OUT[0], IMM[0]\nIF IN[0].wwww\nTEX OUT[0], IN[0], SAMP[0], 2D\nENDIF\nEND\n";
  gpu::ShaderBinary bin(g_arena);
  CHECK(compile(cond, ShaderBackendStage::Fragment, bin) == ShaderError::None);
  for (float enter : {0.0f, 1.0f}) {
    UscMachine m;
    set_plane(m, 0, 0, 0, 1);
    const float in[4] = {0.1f, 0.1f, 0, enter};
    for (uint32_t c = 0; c < 4; ++c) set_plane(m, 1 + c, 0, 0, in[c]);
    load_shared_tex(m, bin, w);
    CHECK(run(m, bin));
    CHECK(m.smp_groups == (enter != 0 ? 1u : 0u));
    CHECK(m.pixout[3] == fbits(enter != 0 ? 1.0f : 0.0f));
  }
}

// The shared-register layout with textures: CONST rows, IMM rows, a block of eight words per sampled SAMP in SAMP order, then the literals;
// the metadata and target words; bit flips and a cut program; an allocation failure at every point.
void test_texture_layout() {
  const std::string text = std::string(kVertexHeader) +
                           "DCL CONST[0]\nDCL SAMP[0..2]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], 2D, FLOAT\nDCL SVIEW[2], 1D, FLOAT\n"
                           "IMM[0] FLT32 { 0.5, 0.5, 0.0, 0.0 }\nMOV OUT[0], IN[0]\n"
                           "TEX TEMP[0], IMM[0], SAMP[2], 1D\nTEX TEMP[1], IN[0], SAMP[0], 2D\nSIN TEMP[1].y, IN[1].xxxx\n"
                           "ADD OUT[1], TEMP[0], TEMP[1]\nEND\n";
  gpu::ShaderBinary bin(g_arena);
  CHECK(compile(text, ShaderBackendStage::Vertex, bin) == ShaderError::None);
  const gpu::ShaderMetadata& md = bin.metadata;
  CHECK(md.samplers_used == 0b101 && md.target[usc_target::kTextureCount] == 2 && md.target[usc_target::kTextureStateBase] == 8);
  // SAMP[0] is a sampled 2D target, SAMP[2] a 1D one, SAMP[1] is not sampled.
  CHECK(md.target[usc_target::kTextureTargets2D] == 0b001);
  CHECK(bin.uniforms.count() > 8 + 16);
  for (uint32_t k = 0; k < 16; ++k) {
    const gpu::ShaderUniform& u = bin.uniforms[8 + k];
    CHECK(u.kind == gpu::ShaderUniform::Kind::Target && u.bits == usc_uniform::texture_word(k < 8 ? 0 : 2, k % 8));
  }
  for (uint32_t k = 24; k < bin.uniforms.count(); ++k) CHECK(bin.uniforms[k].kind == gpu::ShaderUniform::Kind::Literal);
  CHECK(md.target[usc_target::kSharedRegisters] == bin.uniforms.count());
  // Run it: SAMP[2] a 1D texture of two F32 texels, SAMP[0] a 2D one; the SIN's literals sit after the texture blocks.
  TexWorld w;
  TexDesc t1;
  t1.textype = 0;
  t1.format = 18;
  t1.width = 2;
  std::vector<uint8_t> b1;
  put_f32(b1, 3.0f);
  put_f32(b1, 5.0f);
  w.add(t1, b1, 2);
  TexDesc t0;
  t0.width = t0.height = 4;
  t0.levels = 3;
  w.add(t0, mip_texture(), 0);
  UscMachine m;
  m.vtxin[0] = fbits(0.125f);
  m.vtxin[1] = fbits(0.875f);
  m.vtxin[2] = 0;
  m.vtxin[3] = fbits(1);
  m.vtxin[4] = fbits(0.5f);
  load_shared_tex(m, bin, w);
  CHECK(run(m, bin));
  CHECK(m.smp_groups == 2);
  CHECK(close(bitsf(m.vo[4]), 5.0f + 0.0f, 1e-6f));                       // TEMP[0].x (texel 1 of the 1D texture) + red of (0, 3)
  CHECK(close(bitsf(m.vo[5]), 0.0f + sinf(0.5f), 2e-6f));                  // TEMP[0].y 0 + sin
  CHECK(close(bitsf(m.vo[6]), 0.0f, 1e-6f) && close(bitsf(m.vo[7]), 2.0f, 1e-6f));
  // Without textures the words say so.
  gpu::ShaderBinary none(g_arena);
  CHECK(compile(std::string(kVertexHeader) + "MOV OUT[0], IN[0]\nEND\n", ShaderBackendStage::Vertex, none) == ShaderError::None);
  CHECK(none.metadata.samplers_used == 0 && none.metadata.target[usc_target::kTextureCount] == 0 &&
        none.metadata.target[usc_target::kTextureStateBase] == 0xFFFFFFFFu);
  // Flipped bits and a cut program: caught or still run, never out of bounds.
  std::vector<uint8_t> code(bin.code.view().data(), bin.code.view().data() + bin.code.size());
  uint32_t rejected = 0;
  for (size_t byte = 0; byte < code.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = code;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      UscMachine mf;
      mf.vtxin[0] = fbits(0.125f);
      mf.vtxin[1] = fbits(0.875f);
      load_shared_tex(mf, bin, w);
      UscModel model(mf);
      if (!model.run(flipped.data(), static_cast<uint32_t>(flipped.size()), 2000)) ++rejected;
    }
  }
  CHECK(rejected > code.size());
  {
    UscMachine mc;
    load_shared_tex(mc, bin, w);
    UscModel model(mc);
    CHECK(!model.run(code.data(), static_cast<uint32_t>(code.size() / 2)));
  }
  // State words that describe a texture the model cannot read are refused by the model, not misread: a STRIDE texture.
  {
    TexWorld ws = w;
    ws.states[0][0] = (ws.states[0][0] & ~7u) | 4u;
    UscMachine ms;
    ms.vtxin[0] = fbits(0.125f);
    ms.vtxin[1] = fbits(0.875f);
    ms.vtxin[3] = fbits(1);
    ms.vtxin[4] = fbits(0.5f);
    load_shared_tex(ms, bin, ws);
    UscModel model(ms);
    CHECK(!model.run(bin.code.view().data(), static_cast<uint32_t>(bin.code.size())) && ms.error.find("STRIDE") != std::string::npos);
  }
  // An allocation failure at every point.
  gcn::TgsiShader parsed(g_arena);
  const char* error = nullptr;
  uint32_t line = 0;
  CHECK(gcn::parse_tgsi(g_arena, StringView(text.c_str(), text.size()), &parsed, &error, &line));
  PvrRogueShaderBackend backend(g_arena);
  gpu::ShaderSource source;
  source.stage = ShaderBackendStage::Vertex;
  source.parsed = &parsed;
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 400; ++n) {
    gpu::ShaderBinary b(g_arena);
    g_arena.fail_after(n);
    const ShaderError e = backend.compile(source, gpu::ShaderOptions{}, b);
    g_arena.clear_failures();
    CHECK(e == ShaderError::None || e == ShaderError::OutOfMemory);
    if (e == ShaderError::None) break;
    ++failures;
  }
  CHECK(failures > 2);
}

// The unorm8 byte the backend's U8888 packing gives for x: clamped to [0, 1] (NaN to 0), x * 255 + 0.5 truncated.
// --- Vertex input formats (compile_vertex): the host's reading of each format, compared bit for bit with what the program computes.
float ref_small_float(uint32_t v, uint32_t mantissa_bits) {
  const uint32_t e = v >> mantissa_bits & 31, m = v & ((1u << mantissa_bits) - 1);
  if (e == 31) {
    uint32_t bits = 0x7F800000u | m << (23 - mantissa_bits);
    float f;
    memcpy(&f, &bits, 4);
    return f;
  }
  if (e == 0) return ldexpf(static_cast<float>(m), -14 - static_cast<int>(mantissa_bits));
  return ldexpf(1.0f + static_cast<float>(m) / static_cast<float>(1u << mantissa_bits), static_cast<int>(e) - 15);
}
uint32_t ref_half(uint32_t h) {
  const uint32_t r = fbits(ref_small_float(h & 0x7FFF, 10));
  return r | (h & 0x8000u) << 16;
}
uint32_t ref_unorm(uint32_t v, uint32_t bits) { return fbits(static_cast<float>(static_cast<double>(v) / static_cast<double>((1u << bits) - 1))); }
uint32_t ref_snorm(uint32_t v, uint32_t bits) {
  const int32_t s = static_cast<int32_t>(v << (32 - bits)) >> (32 - bits);
  const float f = static_cast<float>(static_cast<double>(s) / static_cast<double>((1u << (bits - 1)) - 1));
  return fbits(f < -1.0f ? -1.0f : f);
}
// The expected (x, y, z, w) of IN[0] for `format` over the dwords `raw`.
void ref_vertex(UscVertexFormat format, const uint32_t raw[4], uint32_t out[4]) {
  const uint32_t v = static_cast<uint32_t>(format);
  const uint32_t one = fbits(1.0f);
  uint8_t bytes[16];
  memcpy(bytes, raw, 16);
  auto field = [&](uint32_t position, uint32_t bits) {
    uint64_t word = 0;
    memcpy(&word, bytes + position / 32 * 4, position % 32 + bits > 32 ? 8 : 4);
    return static_cast<uint32_t>(word >> (position % 32)) & (bits == 32 ? 0xFFFFFFFFu : (1u << bits) - 1);
  };
  if (v >= 48) {
    switch (format) {
      case UscVertexFormat::Bgra8Unorm:
      case UscVertexFormat::Bgrx8Unorm:
        out[0] = ref_unorm(bytes[2], 8), out[1] = ref_unorm(bytes[1], 8), out[2] = ref_unorm(bytes[0], 8);
        out[3] = format == UscVertexFormat::Bgra8Unorm ? ref_unorm(bytes[3], 8) : one;
        return;
      case UscVertexFormat::Rgb10A2Unorm:
        for (uint32_t c = 0; c < 4; ++c) out[c] = ref_unorm(field(10 * c, c == 3 ? 2 : 10), c == 3 ? 2 : 10);
        return;
      case UscVertexFormat::Rgb10A2Uint:
        for (uint32_t c = 0; c < 4; ++c) out[c] = field(10 * c, c == 3 ? 2 : 10);
        return;
      default:   // Rg11B10Float
        out[0] = fbits(ref_small_float(field(0, 11), 6)), out[1] = fbits(ref_small_float(field(11, 11), 6));
        out[2] = fbits(ref_small_float(field(22, 10), 5)), out[3] = one;
        return;
    }
  }
  const uint32_t type = v / 4, components = v % 4 + 1;
  const uint32_t bits = type == 0 || type >= 10 ? 32 : type <= 4 ? 8 : 16;
  const bool integer = (type >= 3 && type <= 4) || (type >= 7 && type <= 8) || type >= 10;
  for (uint32_t c = 0; c < 4; ++c) {
    if (c >= components) {
      out[c] = c < 3 ? 0 : integer ? 1 : one;
      continue;
    }
    const uint32_t f = field(c * bits, bits);
    const int32_t s = bits == 32 ? static_cast<int32_t>(f) : static_cast<int32_t>(f << (32 - bits)) >> (32 - bits);
    switch (type) {
      case 1: case 5: out[c] = ref_unorm(f, bits); break;
      case 2: case 6: out[c] = ref_snorm(f, bits); break;
      case 4: case 8: case 11: out[c] = static_cast<uint32_t>(s); break;
      case 9: out[c] = ref_half(f); break;
      default: out[c] = f; break;   // Float, Uint8/16/32
    }
  }
}

bool run_vertex_format(UscVertexFormat format, const uint32_t raw[4], uint32_t out[4], gpu::ShaderBinary* keep = nullptr) {
  const std::string text = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[1]\nMOV OUT[1], IN[0]\nEND\n";
  PvrRogueShaderBackend backend(g_arena);
  gpu::ShaderSource source;
  source.stage = ShaderBackendStage::Vertex;
  source.text = StringView(text.c_str(), text.size());
  const UscVertexFormat formats[2] = {format, UscVertexFormat::Float4};
  gpu::ShaderBinary bin(g_arena);
  if (backend.compile_vertex(source, gpu::ShaderOptions{}, ArrayView<const UscVertexFormat>(formats, 2), bin) != ShaderError::None) {
    printf("  format %u: %s\n", static_cast<uint32_t>(format), bin.message);
    return false;
  }
  UscMachine m;
  const uint32_t dwords = usc_vertex_format_dwords(format);
  for (uint32_t i = 0; i < 4; ++i) m.vtxin[i] = i < dwords ? raw[i] : 0xDEADBEEFu;   // (what the PDS did not fetch must not be read)
  for (uint32_t i = 0; i < 4; ++i) m.vtxin[4 + i] = fbits(static_cast<float>(i));
  load_shared(m, bin, {});
  if (!run(m, bin)) return false;
  for (uint32_t i = 0; i < 4; ++i) out[i] = m.vo[4 + i];
  if (keep) {
    keep->code.clear();
    (void)keep->code.append(bin.code.view());
    keep->metadata = bin.metadata;
    keep->uniforms.clear();
    for (const gpu::ShaderUniform& u : bin.uniforms) (void)keep->uniforms.push_back(u);
  }
  return m.endtask && m.vo[0] == fbits(0.0f) && m.vo[3] == fbits(3.0f);
}

void test_vertex_formats() {
  CHECK(usc_vertex_format_bytes(UscVertexFormat::Float3) == 12 && usc_vertex_format_dwords(UscVertexFormat::Float3) == 3);
  CHECK(usc_vertex_format_bytes(UscVertexFormat::Unorm8x3) == 3 && usc_vertex_format_dwords(UscVertexFormat::Unorm8x3) == 1);
  CHECK(usc_vertex_format_bytes(UscVertexFormat::Half3) == 6 && usc_vertex_format_dwords(UscVertexFormat::Half3) == 2);
  CHECK(usc_vertex_format_bytes(UscVertexFormat::Rg11B10Float) == 4 && usc_vertex_format_bytes(static_cast<UscVertexFormat>(53)) == 0);
  // Every format on edge patterns and pseudo-random ones.
  std::vector<std::array<uint32_t, 4>> patterns = {
      {0, 0, 0, 0}, {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu}, {0x80808080u, 0x7F7F7F7Fu, 0x81818181u, 0x01010101u},
      {0x80007FFFu, 0x80017FFEu, 0x00018000u, 0x7FFF0000u}, {0x7C00FC00u, 0x7E000001u, 0x03FF0400u, 0x7BFF8001u}, {0x3C00BC00u, 0x3555C000u, 0x0, 0x0},
      {0xFFC007FFu, 0x7FC00000u, 0xF8000000u, 0x0000F800u}, {0x3F800000u, 0xC0000000u, 0x00000001u, 0x7F800000u}};
  uint32_t seed = 0x1234567u;
  for (uint32_t n = 0; n < 40; ++n) {
    std::array<uint32_t, 4> p;
    for (uint32_t& w : p) {
      seed = seed * 1103515245u + 12345u;
      w = seed ^ (seed >> 13) * 2654435761u;
    }
    patterns.push_back(p);
  }
  for (uint32_t f = 0; f < kUscVertexFormats; ++f) {
    const UscVertexFormat format = static_cast<UscVertexFormat>(f);
    uint32_t mismatches = 0;
    for (const auto& p : patterns) {
      uint32_t got[4] = {}, want[4] = {};
      if (!run_vertex_format(format, p.data(), got)) {
        ++mismatches;
        break;
      }
      ref_vertex(format, p.data(), want);
      for (uint32_t c = 0; c < 4; ++c) {
        if (got[c] != want[c]) {
          if (mismatches < 3) printf("  format %u pattern %08x component %u: got %08x want %08x\n", f, p[0], c, got[c], want[c]);
          ++mismatches;
        }
      }
    }
    CHECK(mismatches == 0);
  }
  // Every 8- and 16-bit normalised value is converted to the correctly rounded quotient.
  for (UscVertexFormat format : {UscVertexFormat::Unorm8x4, UscVertexFormat::Snorm8x4}) {
    uint32_t bad = 0;
    for (uint32_t b = 0; b < 256; b += 4) {
      const uint32_t raw[4] = {b | (b + 1) << 8 | (b + 2) << 16 | (b + 3) << 24, 0, 0, 0};
      uint32_t got[4] = {}, want[4] = {};
      bad += !run_vertex_format(format, raw, got);
      ref_vertex(format, raw, want);
      for (uint32_t c = 0; c < 4; ++c) bad += got[c] != want[c];
    }
    CHECK(bad == 0);
  }
  {
    uint32_t bad = 0;
    for (uint32_t v = 0; v < 65536; v += 257) {
      const uint32_t raw[4] = {v | (65535 - v) << 16, (v ^ 0x8000) | (v * 3 & 0xFFFF) << 16, 0, 0};
      for (UscVertexFormat format : {UscVertexFormat::Unorm16x4, UscVertexFormat::Snorm16x4, UscVertexFormat::Half4}) {
        uint32_t got[4] = {}, want[4] = {};
        bad += !run_vertex_format(format, raw, got);
        ref_vertex(format, raw, want);
        for (uint32_t c = 0; c < 4; ++c) bad += got[c] != want[c];
      }
    }
    CHECK(bad == 0);
  }
  // The metadata: the input is fetched (attributes_used) whatever the conversion; a Float4 program is the same code as compile()'s.
  {
    const uint32_t raw[4] = {0x01020304u, 0, 0, 0};
    uint32_t got[4] = {};
    gpu::ShaderBinary bin(g_arena);
    CHECK(run_vertex_format(UscVertexFormat::Unorm8x4, raw, got, &bin) && bin.metadata.attributes_used == 3 && bin.metadata.target[usc_target::kVertexInputs] == 8);
    const std::string text = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nEND\n";
    gpu::ShaderBinary plain(g_arena), four(g_arena);
    CHECK(compile(text, ShaderBackendStage::Vertex, plain) == ShaderError::None);
    PvrRogueShaderBackend backend(g_arena);
    gpu::ShaderSource source;
    source.stage = ShaderBackendStage::Vertex;
    source.text = StringView(text.c_str(), text.size());
    const UscVertexFormat f4[1] = {UscVertexFormat::Float4};
    CHECK(backend.compile_vertex(source, gpu::ShaderOptions{}, ArrayView<const UscVertexFormat>(f4, 1), four) == ShaderError::None &&
          four.code.size() == plain.code.size() && memcmp(four.code.view().data(), plain.code.view().data(), plain.code.size()) == 0);
    // Refusals: a value that is not a format, a fragment program, more formats than inputs.
    const UscVertexFormat bad[1] = {static_cast<UscVertexFormat>(53)};
    CHECK(backend.compile_vertex(source, gpu::ShaderOptions{}, ArrayView<const UscVertexFormat>(bad, 1), four) == ShaderError::BadArgument);
    std::vector<UscVertexFormat> many(17, UscVertexFormat::Float4);
    CHECK(backend.compile_vertex(source, gpu::ShaderOptions{}, ArrayView<const UscVertexFormat>(many.data(), many.size()), four) == ShaderError::BadArgument);
    source.stage = ShaderBackendStage::Fragment;
    CHECK(backend.compile_vertex(source, gpu::ShaderOptions{}, ArrayView<const UscVertexFormat>(f4, 1), four) == ShaderError::BadArgument);
  }
  // A point size added to a program that writes none (after its varyings), and in place of a program's own PSIZE.
  {
    PvrRogueShaderBackend backend(g_arena);
    gpu::ShaderSource source;
    source.stage = ShaderBackendStage::Vertex;
    const std::string text = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[0]\nEND\n";
    source.text = StringView(text.c_str(), text.size());
    gpu::ShaderBinary bin(g_arena);
    CHECK(backend.compile_vertex(source, gpu::ShaderOptions{}, ArrayView<const UscVertexFormat>(), bin, true, fbits(3.5f)) == ShaderError::None);
    CHECK(bin.metadata.target[usc_target::kVertexOutputs] == 9 && bin.metadata.target[usc_target::kPointSizeOffset] == 8);
    UscMachine m;
    for (uint32_t i = 0; i < 4; ++i) m.vtxin[i] = fbits(static_cast<float>(i + 1));
    load_shared(m, bin, {});
    CHECK(run(m, bin) && m.endtask && m.vo_written[8] && m.vo[8] == fbits(3.5f) && m.vo[4] == fbits(1.0f) && !m.vo_written[9]);
    const std::string own = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], PSIZE\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[0].yyyy\nEND\n";
    source.text = StringView(own.c_str(), own.size());
    gpu::ShaderBinary mine(g_arena);
    CHECK(backend.compile_vertex(source, gpu::ShaderOptions{}, ArrayView<const UscVertexFormat>(), mine, true, fbits(3.5f)) == ShaderError::None);
    UscMachine m2;
    for (uint32_t i = 0; i < 4; ++i) m2.vtxin[i] = fbits(static_cast<float>(i + 1));
    load_shared(m2, mine, {});
    CHECK(run(m2, mine) && mine.metadata.target[usc_target::kPointSizeOffset] == 4 && m2.vo[4] == fbits(3.5f));
    gpu::ShaderBinary kept(g_arena);
    CHECK(backend.compile_vertex(source, gpu::ShaderOptions{}, ArrayView<const UscVertexFormat>(), kept) == ShaderError::None);
    UscMachine m3;
    for (uint32_t i = 0; i < 4; ++i) m3.vtxin[i] = fbits(static_cast<float>(i + 1));
    load_shared(m3, kept, {});
    CHECK(run(m3, kept) && kept.metadata.target[usc_target::kPointSizeOffset] == 4 && m3.vo[4] == fbits(2.0f));
    gpu::ShaderBinary none(g_arena);
    source.text = StringView(text.c_str(), text.size());
    CHECK(backend.compile_vertex(source, gpu::ShaderOptions{}, ArrayView<const UscVertexFormat>(), none) == ShaderError::None &&
          none.metadata.target[usc_target::kVertexOutputs] == 8 && none.metadata.target[usc_target::kPointSizeOffset] == 0xFFFFFFFFu);
  }
  // Outputs the fragment program reads flat go after the interpolated ones (the PPP's f32_linear values come before its f32_flat ones), each run
  // in declaration order; the point size after all of them; the links name the slots.
  {
    PvrRogueShaderBackend backend(g_arena);
    gpu::ShaderSource source;
    source.stage = ShaderBackendStage::Vertex;
    const std::string text =
        "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nDCL OUT[1], POSITION\nDCL OUT[2], GENERIC[1]\nDCL OUT[3], COLOR[0]\nDCL OUT[4], GENERIC[2]\n"
        "IMM[0] FLT32 { 10.0, 20.0, 30.0, 40.0 }\n"
        "MOV OUT[1], IN[0]\nMOV OUT[0], IMM[0].xxxx\nMOV OUT[2], IMM[0].yyyy\nMOV OUT[3], IMM[0].zzzz\nMOV OUT[4], IMM[0].wwww\nEND\n";
    source.text = StringView(text.c_str(), text.size());
    gpu::ShaderLink flat[3];
    flat[0].semantic = gcn::TgsiSemantic::Generic, flat[0].semantic_index = 1, flat[0].flat = true;
    flat[1].semantic = gcn::TgsiSemantic::Color, flat[1].semantic_index = 0, flat[1].flat = true;
    flat[2].semantic = gcn::TgsiSemantic::Generic, flat[2].semantic_index = 7, flat[2].flat = true;   // (no such output: ignored)
    gpu::ShaderBinary bin(g_arena);
    CHECK(backend.compile_vertex(source, gpu::ShaderOptions{}, ArrayView<const UscVertexFormat>(), bin, true, fbits(1.0f),
                                 ArrayView<const gpu::ShaderLink>(flat, 3)) == ShaderError::None);
    const uint32_t* t = bin.metadata.target;
    CHECK(t[usc_target::kVaryingSlots] == 4 && t[usc_target::kFlatSlots] == 2 && t[usc_target::kVertexOutputs] == 21 && t[usc_target::kPointSizeOffset] == 20);
    // GENERIC[0] slot 0, GENERIC[2] slot 1 (interpolated), then GENERIC[1] slot 2 and COLOR[0] slot 3 (flat).
    CHECK(bin.metadata.outputs[0].location == 0 && bin.metadata.outputs[4].location == 1 && bin.metadata.outputs[2].location == 2 &&
          bin.metadata.outputs[3].location == 3 && bin.metadata.outputs[1].location == gpu::ShaderLink::kNoLocation);
    UscMachine m;
    for (uint32_t i = 0; i < 4; ++i) m.vtxin[i] = fbits(static_cast<float>(i + 1));
    load_shared(m, bin, {});
    CHECK(run(m, bin) && m.endtask);
    const float want[4] = {10.0f, 40.0f, 20.0f, 30.0f};
    for (uint32_t slot = 0; slot < 4; ++slot)
      for (uint32_t c = 0; c < 4; ++c) CHECK(m.vo_written[4 + 4 * slot + c] && m.vo[4 + 4 * slot + c] == fbits(want[slot]));
    for (uint32_t c = 0; c < 4; ++c) CHECK(m.vo[c] == fbits(static_cast<float>(c + 1)));
    CHECK(m.vo[20] == fbits(1.0f));
    // Without links: declaration order, no flat slots (the code is the one compile() makes).
    gpu::ShaderBinary plain(g_arena);
    CHECK(backend.compile_vertex(source, gpu::ShaderOptions{}, ArrayView<const UscVertexFormat>(), plain) == ShaderError::None);
    CHECK(plain.metadata.target[usc_target::kFlatSlots] == 0 && plain.metadata.outputs[2].location == 1 && plain.metadata.outputs[4].location == 3);
    gpu::ShaderBinary through(g_arena);
    CHECK(compile(text, ShaderBackendStage::Vertex, through) == ShaderError::None && through.code.size() == plain.code.size() &&
          memcmp(through.code.view().data(), plain.code.view().data(), plain.code.size()) == 0);
  }
  // Bit flips of a converting program: the model reports them or still runs (never reads out of bounds).
  {
    const uint32_t raw[4] = {0x3C00BC00u, 0x7E000001u, 0, 0};
    uint32_t got[4] = {};
    gpu::ShaderBinary bin(g_arena);
    CHECK(run_vertex_format(UscVertexFormat::Half4, raw, got, &bin));
    std::vector<uint8_t> code(bin.code.view().data(), bin.code.view().data() + bin.code.size());
    for (size_t i = 0; i < code.size() * 8; i += 7) {
      std::vector<uint8_t> flipped = code;
      flipped[i / 8] ^= static_cast<uint8_t>(1u << (i % 8));
      UscMachine m;
      UscModel model(m);
      (void)model.run(flipped.data(), static_cast<uint32_t>(flipped.size()));
    }
    UscMachine m;
    UscModel model(m);
    CHECK(!model.run(code.data(), static_cast<uint32_t>(code.size() / 2)));
  }
}

uint32_t unorm8(float x) {
  const float c = isnan(x) ? 0.0f : x < 0 ? 0.0f : x > 1 ? 1.0f : x;
  return static_cast<uint32_t>(c * 255.0f + 0.5f);
}

gpu::ShaderError compile_targets(const std::string& text, gpu::ShaderBinary& out, std::vector<UscColourFormat> formats, uint32_t targets) {
  PvrRogueShaderBackend backend(g_arena);
  gpu::ShaderSource source;
  source.stage = ShaderBackendStage::Fragment;
  source.text = StringView(text.c_str(), text.size());
  gpu::ShaderOptions options;
  options.color_targets = targets;
  return backend.compile_for_targets(source, options, ArrayView<const UscColourFormat>(formats.data(), formats.size()), out);
}

// U8888 colour targets (compile_for_targets): one packed register per target, the targets in order, F32x4 and U8888 mixed; clamping,
// NaN, rounding; the target words; refusals; bit flips and an allocation failure at every point.
void test_packed_targets() {
  const std::string one = "FRAG\nDCL IN[0], GENERIC[0], LINEAR\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";
  gpu::ShaderBinary bin(g_arena);
  CHECK(compile_targets(one, bin, {UscColourFormat::U8888}, 1) == ShaderError::None);
  CHECK(bin.metadata.target[usc_target::kPixelOutputs] == 1 && bin.metadata.target[usc_target::kPixelOutputFormat] == 1 &&
        bin.metadata.target[usc_target::kPixelOutputBases] == 0 && bin.metadata.color_outputs == 1);
  const float cases[][4] = {{0.0f, 1.0f, 0.5f, 0.25f}, {-1.0f, 2.0f, NAN, 0.75f}, {0.1f, 0.2f, 0.3f, 0.9f}, {1.0f, 1.0f, 1.0f, 1.0f},
                            {-0.0f, INFINITY, -INFINITY, 0.999f}};
  for (const auto& v : cases) {
    UscMachine m;
    m.x = 3;
    m.y = 5;
    set_plane(m, 0, 0, 0, 1.0f);
    for (uint32_t c = 0; c < 4; ++c) set_plane(m, 1 + c, 0, 0, v[c]);
    load_shared(m, bin, {});
    CHECK(run(m, bin) && m.ended);
    const uint32_t want = unorm8(v[0]) | unorm8(v[1]) << 8 | unorm8(v[2]) << 16 | unorm8(v[3]) << 24;
    CHECK(m.pixout_written[0] && m.pixout[0] == want && !m.pixout_written[1]);
    if (m.pixout[0] != want) printf("  packed %08X, want %08X\n", m.pixout[0], want);
  }
  // Three targets: U8888 at register 0, F32x4 at 1..4, U8888 at 5.
  const std::string three =
      "FRAG\nDCL IN[0], GENERIC[0], LINEAR\nDCL OUT[0], COLOR[0]\nDCL OUT[1], COLOR[1]\nDCL OUT[2], COLOR[2]\nIMM[0] FLT32 { 0.5, 0.25, 0.75, 1.0 }\n"
      "MOV OUT[0], IN[0]\nMOV OUT[1], IMM[0]\nMUL OUT[2], IN[0], IMM[0].yyyy\nEND\n";
  gpu::ShaderBinary mixed(g_arena);
  CHECK(compile_targets(three, mixed, {UscColourFormat::U8888, UscColourFormat::F32x4, UscColourFormat::U8888}, 3) == ShaderError::None);
  CHECK(mixed.metadata.target[usc_target::kPixelOutputs] == 6 && mixed.metadata.target[usc_target::kPixelOutputFormat] == 5 &&
        mixed.metadata.target[usc_target::kPixelOutputBases] == (0u | 1u << 4 | 5u << 8) && mixed.metadata.color_outputs == 7);
  {
    UscMachine m;
    set_plane(m, 0, 0, 0, 1.0f);
    const float in[4] = {0.2f, 0.4f, 0.6f, 0.8f};
    for (uint32_t c = 0; c < 4; ++c) set_plane(m, 1 + c, 0, 0, in[c]);
    load_shared(m, mixed, {});
    CHECK(run(m, mixed) && m.ended);
    CHECK(m.pixout[0] == (unorm8(in[0]) | unorm8(in[1]) << 8 | unorm8(in[2]) << 16 | unorm8(in[3]) << 24));
    const float imm[4] = {0.5f, 0.25f, 0.75f, 1.0f};
    for (uint32_t c = 0; c < 4; ++c) CHECK(m.pixout_written[1 + c] && m.pixout[1 + c] == fbits(imm[c]));
    CHECK(m.pixout[5] == (unorm8(in[0] * 0.25f) | unorm8(in[1] * 0.25f) << 8 | unorm8(in[2] * 0.25f) << 16 | unorm8(in[3] * 0.25f) << 24));
  }
  // COLOR0 to every target, four U8888 targets in registers 0..3.
  gpu::ShaderBinary all(g_arena);
  CHECK(compile_targets("FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL OUT[0], COLOR\nIMM[0] FLT32 { 1.0, 0.0, 0.5, 1.0 }\nMOV OUT[0], IMM[0]\nEND\n", all,
                        std::vector<UscColourFormat>(4, UscColourFormat::U8888), 4) == ShaderError::None);
  CHECK(all.metadata.target[usc_target::kPixelOutputs] == 4 && all.metadata.target[usc_target::kPixelOutputFormat] == 0xF &&
        all.metadata.target[usc_target::kPixelOutputBases] == (0u | 1u << 4 | 2u << 8 | 3u << 12));
  {
    UscMachine m;
    load_shared(m, all, {});
    CHECK(run(m, all) && m.ended);
    for (uint32_t t = 0; t < 4; ++t) CHECK(m.pixout_written[t] && m.pixout[t] == 0xFF80'00FFu);
  }
  // compile() is compile_for_targets with F32x4 everywhere: the same code.
  gpu::ShaderBinary f32(g_arena), f32_explicit(g_arena);
  CHECK(compile(one, ShaderBackendStage::Fragment, f32) == ShaderError::None);
  CHECK(compile_targets(one, f32_explicit, {UscColourFormat::F32x4}, 1) == ShaderError::None);
  CHECK(f32.code.size() == f32_explicit.code.size() && memcmp(f32.code.view().data(), f32_explicit.code.view().data(), f32.code.size()) == 0);
  CHECK(f32.metadata.target[usc_target::kPixelOutputFormat] == 0 && f32.metadata.target[usc_target::kPixelOutputs] == 4);
  // Refusals: fewer formats than targets, a format value that does not exist, more registers than eight.
  gpu::ShaderBinary bad(g_arena);
  CHECK(compile_targets(three, bad, {UscColourFormat::U8888}, 3) == ShaderError::BadArgument);
  CHECK(compile_targets(one, bad, {static_cast<UscColourFormat>(7)}, 1) == ShaderError::BadArgument);
  CHECK(compile_targets(three, bad, {UscColourFormat::F32x4, UscColourFormat::F32x4, UscColourFormat::U8888}, 3) == ShaderError::TooLarge);
  // A vertex program ignores the formats.
  gpu::ShaderBinary vs(g_arena);
  {
    const std::string vtext = std::string(kVertexHeader) + "MOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
    PvrRogueShaderBackend backend(g_arena);
    gpu::ShaderSource source;
    source.stage = ShaderBackendStage::Vertex;
    source.text = StringView(vtext.c_str(), vtext.size());
    CHECK(backend.compile_for_targets(source, gpu::ShaderOptions{}, ArrayView<const UscColourFormat>(), vs) == ShaderError::None);
  }
  // Bit flips of the packed program are caught or still run, never read out of bounds; a cut program is refused.
  std::vector<uint8_t> code(bin.code.view().data(), bin.code.view().data() + bin.code.size());
  for (size_t byte = 0; byte < code.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = code;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      UscMachine m;
      set_plane(m, 0, 0, 0, 1.0f);
      for (uint32_t c = 0; c < 4; ++c) set_plane(m, 1 + c, 0, 0, 0.5f);
      load_shared(m, bin, {});
      UscModel model(m);
      (void)model.run(flipped.data(), static_cast<uint32_t>(flipped.size()), 400);
    }
  }
  {
    UscMachine m;
    set_plane(m, 0, 0, 0, 1.0f);
    for (uint32_t c = 0; c < 4; ++c) set_plane(m, 1 + c, 0, 0, 0.5f);
    load_shared(m, bin, {});
    UscModel model(m);
    CHECK(!model.run(code.data(), static_cast<uint32_t>(code.size() / 2)));
  }
  // An allocation failure at every point (of the compile: the program is parsed first, as TgsiParse reports its own failures as parse errors).
  gcn::TgsiShader parsed(g_arena);
  const char* error = nullptr;
  uint32_t line = 0;
  CHECK(gcn::parse_tgsi(g_arena, StringView(three.c_str(), three.size()), &parsed, &error, &line));
  PvrRogueShaderBackend backend(g_arena);
  gpu::ShaderSource source;
  source.stage = ShaderBackendStage::Fragment;
  source.parsed = &parsed;
  gpu::ShaderOptions options;
  options.color_targets = 3;
  const UscColourFormat formats[3] = {UscColourFormat::U8888, UscColourFormat::F32x4, UscColourFormat::U8888};
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 400; ++n) {
    gpu::ShaderBinary out(g_arena);
    g_arena.fail_after(n);
    const ShaderError e = backend.compile_for_targets(source, options, ArrayView<const UscColourFormat>(formats, 3), out);
    g_arena.clear_failures();
    if (e != ShaderError::None && e != ShaderError::OutOfMemory) printf("  allocation failure %u: %s (%s)\n", n, gpu::shader_error_name(e), out.message);
    CHECK(e == ShaderError::None || e == ShaderError::OutOfMemory);
    if (e == ShaderError::None) break;
    ++failures;
  }
  CHECK(failures > 2);
}

int main() {
  test_vertex_formats();
  test_packed_targets();
  test_float_ops();
  test_round_trunc_trig();
  test_integer_ops();
  test_operands();
  test_vertex_layout();
  test_fragment();
  test_depth_output();
  test_fragment_position();
  test_texture_2d();
  test_texture_targets();
  test_texture_fragment();
  test_texture_layout();
  test_texture_stride();
  test_flow_control();
  test_refusals();
  test_allocation_failures();
  test_model_strictness();
  printf("PvrRogueShaderBackendTest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
