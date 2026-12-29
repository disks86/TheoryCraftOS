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

// Host test of the TGSI to ir2 compiler (AdrenoA2xxCompiler): programs compiled, decoded and run on the shader-core model (FakeAdrenoA2xxShader.hpp)
// and compared with the same arithmetic done on the host: every float operation, modifiers and saturation, constants and immediates (and the
// reserved rows 64-66), the linkage locations and exports of both stages, vertex fetches and their patch slots, IF / ELSE / ENDIF nested with the
// predicate, KILL / KILL_IF, the texture fetches (1D, 2D, 3D, cube, TXB, TXL, vertex-shader samplers), the metadata and target words, every refusal,
// the backend interface, and memory failure at every allocation.
#include <math.h>
#include <stdio.h>
#include <memory>
#include <string>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA2xxShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxCompiler.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using namespace a2xxtest;
using drivertest::DmaArena;
using gpu::ShaderError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

DmaArena* g_arena = nullptr;

bool near(float a, float b) { return fabsf(a - b) <= 1e-5f * (1.0f + fabsf(b)) || (isnan(a) && isnan(b)); }
bool near4(const Vec4& v, float x, float y, float z, float w) { return near(v[0], x) && near(v[1], y) && near(v[2], z) && near(v[3], w); }
void print4(const char* what, const Vec4& v) { printf("  %s = (%g, %g, %g, %g)\n", what, v[0], v[1], v[2], v[3]); }

struct Compiled {
  explicit Compiled(allocators::IAllocator& a) : binary(std::make_unique<gpu::ShaderBinary>(a)) {}
  std::unique_ptr<gpu::ShaderBinary> binary;   // ShaderBinary does not move
  ShaderError error = ShaderError::None;
  std::vector<uint32_t> words() const {
    std::vector<uint32_t> w(binary->code.size() / 4);
    for (size_t i = 0; i < w.size(); ++i) {
      const ConstByteView b = binary->code.view().subview(i * 4, 4);
      w[i] = b[0] | b[1] << 8 | b[2] << 16 | static_cast<uint32_t>(b[3]) << 24;
    }
    return w;
  }
};

Compiled compile(const std::string& text, gpu::ShaderOptions options = gpu::ShaderOptions(), bool quiet = false) {
  Compiled c(*g_arena);
  AdrenoA2xxShaderBackend backend(*g_arena);
  gpu::ShaderSource src;
  src.stage = text.rfind("FRAG", 0) == 0 ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  src.text = StringView(text.c_str(), text.size());
  c.error = backend.compile(src, options, *c.binary);
  if (c.error != ShaderError::None && !quiet) printf("  compile: %s (%s, line %u)\n", gpu::shader_error_name(c.error), c.binary->message, c.binary->line);
  return c;
}

Compiled compile_quiet(const std::string& text) { return compile(text, gpu::ShaderOptions(), true); }

// Loads the constant file from the uniforms (CONST values from `consts`), then runs.
bool execute(const Compiled& c, ShaderCore& core, const std::vector<Vec4>& consts = {}) {
  uint32_t row = 0, comp = 0;
  for (const gpu::ShaderUniform& u : c.binary->uniforms) {
    float value = 0;
    if (u.kind == gpu::ShaderUniform::Kind::Constant) value = u.index < consts.size() ? consts[u.index][u.component] : 0.0f;
    else if (u.kind == gpu::ShaderUniform::Kind::Literal) memcpy(&value, &u.bits, 4);
    core.c[row][comp] = value;
    if (++comp == 4) {
      comp = 0;
      ++row;
    }
  }
  const std::vector<uint32_t> w = c.words();
  return core.run(*g_arena, ArrayView<const uint32_t>(w.data(), w.size()));
}

Vec4 v4(float x, float y, float z, float w) {
  Vec4 v;
  v[0] = x; v[1] = y; v[2] = z; v[3] = w;
  return v;
}

const char* kFsHead = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL CONST[0..3]\nDCL TEMP[0..7]\nDCL SAMP[0]\n"
                      "IMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] FLT32 {3.0, 0.25, 100.0, -7.5}\n";

// Runs a pixel shader with IN[0] = a, IN[1] = b (GENERIC 0 and 1: R2 and R3) and CONST[0..3]; the colour export.
Vec4 run_fs(const std::string& body, const Vec4& a, const Vec4& b, bool* killed = nullptr, const std::vector<Vec4>& consts = {}) {
  const Compiled c = compile(std::string(kFsHead) + body + "99: END\n");
  if (c.error != ShaderError::None) {
    ++g_failed;
    return Vec4();
  }
  ShaderCore core;
  core.r[2] = a;
  core.r[3] = b;
  if (!execute(c, core, consts)) {
    printf("  the model could not run it\n");
    ++g_failed;
  }
  if (killed) *killed = core.killed;
  if (!core.exported[0]) {
    printf("  no colour export\n");
    ++g_failed;
  }
  return core.exports[0];
}

void test_arithmetic() {
  const Vec4 a = v4(1.5f, -2.25f, 0.75f, 4.0f), b = v4(-0.5f, 3.0f, 2.0f, 0.125f);
  const std::vector<Vec4> consts = {v4(1, 2, 3, 4), v4(-1, -2, -3, -4), v4(0.5f, 0.25f, 0.125f, 8), v4(10, 20, 30, 40)};
  struct Case {
    const char* body;
    float want[4];
  };
  const float lrp[4] = {a[0] * (b[0] - 1) + 1, a[1] * (b[1] - 2) + 2, a[2] * (b[2] - 3) + 3, a[3] * (b[3] - 4) + 4};
  const Case cases[] = {
      {"0: MOV OUT[0], IN[0]\n", {a[0], a[1], a[2], a[3]}},
      {"0: ADD OUT[0], IN[0], IN[1]\n", {a[0] + b[0], a[1] + b[1], a[2] + b[2], a[3] + b[3]}},
      {"0: SUB OUT[0], IN[0], IN[1].wzyx\n", {a[0] - b[3], a[1] - b[2], a[2] - b[1], a[3] - b[0]}},
      {"0: MUL OUT[0], IN[0], CONST[0]\n", {a[0] * 1, a[1] * 2, a[2] * 3, a[3] * 4}},
      {"0: MAD OUT[0], IN[0], IN[1], CONST[1]\n", {a[0] * b[0] - 1, a[1] * b[1] - 2, a[2] * b[2] - 3, a[3] * b[3] - 4}},
      {"0: MAX OUT[0], IN[0], IN[1]\n", {1.5f, 3.0f, 2.0f, 4.0f}},
      {"0: MIN OUT[0], IN[0], IN[1]\n", {-0.5f, -2.25f, 0.75f, 0.125f}},
      {"0: ABS OUT[0], IN[0]\n", {1.5f, 2.25f, 0.75f, 4.0f}},
      {"0: NEG OUT[0], IN[0]\n", {-1.5f, 2.25f, -0.75f, -4.0f}},
      {"0: MOV OUT[0], -|IN[0]|\n", {-1.5f, -2.25f, -0.75f, -4.0f}},
      {"0: MOV OUT[0], |CONST[1]|\n", {1, 2, 3, 4}},
      {"0: ADD OUT[0], -|CONST[1]|, |IMM[1]|\n", {2, -1.75f, 97, 3.5f}},
      {"0: FRC OUT[0], IN[0]\n", {0.5f, 0.75f, 0.75f, 0.0f}},
      {"0: FLR OUT[0], IN[0]\n", {1, -3, 0, 4}},
      {"0: CEIL OUT[0], IN[0]\n", {2, -2, 1, 4}},
      {"0: TRUNC OUT[0], IN[0]\n", {1, -2, 0, 4}},
      {"0: SSG OUT[0], IN[0]\n", {1, -1, 1, 1}},
      {"0: SSG OUT[0], IMM[0].wzyw\n", {0, -1, 1, 0}},
      {"0: RCP OUT[0], IN[1].zzzz\n", {0.5f, 0.5f, 0.5f, 0.5f}},
      {"0: RSQ OUT[0], IN[0].wwww\n", {0.5f, 0.5f, 0.5f, 0.5f}},
      {"0: SQRT OUT[0], IN[0].wwww\n", {2, 2, 2, 2}},
      {"0: EX2 OUT[0], IN[1].yyyy\n", {8, 8, 8, 8}},
      {"0: LG2 OUT[0], IN[0].wwww\n", {2, 2, 2, 2}},
      {"0: SIN OUT[0], IN[0].xxxx\n", {sinf(1.5f), sinf(1.5f), sinf(1.5f), sinf(1.5f)}},
      {"0: COS OUT[0], IN[0].yyyy\n", {cosf(-2.25f), cosf(-2.25f), cosf(-2.25f), cosf(-2.25f)}},
      {"0: POW OUT[0], IN[0].wwww, IN[1].xxxx\n", {0.5f, 0.5f, 0.5f, 0.5f}},
      {"0: DIV OUT[0], IN[0], IN[1]\n", {a[0] / b[0], a[1] / b[1], a[2] / b[2], a[3] / b[3]}},
      {"0: DP2 OUT[0], IN[0], IN[1]\n", {a[0] * b[0] + a[1] * b[1], a[0] * b[0] + a[1] * b[1], a[0] * b[0] + a[1] * b[1], a[0] * b[0] + a[1] * b[1]}},
      {"0: DP3 OUT[0], IN[0], IN[1]\n", {0.0f, 0.0f, 0.0f, 0.0f}},   // filled below
      {"0: DP4 OUT[0], IN[0], IN[1]\n", {0.0f, 0.0f, 0.0f, 0.0f}},
      {"0: XPD OUT[0], IN[0], IN[1]\n", {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0], 1.0f}},
      {"0: LRP OUT[0], IN[0], IN[1], CONST[0]\n", {lrp[0], lrp[1], lrp[2], lrp[3]}},
      {"0: CMP OUT[0], IN[0], IN[1], CONST[0]\n", {1, b[1], 3, 4}},
      {"0: SEQ OUT[0], IN[0], IN[0].xyxy\n", {1, 1, 0, 0}},
      {"0: SNE OUT[0], IN[0], IN[0].xyxy\n", {0, 0, 1, 1}},
      {"0: SGE OUT[0], IN[0], IN[1]\n", {1, 0, 0, 1}},
      {"0: SLT OUT[0], IN[0], IN[1]\n", {0, 1, 1, 0}},
      {"0: SGT OUT[0], IN[0], IN[1]\n", {1, 0, 0, 1}},
      {"0: SLE OUT[0], IN[0], IN[1]\n", {0, 1, 1, 0}},
      {"0: ADD_SAT OUT[0], IN[0], IN[1]\n", {1, 0.75f, 1, 1}},
      {"0: RCP_SAT OUT[0], IN[1].xxxx\n", {0, 0, 0, 0}},
      {"0: MOV OUT[0], IMM[1]\n", {3, 0.25f, 100, -7.5f}},
      {"0: MAD OUT[0], CONST[2], IMM[1].yyyy, CONST[3]\n", {10.125f, 20.0625f, 30.03125f, 42}},
      {"0: MOV TEMP[0], IN[0]\n1: MOV TEMP[0].yw, IN[1]\n2: MOV OUT[0], TEMP[0]\n", {a[0], b[1], a[2], b[3]}},
      {"0: MOV TEMP[0], IN[0]\n1: ADD TEMP[0].x, TEMP[0].yyyy, IMM[0].yyyy\n2: MOV OUT[0], TEMP[0]\n", {a[1] + 2, a[1], a[2], a[3]}},
  };
  for (const Case& cs : cases) {
    float want[4] = {cs.want[0], cs.want[1], cs.want[2], cs.want[3]};
    if (strstr(cs.body, "DP3")) for (float& w : want) w = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    if (strstr(cs.body, "DP4")) for (float& w : want) w = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    const Vec4 got = run_fs(cs.body, a, b, nullptr, consts);
    if (!near4(got, want[0], want[1], want[2], want[3])) {
      printf("FAILED: %s", cs.body);
      print4("got", got);
      printf("  expected (%g, %g, %g, %g)\n", want[0], want[1], want[2], want[3]);
      ++g_failed;
    }
  }
  // ROUND: to nearest, ties to even, against the host's nearbyintf.
  const float values[] = {0.5f, 1.5f, 2.5f, -0.5f, -1.5f, -2.5f, 2.4f, 2.6f, -2.6f, 3.0f, 0.0f, 7.5f};
  for (uint32_t i = 0; i + 3 < sizeof(values) / sizeof(values[0]); i += 4) {
    const Vec4 in = v4(values[i], values[i + 1], values[i + 2], values[i + 3]);
    const Vec4 got = run_fs("0: ROUND OUT[0], IN[0]\n", in, in);
    CHECK(near4(got, nearbyintf(in[0]), nearbyintf(in[1]), nearbyintf(in[2]), nearbyintf(in[3])));
    if (!near4(got, nearbyintf(in[0]), nearbyintf(in[1]), nearbyintf(in[2]), nearbyintf(in[3]))) print4("round", got);
  }
}

void test_control_flow() {
  const std::vector<Vec4> consts = {v4(0.5f, 0.5f, 0.5f, 0.5f), v4(1, 1, 1, 1), v4(0.25f, 0.25f, 0.25f, 0.25f), v4(2, 2, 2, 2)};
  const char* if_else = "0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: IF TEMP[0].xxxx\n2: MUL TEMP[1], IN[0], IMM[0].yyyy\n3: ELSE\n"
                        "4: ADD TEMP[1], IN[1], CONST[1]\n5: ENDIF\n6: MOV OUT[0], TEMP[1]\n";
  const Vec4 lo = v4(0.25f, 1, 2, 3), hi = v4(0.75f, 1, 2, 3), b = v4(10, 20, 30, 40);
  CHECK(near4(run_fs(if_else, lo, b, nullptr, consts), 0.5f, 2, 4, 6));
  CHECK(near4(run_fs(if_else, hi, b, nullptr, consts), 11, 21, 31, 41));
  const char* nested = "0: MOV TEMP[2], IN[0]\n1: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n2: IF TEMP[0].xxxx\n3: SLT TEMP[1], IN[1].yyyy, CONST[1].yyyy\n"
                       "4: IF TEMP[1].xxxx\n5: ADD TEMP[2], TEMP[2], IMM[0].xxxx\n6: ELSE\n7: SUB TEMP[2], TEMP[2], IMM[0].yyyy\n8: ENDIF\n"
                       "9: MUL TEMP[2], TEMP[2], IMM[0].yyyy\n10: ELSE\n11: SLT TEMP[1], CONST[2].zzzz, IN[0].zzzz\n12: IF TEMP[1].xxxx\n"
                       "13: MOV TEMP[2], IN[1]\n14: ENDIF\n15: ENDIF\n16: MOV OUT[0], TEMP[2]\n";
  const auto host = [](const Vec4& x, const Vec4& y) {
    Vec4 t = x;
    if (x[0] < 0.5f) {
      if (y[1] < 1) for (int i = 0; i < 4; ++i) t[i] += 0.5f;
      else for (int i = 0; i < 4; ++i) t[i] -= 2;
      for (int i = 0; i < 4; ++i) t[i] *= 2;
    } else if (0.25f < x[2]) {
      t = y;
    }
    return t;
  };
  const Vec4 xs[] = {v4(0.25f, 0, 0.1f, 1), v4(0.75f, 0, 0.1f, 1), v4(0.75f, 0, 0.5f, 1)};
  const Vec4 ys[] = {v4(5, 0.5f, 6, 7), v4(5, 1.5f, 6, 7)};
  for (const Vec4& x : xs) {
    for (const Vec4& y : ys) {
      const Vec4 want = host(x, y), got = run_fs(nested, x, y, nullptr, consts);
      if (!near4(got, want[0], want[1], want[2], want[3])) {
        print4("nested got", got);
        print4("expected", want);
        ++g_failed;
      }
    }
  }
  // KILL inside an IF, KILL_IF.
  bool killed = false;
  const char* discard = "0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: IF TEMP[0].xxxx\n2: KILL\n3: ENDIF\n4: MOV OUT[0], IN[1]\n";
  run_fs(discard, lo, b, &killed, consts);
  CHECK(killed);
  run_fs(discard, hi, b, &killed, consts);
  CHECK(!killed);
  run_fs("0: KILL_IF IN[0]\n1: MOV OUT[0], IN[1]\n", v4(1, 2, -0.5f, 3), b, &killed);
  CHECK(killed);
  run_fs("0: KILL_IF IN[0]\n1: MOV OUT[0], IN[1]\n", v4(1, 2, 0, 3), b, &killed);
  CHECK(!killed);
  const Compiled k = compile(std::string(kFsHead) + "0: KILL_IF IN[0]\n1: MOV OUT[0], IN[1]\n2: END\n");
  CHECK(k.binary->metadata.discards);
  // Unbalanced blocks.
  CHECK(compile(std::string(kFsHead) + "0: IF IN[0].xxxx\n1: MOV OUT[0], IN[0]\n2: END\n").error == ShaderError::Parse);
  CHECK(compile(std::string(kFsHead) + "0: ENDIF\n1: MOV OUT[0], IN[0]\n2: END\n").error == ShaderError::Parse);
  CHECK(compile(std::string(kFsHead) + "0: ELSE\n1: MOV OUT[0], IN[0]\n2: END\n").error == ShaderError::Parse);
}

void test_textures() {
  const std::string head = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL TEMP[0..3]\nDCL SAMP[0]\nDCL SAMP[1]\nDCL SAMP[2]\nDCL SAMP[3]\n"
                           "DCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[1], 3D, FLOAT\nDCL SVIEW[2], CUBE, FLOAT\nDCL SVIEW[3], 1D, FLOAT\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\n";
  const Compiled c = compile(head + "0: TEX TEMP[0], IN[0].yxzw, SAMP[0], 2D\n1: TEX TEMP[1].xyw, -IN[0], SAMP[1], 3D\n2: TXB TEMP[2], IN[0], SAMP[3], 1D\n"
                                    "3: TXL_SAT TEMP[3], IN[0].wzyx, SAMP[0], 2D\n4: ADD TEMP[0], TEMP[0], TEMP[1]\n5: ADD OUT[0], TEMP[0], TEMP[3]\n6: END\n");
  CHECK(c.error == ShaderError::None);
  ShaderCore core;
  core.r[2] = v4(0.25f, 0.5f, 0.75f, 3.0f);
  CHECK(execute(c, core));
  CHECK_EQ(core.fetches.size(), 4);
  if (core.fetches.size() == 4) {
    const TexLog& t0 = core.fetches[0];
    CHECK(t0.const_index == 0 && t0.dimension == isa::kDimension2d && t0.coord[0] == 0.5f && t0.coord[1] == 0.25f && t0.coord[2] == 0.75f && t0.use_comp_lod &&
          t0.use_reg_lod == 0);
    const TexLog& t1 = core.fetches[1];
    CHECK(t1.const_index == 1 && t1.dimension == isa::kDimension3d && t1.coord[0] == -0.25f && t1.coord[2] == -0.75f);
    const TexLog& t2 = core.fetches[2];
    CHECK(t2.const_index == 3 && t2.dimension == isa::kDimension1d && t2.use_reg_lod == 1 && t2.use_comp_lod && t2.lod == 3.0f);
    const TexLog& t3 = core.fetches[3];
    CHECK(t3.const_index == 0 && t3.use_reg_lod == 1 && !t3.use_comp_lod && t3.lod == 0.25f && t3.coord[0] == 3.0f);
  }
  CHECK_EQ(c.binary->metadata.samplers_used, 0xB);
  // TEMP[1].xyw: z keeps its value (0); TXL_SAT clamps (3, 0.75, 0.5, 0) to (1, 0.75, 0.5, 0).
  CHECK(near4(core.exports[0], 0.5f - 0.25f + 1, 0.25f - 0.5f + 0.75f, 0.75f + 0 + 0.5f, 0 + 1 + 0));

  // Cube: the face and the coordinates in [1, 2).
  const Compiled cube = compile(head + "0: TEX OUT[0], IN[0], SAMP[2], CUBE\n1: END\n");
  CHECK(cube.error == ShaderError::None);
  struct Dir {
    float x, y, z, face;
  };
  const Dir dirs[] = {{1, 0.5f, -0.25f, 0}, {-1, 0.25f, 0.5f, 1}, {0.25f, 1, 0.5f, 2}, {0.5f, -1, 0.25f, 3}, {0.25f, -0.5f, 1, 4}, {0.5f, 0.25f, -1, 5}};
  for (const Dir& d : dirs) {
    ShaderCore k;
    k.r[2] = v4(d.x, d.y, d.z, 0);
    CHECK(execute(cube, k));
    CHECK(k.fetches.size() == 1 && k.fetches[0].dimension == isa::kDimensionCube && k.fetches[0].const_index == 2);
    if (k.fetches.size() != 1) continue;
    CHECK_EQ(static_cast<uint32_t>(k.fetches[0].coord[2]), static_cast<uint32_t>(d.face));
    CHECK(k.fetches[0].coord[0] >= 1.0f && k.fetches[0].coord[0] < 2.0f && k.fetches[0].coord[1] >= 1.0f && k.fetches[0].coord[1] < 2.0f);
  }
  // A vertex-shader sampler reads constant 16 + i, with no computed LOD.
  const Compiled vs = compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[1]\nDCL SVIEW[1], 2D, FLOAT\n0: TXL OUT[0], IN[0], SAMP[1], 2D\n1: END\n");
  CHECK(vs.error == ShaderError::None);
  ShaderCore v;
  v.attributes[60] = v4(0.5f, 0.5f, 0, 2);
  CHECK(execute(vs, v));
  CHECK(v.fetches.size() == 1 && v.fetches[0].const_index == 17 && !v.fetches[0].use_comp_lod && v.fetches[0].lod == 2.0f);
  CHECK(compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[4]\n0: TEX OUT[0], IN[0], SAMP[4], 2D\n1: END\n").error == ShaderError::TooLarge);
  CHECK(compile("FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D_ARRAY, FLOAT\n0: TEX OUT[0], IN[0], SAMP[0], 2D_ARRAY\n1: END\n")
            .error == ShaderError::Unsupported);
}

void test_vertex_shader() {
  const char* text = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL IN[3]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[3]\nDCL OUT[2], COLOR[1]\nDCL OUT[3], PSIZE\n"
                     "DCL CONST[0..1]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\n"
                     "0: MAD OUT[0], IN[0], CONST[0], CONST[1]\n1: MUL OUT[1], IN[3], IMM[0].yyyy\n2: MOV OUT[2], -IN[0].wzyx\n3: MOV OUT[3].x, IMM[0].yyyy\n4: END\n";
  const Compiled c = compile(text);
  CHECK(c.error == ShaderError::None);
  ShaderCore core;
  core.attributes[60] = v4(1, 2, 3, 4);        // stream 0: slot 20, sub-slot 0
  core.attributes[63] = v4(-1, -2, -3, -4);    // stream 3: slot 21, sub-slot 0
  core.attributes[61] = v4(99, 99, 99, 99);    // stream 1: never fetched
  CHECK(execute(c, core, {v4(2, 2, 2, 2), v4(0.5f, 0.5f, 0.5f, 0.5f)}));
  CHECK(core.exported[62] && near4(core.exports[62], 2.5f, 4.5f, 6.5f, 8.5f));
  CHECK(core.exported[63] && near(core.exports[63][0], 2.0f));
  CHECK(core.exported[5] && near4(core.exports[5], -2, -4, -6, -8));   // GENERIC[3] -> 5
  CHECK(core.exported[1] && near4(core.exports[1], -4, -3, -2, -1));   // COLOR[1] -> 1
  const gpu::ShaderMetadata& m = c.binary->metadata;
  CHECK_EQ(m.attributes_used, 0x9);
  CHECK(m.inputs[0].location == 0 && m.inputs[1].location == gpu::ShaderLink::kNoLocation && m.inputs[3].location == 3);
  CHECK(m.outputs[0].location == gpu::ShaderLink::kNoLocation && m.outputs[1].location == 5 && m.outputs[2].location == 1);
  CHECK_EQ(m.target[kTargetParameters], 6);
  CHECK_EQ(m.target[kTargetExportMode], 2);
  CHECK_EQ(m.target[kTargetFetchSlot + 1], kNoFetch);
  CHECK_EQ(m.target[kTargetFetchSlot + 4], kNoFetch);
  // The fetch slots name the fetches, and patching one changes what is read.
  std::vector<uint32_t> w = c.words();
  Program p(*g_arena);
  CHECK(isa::decode_program(ArrayView<const uint32_t>(w.data(), w.size()), p) == isa::ProgramError::None);
  const uint32_t s0 = m.target[kTargetFetchSlot + 0], s3 = m.target[kTargetFetchSlot + 3];
  CHECK(s0 >= p.cf_slots && s0 - p.cf_slots < p.slots.count() && p.slots[s0 - p.cf_slots].kind == SlotKind::VertexFetch);
  CHECK(s3 >= p.cf_slots && s3 - p.cf_slots < p.slots.count() && p.slots[s3 - p.cf_slots].vertex.const_index == 21);
  isa::VertexFetchFormat patch;
  patch.format = 6;   // FMT_8_8_8_8
  patch.dst_swizzle = isa::fetch_dst_swizzle(0, 1, 2, 3);
  patch.stride = 4;
  patch.const_index = 20;
  patch.const_index_sel = 2;   // stream 2
  CHECK(isa::patch_vertex_fetch(ArrayView<uint32_t>(w.data(), w.size()), s0, patch));
  CHECK_EQ(m.target[kTargetRegsField], static_cast<uint32_t>(m.vector_registers - 1));
  CHECK_EQ(m.target[kTargetCfSlots], p.cf_slots);
  CHECK_EQ(m.code_bytes, w.size() * 4);

  // Without parameter outputs: parameter 0 = the position; without POSITION: refused.
  const Compiled bare = compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n");
  CHECK(bare.error == ShaderError::None);
  ShaderCore b;
  b.attributes[60] = v4(1, 2, 3, 4);
  CHECK(execute(bare, b));
  CHECK(b.exported[0] && near4(b.exports[0], 1, 2, 3, 4) && near4(b.exports[62], 1, 2, 3, 4));
  CHECK_EQ(bare.binary->metadata.target[kTargetParameters], 1);
  CHECK_EQ(bare.binary->metadata.target[kTargetExportMode], 0);
  CHECK(compile("VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: END\n").error == ShaderError::Unsupported);
  CHECK(compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], FOG\n0: MOV OUT[0], IN[0]\n1: END\n").error == ShaderError::Unsupported);
  CHECK(compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[14]\n0: MOV OUT[0], IN[0]\n1: END\n").error == ShaderError::Unsupported);
  CHECK(compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: KILL\n1: MOV OUT[0], IN[0]\n2: END\n").error == ShaderError::Unsupported);
}

void test_fragment_linkage() {
  const char* text = "FRAG\nDCL IN[0], GENERIC[5], PERSPECTIVE\nDCL IN[1], COLOR[0], CONSTANT\nDCL OUT[0], COLOR\nDCL OUT[1], POSITION\n"
                     "0: ADD OUT[0], IN[0], IN[1]\n1: MOV OUT[1].z, IN[0].xxxx\n2: END\n";
  const Compiled c = compile(text);
  CHECK(c.error == ShaderError::None);
  ShaderCore core;
  core.r[7] = v4(0.25f, 1, 2, 3);   // GENERIC[5] -> 7
  core.r[0] = v4(1, 1, 1, 1);       // COLOR[0] -> 0
  CHECK(execute(c, core));
  CHECK(near4(core.exports[0], 1.25f, 2, 3, 4));
  CHECK(core.exported[61] && near(core.exports[61][0], 0.25f));
  const gpu::ShaderMetadata& m = c.binary->metadata;
  CHECK(m.inputs[0].location == 7 && m.inputs[1].location == 0 && m.inputs[1].flat);
  CHECK(m.writes_depth && m.color_outputs == 1);
  CHECK_EQ(m.target[kTargetFlatInputs], 0x1);
  CHECK_EQ(m.target[kTargetParameters], 8);
  // No colour written: colour 0 is exported as zero.
  const Compiled empty = compile("FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: END\n");
  CHECK(empty.error == ShaderError::None);
  ShaderCore e;
  e.exports[0] = v4(9, 9, 9, 9);
  CHECK(execute(empty, e) && e.exported[0] && near4(e.exports[0], 0, 0, 0, 0));
  // Refused inputs and outputs.
  CHECK(compile("FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR[1]\n0: MOV OUT[0], IN[0]\n1: END\n").error == ShaderError::Unsupported);
  CHECK(compile("FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: END\n").error == ShaderError::Unsupported);
  CHECK(compile("FRAG\nDCL IN[0], FOG\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n").error == ShaderError::Unsupported);
}

// gl_FragCoord and FACE from the param input R(n) (n = the interpolated inputs).
void test_param_input() {
  gpu::ShaderOptions a22x;
  a22x.target_revision = kRevisionA22x;
  const std::string coord = "FRAG\nDCL IN[0], POSITION\nDCL IN[1], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n"
                            "0: MOV OUT[0].xy, IN[0].xyxy\n1: MOV OUT[0].zw, IN[1]\n2: END\n";
  for (const bool a20x : {true, false}) {
    const Compiled c = compile(coord, a20x ? gpu::ShaderOptions() : a22x);
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    const gpu::ShaderMetadata& m = c.binary->metadata;
    CHECK_EQ(m.target[kTargetParamGen], 1);
    CHECK_EQ(m.target[kTargetParameters], 3);   // GENERIC[0] is location 2: R0-R2 interpolated, R3 the param input
    CHECK_EQ(m.inputs[0].location, gpu::ShaderLink::kNoLocation);
    CHECK_EQ(m.inputs[1].location, 2);
    CHECK_EQ(m.target[kTargetFlatInputs], 0);
    for (const bool back : {false, true}) {
      ShaderCore core;
      core.r[2] = v4(0.25f, 0.5f, 0.75f, 1.0f);
      core.preload_param(3, 10, 7, back);
      core.c[kPsTileOffsetRow] = v4(32, 64, 0, 0);   // the A20x tile origin; never read on A22x
      CHECK(execute(c, core) && core.exported[0]);
      const float x = a20x ? 42.5f : 10.5f, y = a20x ? 71.5f : 7.5f;
      CHECK(near4(core.exports[0], x, y, 0.75f, 1.0f));
      if (!near4(core.exports[0], x, y, 0.75f, 1.0f)) print4("gl_FragCoord", core.exports[0]);
    }
  }
  // FACE: +1 front, -1 back, (., 0, 0, 1); a zero x keeps its sign through RECIP_IEEE.
  const Compiled face = compile("FRAG\nDCL IN[0], FACE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n");
  CHECK(face.error == ShaderError::None && face.binary->metadata.target[kTargetParamGen] == 1 && face.binary->metadata.target[kTargetParameters] == 0);
  struct FaceCase {
    float x;
    bool back;
    float want;
  };
  for (const FaceCase& fc : {FaceCase{5, false, 1}, FaceCase{5, true, -1}, FaceCase{0, false, 1}, FaceCase{0, true, -1}, FaceCase{1023, true, -1}}) {
    ShaderCore core;
    core.preload_param(0, fc.x, 3, fc.back);
    CHECK(execute(face, core) && near4(core.exports[0], fc.want, 0, 0, 1));
    if (!near4(core.exports[0], fc.want, 0, 0, 1)) print4("FACE", core.exports[0]);
  }
  // Both, after the highest location that leaves R15 for the param input (GENERIC[12] is location 14), with the facing value used in arithmetic.
  const Compiled both = compile("FRAG\nDCL IN[0], GENERIC[12], PERSPECTIVE\nDCL IN[1], FACE\nDCL IN[2], POSITION\nDCL OUT[0], COLOR\nDCL TEMP[0]\n"
                                "0: MUL TEMP[0].x, IN[1].xxxx, IN[2].yyyy\n1: MOV TEMP[0].yzw, IN[0]\n2: MOV OUT[0], TEMP[0]\n3: END\n", a22x);
  CHECK(both.error == ShaderError::None && both.binary->metadata.target[kTargetParameters] == 15);
  if (both.error == ShaderError::None) {
    ShaderCore core;
    core.r[14] = v4(1, 2, 3, 4);
    core.preload_param(15, 0, 20, true);
    CHECK(execute(both, core) && near4(core.exports[0], -20.5f, 2, 3, 4));
  }
  // No register left for it: location 15 (GENERIC[13]) is interpolated.
  CHECK(compile_quiet("FRAG\nDCL IN[0], GENERIC[13], PERSPECTIVE\nDCL IN[1], FACE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[1]\n1: END\n").error ==
        ShaderError::TooLarge);
  // gl_FragCoord.z and .w have no documented source: reading them is refused; x and y alone (whatever the unused channels name) are not.
  const char* kHead = "FRAG\nDCL IN[0], POSITION\nDCL OUT[0], COLOR\nDCL TEMP[0]\n";
  const char* refused[] = {"0: MOV OUT[0], IN[0]\n", "0: MOV OUT[0].x, IN[0].zzzz\n", "0: DP4 OUT[0], IN[0], IN[0]\n", "0: DP3 OUT[0], IN[0].xyww, IN[0]\n",
                           "0: RCP OUT[0], IN[0].wxyz\n", "0: ADD OUT[0].w, IN[0], IN[0]\n"};
  for (const char* body : refused) CHECK(compile_quiet(std::string(kHead) + body + "1: END\n").error == ShaderError::Unsupported);
  const char* accepted[] = {"0: MOV OUT[0].xy, IN[0]\n", "0: DP2 OUT[0], IN[0], IN[0]\n", "0: RCP OUT[0], IN[0].yzwx\n", "0: MOV OUT[0].zw, IN[0].xxxy\n",
                            "0: DP3 OUT[0], IN[0].xyxw, IN[0].yxyz\n"};
  for (const char* body : accepted) CHECK(compile(std::string(kHead) + body + "1: END\n").error == ShaderError::None);
  // One POSITION and one FACE, index 0.
  CHECK(compile_quiet("FRAG\nDCL IN[0], POSITION\nDCL IN[1], POSITION\nDCL OUT[0], COLOR\n0: MOV OUT[0].xy, IN[1]\n1: END\n").error == ShaderError::Unsupported);
  CHECK(compile_quiet("FRAG\nDCL IN[0], FACE\nDCL IN[1], FACE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[1]\n1: END\n").error == ShaderError::Unsupported);
  CHECK(compile_quiet("FRAG\nDCL IN[0], POSITION[1]\nDCL OUT[0], COLOR\n0: MOV OUT[0].xy, IN[0]\n1: END\n").error == ShaderError::Unsupported);
  // Programs without the param input do not ask for it.
  const Compiled plain = compile("FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n");
  CHECK(plain.error == ShaderError::None && plain.binary->metadata.target[kTargetParamGen] == 0);
}

void test_constants_and_limits() {
  // 62 constants and 4 immediates: logical rows 62, 63 and the next ones skip 64-66.
  std::string text = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL CONST[0..61]\n";
  text += "IMM[0] FLT32 {1.0, 2.0, 3.0, 4.0}\nIMM[1] FLT32 {5.0, 6.0, 7.0, 8.0}\nIMM[2] FLT32 {9.0, 10.0, 11.0, 12.0}\nIMM[3] UINT32 {1, 2, 3, 4}\n";
  text += "0: ADD TEMP[0], CONST[61], IMM[2]\n1: ADD OUT[0], TEMP[0], IMM[1]\n2: END\n";
  text.insert(text.find("DCL CONST"), "DCL TEMP[0]\n");
  const Compiled c = compile(text);
  CHECK(c.error == ShaderError::None);
  const gpu::ShaderMetadata& m = c.binary->metadata;
  CHECK_EQ(m.constant_rows, 70);   // 62 + 4 immediates + internal = 67 logical rows, +3 reserved
  CHECK_EQ(m.uniform_count, 280);
  CHECK_EQ(c.binary->uniforms.count(), 280);
  const auto u = [&](uint32_t row, uint32_t comp) { return c.binary->uniforms[row * 4 + comp]; };
  CHECK(u(61, 2).kind == gpu::ShaderUniform::Kind::Constant && u(61, 2).index == 61 && u(61, 2).component == 2);
  CHECK(u(62, 0).kind == gpu::ShaderUniform::Kind::Literal && u(62, 0).bits == 0x3F800000u);
  CHECK(u(63, 3).bits == 0x41000000u);   // 8.0
  CHECK(u(64, 0).kind == gpu::ShaderUniform::Kind::Target && u(64, 0).bits == 64 && u(66, 3).bits == 66);
  CHECK(u(67, 1).kind == gpu::ShaderUniform::Kind::Literal && u(67, 1).bits == 0x41200000u);   // IMM[2].y = 10
  CHECK(u(68, 3).bits == 4);   // IMM[3] UINT32 bits
  CHECK(u(69, 1).bits == 0x3F800000u && u(69, 3).bits == 0x3FC00000u);   // the internal row
  std::vector<Vec4> consts(62);
  consts[61] = v4(100, 200, 300, 400);
  ShaderCore core;
  CHECK(execute(c, core, consts));
  CHECK(near4(core.exports[0], 114, 216, 318, 420));

  // Limits: registers, constant rows, slots, max_code_bytes.
  CHECK(compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..60]\n0: MOV OUT[0], IN[0]\n1: END\n").error == ShaderError::TooLarge);
  std::string many_imm = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0..63]\n";
  for (int i = 0; i < 62; ++i) many_imm += "IMM[" + std::to_string(i) + "] FLT32 {1.0, 2.0, 3.0, 4.0}\n";
  many_imm += "0: MOV OUT[0], IN[0]\n1: END\n";
  CHECK(compile(many_imm).error == ShaderError::TooLarge);
  std::string long_program = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0]\n";
  for (int i = 0; i < 400; ++i) long_program += std::to_string(i) + ": ADD TEMP[0], TEMP[0], IN[0]\n";
  long_program += "400: MOV OUT[0], TEMP[0]\n401: END\n";
  CHECK(compile(long_program).error == ShaderError::TooLarge);
  gpu::ShaderOptions small;
  small.max_code_bytes = 16;
  CHECK(compile("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n", small).error == ShaderError::TooLarge);
  std::string deep = std::string(kFsHead);
  for (int i = 0; i < 17; ++i) deep += "IF IN[0].xxxx\n";
  for (int i = 0; i < 17; ++i) deep += "ENDIF\n";
  deep += "MOV OUT[0], IN[0]\nEND\n";
  const Compiled d = compile(deep);
  CHECK(d.error == ShaderError::TooLarge || d.error == ShaderError::Parse);
}

void test_refusals_and_backend() {
  // Integer and mask operations, UIF.
  const char* ints[] = {"0: UADD TEMP[0], IN[0], IN[1]\n", "0: FSLT TEMP[0], IN[0], IN[1]\n", "0: F2I TEMP[0], IN[0]\n", "0: UIF IN[0].xxxx\n1: ENDIF\n",
                        "0: AND TEMP[0], IN[0], IN[1]\n", "0: UCMP TEMP[0], IN[0], IN[1], IN[0]\n"};
  for (const char* body : ints) {
    const Compiled c = compile(std::string(kFsHead) + body + "98: MOV OUT[0], IN[0]\n99: END\n");
    CHECK(c.error == ShaderError::Unsupported);
    CHECK(c.binary->line != 0);
  }
  // The backend: stages, parse errors, the parsed form of the other stage.
  AdrenoA2xxShaderBackend backend(*g_arena);
  CHECK(backend.supports(gpu::ShaderBackendStage::Vertex) && backend.supports(gpu::ShaderBackendStage::Fragment));
  CHECK(!backend.supports(gpu::ShaderBackendStage::Compute) && !backend.supports(gpu::ShaderBackendStage::Geometry));
  gpu::ShaderBinary out(*g_arena);
  gpu::ShaderSource src;
  src.stage = gpu::ShaderBackendStage::Compute;
  src.text = StringView("VERT\nDCL OUT[0], POSITION\n0: END\n");
  CHECK(backend.compile(src, gpu::ShaderOptions(), out) == ShaderError::BadArgument);
  src.stage = gpu::ShaderBackendStage::Fragment;
  CHECK(backend.compile(src, gpu::ShaderOptions(), out) == ShaderError::BadArgument);
  src.stage = gpu::ShaderBackendStage::Vertex;
  src.text = StringView("VERT\nDCL OUT[0], POSITION\n0: FROB OUT[0]\n1: END\n");
  CHECK(backend.compile(src, gpu::ShaderOptions(), out) == ShaderError::Parse);
  src.text = StringView();
  CHECK(backend.compile(src, gpu::ShaderOptions(), out) == ShaderError::BadArgument);
  CHECK(link_location(gcn::TgsiSemantic::Color, 1) == 1 && link_location(gcn::TgsiSemantic::Generic, 13) == 15);
  CHECK(link_location(gcn::TgsiSemantic::Color, 2) == gpu::ShaderLink::kNoLocation && link_location(gcn::TgsiSemantic::Fog, 0) == gpu::ShaderLink::kNoLocation);
  CHECK(constant_row(63) == 63 && constant_row(64) == 67);

  // Mutated and truncated programs: never a crash; whatever compiles decodes and runs on the model.
  const std::string base = std::string(kFsHead) + "0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: IF TEMP[0].xxxx\n2: TEX TEMP[1], IN[0], SAMP[0], 2D\n3: ELSE\n"
                           "4: DIV TEMP[1], IN[1], CONST[1]\n5: ENDIF\n6: LRP OUT[0], IN[0], TEMP[1], IMM[1]\n7: END\n";
  static const char kAlphabet[] = "0123456789[].,-|xyzwTEMPINOUTCONSTIMMADDMULSAMPIFELSEENDIFTEXKILL\n ";
  uint32_t seed = 12345, compiled = 0;
  for (uint32_t round = 0; round < 3000; ++round) {
    std::string text = base.substr(0, round % 7 == 0 ? (seed >> 8) % base.size() : base.size());
    for (uint32_t k = 0; k < 1 + round % 4 && !text.empty(); ++k) {
      seed = seed * 1103515245u + 12345u;
      text[(seed >> 8) % text.size()] = kAlphabet[(seed >> 20) % (sizeof(kAlphabet) - 1)];
    }
    const Compiled c = compile_quiet(text);
    if (c.error != ShaderError::None) continue;
    ++compiled;
    ShaderCore core;
    CHECK(execute(c, core));
  }
  CHECK(compiled > 0);

  // Memory failure at every allocation: an error, nothing kept.
  const uint64_t heap = g_arena->live_heap_allocations();
  const std::string text = std::string(kFsHead) + "0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: IF TEMP[0].xxxx\n2: DIV TEMP[1], IN[0], IN[1]\n3: ENDIF\n4: MOV OUT[0], TEMP[1]\n5: END\n";
  bool done = false;
  for (uint32_t n = 0; n < 400 && !done; ++n) {
    gpu::ShaderBinary b(*g_arena);
    gpu::ShaderSource s;
    s.stage = gpu::ShaderBackendStage::Fragment;
    s.text = StringView(text.c_str(), text.size());
    g_arena->fail_after(n);
    const ShaderError e = backend.compile(s, gpu::ShaderOptions(), b);
    g_arena->clear_failures();
    done = e == ShaderError::None;
    if (!done) CHECK(e == ShaderError::OutOfMemory || e == ShaderError::Parse);
  }
  CHECK(done);
  CHECK_EQ(g_arena->live_heap_allocations(), heap);
}

}  // namespace

int main() {
  DmaArena arena;
  g_arena = &arena;
  const uint64_t heap = arena.live_heap_allocations();
  test_arithmetic();
  test_control_flow();
  test_textures();
  test_vertex_shader();
  test_fragment_linkage();
  test_param_input();
  test_constants_and_limits();
  test_refusals_and_backend();
  CHECK_EQ(arena.live_heap_allocations(), heap);
  if (g_failed) {
    printf("AdrenoA2xxCompilerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxCompilerTest: all passed\n");
  return 0;
}
