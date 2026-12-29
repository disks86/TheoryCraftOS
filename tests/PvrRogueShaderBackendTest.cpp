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

void test_refusals() {
  gpu::ShaderBinary bin(g_arena);
  struct Refused { const char* text; ShaderBackendStage stage; ShaderError error; };
  const Refused cases[] = {
      {"FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\nTEX OUT[0], IN[0], SAMP[0], 2D\nEND\n",
       ShaderBackendStage::Fragment, ShaderError::Unsupported},
      {"FRAG\nDCL OUT[0], COLOR\nKILL\nEND\n", ShaderBackendStage::Fragment, ShaderError::Unsupported},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nELSE\nMOV OUT[0], IN[0]\nEND\n", ShaderBackendStage::Vertex, ShaderError::Parse},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nMOV OUT[0], IN[0]\nENDIF\nEND\n", ShaderBackendStage::Vertex, ShaderError::Parse},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nIF IN[0].xxxx\nMOV OUT[0], IN[0]\nEND\n", ShaderBackendStage::Vertex, ShaderError::Parse},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nUIF IN[0].xxxx\nMOV OUT[0], IN[0]\n", ShaderBackendStage::Vertex, ShaderError::Parse},
      {"VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nIF IN[0].xxxx\nELSE\nELSE\nENDIF\nMOV OUT[0], IN[0]\nEND\n", ShaderBackendStage::Vertex, ShaderError::Parse},
      {"FRAG\nDCL IN[0], POSITION\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", ShaderBackendStage::Fragment, ShaderError::Unsupported},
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

int main() {
  test_float_ops();
  test_round_trunc_trig();
  test_integer_ops();
  test_operands();
  test_vertex_layout();
  test_fragment();
  test_depth_output();
  test_flow_control();
  test_refusals();
  test_allocation_failures();
  test_model_strictness();
  printf("PvrRogueShaderBackendTest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
