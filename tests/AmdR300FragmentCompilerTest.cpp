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

// The TGSI fragment compiler of R300-R500 (AMD/R300/AmdR300FragmentCompiler, through AmdR300ShaderBackend) against
// docs/Hardware/AMD/R300.md 11.10 and 11.11: every float operation compiled, rebuilt from the binary, uploaded as a device would into
// the US models (tests/FakeAmdR300Us.hpp) and run on one pixel against the TGSI meaning computed on the host, on an R300, an R420,
// an RS690 (R400-class pixels without a vertex engine), an RV515 and an R520; swizzles without an R300 selector, constants and
// immediates through the 24-bit format, textures (direct, swizzled and partial writes, LOD bias, explicit LOD on R500), the node
// split of dependent reads and the hoisting of independent ones, KILL / KILL_IF, IF / ELSE / ENDIF by predication (R300/R400) and
// by flow control (R500) with KILL inside, depth and colour outputs with the COLOR[0] broadcast, the R400 extended mode, the metadata,
// the binary unpacking with every truncation, and every refusal.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <functional>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR300Stream.hpp"
#include "FakeAmdR300Us.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300FragmentCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300ShaderBackend.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
using gpu::ShaderError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR300Chip chip(uint16_t id) {
  AmdR300Chip c;
  if (!AmdR300Chip::identify(id, BusFacts{}, &c)) CHECK(false);
  return c;
}
constexpr uint16_t kR300 = 0x4144, kR420 = 0x4A48, kRs690 = 0x791E, kR520 = 0x7100, kRv515 = 0x7140;
constexpr uint16_t kChips[] = {kR300, kR420, kRs690, kRv515, kR520};

uint32_t fb(float f) { return __builtin_bit_cast(uint32_t, f); }
using Vec = R300UsVec;
Vec v4(float x, float y, float z, float w) {
  Vec v;
  v.v[0] = x, v.v[1] = y, v.v[2] = z, v.v[3] = w;
  return v;
}

struct Compiled {
  DmaArena arena;
  gpu::ShaderBinary binary{arena};
  ShaderError error = ShaderError::None;
};

void compile(Compiled& c, const std::string& text, uint16_t id, const gpu::ShaderOptions& options = gpu::ShaderOptions{}) {
  const AmdR300ShaderBackend backend(c.arena, chip(id));
  gpu::ShaderSource source;
  source.stage = gpu::ShaderBackendStage::Fragment;
  source.text = StringView(text.c_str());
  c.error = backend.compile(source, options, c.binary);
}

struct Pixel {
  Vec color[4];
  float depth = 0;
  bool killed = false;
  bool ok = false;
  uint32_t tex_ops[8] = {};   // texture operations seen by the sampler, by code
};

// The sampler of the runs: a function of the unit, the coordinates and the operation, so that every one is told apart.
Vec sample_value(uint32_t unit, const Vec& c, uint32_t op) {
  return v4(c.v[0] * 2 + static_cast<float>(unit), c.v[1] + static_cast<float>(op), c.v[2] - 1, c.v[3] * 0.5f + 0.25f);
}

// Uploads a compiled program as a device would (the program rebuilt from the binary, the constant image with CONST taken from
// `consts`) into the model of the chip's fragment shader and runs one pixel whose inputs land in temporaries 0, 1, 2, ...
Pixel execute(Compiled& c, uint16_t id, const std::vector<Vec>& inputs, const std::vector<Vec>& consts = {}) {
  Pixel px;
  const AmdR300Chip ch = chip(id);
  DmaArena arena;
  List<uint32_t> list(arena);
  AmdR300CommandWriter w(list);
  std::vector<uint32_t> image;
  for (uint64_t k = 0; k < c.binary.uniforms.count(); ++k) {
    const gpu::ShaderUniform& u = c.binary.uniforms[k];
    image.push_back(u.kind == gpu::ShaderUniform::Kind::Constant ? fb(consts[u.index].v[u.component]) : u.bits);
  }
  const auto sampler = [&](uint32_t unit, const Vec& coord, uint32_t op) {
    ++px.tex_ops[op & 7];
    return sample_value(unit, coord, op);
  };
  if (ch.r500_group()) {
    R5Program program(arena);
    if (!fragment_r5_program(c.binary, &program)) return px;
    append_r5_program(w, program);
    if (!image.empty()) CHECK(append_r5_constants(w, 0, ArrayView<const uint32_t>(image.data(), image.size())) == FragmentStatus::Ok);
    std::vector<uint32_t> stream;
    for (uint32_t word : list) stream.push_back(word);
    R500UsModel model;
    model.apply(R300Stream::parse(stream));
    const R500UsModel::Result r = model.run(inputs, sampler);
    for (int k = 0; k < 4; ++k) px.color[k] = r.color[k];
    px.depth = r.depth, px.killed = r.killed, px.ok = model.ok && w.ok();
    if (!model.ok) printf("  R500 model: %s\n", model.why);
    return px;
  }
  UsProgram program(arena);
  if (!fragment_us_program(c.binary, &program)) return px;
  append_us_program(w, program);
  if (!image.empty()) CHECK(append_us_constants(w, 0, ArrayView<const uint32_t>(image.data(), image.size())) == FragmentStatus::Ok);
  std::vector<uint32_t> stream;
    for (uint32_t word : list) stream.push_back(word);
  R300UsModel model;
  model.apply(R300Stream::parse(stream));
  const R300UsModel::Result r = model.run(inputs, sampler);
  for (int k = 0; k < 4; ++k) px.color[k] = r.color[k];
  px.depth = r.depth, px.killed = r.killed, px.ok = model.ok && w.ok();
  return px;
}

bool near(float a, float b, float tolerance) {
  if (isnan(a) || isnan(b)) return isnan(a) && isnan(b);
  if (isinf(a) || isinf(b)) return a == b;
  return fabsf(a - b) <= tolerance * (1.0f + fabsf(b));
}
bool same(const Vec& a, const Vec& b, float tolerance = 1e-5f) {
  bool r = true;
  for (int k = 0; k < 4; ++k) r &= near(a.v[k], b.v[k], tolerance);
  return r;
}

const Vec kA = v4(0.3f, -1.7f, 2.5f, -0.5f), kB = v4(1.5f, 0.25f, -2.0f, 4.0f), kC = v4(-0.75f, 3.0f, 0.5f, 1.25f);
const char* kHead = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL IN[1], GENERIC[1], PERSPECTIVE\nDCL IN[2], GENERIC[2], PERSPECTIVE\n"
                    "DCL OUT[0], COLOR\nDCL TEMP[0..3]\n";

// Compiles and runs a fragment program body (after kHead) with IN[0..2] = a, b, c; the colour of target 0.
Pixel run_body(uint16_t id, const std::string& body, const std::vector<Vec>& consts = {}, const std::string& decls = "",
               const std::vector<Vec>& inputs = {kA, kB, kC}) {
  Compiled c;
  compile(c, std::string(kHead) + decls + body + "99: END\n", id);
  if (c.error != ShaderError::None) {
    printf("FAILED on %04x: %s (%s, line %u)\n", id, gpu::shader_error_name(c.error), c.binary.message, c.binary.line);
    ++g_failed;
    return Pixel{};
  }
  return execute(c, id, inputs, consts);
}

void check_op(uint16_t id, const char* op, uint32_t sources, const std::function<Vec(const Vec&, const Vec&, const Vec&)>& ref,
              float tolerance = 1e-5f, const char* srcs = nullptr) {
  std::string body = std::string("0: ") + op + " OUT[0]";
  if (srcs) {
    body += srcs;
  } else {
    for (uint32_t k = 0; k < sources; ++k) body += k == 0 ? ", IN[0]" : k == 1 ? ", IN[1]" : ", IN[2]";
  }
  body += "\n";
  const Pixel px = run_body(id, body);
  const Vec want = ref(kA, kB, kC);
  if (!px.ok || !same(px.color[0], want, tolerance)) {
    printf("FAILED %s%s on %04x: got (%g %g %g %g) want (%g %g %g %g)%s\n", op, srcs ? srcs : "", id, px.color[0].v[0],
           px.color[0].v[1], px.color[0].v[2], px.color[0].v[3], want.v[0], want.v[1], want.v[2], want.v[3],
           px.ok ? "" : " (model error)");
    ++g_failed;
  }
}

Vec each(const Vec& a, const std::function<float(float)>& f) { return v4(f(a.v[0]), f(a.v[1]), f(a.v[2]), f(a.v[3])); }
Vec each2(const Vec& a, const Vec& b, const std::function<float(float, float)>& f) {
  return v4(f(a.v[0], b.v[0]), f(a.v[1], b.v[1]), f(a.v[2], b.v[2]), f(a.v[3], b.v[3]));
}
Vec splat(float x) { return v4(x, x, x, x); }

void test_operations(uint16_t id) {
  using V = const Vec&;
  check_op(id, "MOV", 1, [](V a, V, V) { return a; });
  check_op(id, "ADD", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x + y; }); });
  check_op(id, "SUB", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x - y; }); });
  check_op(id, "MUL", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x * y; }); });
  check_op(id, "MAD", 3, [](V a, V b, V c) { return v4(a.v[0] * b.v[0] + c.v[0], a.v[1] * b.v[1] + c.v[1], a.v[2] * b.v[2] + c.v[2], a.v[3] * b.v[3] + c.v[3]); });
  check_op(id, "MAX", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x > y ? x : y; }); });
  check_op(id, "MIN", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x < y ? x : y; }); });
  check_op(id, "SGE", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x >= y ? 1.0f : 0.0f; }); });
  check_op(id, "SLT", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x < y ? 1.0f : 0.0f; }); });
  check_op(id, "SGT", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x > y ? 1.0f : 0.0f; }); });
  check_op(id, "SLE", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x <= y ? 1.0f : 0.0f; }); });
  check_op(id, "SGE", 2, [](V, V, V) { return v4(1, 1, 1, 1); }, 1e-5f, ", IN[0], IN[0]");
  check_op(id, "SEQ", 2, [](V, V, V) { return v4(1, 0, 0, 1); }, 1e-5f, ", IN[0].xyzw, IN[0].xzyw");
  check_op(id, "SNE", 2, [](V, V, V) { return v4(0, 1, 1, 0); }, 1e-5f, ", IN[0].xyzw, IN[0].xzyw");
  check_op(id, "DP4", 2, [](V a, V b, V) { return splat(a.v[0] * b.v[0] + a.v[1] * b.v[1] + a.v[2] * b.v[2] + a.v[3] * b.v[3]); });
  check_op(id, "DP3", 2, [](V a, V b, V) { return splat(a.v[0] * b.v[0] + a.v[1] * b.v[1] + a.v[2] * b.v[2]); });
  check_op(id, "DP2", 2, [](V a, V b, V) { return splat(a.v[0] * b.v[0] + a.v[1] * b.v[1]); });
  check_op(id, "FRC", 1, [](V a, V, V) { return each(a, [](float x) { return x - floorf(x); }); });
  check_op(id, "FLR", 1, [](V a, V, V) { return each(a, floorf); });
  check_op(id, "CEIL", 1, [](V a, V, V) { return each(a, ceilf); });
  check_op(id, "TRUNC", 1, [](V a, V, V) { return each(a, truncf); });
  check_op(id, "ROUND", 1, [](V a, V, V) { return each(a, [](float x) { return floorf(x + 0.5f); }); });
  check_op(id, "ABS", 1, [](V a, V, V) { return each(a, fabsf); });
  check_op(id, "NEG", 1, [](V a, V, V) { return each(a, [](float x) { return -x; }); });
  check_op(id, "MOV", 1, [](V a, V, V) { return each(a, [](float x) { return -fabsf(x); }); }, 1e-5f, ", -|IN[0]|");
  check_op(id, "SSG", 1, [](V a, V, V) { return each(a, [](float x) { return x > 0 ? 1.0f : x < 0 ? -1.0f : 0.0f; }); });
  check_op(id, "LRP", 3, [](V a, V b, V c) { return v4(a.v[0] * b.v[0] + (1 - a.v[0]) * c.v[0], a.v[1] * b.v[1] + (1 - a.v[1]) * c.v[1],
                                                        a.v[2] * b.v[2] + (1 - a.v[2]) * c.v[2], a.v[3] * b.v[3] + (1 - a.v[3]) * c.v[3]); });
  check_op(id, "XPD", 2, [](V a, V b, V) { return v4(a.v[1] * b.v[2] - a.v[2] * b.v[1], a.v[2] * b.v[0] - a.v[0] * b.v[2],
                                                      a.v[0] * b.v[1] - a.v[1] * b.v[0], 1.0f); });
  check_op(id, "CMP", 3, [](V a, V b, V c) { return v4(a.v[0] < 0 ? b.v[0] : c.v[0], a.v[1] < 0 ? b.v[1] : c.v[1], a.v[2] < 0 ? b.v[2] : c.v[2],
                                                        a.v[3] < 0 ? b.v[3] : c.v[3]); });
  check_op(id, "DIV", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { return x / y; }); });
  check_op(id, "RCP", 1, [](V a, V, V) { return splat(1.0f / a.v[0]); });
  check_op(id, "RSQ", 1, [](V, V, V) { return splat(1.0f / sqrtf(0.25f)); }, 1e-5f, ", IN[1].yyyy");
  check_op(id, "RSQ", 1, [](V, V, V) { return splat(1.0f / sqrtf(1.7f)); }, 1e-5f, ", IN[0].yyyy");   // |x|
  check_op(id, "SQRT", 1, [](V, V b, V) { return splat(sqrtf(b.v[0])); }, 1e-5f, ", IN[1]");
  check_op(id, "EX2", 1, [](V a, V, V) { return splat(exp2f(a.v[0])); });
  check_op(id, "LG2", 1, [](V, V b, V) { return splat(log2f(b.v[0])); }, 1e-5f, ", IN[1]");
  check_op(id, "POW", 2, [](V, V b, V c) { return splat(powf(b.v[0], c.v[2])); }, 1e-5f, ", IN[1], IN[2].zzzz");
  check_op(id, "MOV_SAT", 1, [](V a, V, V) { return each(a, [](float x) { return x < 0 ? 0.0f : x > 1 ? 1.0f : x; }); });
  check_op(id, "ADD_SAT", 2, [](V a, V b, V) { return each2(a, b, [](float x, float y) { float s = x + y; return s < 0 ? 0.0f : s > 1 ? 1.0f : s; }); });
  // Swizzles: the R300/R400 selectors (RGB, splats, GBR, BRG) and those built in a temporary first (YXZ, ABG, mixed).
  for (const char* swz : {"xyzw", "xxxx", "yyyy", "zzzz", "wwww", "yzxw", "zxyw", "yxzw", "wzyx", "zzxy", "wzyw", "xwww", "wyxz"}) {
    std::string srcs = std::string(", IN[0].") + swz;
    check_op(id, "MOV", 1, [swz](V a, V, V) {
      auto c = [&](char ch) { return a.v[ch == 'x' ? 0 : ch == 'y' ? 1 : ch == 'z' ? 2 : 3]; };
      return v4(c(swz[0]), c(swz[1]), c(swz[2]), c(swz[3]));
    }, 1e-5f, srcs.c_str());
  }
  check_op(id, "MAD", 3, [](V a, V b, V c) { return v4(a.v[1] * b.v[3] - c.v[2], a.v[0] * b.v[2] - c.v[1], a.v[2] * b.v[1] - c.v[0], a.v[3] * b.v[0] - c.v[3]); },
           1e-5f, ", IN[0].yxzw, IN[1].wzyx, -IN[2].zyxw");
  // Sine and cosine: the R500 opcodes are exact in the model, the R300/R400 polynomial within 0.002.
  const float tolerance = chip(id).r500_group() ? 1e-4f : 2e-3f;
  for (float x : {-7.0f, -3.1f, -1.0f, 0.0f, 0.7f, 1.5707963f, 2.9f, 3.3f, 12.5f}) {
    char decl[96];
    snprintf(decl, sizeof(decl), "IMM[0] FLT32 {%.9g, 0.0, 0.0, 0.0}\n", x);
    for (const char* op : {"SIN", "COS"}) {
      const Pixel px = run_body(id, std::string("0: ") + op + " OUT[0], IMM[0].xxxx\n", {}, decl);
      const float want = op[0] == 'S' ? sinf(x) : cosf(x);
      // The R300/R400 constant goes through the 24-bit format: compare with the angle as the hardware holds it.
      const float held = chip(id).r500_group() ? x : r300_float24_to_float(us_float24(fb(x)));
      const float want_held = op[0] == 'S' ? sinf(held) : cosf(held);
      CHECK(px.ok && (fabsf(px.color[0].v[0] - want) <= tolerance || fabsf(px.color[0].v[0] - want_held) <= tolerance) &&
            fabsf(px.color[0].v[3] - px.color[0].v[0]) <= 1e-6f);
    }
  }
  // SSG of zero.
  const Pixel z = run_body(id, "0: SSG OUT[0], IN[0]\n", {}, "", {v4(0, -0.0f, 2, -3)});
  CHECK(z.ok && same(z.color[0], v4(0, 0, 1, -1)));
}

void test_constants(uint16_t id) {
  // CONST, immediates and a write mask; the R300/R400 constants go through the 24-bit format (exact for these values).
  const std::vector<Vec> consts = {v4(0.5f, 2, -4, 8), v4(1, 0.25f, 3, -1)};
  const Pixel px = run_body(id, "0: MAD TEMP[0], IN[0], CONST[0], CONST[1]\n1: MUL TEMP[0].yw, TEMP[0], IMM[0].zzxx\n2: MOV OUT[0], TEMP[0]\n",
                            consts, "DCL CONST[0..1]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\n");
  Vec t;
  for (int k = 0; k < 4; ++k) t.v[k] = kA.v[k] * consts[0].v[k] + consts[1].v[k];
  t.v[1] *= -1, t.v[3] *= 0.5f;
  CHECK(px.ok && same(px.color[0], t, 1e-4f));
  // The constant image: CONST rows as Constant, then the immediate, no internal rows.
  Compiled c;
  compile(c, std::string(kHead) + "DCL CONST[0..1]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\n0: MOV OUT[0], IMM[0]\n1: END\n", id);
  CHECK(c.error == ShaderError::None && c.binary.metadata.constant_rows == 3 && c.binary.uniforms.count() == 12);
  if (c.binary.uniforms.count() == 12) {
    CHECK(c.binary.uniforms[5].kind == gpu::ShaderUniform::Kind::Constant && c.binary.uniforms[5].index == 1 && c.binary.uniforms[5].component == 1);
    CHECK(c.binary.uniforms[9].kind == gpu::ShaderUniform::Kind::Literal && c.binary.uniforms[9].bits == fb(2.0f));
  }
  // 40 constants: too many for R300/R400 (32), fine on R500 (256).
  Compiled many;
  compile(many, std::string(kHead) + "DCL CONST[0..39]\n0: ADD OUT[0], CONST[0], CONST[39]\n1: END\n", id);
  CHECK(many.error == (chip(id).r500_group() ? ShaderError::None : ShaderError::TooLarge));
}

void test_textures(uint16_t id) {
  const bool r500 = chip(id).r500_group();
  const std::string samp = "DCL SAMP[0]\nDCL SAMP[3]\nDCL SVIEW[0], 2D, FLOAT\nDCL SVIEW[3], 3D, FLOAT\n";
  // Direct sample into the output, a swizzled and negated coordinate, a partial and saturated write, LOD bias.
  Pixel px = run_body(id, "0: TEX OUT[0], IN[0], SAMP[0], 2D\n", {}, samp);
  CHECK(px.ok && same(px.color[0], sample_value(0, kA, 1)) && px.tex_ops[1] == 1);
  px = run_body(id, "0: TEX TEMP[0], -IN[1].yxzw, SAMP[3], 3D\n1: MOV OUT[0], TEMP[0]\n", {}, samp);
  CHECK(px.ok && same(px.color[0], sample_value(3, v4(-kB.v[1], -kB.v[0], -kB.v[2], -kB.v[3]), 1)));
  px = run_body(id, "0: MOV TEMP[0], IN[2]\n1: TEX_SAT TEMP[0].xz, IN[0], SAMP[0], 2D\n2: MOV OUT[0], TEMP[0]\n", {}, samp);
  {
    const Vec s = sample_value(0, kA, 1);
    auto sat = [](float x) { return x < 0 ? 0.0f : x > 1 ? 1.0f : x; };
    CHECK(px.ok && same(px.color[0], v4(sat(s.v[0]), kC.v[1], sat(s.v[2]), kC.v[3])));
  }
  px = run_body(id, "0: TXB OUT[0], IN[1], SAMP[3], 3D\n", {}, samp);
  CHECK(px.ok && same(px.color[0], sample_value(3, kB, 4)) && px.tex_ops[4] == 1);
  // TXL: explicit LOD on R500 (operation 5), refused on R300/R400.
  Compiled txl;
  compile(txl, std::string(kHead) + samp + "0: TXL OUT[0], IN[0], SAMP[0], 2D\n1: END\n", id);
  CHECK(txl.error == (r500 ? ShaderError::None : ShaderError::Unsupported));
  if (r500 && txl.error == ShaderError::None) {
    px = execute(txl, id, {kA, kB, kC});
    CHECK(px.ok && same(px.color[0], sample_value(0, kA, 5)));
  }
  // A dependent read: the second sample's coordinates come from the first through an ALU instruction (a second node on R300).
  Compiled dep;
  compile(dep, std::string(kHead) + samp + "0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MUL TEMP[1], TEMP[0], IN[1]\n"
                                         "2: TEX TEMP[2], TEMP[1], SAMP[3], 3D\n3: ADD OUT[0], TEMP[2], IN[2]\n4: END\n", id);
  CHECK(dep.error == ShaderError::None);
  if (dep.error == ShaderError::None) {
    if (!r500) CHECK(dep.binary.metadata.target[kFsNodes] == 2 && dep.binary.metadata.target[kFsTexCount] == 2);
    px = execute(dep, id, {kA, kB, kC});
    Vec t0 = sample_value(0, kA, 1), t1;
    for (int k = 0; k < 4; ++k) t1.v[k] = t0.v[k] * kB.v[k];
    const Vec t2 = sample_value(3, t1, 1);
    CHECK(px.ok && same(px.color[0], each2(t2, kC, [](float x, float y) { return x + y; }), 1e-5f));
    CHECK(dep.binary.metadata.samplers_used == 0x9);
  }
  // An independent read after ALU work joins the first node.
  Compiled hoist;
  compile(hoist, std::string(kHead) + samp + "0: MUL TEMP[1], IN[0], IN[1]\n1: TEX TEMP[2], IN[2], SAMP[0], 2D\n"
                                           "2: ADD OUT[0], TEMP[2], TEMP[1]\n3: END\n", id);
  CHECK(hoist.error == ShaderError::None);
  if (hoist.error == ShaderError::None) {
    if (!r500) CHECK(hoist.binary.metadata.target[kFsNodes] == 1);
    px = execute(hoist, id, {kA, kB, kC});
    CHECK(px.ok && same(px.color[0], each2(sample_value(0, kC, 1), each2(kA, kB, [](float x, float y) { return x * y; }),
                                         [](float x, float y) { return x + y; })));
  }
  // Moving a sample ahead of an ALU instruction that reads its destination would change it: a new node.
  Compiled war;
  compile(war, std::string(kHead) + samp + "0: MOV TEMP[1], IN[0]\n1: ADD TEMP[2], TEMP[1], IN[1]\n2: TEX TEMP[1], IN[2], SAMP[0], 2D\n"
                                         "3: ADD OUT[0], TEMP[2], TEMP[1]\n4: END\n", id);
  CHECK(war.error == ShaderError::None);
  if (war.error == ShaderError::None) {
    if (!r500) CHECK(war.binary.metadata.target[kFsNodes] == 2);
    px = execute(war, id, {kA, kB, kC});
    CHECK(px.ok && same(px.color[0], each2(each2(kA, kB, [](float x, float y) { return x + y; }), sample_value(0, kC, 1),
                                         [](float x, float y) { return x + y; })));
  }
  // Four levels of dependent reads: more than the four nodes allow on R300/R400.
  std::string chain = std::string(kHead) + samp + "0: TEX TEMP[0], IN[0], SAMP[0], 2D\n";
  for (int k = 1; k <= 4; ++k) {
    chain += std::to_string(2 * k - 1) + ": ADD TEMP[1], TEMP[0], IN[1]\n";
    chain += std::to_string(2 * k) + ": TEX TEMP[0], TEMP[1], SAMP[0], 2D\n";
  }
  chain += "20: MOV OUT[0], TEMP[0]\n21: END\n";
  Compiled deep;
  compile(deep, chain, id);
  CHECK(deep.error == (r500 ? ShaderError::None : ShaderError::TooLarge));
  if (r500 && deep.error == ShaderError::None) {
    px = execute(deep, id, {kA, kB, kC});
    Vec t = sample_value(0, kA, 1);
    for (int k = 1; k <= 4; ++k) t = sample_value(0, each2(t, kB, [](float x, float y) { return x + y; }), 1);
    CHECK(px.ok && same(px.color[0], t, 1e-5f));
  }
  // KILL_IF on a component below zero (kA.y and .w are negative) and not (kB.xyw >= 0 but z < 0; kC all but x positive).
  px = run_body(id, "0: KILL_IF IN[0]\n1: MOV OUT[0], IN[1]\n", {}, samp);
  CHECK(px.ok && px.killed);
  px = run_body(id, "0: KILL_IF |IN[0]|\n1: MOV OUT[0], IN[1]\n", {}, samp);
  CHECK(px.ok && !px.killed && same(px.color[0], kB));
  px = run_body(id, "0: KILL_IF IN[2].yzww\n1: MOV OUT[0], IN[1]\n", {}, samp);
  CHECK(px.ok && !px.killed);
  px = run_body(id, "0: KILL\n1: MOV OUT[0], IN[1]\n", {}, samp);
  CHECK(px.ok && px.killed);
  Compiled k;
  compile(k, std::string(kHead) + "0: KILL\n1: END\n", id);
  CHECK(k.error == ShaderError::None && k.binary.metadata.discards && (k.binary.metadata.target[kFsFlags] & kFsFlagKills));
}

// IF / ELSE / ENDIF: nested, with every combination of conditions, a KILL inside one side and writes to an output and a temporary.
void test_branches(uint16_t id) {
  const std::string body =
      "0: MOV TEMP[0], IN[2]\n"
      "1: IF IN[0].xxxx\n"
      "2:   ADD TEMP[0].xy, TEMP[0], IN[1]\n"
      "3:   IF IN[0].yyyy\n"
      "4:     MUL TEMP[0].z, TEMP[0], IN[1]\n"
      "5:   ELSE\n"
      "6:     MOV TEMP[0].w, IN[1].xxxx\n"
      "7:     KILL_IF IN[0].zzzz\n"
      "8:   ENDIF\n"
      "9: ELSE\n"
      "10:  MOV TEMP[0].x, IN[1].wwww\n"
      "11: ENDIF\n"
      "12: MOV OUT[0], TEMP[0]\n";
  for (int mask = 0; mask < 8; ++mask) {
    const float x = mask & 1 ? 1.5f : 0.0f, y = mask & 2 ? -2.0f : 0.0f, z = mask & 4 ? -1.0f : 1.0f;
    const Vec in0 = v4(x, y, z, 0);
    Vec want = kC;
    bool killed = false;
    if (x != 0) {
      want.v[0] += kB.v[0], want.v[1] += kB.v[1];
      if (y != 0) {
        want.v[2] *= kB.v[2];
      } else {
        want.v[3] = kB.v[0];
        killed = z < 0;
      }
    } else {
      want.v[0] = kB.v[3];
    }
    const Pixel px = run_body(id, body, {}, "", {in0, kB, kC});
    CHECK(px.ok && px.killed == killed);
    if (!killed) CHECK(same(px.color[0], want));
    if (!px.ok || px.killed != killed || (!killed && !same(px.color[0], want))) {
      printf("  branches on %04x, mask %d: got (%g %g %g %g) killed %d\n", id, mask, px.color[0].v[0], px.color[0].v[1],
             px.color[0].v[2], px.color[0].v[3], px.killed);
    }
  }
  Compiled c;
  compile(c, std::string(kHead) + body + "99: END\n", id);
  CHECK(c.error == ShaderError::None && c.binary.metadata.target[kFsBranchDepth] == (chip(id).r500_group() ? 2u : 0u));
  // An unconditional KILL inside a branch kills only where the branch runs.
  for (float cond : {0.0f, 2.0f}) {
    const Pixel px = run_body(id, "0: IF IN[0].xxxx\n1: KILL\n2: ENDIF\n3: MOV OUT[0], IN[1]\n", {}, "", {v4(cond, 0, 0, 0), kB, kC});
    CHECK(px.ok && px.killed == (cond != 0));
  }
  // Unbalanced constructs are parse errors.
  for (const char* bad : {"0: ELSE\n", "0: ENDIF\n", "0: IF IN[0].xxxx\n"}) {
    Compiled e;
    compile(e, std::string(kHead) + bad + "9: END\n", id);
    CHECK(e.error == ShaderError::Parse);
  }
}

void test_outputs(uint16_t id) {
  // Depth from POSITION.z and two colour targets.
  Compiled c;
  compile(c, "FRAG\nDCL IN[0], GENERIC[0]\nDCL IN[1], COLOR[0]\nDCL OUT[0], POSITION\nDCL OUT[1], COLOR[2]\nDCL OUT[2], COLOR[0]\n"
             "0: MOV OUT[0].z, IN[0].wwww\n1: MOV OUT[1], IN[1]\n2: MUL OUT[2], IN[0], IN[1]\n3: END\n", id);
  CHECK(c.error == ShaderError::None);
  if (c.error != ShaderError::None) return;
  const gpu::ShaderMetadata& m = c.binary.metadata;
  CHECK(m.stage == gpu::ShaderBackendStage::Fragment && m.writes_depth && m.color_outputs == 0x5 && !m.discards);
  CHECK(m.outputs[0].location == gpu::ShaderLink::kNoLocation && m.outputs[1].location == 2 && m.outputs[2].location == 0);
  CHECK(m.input_count == 2 && m.inputs[0].location == 0 && m.inputs[1].location == 1 && m.inputs[1].semantic == gcn::TgsiSemantic::Color);
  CHECK(m.target[kFsWFmt] == 1 && m.target[kFsDepthSrc] == 1 && (m.target[kFsFlags] & kFsFlagDepth));
  CHECK(m.code_bytes == c.binary.code.size());
  const Pixel px = execute(c, id, {kA, kB});
  CHECK(px.ok && near(px.depth, kA.v[3], 1e-6f) && same(px.color[2], kB) && same(px.color[0], each2(kA, kB, [](float x, float y) { return x * y; })));
  // COLOR[0] to every bound target.
  gpu::ShaderOptions three;
  three.color_targets = 3;
  Compiled b;
  compile(b, "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", id, three);
  CHECK(b.error == ShaderError::None && b.binary.metadata.color_outputs == 0x7);
  if (b.error == ShaderError::None) {
    const Pixel p3 = execute(b, id, {kA});
    CHECK(p3.ok && same(p3.color[0], kA) && same(p3.color[1], kA) && same(p3.color[2], kA) && same(p3.color[3], Vec{}));
  }
  // A program that writes nothing still builds (a no-op ALU instruction / the closing output instruction).
  Compiled e;
  compile(e, "FRAG\nDCL OUT[0], COLOR\n0: END\n", id);
  CHECK(e.error == ShaderError::None && e.binary.metadata.color_outputs == 0);
  if (e.error == ShaderError::None) CHECK(execute(e, id, {}).ok);
}

// A long program: past 64 ALU instructions the R400 class switches to the extended mode; the R300 group cannot.
void test_long_program() {
  std::string body = "0: MOV TEMP[0], IN[0]\n";
  for (int k = 1; k <= 80; ++k) body += std::to_string(k) + ": ADD TEMP[0], TEMP[0], IN[1]\n";
  body += "81: MOV OUT[0], TEMP[0]\n";
  Vec want = kA;
  for (int k = 0; k < 80; ++k) want = each2(want, kB, [](float x, float y) { return x + y; });
  for (uint16_t id : kChips) {
    Compiled c;
    compile(c, std::string(kHead) + body + "99: END\n", id);
    if (id == kR300) {
      CHECK(c.error == ShaderError::TooLarge);
      continue;
    }
    CHECK(c.error == ShaderError::None);
    if (c.error != ShaderError::None) continue;
    if (!chip(id).r500_group()) CHECK((c.binary.metadata.target[kFsFlags] & kFsFlagExtended) != 0);
    const Pixel px = execute(c, id, {kA, kB});
    CHECK(px.ok && same(px.color[0], want, 1e-4f));
  }
  // 600 instructions: more than R500's 512.
  std::string longer = std::string(kHead);
  for (int k = 0; k < 600; ++k) longer += std::to_string(k) + ": ADD TEMP[0], TEMP[0], IN[1]\n";
  longer += "600: END\n";
  Compiled r5;
  compile(r5, longer, kR520);
  CHECK(r5.error == ShaderError::TooLarge);
}

void test_refusals_and_binary() {
  auto error = [](const std::string& text, uint16_t id) {
    Compiled x;
    compile(x, text, id);
    return x.error;
  };
  for (uint16_t id : kChips) {
    CHECK(error("FRAG\nDCL IN[0], FACE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", id) == ShaderError::Unsupported);
    CHECK(error(std::string(kHead) + "0: UADD OUT[0], IN[0], IN[1]\n1: END\n", id) == ShaderError::Unsupported);
    CHECK(error(std::string(kHead) + "0: UIF IN[0].xxxx\n1: ENDIF\n2: END\n", id) == ShaderError::Unsupported);
    CHECK(error(std::string(kHead) + "DCL SAMP[0]\nDCL SVIEW[0], 2D_ARRAY, FLOAT\n0: TEX OUT[0], IN[0], SAMP[0], 2D_ARRAY\n1: END\n", id) ==
          ShaderError::Unsupported);
    CHECK(error("FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: END\n", id) == ShaderError::Unsupported);
    CHECK(error("FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR[4]\n0: MOV OUT[0], IN[0]\n1: END\n", id) == ShaderError::Unsupported);
    CHECK(error(std::string(kHead) + "0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n", id) != ShaderError::None);   // no SAMP declared
    CHECK(error(std::string(kHead) + "0: MOV OUT[0], TEMP[9]\n1: END\n", id) == ShaderError::Parse);
    // Too many temporaries for the chip.
    const uint32_t limit = chip(id).r500_group() ? 128 : chip(id).r400_class_pixels() ? 64 : 32;
    CHECK(error("FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL TEMP[0.." + std::to_string(limit - 1) + "]\n0: MOV OUT[0], IN[0]\n1: END\n", id) ==
          ShaderError::TooLarge);
    // The vertex stage of a program is refused by the fragment stage.
    gpu::ShaderSource vs;
    vs.stage = gpu::ShaderBackendStage::Fragment;
    vs.text = StringView("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n");
    Compiled x;
    CHECK(AmdR300ShaderBackend(x.arena, chip(id)).supports(gpu::ShaderBackendStage::Fragment));
    CHECK(AmdR300ShaderBackend(x.arena, chip(id)).compile(vs, gpu::ShaderOptions{}, x.binary) == ShaderError::BadArgument);
    // max_code_bytes.
    gpu::ShaderOptions small;
    small.max_code_bytes = 8;
    Compiled s;
    compile(s, std::string(kHead) + "0: MOV OUT[0], IN[0]\n1: END\n", id, small);
    CHECK(s.error == ShaderError::TooLarge);
  }
  // Nine IF levels: more than the R300/R400 predicate rows; R500 takes them in full flow-control mode.
  std::string nest = std::string(kHead);
  for (int k = 0; k < 9; ++k) nest += std::to_string(k) + ": IF IN[0].xxxx\n";
  nest += "20: MOV OUT[0], IN[1]\n";
  for (int k = 0; k < 9; ++k) nest += std::to_string(30 + k) + ": ENDIF\n";
  nest += "50: END\n";
  CHECK(error(nest, kR420) == ShaderError::TooLarge);
  Compiled n5;
  compile(n5, nest, kR520);
  CHECK(n5.error == ShaderError::None);
  if (n5.error == ShaderError::None) {
    CHECK((n5.binary.metadata.target[kFsFcCtrl] >> 31) == 1 && n5.binary.metadata.target[kFsBranchDepth] == 9);
    const Pixel px = execute(n5, kR520, {v4(1, 0, 0, 0), kB});
    CHECK(px.ok && same(px.color[0], kB));
  }

  // Unpacking: the binary of each kind is refused by the other, and every truncation of the code is refused.
  for (uint16_t id : {kR420, kR520}) {
    Compiled c;
    compile(c, std::string(kHead) + "DCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: MUL OUT[0], TEMP[0], IN[1]\n2: END\n", id);
    CHECK(c.error == ShaderError::None);
    DmaArena arena;
    UsProgram us(arena);
    R5Program r5(arena);
    const bool r500 = chip(id).r500_group();
    CHECK(fragment_us_program(c.binary, &us) == !r500 && fragment_r5_program(c.binary, &r5) == r500);
    const uint64_t size = c.binary.code.size();
    for (uint64_t cut = 0; cut < size; cut += 4) {
      gpu::ShaderBinary t(arena);
      t.metadata = c.binary.metadata;
      CHECK(t.code.append(c.binary.code.view().first(cut)));
      CHECK(!fragment_us_program(t, &us) && !fragment_r5_program(t, &r5));
    }
    // A count that does not match the code.
    gpu::ShaderBinary t(arena);
    t.metadata = c.binary.metadata;
    CHECK(t.code.append(c.binary.code.view()));
    t.metadata.target[kFsAluCount] += 1;
    CHECK(!fragment_us_program(t, &us) && !fragment_r5_program(t, &r5));
    t.metadata.target[kFsAluCount] = 0;
    CHECK(!fragment_us_program(t, &us) && !fragment_r5_program(t, &r5));
  }
}

// The R300/R400 code words of a known program, computed by hand from 11.10: MOV OUT[0], IN[0] is one ALU instruction reading temporary 0
// (output RGB and alpha to target 0) after the program's own instruction into the output row.
void test_words() {
  Compiled c;
  compile(c, "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", kR300);
  CHECK(c.error == ShaderError::None);
  if (c.error != ShaderError::None) return;
  const gpu::ShaderMetadata& m = c.binary.metadata;
  CHECK(m.target[kFsAluCount] == 2 && m.target[kFsTexCount] == 0 && m.target[kFsNodes] == 1 && c.binary.code.size() == 40);
  CHECK(m.target[kFsConfig] == 0 && m.target[kFsPixsize] == 1 && m.target[kFsCodeAddr0 + 3] == (0u | 1u << 6 | 1u << 22));
  CHECK(m.target[kFsCodeOffset] == (1u << 6));
  DmaArena arena;
  UsProgram us(arena);
  CHECK(fragment_us_program(c.binary, &us) && us.alu.count() == 2);
  if (us.alu.count() != 2) return;
  // Instruction 0: temporary 1 (the output row) = r0 x 1 + 0: RGB selectors src0.rgb, 1.0, 0.0; alpha src0.a, 1.0, 0.0.
  CHECK(us.alu[0].rgb_addr == (0u | 1u << 18 | 7u << 23));
  CHECK(us.alu[0].rgb_inst == (0u | 21u << 7 | 20u << 14));
  CHECK(us.alu[0].alpha_addr == (0u | 1u << 18 | 1u << 23));
  CHECK(us.alu[0].alpha_inst == (9u | 17u << 7 | 16u << 14));
  // Instruction 1: the output of r1 to target 0.
  CHECK(us.alu[1].rgb_addr == (1u | 7u << 26) && us.alu[1].alpha_addr == (1u | 1u << 24));
  CHECK(us.alu[1].rgb_inst == us.alu[0].rgb_inst && us.alu[1].alpha_inst == us.alu[0].alpha_inst);
}

}  // namespace

int main() {
  for (uint16_t id : kChips) {
    test_operations(id);
    test_constants(id);
    test_textures(id);
    test_branches(id);
    test_outputs(id);
  }
  test_long_program();
  test_refusals_and_binary();
  test_words();
  if (g_failed) {
    printf("AmdR300FragmentCompilerTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR300FragmentCompilerTest: all passed\n");
  return 0;
}
