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

// Host test of the TGSI to PP compiler (MaliUtgardPpCompiler): fragment programs compiled, checked with check_pp_program, run on the PP model
// (FakeMaliUtgardPpShader.hpp) and compared with the same arithmetic on the host: every float operation, modifiers and saturation, swizzles and write
// masks, immediates as float16 constants and CONST rows as uniform loads (several in one TGSI instruction), IF / ELSE / ENDIF nested, KILL and
// KILL_IF, the texture loads (2D, 3D, 1D, cube, TXB, TXL), gl_FragCoord, FACE, COLOR[1] and the depth output, the metadata and target words, the
// register limit, every refusal, the float16 conversion, the backend interface and memory failure at every allocation.
#include <math.h>
#include <stdio.h>
#include <memory>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliUtgardPpShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPpCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPpIsa.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;
using drivertest::DmaArena;
using drivertest::PpFragmentInputs;
using drivertest::PpFragmentResult;
using drivertest::PpSampleRequest;
using drivertest::PpShaderModel;
using drivertest::PpVec4;
using gpu::ShaderError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

DmaArena* g_arena = nullptr;

PpVec4 v4(float x, float y, float z, float w) {
  PpVec4 v;
  v[0] = x, v[1] = y, v[2] = z, v[3] = w;
  return v;
}
bool near(float a, float b) { return fabsf(a - b) <= 2e-3f * (1.0f + fabsf(b)) || (isnan(a) && isnan(b)) || (isinf(a) && a == b); }
bool near4(const PpVec4& v, const PpVec4& e) { return near(v[0], e[0]) && near(v[1], e[1]) && near(v[2], e[2]) && near(v[3], e[3]); }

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
  uint32_t target(uint32_t word) const { return binary->metadata.target[word]; }
};

Compiled compile(const std::string& text, const gpu::ShaderOptions& options = gpu::ShaderOptions()) {
  Compiled c(*g_arena);
  MaliUtgardShaderBackend backend(*g_arena);
  gpu::ShaderSource s;
  s.stage = gpu::ShaderBackendStage::Fragment;
  s.text = StringView(text.c_str(), text.size());
  c.error = backend.compile(s, options, *c.binary);
  if (c.error == ShaderError::None) {
    const std::vector<uint32_t> w = c.words();
    PpProgramIssue issue;
    CHECK(check_pp_program(ArrayView<const uint32_t>(w.data(), w.size()), &issue));
    CHECK(c.binary->metadata.code_bytes == w.size() * 4);
    CHECK(c.target(pp_target::kFirstInstructionWords) == pp_first_instruction_words(ArrayView<const uint32_t>(w.data(), w.size())));
  }
  return c;
}

const char* kHead = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL CONST[0..3]\nDCL TEMP[0..7]\n"
                    "DCL SAMP[0]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] FLT32 {3.0, 0.25, 100.0, -7.5}\n";

const PpVec4 kA = v4(1.5f, -2.25f, 0.75f, 4.0f), kB = v4(-0.5f, 3.0f, 0.75f, -6.0f);
const std::vector<PpVec4> kConsts = {v4(0.25f, -1.0f, 8.0f, 0.5f), v4(2.0f, 3.0f, -4.0f, 1.0f), v4(10.0f, 20.0f, 30.0f, 40.0f), v4(0.125f, 0.0625f, 0.03125f, 2.0f)};

PpFragmentInputs inputs(const PpVec4& a, const PpVec4& b) {
  PpFragmentInputs in;
  in.varyings = {a, b};
  in.uniforms = kConsts;
  return in;
}

// Runs `body` with IN[0] = a, IN[1] = b; the colour output register.
PpVec4 run(const std::string& body, const PpVec4& a, const PpVec4& b, PpFragmentResult* result = nullptr, const PpFragmentInputs* custom = nullptr,
           const std::string& head = kHead) {
  const Compiled c = compile(head + body + "99: END\n");
  if (c.error != ShaderError::None) {
    printf("  compile failed: %s (%s)\n", gpu::shader_error_name(c.error), c.binary->message);
    ++g_failed;
    return PpVec4();
  }
  const PpFragmentResult r = PpShaderModel::run(c.words(), custom ? *custom : inputs(a, b));
  if (!r.ok) {
    printf("  run failed: %s\n", r.error);
    ++g_failed;
  }
  if (result) *result = r;
  return r.regs[c.target(pp_target::kColorRegister) % 12];
}

void expect(const char* body, const PpVec4& expected, int line) {
  const PpVec4 got = run(body, kA, kB);
  if (!near4(got, expected)) {
    printf("FAILED line %d: %s  got (%g, %g, %g, %g), expected (%g, %g, %g, %g)\n", line, body, got[0], got[1], got[2], got[3], expected[0], expected[1],
           expected[2], expected[3]);
    ++g_failed;
  }
}

float sat(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

void test_float16() {
  CHECK_EQ(float32_to_float16(0x3F800000u), 0x3C00u);   // 1.0
  CHECK_EQ(float32_to_float16(0x3F000000u), 0x3800u);   // 0.5
  CHECK_EQ(float32_to_float16(0xC0000000u), 0xC000u);   // -2.0
  CHECK_EQ(float32_to_float16(0x00000000u), 0x0000u);
  CHECK_EQ(float32_to_float16(0x80000000u), 0x8000u);   // -0
  CHECK_EQ(float32_to_float16(0x477FE000u), 0x7BFFu);   // 65504, the largest
  CHECK_EQ(float32_to_float16(0x477FF000u), 0x7C00u);   // 65520 rounds to infinity
  CHECK_EQ(float32_to_float16(0x7F800000u), 0x7C00u);   // infinity
  CHECK_EQ(float32_to_float16(0x7FC00000u), 0x7E00u);   // quiet NaN
  CHECK_EQ(float32_to_float16(0x33800000u), 0x0001u);   // 2^-24, the smallest subnormal
  CHECK_EQ(float32_to_float16(0x33000000u), 0x0000u);   // 2^-25: the tie goes to even (0)
  CHECK_EQ(float32_to_float16(0x33C00000u), 0x0002u);   // 1.5 x 2^-24: the tie goes to even (2)
  CHECK_EQ(float32_to_float16(0x38800000u), 0x0400u);   // 2^-14, the smallest normal
  CHECK_EQ(float32_to_float16(0x3F801000u), 0x3C00u);   // 1 + 2^-11: tie to even
  CHECK_EQ(float32_to_float16(0x3F803000u), 0x3C02u);   // 1 + 3 x 2^-11: tie to even (up)
  CHECK_EQ(float32_to_float16(0x3F801001u), 0x3C01u);   // just above the tie
  CHECK_EQ(float32_to_float16(0x2E000000u), 0x0000u);   // 2^-35: zero
  // Every float16 converted to float32 and back is itself.
  for (uint32_t h = 0; h < 0x10000; ++h) {
    if ((h & 0x7C00) == 0x7C00 && (h & 0x3FF)) continue;   // NaNs
    const float f = PpShaderModel::half_to_float(static_cast<uint16_t>(h));
    uint32_t bits;
    memcpy(&bits, &f, 4);
    if (float32_to_float16(bits) != h) {
      printf("FAILED: half 0x%04x\n", h);
      ++g_failed;
      break;
    }
  }
}

void test_arithmetic() {
  const PpVec4 a = kA, b = kB;
  auto each = [&](float (*f)(float, float)) { return v4(f(a[0], b[0]), f(a[1], b[1]), f(a[2], b[2]), f(a[3], b[3])); };
  expect("0: MOV OUT[0], IN[0]\n", a, __LINE__);
  expect("0: ADD OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return x + y; }), __LINE__);
  expect("0: SUB OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return x - y; }), __LINE__);
  expect("0: MUL OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return x * y; }), __LINE__);
  expect("0: MAD OUT[0], IN[0], IN[1], IN[0]\n", each([](float x, float y) { return x * y + x; }), __LINE__);
  expect("0: MAX OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return x > y ? x : y; }), __LINE__);
  expect("0: MIN OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return x < y ? x : y; }), __LINE__);
  expect("0: SLT OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return x < y ? 1.0f : 0.0f; }), __LINE__);
  expect("0: SLE OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return x <= y ? 1.0f : 0.0f; }), __LINE__);
  expect("0: SGT OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return x > y ? 1.0f : 0.0f; }), __LINE__);
  expect("0: SGE OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return x >= y ? 1.0f : 0.0f; }), __LINE__);
  expect("0: SEQ OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return x == y ? 1.0f : 0.0f; }), __LINE__);
  expect("0: SNE OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return x != y ? 1.0f : 0.0f; }), __LINE__);
  expect("0: ABS OUT[0], IN[1]\n", v4(0.5f, 3, 0.75f, 6), __LINE__);
  expect("0: NEG OUT[0], IN[1]\n", v4(0.5f, -3, -0.75f, 6), __LINE__);
  expect("0: FRC OUT[0], IN[0]\n", v4(0.5f, 0.75f, 0.75f, 0), __LINE__);
  expect("0: FLR OUT[0], IN[0]\n", v4(1, -3, 0, 4), __LINE__);
  expect("0: CEIL OUT[0], IN[0]\n", v4(2, -2, 1, 4), __LINE__);
  expect("0: TRUNC OUT[0], IN[0]\n", v4(1, -2, 0, 4), __LINE__);
  expect("0: ROUND OUT[0], IN[0]\n", v4(2, -2, 1, 4), __LINE__);
  expect("0: SSG OUT[0], IN[1]\n", v4(-1, 1, 1, -1), __LINE__);
  expect("0: SSG OUT[0], IMM[0].wzyw\n", v4(0, -1, 1, 0), __LINE__);
  expect("0: RCP OUT[0], IN[0].wwww\n", v4(0.25f, 0.25f, 0.25f, 0.25f), __LINE__);
  expect("0: RCP OUT[0].y, IN[0].wwww\n", v4(0, 0.25f, 0, 0), __LINE__);
  expect("0: RSQ OUT[0], IN[0].wwww\n", v4(0.5f, 0.5f, 0.5f, 0.5f), __LINE__);
  expect("0: SQRT OUT[0], IN[0].wwww\n", v4(2, 2, 2, 2), __LINE__);
  expect("0: EX2 OUT[0], IN[0].xxxx\n", v4(exp2f(1.5f), exp2f(1.5f), exp2f(1.5f), exp2f(1.5f)), __LINE__);
  expect("0: LG2 OUT[0], IN[0].wwww\n", v4(2, 2, 2, 2), __LINE__);
  expect("0: POW OUT[0], IN[0].wwww, IN[0].xxxx\n", v4(8, 8, 8, 8), __LINE__);
  expect("0: SIN OUT[0], IN[0].xxxx\n", v4(sinf(1.5f), sinf(1.5f), sinf(1.5f), sinf(1.5f)), __LINE__);
  expect("0: COS OUT[0], IN[0].zzzz\n", v4(cosf(0.75f), cosf(0.75f), cosf(0.75f), cosf(0.75f)), __LINE__);
  expect("0: DIV OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return x / y; }), __LINE__);
  expect("0: LRP OUT[0], IMM[1].yyyy, IN[0], IN[1]\n", each([](float x, float y) { return 0.25f * x + 0.75f * y; }), __LINE__);
  const float dp2 = a[0] * b[0] + a[1] * b[1], dp3 = dp2 + a[2] * b[2], dp4 = dp3 + a[3] * b[3];
  expect("0: DP2 OUT[0], IN[0], IN[1]\n", v4(dp2, dp2, dp2, dp2), __LINE__);
  expect("0: DP3 OUT[0], IN[0], IN[1]\n", v4(dp3, dp3, dp3, dp3), __LINE__);
  expect("0: DP4 OUT[0], IN[0], IN[1]\n", v4(dp4, dp4, dp4, dp4), __LINE__);
  expect("0: XPD OUT[0], IN[0], IN[1]\n", v4(a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0], 1), __LINE__);
  expect("0: CMP OUT[0], IN[1], IN[0], IMM[1]\n", v4(a[0], 0.25f, 100, a[3]), __LINE__);
  // CMP into one of its own sources: every component reads the sources as they were.
  expect("0: MOV TEMP[0], IN[1]\n1: CMP TEMP[0], TEMP[0].wzyx, TEMP[0], IN[0]\n2: MOV OUT[0], TEMP[0]\n", v4(b[0], a[1], a[2], b[3]), __LINE__);
  // Modifiers, swizzles, saturation, write masks.
  expect("0: ADD OUT[0], -|IN[1]|, |IMM[1]|\n", v4(2.5f, -2.75f, 99.25f, 1.5f), __LINE__);
  expect("0: MOV OUT[0], IN[0].wzyx\n", v4(a[3], a[2], a[1], a[0]), __LINE__);
  expect("0: MUL_SAT OUT[0], IN[0], IN[1]\n", each([](float x, float y) { return sat(x * y); }), __LINE__);
  expect("0: MOV_SAT OUT[0], IN[0]\n", v4(1, 0, 0.75f, 1), __LINE__);
  expect("0: DP3_SAT OUT[0], IN[0], IN[0]\n", v4(1, 1, 1, 1), __LINE__);
  expect("0: MOV TEMP[0], IN[0]\n1: ADD TEMP[0].xz, TEMP[0].yyyy, IMM[0].yyyy\n2: MOV OUT[0], TEMP[0]\n", v4(a[1] + 2, a[1], a[1] + 2, a[3]), __LINE__);
  expect("0: MOV TEMP[1], IN[0]\n1: RCP TEMP[1].yw, IN[1].wwww\n2: MOV OUT[0], TEMP[1]\n", v4(a[0], -1.0f / 6, a[2], -1.0f / 6), __LINE__);
  // Immediates and constants: one, two, three different ones in one instruction; CONST rows as uniform loads, two rows in one instruction.
  expect("0: MOV OUT[0], IMM[1]\n", v4(3, 0.25f, 100, -7.5f), __LINE__);
  expect("0: ADD OUT[0], IMM[0], IMM[1]\n", v4(3.5f, 2.25f, 99, -7.5f), __LINE__);
  expect("0: MAD OUT[0], IMM[0], IMM[1], IMM[0].wzyx\n", v4(1.5f, -0.5f, -98, 0.5f), __LINE__);
  expect("0: MOV OUT[0], CONST[2]\n", kConsts[2], __LINE__);
  expect("0: ADD OUT[0], CONST[0], CONST[1]\n", v4(2.25f, 2, 4, 1.5f), __LINE__);
  expect("0: MAD OUT[0], CONST[2], IMM[1].yyyy, CONST[3]\n", v4(2.625f, 5.0625f, 7.53125f, 12), __LINE__);
  expect("0: MAD OUT[0], CONST[1], CONST[1], CONST[1]\n", v4(6, 12, 12, 2), __LINE__);
  expect("0: LRP OUT[0], CONST[3].xxxx, CONST[2], IMM[1]\n", v4(0.125f * 10 + 0.875f * 3, 0.125f * 20 + 0.875f * 0.25f, 0.125f * 30 + 0.875f * 100,
                                                                 0.125f * 40 - 0.875f * 7.5f), __LINE__);
  expect("0: CMP OUT[0], CONST[0], IMM[0], IMM[1]\n", v4(3, 2, 100, -7.5f), __LINE__);
  expect("0: CMP OUT[0], -CONST[0], CONST[2], IN[0]\n", v4(10, a[1], 30, 40), __LINE__);
  // Temporaries chained.
  expect("0: MUL TEMP[0], IN[0], IMM[0].yyyy\n1: ADD TEMP[1], TEMP[0], IN[1]\n2: MAD TEMP[2], TEMP[1], TEMP[0], CONST[1]\n3: MOV OUT[0], TEMP[2]\n",
         v4((2 * a[0] + b[0]) * 2 * a[0] + 2, (2 * a[1] + b[1]) * 2 * a[1] + 3, (2 * a[2] + b[2]) * 2 * a[2] - 4, (2 * a[3] + b[3]) * 2 * a[3] + 1), __LINE__);
}

void test_control_flow() {
  const char* if_else = "0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: IF TEMP[0].xxxx\n2: MUL TEMP[1], IN[0], IMM[0].yyyy\n3: ELSE\n"
                        "4: ADD TEMP[1], IN[0], IMM[1]\n5: ENDIF\n6: MOV OUT[0], TEMP[1]\n";
  PpVec4 small = kA;
  small[0] = 0.125f;
  CHECK(near4(run(if_else, small, kB), v4(0.25f, -4.5f, 1.5f, 8)));
  CHECK(near4(run(if_else, kA, kB), v4(4.5f, -2.0f, 100.75f, -3.5f)));
  // IF without ELSE, nested IFs, an IF on an immediate and on a constant.
  const char* nested = "0: MOV TEMP[0], IN[1]\n1: IF IN[0].xxxx\n2: ADD TEMP[0], TEMP[0], IMM[0].yyyy\n3: IF IN[0].yyyy\n4: MUL TEMP[0], TEMP[0], IMM[0].yyyy\n"
                       "5: ELSE\n6: MOV TEMP[0], IMM[1]\n7: ENDIF\n8: ENDIF\n9: MOV OUT[0], TEMP[0]\n";
  CHECK(near4(run(nested, v4(0, 1, 0, 0), kB), kB));
  CHECK(near4(run(nested, v4(1, 1, 0, 0), kB), v4(3, 10, 5.5f, -8)));
  CHECK(near4(run(nested, v4(1, 0, 0, 0), kB), v4(3, 0.25f, 100, -7.5f)));
  CHECK(near4(run("0: MOV TEMP[0], IN[0]\n1: IF IMM[0].wwww\n2: MOV TEMP[0], IN[1]\n3: ENDIF\n4: MOV OUT[0], TEMP[0]\n", kA, kB), kA));
  CHECK(near4(run("0: MOV TEMP[0], IN[0]\n1: IF CONST[0].yyyy\n2: MOV TEMP[0], IN[1]\n3: ENDIF\n4: MOV OUT[0], TEMP[0]\n", kA, kB), kB));
  // An IF that ends the program.
  CHECK(near4(run("0: MOV OUT[0], IN[0]\n1: IF IN[1].xxxx\n2: MOV OUT[0], IN[1]\n3: ENDIF\n", kA, kB), kB));
  // KILL and KILL_IF.
  PpFragmentResult r;
  (void)run("0: MOV OUT[0], IN[0]\n1: KILL\n", kA, kB, &r);
  CHECK(r.discarded);
  (void)run("0: KILL_IF IN[0]\n1: MOV OUT[0], IN[0]\n", kA, kB, &r);
  CHECK(r.discarded);   // a.y < 0
  CHECK(near4(run("0: KILL_IF IN[0].xzww\n1: MOV OUT[0], IN[0]\n", kA, kB, &r), kA));
  CHECK(!r.discarded);
  (void)run("0: KILL_IF -IN[0].xzww\n1: MOV OUT[0], IN[0]\n", kA, kB, &r);
  CHECK(r.discarded);
  (void)run("0: IF IN[1].xxxx\n1: KILL\n2: ENDIF\n3: MOV OUT[0], IN[0]\n", kA, kB, &r);
  CHECK(r.discarded);
  (void)run("0: IF IN[1].xxxx\n1: KILL\n2: ENDIF\n3: MOV OUT[0], IN[0]\n", kA, v4(0, 0, 0, 0), &r);
  CHECK(!r.discarded);
  const Compiled k = compile(std::string(kHead) + "0: KILL_IF IN[0]\n1: MOV OUT[0], IN[0]\n2: END\n");
  CHECK(k.error == ShaderError::None && k.binary->metadata.discards);
}

void test_textures() {
  PpSampleRequest seen;
  PpFragmentInputs in = inputs(kA, kB);
  in.sample = [&seen](const PpSampleRequest& q) {
    seen = q;
    return v4(q.coords[0] * 10 + static_cast<float>(q.sampler), q.coords[1] * 10, q.cube ? 7.0f : 3.0f, q.lod);
  };
  const std::string head = std::string(kHead) + "DCL SAMP[1]\nDCL SVIEW[1], CUBE, FLOAT\nDCL SAMP[2]\nDCL SVIEW[2], 3D, FLOAT\n";
  PpFragmentResult r;
  PpVec4 c = run("0: TEX OUT[0], IN[0], SAMP[0], 2D\n", kA, kB, &r, &in, head);
  CHECK(near4(c, v4(15, -22.5f, 3, 0)) && seen.coord_mask == 0x3 && !seen.cube && !seen.lod_given);
  c = run("0: TEX TEMP[0], IN[0].yxzw, SAMP[0], 2D\n1: ADD OUT[0], TEMP[0], IMM[0]\n", kA, kB, &r, &in, head);
  CHECK(near4(c, v4(-22, 17, 2, 0)));
  c = run("0: TXB OUT[0], IN[0], SAMP[0], 2D\n", kA, kB, &r, &in, head);
  CHECK(near4(c, v4(15, -22.5f, 3, 4)) && seen.lod_given && !seen.explicit_lod && near(seen.lod, 4));
  c = run("0: TXL OUT[0], IN[1], SAMP[0], 2D\n", kA, kB, &r, &in, head);
  CHECK(near4(c, v4(-5, 30, 3, -6)) && seen.lod_given && seen.explicit_lod);
  c = run("0: TEX OUT[0], IN[1], SAMP[1], CUBE\n", kA, kB, &r, &in, head);
  CHECK(near4(c, v4(-4, 30, 7, 0)) && seen.cube && seen.coord_mask == 0x7);
  c = run("0: TEX OUT[0], IN[1], SAMP[2], 3D\n", kA, kB, &r, &in, head);
  CHECK(near4(c, v4(-3, 30, 3, 0)) && !seen.cube && seen.coord_mask == 0x7);
  // Coordinates from a constant and an immediate (moved into a register first), and a saturated result.
  c = run("0: TEX_SAT OUT[0], IMM[1].yyyy, SAMP[0], 2D\n", kA, kB, &r, &in, head);
  CHECK(near4(c, v4(1, 1, 1, 0)));
  c = run("0: TEX OUT[0], CONST[3], SAMP[0], 2D\n", kA, kB, &r, &in, head);
  CHECK(near4(c, v4(1.25f, 0.625f, 3, 0)));
  const Compiled t = compile(head + "0: TEX TEMP[0], IN[0], SAMP[2], 3D\n1: TEX OUT[0], TEMP[0], SAMP[0], 2D\n2: END\n");
  CHECK(t.error == ShaderError::None && t.binary->metadata.samplers_used == 0x5);
}

void test_linkage_and_outputs() {
  // gl_FragCoord with 1/w, FACE as +1/-1, the varying locations.
  const std::string head = "FRAG\nDCL IN[0], POSITION\nDCL IN[1], GENERIC[3], PERSPECTIVE\nDCL IN[2], FACE, CONSTANT\nDCL IN[3], COLOR[1], COLOR\n"
                           "DCL OUT[0], COLOR\nDCL OUT[1], COLOR[1]\nDCL OUT[2], POSITION\nDCL TEMP[0..1]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\n";
  PpFragmentInputs in;
  in.varyings = {v4(1, 2, 3, 4), v4(5, 6, 7, 8)};
  in.frag_coord = v4(10.5f, 20.5f, 0.25f, 4.0f);
  in.front_facing = false;
  const char* body = "0: MOV OUT[0], IN[0]\n1: ADD OUT[1], IN[1], IN[2]\n2: MUL OUT[2].z, IN[3].wwww, IMM[0].xxxx\n3: END\n";
  const Compiled c = compile(head + body);
  CHECK(c.error == ShaderError::None);
  if (c.error != ShaderError::None) return;
  const gpu::ShaderMetadata& m = c.binary->metadata;
  CHECK(m.input_count == 4 && m.inputs[0].location == gpu::ShaderLink::kNoLocation && m.inputs[1].location == 0 && m.inputs[2].location == gpu::ShaderLink::kNoLocation &&
        m.inputs[3].location == 1);
  CHECK(m.inputs[1].semantic == gcn::TgsiSemantic::Generic && m.inputs[1].semantic_index == 3 && m.inputs[3].semantic == gcn::TgsiSemantic::Color);
  CHECK(c.target(pp_target::kVaryingCount) == 2 && m.color_outputs == 3 && m.writes_depth && m.output_count == 3);
  CHECK(c.target(pp_target::kColor1Register) < kPpCompilerRegisters && c.target(pp_target::kDepthRegister) < kPpCompilerRegisters);
  CHECK(c.target(pp_target::kColorRegister) != c.target(pp_target::kColor1Register));
  CHECK(c.target(pp_target::kInstructionCount) > 3 && m.code_alignment == 32 && m.vector_registers <= kPpCompilerRegisters);
  PpFragmentResult r = PpShaderModel::run(c.words(), in);
  CHECK(r.ok);
  CHECK(near4(r.regs[c.target(pp_target::kColorRegister)], v4(10.5f, 20.5f, 0.25f, 0.25f)));
  CHECK(near4(r.regs[c.target(pp_target::kColor1Register)], v4(0, 1, 2, 3)));   // back facing: -1
  CHECK(near(r.regs[c.target(pp_target::kDepthRegister)][0], 4));
  in.front_facing = true;
  r = PpShaderModel::run(c.words(), in);
  CHECK(near4(r.regs[c.target(pp_target::kColor1Register)], v4(2, 3, 4, 5)));
  // Without COLOR[1] or depth: no registers named for them.
  const Compiled plain = compile(std::string(kHead) + "0: MOV OUT[0], IN[1]\n1: END\n");
  CHECK(plain.error == ShaderError::None && plain.target(pp_target::kColor1Register) == pp_target::kNoRegister &&
        plain.target(pp_target::kDepthRegister) == pp_target::kNoRegister && !plain.binary->metadata.writes_depth);
  CHECK(plain.binary->metadata.constant_rows == 0 && plain.target(pp_target::kVaryingCount) == 2);
  const Compiled rows = compile(std::string(kHead) + "0: ADD OUT[0], CONST[3], CONST[1]\n1: END\n");
  CHECK(rows.error == ShaderError::None && rows.binary->metadata.constant_rows == 4);
  // No colour written: the program still ends with the colour register named.
  const Compiled none = compile("FRAG\nDCL OUT[0], COLOR\nEND\n");
  CHECK(none.error == ShaderError::None && none.target(pp_target::kColorRegister) < kPpCompilerRegisters && none.target(pp_target::kInstructionCount) == 1);
}

void test_registers() {
  // Six values live at once fit; a seventh does not.
  std::string six = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL TEMP[0..7]\nIMM[0] FLT32 {1.0, 2.0, 3.0, 4.0}\n";
  std::string body;
  for (uint32_t t = 0; t < 5; ++t) body += "0: ADD TEMP[" + std::to_string(t) + "], IN[0], IMM[0]." + "xyzw"[t % 4] + "\n";
  std::string sum = "0: ADD TEMP[5], TEMP[0], TEMP[1]\n0: ADD TEMP[5], TEMP[5], TEMP[2]\n0: ADD TEMP[5], TEMP[5], TEMP[3]\n0: ADD OUT[0], TEMP[5], TEMP[4]\n";
  const Compiled fits = compile(six + body + sum + "0: END\n");
  CHECK(fits.error == ShaderError::None);
  if (fits.error == ShaderError::None) {
    PpFragmentInputs in;
    in.varyings = {v4(1, 1, 1, 1)};
    const PpFragmentResult r = PpShaderModel::run(fits.words(), in);
    CHECK(r.ok && near4(r.regs[fits.target(pp_target::kColorRegister)], v4(5 + 1 + 2 + 3 + 4 + 1, 16, 16, 16)));
  }
  CHECK(fits.error == ShaderError::None && fits.target(pp_target::kStackSlots) == 0);
  // A seventh is spilled to the fragment stack (F4b): the program still computes the same.
  std::string seven = six;
  for (uint32_t t = 0; t < 6; ++t) seven += "0: ADD TEMP[" + std::to_string(t) + "], IN[0], IMM[0]." + "xyzw"[t % 4] + "\n";
  seven += "0: ADD TEMP[6], TEMP[0], TEMP[1]\n0: ADD TEMP[6], TEMP[6], TEMP[2]\n0: ADD TEMP[6], TEMP[6], TEMP[3]\n0: ADD TEMP[6], TEMP[6], TEMP[4]\n"
           "0: ADD OUT[0], TEMP[6], TEMP[5]\n0: END\n";
  auto run_spilled = [](const Compiled& c, const PpVec4& in0, const PpVec4& in1, PpFragmentResult* out) {
    PpFragmentInputs in;
    in.varyings = {in0, in1};
    in.uniforms = kConsts;
    in.stack_slots = c.target(pp_target::kStackSlots);
    *out = PpShaderModel::run(c.words(), in);
    if (!out->ok) printf("  run failed: %s\n", out->error);
    return out->regs[c.target(pp_target::kColorRegister) % 12];
  };
  const Compiled spilled = compile(seven);
  CHECK(spilled.error == ShaderError::None && spilled.target(pp_target::kStackSlots) >= 1);
  if (spilled.error == ShaderError::None) {
    PpFragmentResult r;
    const PpVec4 got = run_spilled(spilled, v4(1, 1, 1, 1), PpVec4(), &r);
    CHECK(r.ok && r.stack_writes >= 1 && r.stack_reads >= 1);
    // 6 x (1 + imm.x/y/z/w in turn): 2 + 3 + 4 + 5 + 2 + 3 per component.
    CHECK(near4(got, v4(19, 19, 19, 19)));
    // Every spill instruction as Mesa writes it: temp_write dest 3, alignment 2, source a whole register, index -k; the load source 3.
    const std::vector<uint32_t> w = spilled.words();
    uint32_t stores = 0, loads = 0;
    for (size_t pc = 0; pc < w.size();) {
      PpInstruction i;
      if (PpInstruction::decode(ArrayView<const uint32_t>(w.data() + pc, w.size() - pc), &i) != PpDecodeError::None) break;
      if (i.has(PpInstruction::Slot::TempWrite)) {
        ++stores;
        CHECK(i.get(pp_isa::TempWrite::Field::Dest) == 3 && i.get(pp_isa::TempWrite::Field::Alignment) == 2 && (i.get(pp_isa::TempWrite::Field::Source) & 3) == 0);
        const uint32_t index = i.get(pp_isa::TempWrite::Field::Index);
        CHECK(index >= 0x10000 - spilled.target(pp_target::kStackSlots) && i.get(pp_isa::TempWrite::Field::OffsetReg) == ((index >> 2) & 0x3F) &&
              i.get(pp_isa::TempWrite::Field::OffsetEn) == 0);
      }
      if (i.has(PpInstruction::Slot::Uniform) && i.get(pp_isa::Uniform::Field::Source) == pp_isa::uniform_src::kTemporary) ++loads;
      pc += i.words();
    }
    CHECK(stores >= 1 && loads >= 1);
  }
  // Many values live across IF / ELSE: a value written in one branch and read after ENDIF comes from the stack on both paths.
  std::string wide = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL TEMP[0..15]\n"
                     "IMM[0] FLT32 {1.0, 2.0, 3.0, 4.0}\n";
  for (uint32_t t = 0; t < 12; ++t) wide += "0: MAD TEMP[" + std::to_string(t) + "], IN[0], IMM[0]." + "xyzw"[t % 4] + ", IN[1]." + "wzyx"[t % 4] + "\n";
  wide += "0: IF IN[1].xxxx\n";
  for (uint32_t t = 0; t < 12; t += 2) wide += "0: MUL TEMP[" + std::to_string(t) + "], TEMP[" + std::to_string(t) + "], IMM[0].yyyy\n";
  wide += "0: ELSE\n";
  for (uint32_t t = 1; t < 12; t += 2) wide += "0: ADD TEMP[" + std::to_string(t) + "], TEMP[" + std::to_string(t) + "], -IN[0]\n";
  wide += "0: ENDIF\n0: MOV TEMP[12], TEMP[0]\n";
  for (uint32_t t = 1; t < 12; ++t) wide += "0: ADD TEMP[12], TEMP[12], TEMP[" + std::to_string(t) + "]\n";
  wide += "0: MOV OUT[0], TEMP[12]\n0: END\n";
  const Compiled w = compile(wide);
  CHECK(w.error == ShaderError::None && w.target(pp_target::kStackSlots) >= 6);
  if (w.error == ShaderError::None) {
    const float imm[4] = {1, 2, 3, 4};
    for (const float cond : {0.0f, 1.0f}) {
      const PpVec4 a = v4(0.5f, -1.0f, 2.0f, 0.25f), b = v4(cond, 0.75f, -0.5f, 3.0f);
      PpVec4 expected;
      for (uint32_t c = 0; c < 4; ++c) {
        float sum = 0;
        for (uint32_t t = 0; t < 12; ++t) {
          float v = a[c] * imm[t % 4] + b[3 - t % 4];
          if (cond != 0 && t % 2 == 0) v *= 2;
          if (cond == 0 && t % 2 == 1) v -= a[c];
          sum += v;
        }
        expected[c] = sum;
      }
      PpFragmentResult r;
      const PpVec4 got = run_spilled(w, a, b, &r);
      CHECK(r.ok && near4(got, expected));
    }
  }
  // More live values than 64 spill slots hold.
  std::string huge = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL CONST[0..3]\nDCL TEMP[0..127]\n";
  for (uint32_t t = 0; t < 80; ++t) huge += "0: MUL TEMP[" + std::to_string(t) + "], IN[0], CONST[" + std::to_string(t % 4) + "]\n";
  huge += "0: MOV TEMP[100], TEMP[0]\n";
  for (uint32_t t = 1; t < 80; ++t) huge += "0: ADD TEMP[100], TEMP[100], TEMP[" + std::to_string(t) + "]\n";
  huge += "0: MOV OUT[0], TEMP[100]\n0: END\n";
  const Compiled too_many = compile(huge);
  CHECK(too_many.error == ShaderError::TooLarge && strstr(too_many.binary->message, "spill"));
  // max_code_bytes.
  gpu::ShaderOptions small;
  small.max_code_bytes = 8;
  CHECK(compile(std::string(kHead) + "0: ADD OUT[0], IN[0], IN[1]\n1: END\n", small).error == ShaderError::TooLarge);
}

void test_refusals_and_backend() {
  auto refused = [](const std::string& text, ShaderError error, const gpu::ShaderOptions& options = gpu::ShaderOptions()) {
    const Compiled c = compile(text, options);
    const bool ok = c.error == error && c.binary->message[0] != 0;
    if (!ok) printf("  got %s (%s)\n", gpu::shader_error_name(c.error), c.binary->message);
    return ok;
  };
  const std::string h = kHead;
  CHECK(refused(h + "0: UADD OUT[0], IN[0], IN[1]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: AND OUT[0], IN[0], IN[1]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: F2I OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: UIF IN[0].xxxx\n1: ENDIF\n2: END\n", ShaderError::Unsupported));
  CHECK(refused("FRAG\nDCL IN[0], GENERIC[0], CONSTANT\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused("FRAG\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], 2D_ARRAY, FLOAT\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\n0: TEX OUT[0], IMM[0], SAMP[0], 2D_ARRAY\n1: END\n",
                ShaderError::Unsupported));
  CHECK(refused("FRAG\nDCL OUT[0], GENERIC[0]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\n0: MOV OUT[0], IMM[0]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused("FRAG\nDCL IN[0], PSIZE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported) ||
        refused("FRAG\nDCL IN[0], PSIZE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Parse));
  CHECK(refused(h + "0: MOV OUT[0], IN[5]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: MOV OUT[0], TEMP[9]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: MOV OUT[0], IMM[7]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: ELSE\n1: END\n", ShaderError::Parse));
  CHECK(refused(h + "0: ENDIF\n1: END\n", ShaderError::Parse));
  CHECK(refused(h + "0: IF IN[0].xxxx\n1: END\n", ShaderError::Parse));
  gpu::ShaderOptions two;
  two.color_targets = 2;
  CHECK(refused(h + "0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported, two));
  CHECK(refused("FRAG\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0\n1: END\n", ShaderError::Parse));

  MaliUtgardShaderBackend backend(*g_arena);
  CHECK(backend.supports(gpu::ShaderBackendStage::Fragment) && backend.supports(gpu::ShaderBackendStage::Vertex) &&
        !backend.supports(gpu::ShaderBackendStage::Compute));
  CHECK(backend.name()[0] != 0);
  gpu::ShaderBinary b(*g_arena);
  gpu::ShaderSource s;
  s.stage = gpu::ShaderBackendStage::Vertex;
  const std::string vs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n";
  s.text = StringView(vs.c_str(), vs.size());
  CHECK(backend.compile(s, gpu::ShaderOptions(), b) == ShaderError::None);   // the GP compiler (MaliUtgardGpCompilerTest)
  s.stage = gpu::ShaderBackendStage::Compute;
  CHECK(backend.compile(s, gpu::ShaderOptions(), b) == ShaderError::BadArgument);
  s.stage = gpu::ShaderBackendStage::Fragment;
  CHECK(backend.compile(s, gpu::ShaderOptions(), b) == ShaderError::BadArgument);   // a vertex program as a fragment one
  s.text = StringView();
  CHECK(backend.compile(s, gpu::ShaderOptions(), b) == ShaderError::BadArgument);
  // The parsed form directly.
  const std::string fs = h + "0: ADD OUT[0], IN[0], IN[1]\n1: END\n";
  gcn::TgsiShader parsed(*g_arena);
  const char* error = nullptr;
  uint32_t line = 0;
  CHECK(gcn::parse_tgsi(*g_arena, StringView(fs.c_str(), fs.size()), &parsed, &error, &line));
  s.parsed = &parsed;
  CHECK(backend.compile(s, gpu::ShaderOptions(), b) == ShaderError::None && b.code.size() > 0);
  CHECK(compile_pp_tgsi(*g_arena, parsed, gpu::ShaderOptions(), b) == ShaderError::None);

  // Memory failure at every allocation: an error, nothing kept.
  const uint64_t heap = g_arena->live_heap_allocations();
  const std::string text = h + "0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: IF TEMP[0].xxxx\n2: DIV TEMP[1], IN[0], IN[1]\n3: ELSE\n4: KILL_IF IN[1]\n5: ENDIF\n"
                               "6: TEX TEMP[2], TEMP[1], SAMP[0], 2D\n7: MOV OUT[0], TEMP[2]\n8: END\n";
  bool done = false;
  for (uint32_t n = 0; n < 2000 && !done; ++n) {
    gpu::ShaderBinary out(*g_arena);
    gpu::ShaderSource src;
    src.stage = gpu::ShaderBackendStage::Fragment;
    src.text = StringView(text.c_str(), text.size());
    g_arena->fail_after(n);
    const ShaderError e = backend.compile(src, gpu::ShaderOptions(), out);
    g_arena->clear_failures();
    done = e == ShaderError::None;
    if (!done) CHECK(e == ShaderError::OutOfMemory || e == ShaderError::Parse);
  }
  CHECK(done);
  // The same through the spill path.
  std::string spills = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL TEMP[0..9]\nIMM[0] FLT32 {1.0, 2.0, 3.0, 4.0}\n";
  for (uint32_t t = 0; t < 8; ++t) spills += "0: ADD TEMP[" + std::to_string(t) + "], IN[0], IMM[0]." + "xyzw"[t % 4] + "\n";
  spills += "0: MOV TEMP[8], TEMP[0]\n";
  for (uint32_t t = 1; t < 8; ++t) spills += "0: MUL TEMP[8], TEMP[8], TEMP[" + std::to_string(t) + "]\n";
  spills += "0: MOV OUT[0], TEMP[8]\n0: END\n";
  done = false;
  for (uint32_t n = 0; n < 4000 && !done; ++n) {
    gpu::ShaderBinary out(*g_arena);
    gpu::ShaderSource src;
    src.stage = gpu::ShaderBackendStage::Fragment;
    src.text = StringView(spills.c_str(), spills.size());
    g_arena->fail_after(n);
    const ShaderError e = backend.compile(src, gpu::ShaderOptions(), out);
    g_arena->clear_failures();
    done = e == ShaderError::None;
    if (done) CHECK(out.metadata.target[pp_target::kStackSlots] >= 1);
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
  test_float16();
  test_arithmetic();
  test_control_flow();
  test_textures();
  test_linkage_and_outputs();
  test_registers();
  test_refusals_and_backend();
  CHECK_EQ(arena.live_heap_allocations(), heap);
  if (g_failed) {
    printf("MaliUtgardPpCompilerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardPpCompilerTest: all passed\n");
  return 0;
}
