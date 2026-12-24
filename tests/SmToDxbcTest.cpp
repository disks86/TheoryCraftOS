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

// Host-side tests of src/Windows/d3d9/sm_to_dxbc.h, which makes Shader Model 4 of a Direct3D 9 shader for d3d9.dll:
//   - shaders a compiler made (tests/data/d3d9, scripts/gen-d3d9-test-shaders.sh) are translated, the kernel's compiler takes the result, and - where
//     the kernel's own compiler for Direct3D 9 bytecode takes the shader too - both programs give the same numbers for the same inputs;
//   - shaders written here token by token, one for each kind of instruction, give the numbers worked out here - pixel shaders 1.x among them, with
//     their modifiers, factors and texture registers;
//   - the end of a pixel shader does the alpha test and fog its state registers ask for;
//   - what is refused is refused, and shaders that end early or have a bit turned (every length, bits all over) are taken or refused without a
//     wrong read (the test runs under ASan and UBSan), and what is taken of them the kernel's compiler takes or refuses the same way.
#include <math.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <functional>
#include <string>
#include <vector>
#include "Kernel/Dxgkrnl/D3d9Shader.hpp"
#include "../src/Windows/d3d9/sm_to_dxbc.h"

using namespace dxgk;

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct HostAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    void* p = nullptr;
    if (posix_memalign(&p, alignment < sizeof(void*) ? sizeof(void*) : alignment, size)) return nullptr;
    ++live;
    return p;
  }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

using Tokens = std::vector<uint32_t>;

// (the two big structures of a translation, once)
SmShader g_shader;
SmContext g_context;

Tokens read_tokens(const char* name) {
  const std::string path = std::string("tests/data/d3d9/") + name;
  FILE* f = fopen(path.c_str(), "rb");
  Tokens out;
  if (!f) return out;
  uint32_t word;
  while (fread(&word, 4, 1, f) == 1) out.push_back(word);
  fclose(f);
  return out;
}

UniquePointer<D3d9Program> compile_translated(HostAllocator& allocator, const SmShader& shader, NtStatus* status_out = nullptr) {
  UniquePointer<D3d9Program> p;
  const NtStatus s = D3d9Program::compile_dxbc(allocator, ConstByteView(shader.dxbc, shader.dxbc_size), &p);
  if (status_out) *status_out = s;
  return p;
}

bool near_value(float a, float b) {
  if (isnan(a) || isnan(b)) return isnan(a) == isnan(b);
  const float scale = fabsf(a) > fabsf(b) ? fabsf(a) : fabsf(b);
  return fabsf(a - b) <= 1e-4f * (scale > 1.0f ? scale : 1.0f);
}

// ---- the token streams written here --------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kTemp = 0, kInput = 1, kConst = 2, kAddr = 3, kRastOut = 4, kAttrOut = 5, kTexOut = 6, kConstInt = 7, kColorOut = 8, kDepthOut = 9, kSampler = 10,
                   kConstBool = 14, kLabel = 18, kPredicate = 19;
constexpr uint32_t kXyzw = 0xE4;

uint32_t reg(uint32_t type, uint32_t number) { return 0x80000000u | ((type & 7) << 28) | ((type & 0x18) << 8) | number; }
uint32_t dst(uint32_t type, uint32_t number, uint32_t mask = 0xF, bool saturate = false) { return reg(type, number) | (mask << 16) | (saturate ? 1u << 20 : 0u); }
uint32_t src(uint32_t type, uint32_t number, uint32_t swizzle = kXyzw, uint32_t modifier = 0) { return reg(type, number) | (swizzle << 16) | (modifier << 24); }
constexpr uint32_t swz(uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return x | y << 2 | z << 4 | w << 6; }
uint32_t float_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

struct Asm {
  Tokens t;
  bool vertex;
  bool lengths;      // (an instruction says how many parameters it has from Shader Model 2 on)
  Asm(bool vertex_stage, uint32_t major, uint32_t minor) : vertex(vertex_stage), lengths(major >= 2) {
    t.push_back((vertex ? 0xFFFE0000u : 0xFFFF0000u) | (major << 8) | minor);
    if (vertex) {      // v0 the position, v1 a colour, v2 texture coordinates
      dcl(0, 0, reg(kInput, 0));
      dcl(10, 0, reg(kInput, 1));
      dcl(5, 0, reg(kInput, 2));
    }
  }
  Asm& dcl(uint32_t usage, uint32_t index, uint32_t register_token) {
    t.insert(t.end(), {31u | (2u << 24), 0x80000000u | usage | (index << 16), register_token | (0xFu << 16)});
    return *this;
  }
  Asm& def(uint32_t number, float x, float y, float z, float w) {
    t.insert(t.end(), {81u | (5u << 24), dst(kConst, number), float_bits(x), float_bits(y), float_bits(z), float_bits(w)});
    return *this;
  }
  Asm& ins(uint32_t op, std::initializer_list<uint32_t> parameters, uint32_t flags = 0) {
    t.push_back(op | (flags << 16) | (lengths ? static_cast<uint32_t>(parameters.size()) << 24 : 0u));
    t.insert(t.end(), parameters);
    return *this;
  }
  Tokens end() {
    Tokens out = t;
    out.push_back(0x0000FFFF);
    return out;
  }
};

// What the tests give a shader: the inputs v0 .. v2 (a pixel shader: the two colours and two sets of texture coordinates), and the constants.
const float kIn[4][4] = {{0.25f, -0.5f, 0.75f, 1.0f}, {0.3f, -0.6f, 2.4f, 0.5f}, {0.125f, 0.875f, 0.0f, 1.0f}, {1.5f, 0.2f, -0.3f, 0.9f}};
const float kMore[2][4] = {{0.5f, 0.25f, -1.0f, 1.0f}, {2.0f, 0.0f, 0.5f, 1.0f}};
const float kFog = 0.25f;
float constant_value(unsigned reg_number, unsigned component) { return 0.1f * static_cast<float>(reg_number + 1) + 0.37f * static_cast<float>(component) - 0.5f; }

struct Result { float position[4]; float colour[4]; float depth[4]; bool alive; bool ok; bool has_depth; };

// The depth of the pixel a pixel shader runs for, and the 1 / w its position has.
float g_depth = 0.0f, g_inverse_w = 0.0f;
// What a pixel shader's state registers hold in the tests that do not say: no alpha test, no fog.
float g_state[SM_STATE_REGISTERS][4];
// (a vertex shader's state register: no half-pixel move, so that its position is the kernel's own compiler's)
void put_state(uint8_t* constants) {
  if (!g_shader.vertex) memcpy(constants + g_shader.state_register * 16, g_state, sizeof g_state);
  else memset(constants + g_shader.state_register * 16, 0, 16 * SM_VS_STATE_REGISTERS);
}

// Translates, compiles and runs: a vertex shader's position and COLOR0, a pixel shader's colour. `bools`: the device's bool constants (bit n: b<n>).
Result run_tokens(HostAllocator& allocator, const Tokens& tokens, uint32_t bools = 0, int* translate_status = nullptr) {
  Result r = {};
  const int status = sm_translate(tokens.data(), tokens.size(), &g_shader, &g_context);
  if (translate_status) *translate_status = status;
  if (status != SM_OK) return r;
  UniquePointer<D3d9Program> program = compile_translated(allocator, g_shader);
  if (!program) return r;
  static uint8_t constants[8192];
  memset(constants, 0, sizeof constants);
  for (unsigned n = 0; n < g_shader.float_registers; ++n)
    for (unsigned k = 0; k < 4; ++k) { const float v = constant_value(n, k); memcpy(constants + n * 16 + k * 4, &v, 4); }
  if (g_shader.bools_used)
    for (unsigned n = 0; n < 16; ++n) { const uint32_t v = (bools >> n & 1) ? 0xFFFFFFFFu : 0u; memcpy(constants + (g_shader.float_registers + n) * 16, &v, 4); }
  put_state(constants);
  graphics::Vec4 in[16] = {};
  for (unsigned i = 0; i < 4; ++i) in[i] = {kIn[i][0], kIn[i][1], kIn[i][2], kIn[i][3]};
  if (!g_shader.vertex) {      // (a pixel shader: texture coordinates 2 and 3 as well)
    in[4] = {kMore[0][0], kMore[0][1], kMore[0][2], kMore[0][3]};
    in[5] = {kMore[1][0], kMore[1][1], kMore[1][2], kMore[1][3]};
    in[SM_SLOT_TEXCOORD + 8 - 1] = {kFog, 0, 0, 0};      // (the vertex shader's fog factor)
  }
  if (g_shader.vertex) {
    graphics::ShaderIo io = {};
    program->run_vertex(in, constants, &io);
    const float p[4] = {io.position.x, io.position.y, io.position.z, io.position.w}, c[4] = {io.varying[0].x, io.varying[0].y, io.varying[0].z, io.varying[0].w};
    memcpy(r.position, p, sizeof p);
    memcpy(r.colour, c, sizeof c);
    r.alive = true;
  } else {
    graphics::Vec4 colours[graphics::kMaxColorTargets] = {};
    graphics::FragmentContext context;
    context.position = {32.5f, 16.5f, g_depth, g_inverse_w};
    r.has_depth = program->writes_depth();
    context.depth_out = &r.depth[0];
    r.alive = program->run_fragment_ex(in, context, constants, nullptr, &colours[0]);
    const float c[4] = {colours[0].x, colours[0].y, colours[0].z, colours[0].w};
    memcpy(r.colour, c, sizeof c);
  }
  r.ok = true;
  return r;
}

// A vertex shader of Shader Model 2 whose body leaves its result in r0: the position is v0, the result goes out as COLOR0.
Result run_vertex_body(HostAllocator& allocator, const std::function<void(Asm&)>& body, uint32_t bools = 0) {
  Asm a(true, 2, 0);
  body(a);
  a.ins(1, {dst(kRastOut, 0), src(kInput, 0)});
  a.ins(1, {dst(kAttrOut, 0), src(kTemp, 0)});
  return run_tokens(allocator, a.end(), bools);
}
bool colour_is(const Result& r, float x, float y, float z, float w) {
  const float want[4] = {x, y, z, w};
  bool same = r.ok;
  for (unsigned k = 0; k < 4; ++k) same = same && near_value(r.colour[k], want[k]);
  if (!same) printf("  got %g %g %g %g, wanted %g %g %g %g%s\n", r.colour[0], r.colour[1], r.colour[2], r.colour[3], x, y, z, w, r.ok ? "" : " (not translated or compiled)");
  return same;
}
float cv(unsigned n, unsigned k) { return constant_value(n, k); }

void test_instructions(HostAllocator& allocator) {
  const float* v1 = kIn[1];
  // a constant the shader defines; a swizzle and a negation of it
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.def(5, 1, 2, 3, 4).ins(1, {dst(kTemp, 0), src(kConst, 5, swz(3, 2, 1, 0), 1)}); }), -4, -3, -2, -1));
  // add, sub, mul, mad; a write mask; saturate
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.ins(3, {dst(kTemp, 0), src(kInput, 1), src(kConst, 0)}); }), v1[0] - cv(0, 0), v1[1] - cv(0, 1), v1[2] - cv(0, 2), v1[3] - cv(0, 3)));
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) {
          a.ins(1, {dst(kTemp, 0), src(kConst, 1)});
          a.ins(4, {dst(kTemp, 0, 0x5), src(kInput, 1), src(kConst, 0), src(kConst, 2, swz(3, 3, 3, 3), 1)});
        }), v1[0] * cv(0, 0) - cv(2, 3), cv(1, 1), v1[2] * cv(0, 2) - cv(2, 3), cv(1, 3)));
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.ins(5, {dst(kTemp, 0, 0xF, true), src(kInput, 1), src(kInput, 1)}); }), 0.09f, 0.36f, 1.0f, 0.25f));
  // rcp, rsq (of the absolute value), exp and log to the base 2, frc, abs, min, max
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) {
          a.ins(6, {dst(kTemp, 0, 0x1), src(kInput, 1, swz(3, 3, 3, 3))});
          a.ins(7, {dst(kTemp, 0, 0x2), src(kInput, 1, swz(1, 1, 1, 1))});
          a.ins(14, {dst(kTemp, 0, 0x4), src(kInput, 1, swz(0, 0, 0, 0))});
          a.ins(15, {dst(kTemp, 0, 0x8), src(kInput, 1, swz(2, 2, 2, 2))});
        }), 2.0f, 1.0f / sqrtf(0.6f), powf(2.0f, 0.3f), log2f(2.4f)));
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) {
          a.ins(19, {dst(kTemp, 0, 0x1), src(kInput, 1, swz(2, 2, 2, 2))});
          a.ins(35, {dst(kTemp, 0, 0x2), src(kInput, 1)});
          a.ins(10, {dst(kTemp, 0, 0x4), src(kInput, 1), src(kInput, 1, swz(0, 0, 0, 0))});
          a.ins(11, {dst(kTemp, 0, 0x8), src(kInput, 1), src(kInput, 1, swz(2, 2, 2, 2))});
        }), 2.4f - 2.0f, 0.6f, 0.3f, 2.4f));
  // slt and sge give 1 or 0; sgn gives -1, 0 or 1
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) {
          a.def(9, 0, 0, 0, 0);
          a.ins(12, {dst(kTemp, 0, 0x3), src(kInput, 1), src(kConst, 9)});
          a.ins(13, {dst(kTemp, 0, 0xC), src(kInput, 1), src(kInput, 1, swz(3, 3, 3, 3))});
        }), 0, 1, 1, 1));
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.def(9, 0.3f, 0, 0, 0).ins(3, {dst(kTemp, 1), src(kInput, 1), src(kConst, 9, 0)}).ins(34, {dst(kTemp, 0), src(kTemp, 1), src(kTemp, 2), src(kTemp, 3)}); }), 0, -1, 1, 1));
  // dot products; dst; lit
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) {
          a.ins(8, {dst(kTemp, 0, 0x3), src(kInput, 1), src(kInput, 0)});
          a.ins(9, {dst(kTemp, 0, 0xC), src(kInput, 1), src(kInput, 0)});
        }), 0.3f * 0.25f + 0.6f * 0.5f + 2.4f * 0.75f, 2.175f, 2.175f + 0.5f, 2.675f));
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.ins(17, {dst(kTemp, 0), src(kInput, 1), src(kInput, 0)}); }), 1, -0.6f * -0.5f, 2.4f, 1.0f));
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.ins(16, {dst(kTemp, 0), src(kInput, 0, swz(0, 2, 2, 3))}); }), 1, 0.25f, powf(0.75f, 1.0f), 1));
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.ins(16, {dst(kTemp, 0), src(kInput, 1)}); }), 1, 0.3f, 0, 1));      // (a.y is not above 0: no highlight)
  // cross product, normalize, lrp, pow
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.ins(1, {dst(kTemp, 0), src(kInput, 0)}).ins(33, {dst(kTemp, 0, 0x7), src(kInput, 1), src(kInput, 0)}); }),
                  -0.6f * 0.75f - 2.4f * -0.5f, 2.4f * 0.25f - 0.3f * 0.75f, 0.3f * -0.5f - -0.6f * 0.25f, 1.0f));
  {
    const float length = sqrtf(0.25f * 0.25f + 0.5f * 0.5f + 0.75f * 0.75f);
    CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.ins(36, {dst(kTemp, 0), src(kInput, 0)}); }), 0.25f / length, -0.5f / length, 0.75f / length, 1.0f / length));
  }
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.ins(18, {dst(kTemp, 0), src(kInput, 2), src(kInput, 0), src(kInput, 1)}); }),
                  0.125f * (0.25f - 0.3f) + 0.3f, 0.875f * (-0.5f + 0.6f) - 0.6f, 2.4f, 1.0f));
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.ins(32, {dst(kTemp, 0), src(kInput, 1, swz(1, 1, 1, 1)), src(kInput, 1, swz(2, 2, 2, 2))}); }),
                  powf(0.6f, 2.4f), powf(0.6f, 2.4f), powf(0.6f, 2.4f), powf(0.6f, 2.4f)));
  // sincos: x the cosine, y the sine (Shader Model 2 gives it two constants that are not needed)
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) {
          a.ins(1, {dst(kTemp, 0), src(kInput, 0)});
          a.ins(37, {dst(kTemp, 0, 0x3), src(kInput, 1, swz(0, 0, 0, 0)), src(kConst, 0), src(kConst, 1)});
        }), cosf(0.3f), sinf(0.3f), 0.75f, 1.0f));
  // a matrix of four rows of constants; one of three by three
  {
    float want[4];
    for (unsigned row = 0; row < 4; ++row) want[row] = 0.25f * cv(2 + row, 0) - 0.5f * cv(2 + row, 1) + 0.75f * cv(2 + row, 2) + cv(2 + row, 3);
    CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.ins(20, {dst(kTemp, 0), src(kInput, 0), src(kConst, 2)}); }), want[0], want[1], want[2], want[3]));
    for (unsigned row = 0; row < 3; ++row) want[row] = 0.25f * cv(2 + row, 0) - 0.5f * cv(2 + row, 1) + 0.75f * cv(2 + row, 2);
    CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.ins(1, {dst(kTemp, 0), src(kInput, 0)}).ins(23, {dst(kTemp, 0, 0x7), src(kInput, 0), src(kConst, 2)}); }),
                    want[0], want[1], want[2], 1.0f));
  }
  // a constant far up the block, and constants addressed through a0 (2.4 is nearest 2)
  CHECK(colour_is(run_vertex_body(allocator, [](Asm& a) { a.ins(1, {dst(kTemp, 0), src(kConst, 100)}); }), cv(100, 0), cv(100, 1), cv(100, 2), cv(100, 3)));
  {
    const Result r = run_vertex_body(allocator, [](Asm& a) {
      a.ins(46, {dst(kAddr, 0, 0x1), src(kInput, 1, swz(2, 2, 2, 2))});
      a.t.push_back(1u | (3u << 24));      // mov r0, c[a0.x + 10]
      a.t.push_back(dst(kTemp, 0));
      a.t.push_back(src(kConst, 10) | 0x2000u);
      a.t.push_back(src(kAddr, 0, swz(0, 0, 0, 0)));
    });
    CHECK(colour_is(r, cv(12, 0), cv(12, 1), cv(12, 2), cv(12, 3)));
    CHECK(g_shader.relative && g_shader.float_registers == SM_RELATIVE_REGISTERS);
  }
  // if on a bool the shader defines, on one of the device's, and on a comparison
  auto branch = [](uint32_t which) {
    return [which](Asm& a) {
      if (which == 0) a.t.insert(a.t.end(), {47u | (2u << 24), dst(kConstBool, 3), 1u});      // defb b3, true
      if (which <= 1) a.ins(40, {src(kConstBool, which == 0 ? 3 : 5)});
      else a.ins(41, {src(kInput, 1, swz(0, 0, 0, 0)), src(kInput, 1, swz(3, 3, 3, 3))}, which == 2 ? 4 /* < */ : 1 /* > */);
      a.ins(1, {dst(kTemp, 0), src(kInput, 0)});
      a.ins(42, {});
      a.ins(1, {dst(kTemp, 0), src(kInput, 1)});
      a.ins(43, {});
    };
  };
  CHECK(colour_is(run_vertex_body(allocator, branch(0)), 0.25f, -0.5f, 0.75f, 1.0f));
  CHECK(colour_is(run_vertex_body(allocator, branch(1), 1u << 5), 0.25f, -0.5f, 0.75f, 1.0f));
  CHECK(g_shader.bools_used && g_shader.constant_registers == g_shader.float_registers + SM_BOOL_REGISTERS + SM_VS_STATE_REGISTERS);
  CHECK(colour_is(run_vertex_body(allocator, branch(1), ~(1u << 5)), 0.3f, -0.6f, 2.4f, 0.5f));
  CHECK(colour_is(run_vertex_body(allocator, branch(2)), 0.25f, -0.5f, 0.75f, 1.0f));      // 0.3 < 0.5
  CHECK(colour_is(run_vertex_body(allocator, branch(3)), 0.3f, -0.6f, 2.4f, 0.5f));        // 0.3 > 0.5 is not so

  // a pixel shader: its inputs by what they are (v0, v1 the colours, t0, t1 the texture coordinates), cmp, dp2add, texkill
  auto pixel = [&](const std::function<void(Asm&)>& body) {
    Asm a(false, 2, 0);
    body(a);
    a.ins(1, {dst(kColorOut, 0), src(kTemp, 0)});
    return run_tokens(allocator, a.end());
  };
  CHECK(colour_is(pixel([](Asm& a) { a.ins(2, {dst(kTemp, 0), src(kInput, 0), src(kAddr, 1)}); }), 0.25f + 1.5f, -0.5f + 0.2f, 0.75f - 0.3f, 1.0f + 0.9f));
  CHECK(colour_is(pixel([](Asm& a) { a.ins(88, {dst(kTemp, 0), src(kInput, 0), src(kInput, 1), src(kAddr, 0)}); }), 0.3f, 0.875f, 2.4f, 0.5f));
  CHECK(colour_is(pixel([](Asm& a) { a.ins(90, {dst(kTemp, 0), src(kInput, 0), src(kInput, 1), src(kAddr, 0, swz(1, 1, 1, 1))}); }),
                  0.25f * 0.3f + 0.5f * 0.6f + 0.875f, 1.25f, 1.25f, 1.25f));
  {
    Result r = pixel([](Asm& a) { a.ins(1, {dst(kTemp, 0), src(kInput, 0)}).ins(65, {dst(kTemp, 0)}); });      // (r0.y is below 0)
    CHECK(r.ok && !r.alive);
    r = pixel([](Asm& a) { a.ins(1, {dst(kTemp, 0), src(kAddr, 0)}).ins(65, {dst(kTemp, 0)}); });
    CHECK(r.ok && r.alive);
  }
  // a vertex shader of Shader Model 3: outputs by their declarations
  {
    Asm a(true, 3, 0);
    a.dcl(0, 0, reg(kTexOut, 0)).dcl(10, 0, reg(kTexOut, 1)).dcl(5, 3, reg(kTexOut, 2));
    a.ins(1, {dst(kTexOut, 0), src(kInput, 0)}).ins(1, {dst(kTexOut, 1), src(kInput, 2)}).ins(1, {dst(kTexOut, 2), src(kInput, 1)});
    const Result r = run_tokens(allocator, a.end());
    CHECK(colour_is(r, 0.125f, 0.875f, 0.0f, 1.0f) && near_value(r.position[0], 0.25f) && near_value(r.position[3], 1.0f));
    CHECK(g_shader.varying_mask == ((1u << SM_SLOT_POSITION) | (1u << SM_SLOT_COLOR) | (1u << (SM_SLOT_TEXCOORD + 3))));
    CHECK(g_shader.input_count == 3 && g_shader.inputs[1].usage == 10 && g_shader.inputs[1].reg == 1 && g_shader.inputs[2].usage == 5);
  }
}

// Pixel shaders 1.x: v0, v1 the colours (kIn[0], kIn[1]); the texture coordinates 0 .. 3 are kIn[2], kIn[3], kMore[0], kMore[1].
void test_pixel_shaders_1(HostAllocator& allocator) {
  const float *v0 = kIn[0], *v1 = kIn[1];
  auto pixel = [&](uint32_t minor, const std::function<void(Asm&)>& body) {
    Asm a(false, 1, minor);
    body(a);
    return run_tokens(allocator, a.end());
  };
  auto shifted = [](uint32_t type, uint32_t number, uint32_t shift, bool saturate = false) { return dst(type, number, 0xF, saturate) | (shift << 24); };
  // the colour is what r0 holds at the end
  CHECK(colour_is(pixel(1, [](Asm& a) { a.ins(1, {dst(kTemp, 0), src(kInput, 1)}); }), v1[0], v1[1], v1[2], v1[3]));
  CHECK(colour_is(pixel(1, [](Asm& a) { a.ins(2, {dst(kTemp, 1), src(kInput, 0), src(kConst, 2)}).ins(5, {dst(kTemp, 0), src(kTemp, 1), src(kInput, 1)}); }),
                  (v0[0] + cv(2, 0)) * v1[0], (v0[1] + cv(2, 1)) * v1[1], (v0[2] + cv(2, 2)) * v1[2], (v0[3] + cv(2, 3)) * v1[3]));
  // the modifiers of a source: _bias, _bx2, 1 - x, _x2, and the negated _bx2
  CHECK(colour_is(pixel(1, [](Asm& a) { a.ins(1, {dst(kTemp, 0), src(kInput, 0, kXyzw, 2)}); }), v0[0] - 0.5f, v0[1] - 0.5f, v0[2] - 0.5f, v0[3] - 0.5f));
  CHECK(colour_is(pixel(1, [](Asm& a) { a.ins(1, {dst(kTemp, 0), src(kInput, 0, kXyzw, 4)}); }), 2 * v0[0] - 1, 2 * v0[1] - 1, 2 * v0[2] - 1, 2 * v0[3] - 1));
  CHECK(colour_is(pixel(1, [](Asm& a) { a.ins(1, {dst(kTemp, 0), src(kInput, 0, kXyzw, 6)}); }), 1 - v0[0], 1 - v0[1], 1 - v0[2], 1 - v0[3]));
  CHECK(colour_is(pixel(4, [](Asm& a) { a.ins(1, {dst(kTemp, 0), src(kInput, 0, swz(2, 2, 2, 3), 7)}); }), 2 * v0[2], 2 * v0[2], 2 * v0[2], 2 * v0[3]));
  CHECK(colour_is(pixel(1, [](Asm& a) { a.ins(2, {dst(kTemp, 0), src(kInput, 0, kXyzw, 5), src(kInput, 1, kXyzw, 4)}); }),
                  -(2 * v0[0] - 1) + 2 * v1[0] - 1, -(2 * v0[1] - 1) + 2 * v1[1] - 1, -(2 * v0[2] - 1) + 2 * v1[2] - 1, -(2 * v0[3] - 1) + 2 * v1[3] - 1));
  // the factor of a destination, and saturation after it
  CHECK(colour_is(pixel(1, [&](Asm& a) { a.ins(2, {shifted(kTemp, 0, 1), src(kInput, 0), src(kInput, 1)}); }), 2 * (v0[0] + v1[0]), 2 * (v0[1] + v1[1]), 2 * (v0[2] + v1[2]), 2 * (v0[3] + v1[3])));
  CHECK(colour_is(pixel(1, [&](Asm& a) { a.ins(1, {shifted(kTemp, 0, 15), src(kInput, 1)}); }), v1[0] / 2, v1[1] / 2, v1[2] / 2, v1[3] / 2));
  CHECK(colour_is(pixel(1, [&](Asm& a) { a.ins(1, {shifted(kTemp, 0, 2, true), src(kInput, 0)}); }), 1, 0, 1, 1));      // (4 x, kept between 0 and 1)
  // lrp, mad, dp3 with a write mask, cnd on r0.a, cmp
  CHECK(colour_is(pixel(1, [](Asm& a) { a.ins(18, {dst(kTemp, 0), src(kInput, 0, swz(3, 3, 3, 3), 2), src(kInput, 0), src(kInput, 1)}); }),
                  0.5f * (v0[0] - v1[0]) + v1[0], 0.5f * (v0[1] - v1[1]) + v1[1], 0.5f * (v0[2] - v1[2]) + v1[2], 0.5f * (v0[3] - v1[3]) + v1[3]));
  {
    const float dot = v0[0] * v1[0] + v0[1] * v1[1] + v0[2] * v1[2];
    CHECK(colour_is(pixel(1, [](Asm& a) { a.ins(1, {dst(kTemp, 0), src(kInput, 0)}).ins(8, {dst(kTemp, 0, 0x7), src(kInput, 0), src(kInput, 1)}); }), dot, dot, dot, v0[3]));
  }
  CHECK(colour_is(pixel(1, [](Asm& a) {      // (r0.a is 1: the first of the two)
          a.ins(1, {dst(kTemp, 0), src(kInput, 0)}).ins(80, {dst(kTemp, 0), src(kTemp, 0, swz(3, 3, 3, 3)), src(kInput, 1), src(kConst, 1)});
        }), v1[0], v1[1], v1[2], v1[3]));
  CHECK(colour_is(pixel(1, [](Asm& a) {      // (r0.a is 0.5, which is not above it: the second)
          a.ins(1, {dst(kTemp, 0), src(kInput, 1)}).ins(80, {dst(kTemp, 0), src(kTemp, 0, swz(3, 3, 3, 3)), src(kInput, 0), src(kConst, 1)});
        }), cv(1, 0), cv(1, 1), cv(1, 2), cv(1, 3)));
  CHECK(colour_is(pixel(2, [](Asm& a) { a.ins(88, {dst(kTemp, 0), src(kInput, 0), src(kInput, 1), src(kConst, 0)}); }), v1[0], cv(0, 1), v1[2], v1[3]));
  // a constant the shader defines
  CHECK(colour_is(pixel(1, [](Asm& a) { a.def(3, 0.25f, 0.5f, 0.75f, 1.0f).ins(1, {dst(kTemp, 0), src(kConst, 3, swz(2, 2, 2, 0))}); }), 0.75f, 0.75f, 0.75f, 0.25f));

  // texcoord: the coordinates between 0 and 1, with 1 for alpha; t<n> is then a register like the others
  CHECK(colour_is(pixel(1, [](Asm& a) { a.ins(64, {dst(kAddr, 1)}).ins(1, {dst(kTemp, 0), src(kAddr, 1)}); }), 1.0f, 0.2f, 0.0f, 1.0f));
  CHECK(colour_is(pixel(1, [](Asm& a) { a.ins(64, {dst(kAddr, 0)}).ins(2, {dst(kAddr, 0), src(kAddr, 0), src(kInput, 0)}).ins(1, {dst(kTemp, 0), src(kAddr, 0)}); }),
                  0.125f + v0[0], 0.875f + v0[1], 0.0f + v0[2], 1.0f + v0[3]));
  // texkill: by the coordinates' first three components
  {
    Result r = pixel(1, [](Asm& a) { a.ins(65, {dst(kAddr, 0)}).ins(1, {dst(kTemp, 0), src(kInput, 0)}); });
    CHECK(r.ok && r.alive);
    r = pixel(1, [](Asm& a) { a.ins(65, {dst(kAddr, 1)}).ins(1, {dst(kTemp, 0), src(kInput, 0)}); });      // (coordinates 1 have z below 0)
    CHECK(r.ok && !r.alive);
    r = pixel(4, [](Asm& a) { a.ins(64, {dst(kTemp, 2, 0x7), src(kAddr, 1)}).ins(65, {dst(kTemp, 2)}).ins(1, {dst(kTemp, 0), src(kInput, 0)}); });
    CHECK(r.ok && !r.alive);
  }
  // texm3x3pad, texm3x3pad, texm3x3: the coordinates 1, 2 and 3 as the rows of a matrix, times a vector; texdp3
  {
    const float x[3] = {0.125f, 0.875f, 0.0f};      // (t0 after texcoord)
    auto row = [&](const float* m) { return m[0] * x[0] + m[1] * x[1] + m[2] * x[2]; };
    CHECK(colour_is(pixel(2, [](Asm& a) {
            a.ins(64, {dst(kAddr, 0)}).ins(73, {dst(kAddr, 1), src(kAddr, 0)}).ins(73, {dst(kAddr, 2), src(kAddr, 0)}).ins(86, {dst(kAddr, 3), src(kAddr, 0)});
            a.ins(1, {dst(kTemp, 0), src(kAddr, 3)});
          }), row(kIn[3]), row(kMore[0]), row(kMore[1]), 1.0f));
    CHECK(colour_is(pixel(2, [](Asm& a) { a.ins(64, {dst(kAddr, 0)}).ins(85, {dst(kAddr, 1), src(kAddr, 0)}).ins(1, {dst(kTemp, 0), src(kAddr, 1)}); }),
                    row(kIn[3]), row(kIn[3]), row(kIn[3]), row(kIn[3])));
  }
  // 1.4: texcrd takes coordinates as they are (and divided by w), r0 .. r5, phase
  CHECK(colour_is(pixel(4, [](Asm& a) {
          a.ins(64, {dst(kTemp, 3, 0x7), src(kAddr, 1)}).ins(1, {dst(kTemp, 3, 0x8), src(kInput, 0)});
          a.ins(0xFFFD, {});
          a.ins(5, {dst(kTemp, 5), src(kTemp, 3), src(kInput, 1)}).ins(1, {dst(kTemp, 0), src(kTemp, 5)});
        }), 1.5f * v1[0], 0.2f * v1[1], -0.3f * v1[2], v0[3] * v1[3]));
  CHECK(colour_is(pixel(4, [](Asm& a) { a.ins(64, {dst(kTemp, 0, 0x3), src(kAddr, 1, kXyzw, 10)}).ins(1, {dst(kTemp, 0, 0xC), src(kInput, 0)}); }),
                  1.5f / 0.9f, 0.2f / 0.9f, v0[2], v0[3]));

  // the instructions that sample are translated and compiled (there is no texture here to look at): stage n at coordinates n, at another register's
  // components, at two rows of a matrix, at a dot product; 1.4's texld from coordinates and from a register
  auto compiles = [&](uint32_t minor, uint32_t samplers, const std::function<void(Asm&)>& body) {
    Asm a(false, 1, minor);
    body(a);
    const Tokens tokens = a.end();
    if (sm_translate(tokens.data(), tokens.size(), &g_shader, &g_context) != SM_OK) return false;
    UniquePointer<D3d9Program> program = compile_translated(allocator, g_shader);
    return program && g_shader.sampler_mask == samplers && program->texture_unit_mask() == samplers;
  };
  CHECK(compiles(1, 0x3, [](Asm& a) { a.ins(66, {dst(kAddr, 0)}).ins(66, {dst(kAddr, 1)}).ins(5, {dst(kTemp, 0), src(kAddr, 0), src(kAddr, 1)}); }));
  CHECK(compiles(1, 0x7, [](Asm& a) { a.ins(66, {dst(kAddr, 0)}).ins(69, {dst(kAddr, 1), src(kAddr, 0)}).ins(70, {dst(kAddr, 2), src(kAddr, 0)}).ins(1, {dst(kTemp, 0), src(kAddr, 2)}); }));
  CHECK(compiles(1, 0x5, [](Asm& a) { a.ins(66, {dst(kAddr, 0)}).ins(71, {dst(kAddr, 1), src(kAddr, 0, kXyzw, 4)}).ins(72, {dst(kAddr, 2), src(kAddr, 0, kXyzw, 4)}).ins(1, {dst(kTemp, 0), src(kAddr, 2)}); }));
  CHECK(compiles(2, 0x3, [](Asm& a) { a.ins(66, {dst(kAddr, 0)}).ins(83, {dst(kAddr, 1), src(kAddr, 0)}).ins(1, {dst(kTemp, 0), src(kAddr, 1)}); }));
  CHECK(compiles(4, 0x3, [](Asm& a) { a.ins(66, {dst(kTemp, 0), src(kAddr, 0)}).ins(0xFFFD, {}).ins(66, {dst(kTemp, 1), src(kTemp, 0)}).ins(5, {dst(kTemp, 0), src(kTemp, 0), src(kTemp, 1)}); }));

  // what is not there, and what is not right
  auto status_of = [](uint32_t minor, const std::function<void(Asm&)>& body) {
    Asm a(false, 1, minor);
    body(a);
    const Tokens tokens = a.end();
    return sm_translate(tokens.data(), tokens.size(), &g_shader, &g_context);
  };
  CHECK(status_of(1, [](Asm& a) { a.ins(67, {dst(kAddr, 1), src(kAddr, 0), src(kAddr, 2)}); }) != SM_OK);                         // texbem has two parameters
  CHECK(status_of(4, [](Asm& a) { a.ins(67, {dst(kTemp, 1), src(kTemp, 0)}); }) != SM_OK);                                              // ... and is no 1.4 instruction
  CHECK(status_of(4, [](Asm& a) { a.ins(89, {dst(kTemp, 1, 0x7), src(kTemp, 0), src(kTemp, 2)}); }) == SM_INVALID);                  // bem writes .rg only
  CHECK(status_of(1, [](Asm& a) { a.ins(89, {dst(kTemp, 1, 0x3), src(kTemp, 0), src(kTemp, 2)}); }) != SM_OK);                       // ... and is 1.4's
  CHECK(status_of(1, [](Asm& a) { a.ins(73, {dst(kAddr, 1), src(kAddr, 0)}).ins(73, {dst(kAddr, 2), src(kAddr, 0)}).ins(74, {dst(kAddr, 3), src(kAddr, 0)}); }) == SM_OK);
  CHECK(status_of(4, [](Asm& a) { a.ins(87, {dst(kTemp, 5)}); }) == SM_OK);                                                        // texdepth
  CHECK(status_of(1, [](Asm& a) { a.ins(72, {dst(kAddr, 1), src(kAddr, 0)}); }) == SM_INVALID);                                       // texm3x2tex with no row before it
  CHECK(status_of(1, [](Asm& a) { a.ins(66, {dst(kAddr, 7)}); }) == SM_INVALID);                                                      // a stage that is not there
  CHECK(status_of(1, [](Asm& a) { a.ins(6, {dst(kTemp, 0), src(kInput, 0)}); }) == SM_UNSUPPORTED);                                   // rcp is no instruction of theirs
  CHECK(status_of(5, [](Asm& a) { a.ins(1, {dst(kTemp, 0), src(kInput, 0)}); }) == SM_INVALID);                                       // ps_1_5
  {
    Asm a(true, 1, 1);
    a.ins(1, {dst(kRastOut, 0) | (1u << 24), src(kInput, 0)});      // a factor on a vertex shader's destination
    const Tokens tokens = a.end();
    CHECK(sm_translate(tokens.data(), tokens.size(), &g_shader, &g_context) == SM_INVALID);
  }
}

// The bump environment instructions of pixel shaders 1.x (texbem, texbeml; 1.4's bem): a stage's coordinates moved by its matrix (D3DTSS_BUMPENVMAT*,
// the shader's bump registers after its fill registers) times du, dv of another register; texbeml scaling by the luminance. The textures here give
// back where they are looked up, so the moved coordinates can be seen.
struct EchoTextures final : graphics::ITextureSet {
  graphics::Vec4 sample(uint32_t unit, float u, float v) const override { return {u, v, 0.25f + 0.125f * static_cast<float>(unit), 1.0f}; }
};
Result run_bump(HostAllocator& allocator, const Tokens& tokens, const float matrix[6][4], const float luminance[6][2]) {
  Result r = {};
  if (sm_translate(tokens.data(), tokens.size(), &g_shader, &g_context) != SM_OK) return r;
  UniquePointer<D3d9Program> program = compile_translated(allocator, g_shader);
  if (!program) return r;
  static uint8_t constants[8192];
  memset(constants, 0, sizeof constants);
  for (unsigned n = 0; n < g_shader.float_registers; ++n)
    for (unsigned k = 0; k < 4; ++k) { const float v = constant_value(n, k); memcpy(constants + n * 16 + k * 4, &v, 4); }
  put_state(constants);
  // (the layout draw.inc fills in: stage n's matrix at 2n, its luminance scale and offset at 2n + 1, from bump_register on)
  if ((g_shader.bump_register + 2 * g_shader.bump_stages) * 16 > sizeof constants || g_shader.constant_registers < g_shader.bump_register + 2 * g_shader.bump_stages) return r;
  for (unsigned n = 0; n < g_shader.bump_stages; ++n) {
    memcpy(constants + (g_shader.bump_register + 2 * n) * 16, matrix[n], 16);
    memcpy(constants + (g_shader.bump_register + 2 * n + 1) * 16, luminance[n], 8);
  }
  graphics::Vec4 in[16] = {};
  for (unsigned i = 0; i < 4; ++i) in[i] = {kIn[i][0], kIn[i][1], kIn[i][2], kIn[i][3]};
  in[4] = {kMore[0][0], kMore[0][1], kMore[0][2], kMore[0][3]};
  in[5] = {kMore[1][0], kMore[1][1], kMore[1][2], kMore[1][3]};
  in[SM_SLOT_TEXCOORD + 8 - 1] = {kFog, 0, 0, 0};
  graphics::Vec4 colours[graphics::kMaxColorTargets] = {};
  graphics::FragmentContext context;
  context.position = {32.5f, 16.5f, 0.0f, 0.0f};
  EchoTextures textures;
  r.alive = program->run_fragment_ex(in, context, constants, &textures, &colours[0]);
  const float c[4] = {colours[0].x, colours[0].y, colours[0].z, colours[0].w};
  memcpy(r.colour, c, sizeof c);
  r.ok = true;
  return r;
}
void test_bump(HostAllocator& allocator) {
  float matrix[6][4] = {}, luminance[6][2] = {};
  const float m[4] = {0.5f, -0.25f, 1.0f, 2.0f};      // (M00, M01, M10, M11)
  memcpy(matrix[1], m, sizeof m);
  luminance[1][0] = 2.0f, luminance[1][1] = 0.1f;
  // texbem t1, t0: t0 is stage 0 at coordinates 0 (0.125, 0.875), so du 0.125 and dv 0.875 move coordinates 1 (1.5, 0.2) by stage 1's matrix
  const float *c0 = kIn[2], *c1 = kIn[3];
  const float u = c1[0] + m[0] * c0[0] + m[2] * c0[1], v = c1[1] + m[1] * c0[0] + m[3] * c0[1];
  Asm a(false, 1, 1);
  a.ins(66, {dst(kAddr, 0)}).ins(67, {dst(kAddr, 1), src(kAddr, 0)}).ins(1, {dst(kTemp, 0), src(kAddr, 1)});
  Result r = run_bump(allocator, a.end(), matrix, luminance);
  CHECK(g_shader.bump_stages == 2 && g_shader.bump_register == g_shader.fill_register + 2 && g_shader.sampler_mask == 0x3);
  CHECK(colour_is(r, u, v, 0.375f, 1.0f));
  // texbeml: the same, times t0's third number (0.25) * the scale + the offset, not clamped
  Asm b(false, 1, 2);
  b.ins(66, {dst(kAddr, 0)}).ins(68, {dst(kAddr, 1), src(kAddr, 0)}).ins(1, {dst(kTemp, 0), src(kAddr, 1)});
  const float l = 0.25f * 2.0f + 0.1f;
  CHECK(colour_is(run_bump(allocator, b.end(), matrix, luminance), u * l, v * l, 0.375f * l, l));
  luminance[1][0] = 10.0f;      // (above 1: not clamped)
  const float big = 0.25f * 10.0f + 0.1f;
  CHECK(colour_is(run_bump(allocator, b.end(), matrix, luminance), u * big, v * big, 0.375f * big, big));
  luminance[1][0] = 2.0f;
  // the source's swizzle and modifier count: texbem t1, t0_bx2 (2 x - 1)
  Asm c(false, 1, 3);
  c.ins(66, {dst(kAddr, 0)}).ins(67, {dst(kAddr, 1), src(kAddr, 0, kXyzw, 4)}).ins(1, {dst(kTemp, 0), src(kAddr, 1)});
  const float du = 2.0f * c0[0] - 1.0f, dv = 2.0f * c0[1] - 1.0f;
  CHECK(colour_is(run_bump(allocator, c.end(), matrix, luminance), c1[0] + m[0] * du + m[2] * dv, c1[1] + m[1] * du + m[3] * dv, 0.375f, 1.0f));
  // two of them: texbem t1, t0 and texbem t3, t2 with stage 3's matrix
  float matrix3[6][4] = {};
  memcpy(matrix3[1], m, sizeof m);
  const float m3[4] = {-1.0f, 0.5f, 0.25f, 0.0f};
  memcpy(matrix3[3], m3, sizeof m3);
  Asm e(false, 1, 3);
  e.ins(66, {dst(kAddr, 0)}).ins(67, {dst(kAddr, 1), src(kAddr, 0)}).ins(66, {dst(kAddr, 2)}).ins(67, {dst(kAddr, 3), src(kAddr, 2)});
  e.ins(2, {dst(kTemp, 0), src(kAddr, 1), src(kAddr, 3)});
  const float *c2 = kMore[0], *c3 = kMore[1];
  const float u3 = c3[0] + m3[0] * c2[0] + m3[2] * c2[1], v3 = c3[1] + m3[1] * c2[0] + m3[3] * c2[1];
  Result two = run_bump(allocator, e.end(), matrix3, luminance);
  CHECK(g_shader.bump_stages == 4 && g_shader.sampler_mask == 0xF);
  CHECK(colour_is(two, u + u3, v + v3, 0.375f + 0.625f, 2.0f));
  // bem r3.rg, r1, r2 (1.4): r1.rg + stage 3's matrix times r2's r, g; r3's b and a stay
  Asm f(false, 1, 4);
  f.ins(64, {dst(kTemp, 1, 0x7), src(kAddr, 0)}).ins(64, {dst(kTemp, 2, 0x7), src(kAddr, 1)}).ins(1, {dst(kTemp, 3), src(kConst, 0)});
  f.ins(89, {dst(kTemp, 3, 0x3), src(kTemp, 1), src(kTemp, 2)}).ins(1, {dst(kTemp, 0), src(kTemp, 3)});
  CHECK(colour_is(run_bump(allocator, f.end(), matrix3, luminance), c0[0] + m3[0] * c1[0] + m3[2] * c1[1], c0[1] + m3[1] * c1[0] + m3[3] * c1[1], cv(0, 2), cv(0, 3)));
}

// Projected texture coordinates of pixel shaders 1.1 to 1.3 (D3DTTFF_PROJECTED): the coordinate is divided by its fourth number where the stage is
// sampled; 1.4 ignores the flag (it divides with a source modifier). The textures here give back where they are looked up.
void test_ps1_projection(HostAllocator& allocator) {
  const float* c1 = kIn[3];      // TEXCOORD1: 1.5, 0.2, -0.3, 0.9 (its fourth number is the divisor)
  auto run = [&](const Tokens& tokens, unsigned projected) {
    Result r = {};
    if (sm_translate_variants(tokens.data(), tokens.size(), &g_shader, &g_context, 0, projected) != SM_OK) return r;
    UniquePointer<D3d9Program> program = compile_translated(allocator, g_shader);
    if (!program) return r;
    static uint8_t constants[8192];
    memset(constants, 0, sizeof constants);
    for (unsigned n = 0; n < g_shader.float_registers; ++n)
      for (unsigned k = 0; k < 4; ++k) { const float v = constant_value(n, k); memcpy(constants + n * 16 + k * 4, &v, 4); }
    put_state(constants);
    graphics::Vec4 in[16] = {};
    for (unsigned i = 0; i < 4; ++i) in[i] = {kIn[i][0], kIn[i][1], kIn[i][2], kIn[i][3]};
    in[4] = {kMore[0][0], kMore[0][1], kMore[0][2], kMore[0][3]};
    in[5] = {kMore[1][0], kMore[1][1], kMore[1][2], kMore[1][3]};
    graphics::Vec4 colours[graphics::kMaxColorTargets] = {};
    EchoTextures textures;
    graphics::FragmentContext context;
    r.alive = program->run_fragment_ex(in, context, constants, &textures, &colours[0]);
    const float c[4] = {colours[0].x, colours[0].y, colours[0].z, colours[0].w};
    memcpy(r.colour, c, sizeof c);
    r.ok = true;
    return r;
  };
  // tex t1; mov r0, t1: the colour is the texture's texel (u, v, 0.375, 1)
  Asm a(false, 1, 3);
  a.ins(66, {dst(kAddr, 1)}).ins(1, {dst(kTemp, 0), src(kAddr, 1)});
  CHECK(colour_is(run(a.end(), 0), c1[0], c1[1], 0.375f, 1.0f));
  CHECK(colour_is(run(a.end(), 2), c1[0] / c1[3], c1[1] / c1[3], 0.375f, 1.0f));
  CHECK(colour_is(run(a.end(), 1), c1[0], c1[1], 0.375f, 1.0f));      // (stage 0 is not the projected one)
  // texbem t1, t0 moves the projected coordinate by stage 1's matrix times t0's texel; the divided coordinates are used where it samples
  {
    float matrix[6][4] = {}, luminance[6][2] = {};
    const float m[4] = {0.5f, -0.25f, 1.0f, 2.0f};
    memcpy(matrix[1], m, sizeof m);
    Asm b(false, 1, 3);
    b.ins(66, {dst(kAddr, 0)}).ins(67, {dst(kAddr, 1), src(kAddr, 0)}).ins(1, {dst(kTemp, 0), src(kAddr, 1)});
    Result r = {};
    const Tokens tokens = b.end();
    if (sm_translate_variants(tokens.data(), tokens.size(), &g_shader, &g_context, 0, 2) != SM_OK) { CHECK(0 && "texbem with projection translates"); return; }
    UniquePointer<D3d9Program> program = compile_translated(allocator, g_shader);
    CHECK(program != nullptr);
    if (!program) return;
    static uint8_t constants[8192];
    memset(constants, 0, sizeof constants);
    for (unsigned n = 0; n < g_shader.float_registers; ++n)
      for (unsigned k = 0; k < 4; ++k) { const float v = constant_value(n, k); memcpy(constants + n * 16 + k * 4, &v, 4); }
    put_state(constants);
    memcpy(constants + (g_shader.bump_register + 2) * 16, matrix[1], 16);
    memcpy(constants + (g_shader.bump_register + 3) * 16, luminance[1], 8);
    graphics::Vec4 in[16] = {};
    for (unsigned i = 0; i < 4; ++i) in[i] = {kIn[i][0], kIn[i][1], kIn[i][2], kIn[i][3]};
    in[4] = {kMore[0][0], kMore[0][1], kMore[0][2], kMore[0][3]};
    in[5] = {kMore[1][0], kMore[1][1], kMore[1][2], kMore[1][3]};
    graphics::Vec4 colours[graphics::kMaxColorTargets] = {};
    EchoTextures textures;
    graphics::FragmentContext context;
    r.alive = program->run_fragment_ex(in, context, constants, &textures, &colours[0]);
    const float c[4] = {colours[0].x, colours[0].y, colours[0].z, colours[0].w};
    memcpy(r.colour, c, sizeof c);
    r.ok = true;
    const float* c0 = kIn[2];
    const float u = c1[0] / c1[3], v = c1[1] / c1[3];
    CHECK(colour_is(r, u + m[0] * c0[0] + m[2] * c0[1], v + m[1] * c0[0] + m[3] * c0[1], 0.375f, 1.0f));
  }
  // ps_1_4 ignores D3DTTFF_PROJECTED: texld r1, t1; mov r0, r1 samples at the coordinates as they are
  Asm c(false, 1, 4);
  c.ins(66, {dst(kTemp, 1), src(kAddr, 1)}).ins(1, {dst(kTemp, 0), src(kTemp, 1)});
  CHECK(colour_is(run(c.end(), 2), c1[0], c1[1], 0.375f, 1.0f));
}

// What a pixel shader's end does by its state registers: the alpha test and fog. (The depth of the pixel is 0 here.)
void test_pixel_state(HostAllocator& allocator) {
  const float *v0 = kIn[0], *v1 = kIn[1];
  // a shader of each model that gives v1 (alpha 0.5: 128 of 255) or v0 (alpha 1)
  auto run = [&](uint32_t major, uint32_t input) {
    Asm a(false, major, major == 1 ? 1 : 0);
    if (major == 3) a.dcl(10, input, reg(kInput, 0) );
    if (major == 1) a.ins(1, {dst(kTemp, 0), src(kInput, input)});
    else a.ins(1, {dst(kColorOut, 0), src(kInput, major == 3 ? 0 : input)});
    return run_tokens(allocator, a.end());
  };
  auto alpha = [&](float reference, float below, float equal, float above) {
    sm_state_none(g_state);
    g_state[SM_STATE_ALPHA][0] = reference;
    g_state[SM_STATE_ALPHA_KEEP][0] = below; g_state[SM_STATE_ALPHA_KEEP][1] = equal; g_state[SM_STATE_ALPHA_KEEP][2] = above;
  };
  for (uint32_t major = 1; major <= 3; ++major) {
    alpha(128, 0, 1, 1);      // greater or equal
    Result r = run(major, 1);
    CHECK(r.ok && r.alive && near_value(r.colour[0], v1[0]) && near_value(r.colour[3], v1[3]));
    alpha(128, 0, 0, 1);      // greater
    CHECK(!run(major, 1).alive && run(major, 0).alive);
    alpha(128, 0, 1, 0);      // equal
    CHECK(run(major, 1).alive && !run(major, 0).alive);
    alpha(129, 1, 0, 0);      // less
    CHECK(run(major, 1).alive && !run(major, 0).alive);
    alpha(128, 1, 0, 1);      // not equal
    CHECK(!run(major, 1).alive && run(major, 0).alive);
    alpha(0, 0, 0, 0);        // never
    CHECK(!run(major, 1).alive);
    alpha(255, 1, 1, 0);      // less or equal: an alpha above 1 is 255
    CHECK(run(major, 0).alive);
  }
  // fog by the vertex shader's factor: a quarter of the colour, three quarters of the fog's; the alpha stays
  const float fog[3] = {1.0f, 0.0f, 0.5f};
  auto fogged = [&](float f, const float* c, unsigned k) { return fog[k] + f * (c[k] - fog[k]); };
  for (uint32_t major = 1; major <= 3; ++major) {
    sm_state_none(g_state);
    memcpy(g_state[SM_STATE_FOG_COLOUR], fog, sizeof fog);
    g_state[SM_STATE_FOG_SOURCE][0] = 1; g_state[SM_STATE_FOG_SOURCE][3] = 0;
    Result r = run(major, 0);
    if (major < 3) CHECK(colour_is(r, fogged(kFog, v0, 0), fogged(kFog, v0, 1), fogged(kFog, v0, 2), v0[3]));
    else CHECK(colour_is(r, v0[0], v0[1], v0[2], v0[3]));      // (Shader Model 3 does its own fog)
    // the linear factor of the depth: depth * x + y, kept between 0 and 1
    g_state[SM_STATE_FOG_SOURCE][0] = 0; g_state[SM_STATE_FOG_SOURCE][1] = 1;
    g_state[SM_STATE_FOG][0] = -2.0f; g_state[SM_STATE_FOG][1] = 0.6f;
    r = run(major, 0);
    if (major < 3) CHECK(colour_is(r, fogged(0.6f, v0, 0), fogged(0.6f, v0, 1), fogged(0.6f, v0, 2), v0[3]));
    g_state[SM_STATE_FOG][1] = 1.5f;
    r = run(major, 0);
    CHECK(colour_is(r, v0[0], v0[1], v0[2], v0[3]));
    // the exponential one: at depth 0 there is no fog yet
    g_state[SM_STATE_FOG_SOURCE][1] = 0; g_state[SM_STATE_FOG_SOURCE][2] = 1;
    g_state[SM_STATE_FOG][2] = 3.0f; g_state[SM_STATE_FOG][3] = 5.0f;
    r = run(major, 0);
    CHECK(colour_is(r, v0[0], v0[1], v0[2], v0[3]));
  }
  // the depth: z, or the w before the projection divided (the position has 1 / w); a position with no w at all is no depth
  for (uint32_t major = 1; major <= 2; ++major) {
    sm_state_none(g_state);
    memcpy(g_state[SM_STATE_FOG_COLOUR], fog, sizeof fog);
    g_state[SM_STATE_FOG_SOURCE][1] = 1; g_state[SM_STATE_FOG_SOURCE][3] = 0;
    g_state[SM_STATE_FOG][0] = -0.5f; g_state[SM_STATE_FOG][1] = 1.5f;      // (linear between 1 and 3)
    g_depth = 0.9f; g_inverse_w = 1.0f / 2.5f;
    CHECK(colour_is(run(major, 0), v0[0], v0[1], v0[2], v0[3]));              // by z, 0.9: before the fog starts
    g_state[SM_STATE_ALPHA][1] = 0; g_state[SM_STATE_ALPHA][2] = 1;
    CHECK(colour_is(run(major, 0), fogged(0.25f, v0, 0), fogged(0.25f, v0, 1), fogged(0.25f, v0, 2), v0[3]));      // by w, 2.5
    g_state[SM_STATE_FOG_SOURCE][1] = 0; g_state[SM_STATE_FOG_SOURCE][2] = 1;
    g_state[SM_STATE_FOG][2] = 0.4f; g_state[SM_STATE_FOG][3] = 0;            // 2 ^ -(0.4 * 2.5) = 0.5
    CHECK(colour_is(run(major, 0), fogged(0.5f, v0, 0), fogged(0.5f, v0, 1), fogged(0.5f, v0, 2), v0[3]));
    g_state[SM_STATE_FOG][2] = 0; g_state[SM_STATE_FOG][3] = 0.16f;           // 2 ^ -(0.16 * 2.5 * 2.5) = 0.5
    CHECK(colour_is(run(major, 0), fogged(0.5f, v0, 0), fogged(0.5f, v0, 1), fogged(0.5f, v0, 2), v0[3]));
    g_depth = 0.0f; g_inverse_w = 0.0f;
    g_state[SM_STATE_ALPHA][1] = 1; g_state[SM_STATE_ALPHA][2] = 0;
    const Result r = run(major, 0);
    CHECK(r.ok && r.colour[0] == r.colour[0]);      // (not a NaN)
  }
  sm_state_none(g_state);
  // the state registers follow the floats and the bools
  {
    Asm a(false, 2, 1);      // (ps_2_x: ps_2_0 has no bools)
    a.ins(40, {src(kConstBool, 2)}).ins(1, {dst(kColorOut, 0), src(kConst, 6)}).ins(42, {}).ins(1, {dst(kColorOut, 0), src(kInput, 0)}).ins(43, {});
    const Tokens tokens = a.end();
    CHECK(sm_translate(tokens.data(), tokens.size(), &g_shader, &g_context) == SM_OK && g_shader.float_registers == 7 && g_shader.state_register == 7 + SM_BOOL_REGISTERS &&
          g_shader.constant_registers == 7 + SM_BOOL_REGISTERS + SM_STATE_REGISTERS);
    CHECK(colour_is(run_tokens(allocator, tokens, 1u << 2), cv(6, 0), cv(6, 1), cv(6, 2), cv(6, 3)));
  }
}

// A pixel shader 1.1 with a bit of everything, for the tests of damaged shaders.
Tokens pixel_shader_1_sample() {
  Asm a(false, 1, 1);
  a.def(0, 0.5f, 0.5f, 0.5f, 1.0f);
  a.ins(66, {dst(kAddr, 0)}).ins(64, {dst(kAddr, 1)}).ins(71, {dst(kAddr, 2), src(kAddr, 0, kXyzw, 4)}).ins(72, {dst(kAddr, 3), src(kAddr, 0, kXyzw, 4)});
  a.ins(8, {dst(kTemp, 1, 0x7, true) | (1u << 24), src(kAddr, 0, kXyzw, 4), src(kInput, 0, kXyzw, 4)});
  a.ins(18, {dst(kTemp, 0), src(kInput, 1, swz(3, 3, 3, 3)), src(kAddr, 3), src(kAddr, 1, kXyzw, 6)});
  a.ins(4, {dst(kTemp, 0, 0x7), src(kTemp, 0), src(kTemp, 1), src(kConst, 0)}, 0x40 /* (with the instruction before it) */);
  return a.end();
}

void test_refusals() {
  auto status_of = [](const Tokens& t) { return sm_translate(t.data(), t.size(), &g_shader, &g_context); };
  CHECK(status_of({0xFFFF0101, 0x0000FFFF}) == SM_OK);               // a pixel shader 1.1 of no instructions: r0 as it is
  CHECK(status_of({0xFFFE0400, 0x0000FFFF}) == SM_INVALID);          // no such version
  CHECK(status_of({0x12345678, 0x0000FFFF}) == SM_INVALID);
  CHECK(status_of({0xFFFE0200}) == SM_INVALID);                      // no end
  CHECK(sm_translate(nullptr, 0, &g_shader, &g_context) == SM_INVALID);
  CHECK(status_of(Asm(true, 2, 0).end()) == SM_INVALID);             // a vertex shader that writes no position
  {
    Asm a(true, 2, 0);
    a.ins(27, {src(15, 0), src(7, 0)});      // loop aL, i0 with no endloop
    CHECK(status_of(a.end()) == SM_INVALID);
    Asm b(true, 2, 0);
    b.ins(25, {src(18, 0)}).ins(1, {dst(kRastOut, 0), src(kInput, 0)});      // call l0: a subroutine call is taken (the label is checked by the kernel's compiler)
    CHECK(status_of(b.end()) == SM_OK);
    Asm e(true, 2, 0);
    e.ins(39, {});                           // endrep with no rep
    CHECK(status_of(e.end()) == SM_INVALID);
    Asm f(true, 2, 0);
    f.ins(44, {});                           // break outside a loop
    CHECK(status_of(f.end()) == SM_INVALID);
    Asm g(true, 2, 0);
    g.ins(38, {src(7, 0)}).ins(29, {});      // rep ended by endloop
    CHECK(status_of(g.end()) == SM_INVALID);
    Asm h(true, 2, 0);
    for (int i = 0; i < 5; ++i) h.ins(38, {src(7, 0)});      // five loops inside one another: Direct3D 9 has four
    for (int i = 0; i < 5; ++i) h.ins(39, {});
    h.ins(1, {dst(kRastOut, 0), src(kInput, 0)});
    CHECK(status_of(h.end()) == SM_UNSUPPORTED);
    Asm v(true, 3, 0);
    v.dcl(2u << 27, 0, reg(kSampler, 0));
    v.ins(95, {dst(kTemp, 0), src(kInput, 0), src(kSampler, 0)}).ins(1, {dst(kRastOut, 0), src(kInput, 0)});      // texldl in a vertex shader 3.0: a vertex texture
    CHECK(status_of(v.end()) == SM_OK && g_shader.sampler_kind[0] == SM_SAMPLER_2D);
    Asm l(false, 2, 0);
    l.dcl(2u << 27, 0, reg(kSampler, 0));
    l.ins(95, {dst(kTemp, 0), src(kAddr, 0), src(kSampler, 0)});       // texldl in a pixel shader 2.0: 3.0 has it
    CHECK(status_of(l.end()) == SM_INVALID);
    Asm m(false, 3, 0);
    m.ins(1, {dst(kColorOut, 0), src(17, 0)});                         // vPos not declared
    CHECK(status_of(m.end()) == SM_INVALID);
  }
  {
    Asm a(false, 2, 0);
    a.dcl(1u << 27, 0, reg(kSampler, 0));      // a one-dimensional sampler (D3DSTT_1D): not taken
    a.ins(66, {dst(kTemp, 0), src(kAddr, 0), src(kSampler, 0)});
    CHECK(status_of(a.end()) == SM_UNSUPPORTED);
  }
  for (unsigned type = 2; type <= 4; ++type) {
    Asm a(false, 2, 0);
    a.dcl(type << 27, 0, reg(kSampler, 0));      // two-dimensional, cube and volume samplers
    a.ins(66, {dst(kTemp, 0), src(kAddr, 0), src(kSampler, 0)});
    CHECK(status_of(a.end()) == SM_OK);
    CHECK(g_shader.sampler_kind[0] == (type == 3 ? SM_SAMPLER_CUBE : type == 4 ? SM_SAMPLER_VOLUME : SM_SAMPLER_2D));
  }
  // the fill registers: one for each sampler up to the highest read, after the state registers
  {
    Asm a(false, 2, 0);
    a.dcl(2u << 27, 0, reg(kSampler, 2));
    a.ins(66, {dst(kTemp, 0), src(kAddr, 0), src(kSampler, 2)}).ins(1, {dst(kColorOut, 0), src(kTemp, 0)});
    CHECK(status_of(a.end()) == SM_OK && g_shader.fill_register == g_shader.state_register + SM_STATE_REGISTERS &&
          g_shader.constant_registers == g_shader.fill_register + 3);
  }
  // the constants each version has: c8 is past a pixel shader 1.x's, c32 past 2.0's, c224 past 3.0's; vertex shaders have 256
  {
    struct Limit { bool vertex; uint32_t major, minor, number; int status; };
    const Limit limits[] = {{false, 1, 4, 7, SM_OK}, {false, 1, 4, 8, SM_INVALID}, {false, 2, 0, 31, SM_OK}, {false, 2, 0, 32, SM_INVALID},
                            {false, 3, 0, 223, SM_OK}, {false, 3, 0, 224, SM_INVALID}, {true, 2, 0, 255, SM_OK}, {true, 2, 0, 256, SM_INVALID}};
    for (const Limit& l : limits) {
      Asm a(l.vertex, l.major, l.minor);
      if (l.vertex) a.ins(1, {dst(kRastOut, 0), src(kConst, l.number)});
      else a.ins(1, {dst(l.major == 1 ? kTemp : kColorOut, 0), src(kConst, l.number)});
      { const int got = status_of(a.end()); if (got != l.status) printf("  limit %u.%u c%u: %d\n", l.major, l.minor, l.number, got); CHECK(got == l.status); }
    }
    Asm a(false, 2, 0);
    a.ins(40, {src(kConstBool, 0)}).ins(1, {dst(kColorOut, 0), src(kInput, 0)}).ins(43, {});      // if b0 in a pixel shader 2.0: it has no bools
    CHECK(status_of(a.end()) == SM_INVALID);
  }
  {
    Asm a(false, 2, 0);
    a.ins(1, {dst(kColorOut, 0), src(kInput, 0)}).ins(1, {dst(kColorOut, 1), src(kInput, 0)}).ins(1, {dst(kColorOut, 3), src(kInput, 0)});      // more render targets
    CHECK(status_of(a.end()) == SM_OK && g_shader.target_mask == ((1u << 1) | (1u << 3)));
    Asm b(false, 2, 0);
    b.ins(1, {dst(kColorOut, 4), src(kInput, 0)});      // there is no oC4
    CHECK(status_of(b.end()) == SM_INVALID);
    Asm one(false, 1, 4);
    one.ins(1, {dst(kColorOut, 1), src(kInput, 0)});      // nor an oC1 below 2.0
    CHECK(status_of(one.end()) == SM_INVALID);
  }
  {
    Asm a(true, 2, 0);
    a.ins(1, {dst(kTemp, 40), src(kInput, 0)});      // a temporary that is not there
    CHECK(status_of(a.end()) == SM_INVALID);
  }
  {
    Asm a(true, 2, 0);
    a.ins(1, {dst(kRastOut, 0), src(kInput, 0)});
    a.ins(2, {dst(kTemp, 0), src(kInput, 0)});      // add with one source
    CHECK(status_of(a.end()) == SM_INVALID);
  }
}

// ---- the shaders a compiler made ---------------------------------------------------------------------------------------------------------------------

void test_fixtures(HostAllocator& allocator, std::vector<Tokens>* all) {
  static const char* const names[] = {"vs_basic.vs_1_1.bin", "vs_basic.vs_2_0.bin", "vs_basic.vs_3_0.bin", "vs_math.vs_2_0.bin", "vs_math.vs_3_0.bin",
                                      "ps_tex.ps_2_0.bin",   "ps_tex.ps_3_0.bin",   "ps_math.ps_2_0.bin",  "ps_math.ps_3_0.bin",
                                      "ps_cube.ps_2_0.bin",  "ps_volume.ps_2_0.bin"};
  for (const char* name : names) {
    const Tokens tokens = read_tokens(name);
    CHECK(tokens.size() > 8);
    if (tokens.size() <= 8) { printf("  (%s is not there)\n", name); continue; }
    all->push_back(tokens);
    const int status = sm_translate(tokens.data(), tokens.size(), &g_shader, &g_context);
    if (status != SM_OK) printf("  %s: not translated (%d)\n", name, status);
    CHECK(status == SM_OK);
    if (status != SM_OK) continue;
    NtStatus compiled = 0;
    UniquePointer<D3d9Program> translated = compile_translated(allocator, g_shader, &compiled);
    if (!translated) printf("  %s: the kernel does not take the translation (%08x)\n", name, static_cast<unsigned>(compiled));
    CHECK(translated && compiled == status::kSuccess);
    if (!translated) continue;
    CHECK((translated->stage() == graphics::ShaderStage::Vertex) == (g_shader.vertex != 0));
    CHECK(translated->constant_bytes() == g_shader.constant_registers * 16);
    const bool textured = g_shader.sampler_mask != 0;
    const bool cube = strncmp(name, "ps_cube", 7) == 0, volume = strncmp(name, "ps_volume", 9) == 0;
    CHECK(textured == (strncmp(name, "ps_tex", 6) == 0 || cube || volume) && (!textured || translated->texture_unit_mask() == 1));
    // (dcl_cube and dcl_volume: the translation declares a cube or a volume, which the kernel's program records for the draw's check of the bound texture)
    CHECK(!textured || g_shader.sampler_kind[0] == (cube ? SM_SAMPLER_CUBE : volume ? SM_SAMPLER_VOLUME : SM_SAMPLER_2D));
    CHECK(!textured || translated->texture_kind(0) == (cube ? graphics::TextureKind::TextureCube : volume ? graphics::TextureKind::Texture3D : graphics::TextureKind::Texture2D));
    // The kernel's own compiler for this bytecode takes the simpler ones: the two programs then agree on every input set.
    UniquePointer<D3d9Program> native;
    const NtStatus native_status = D3d9Program::compile(allocator, ConstByteView(reinterpret_cast<const uint8_t*>(tokens.data()), tokens.size() * 4), &native);
    if (native_status != status::kSuccess || !native || textured) {
      printf("  %s: translated and compiled (%zu tokens to %zu bytes); not compared (%s)\n", name, tokens.size(), g_shader.dxbc_size,
             textured ? "it samples a texture" : "the kernel's Direct3D 9 compiler does not take it");
      continue;
    }
    int compared = 0;
    for (unsigned set = 0; set < 6; ++set) {
      uint8_t constants[8192] = {};
      for (unsigned n = 0; n < 8; ++n)
        for (unsigned k = 0; k < 4; ++k) { const float v = constant_value(n + set, k) * (set & 1 ? -1.3f : 0.8f); memcpy(constants + n * 16 + k * 4, &v, 4); }
      put_state(constants);
      graphics::Vec4 in[16] = {};
      for (unsigned i = 0; i < 4; ++i) in[i] = {kIn[(i + set) % 4][0] + 0.05f * set, kIn[(i + set) % 4][1], kIn[(i + set) % 4][2], kIn[(i + set) % 4][3]};
      bool same = true;
      if (g_shader.vertex) {
        graphics::ShaderIo x = {}, y = {};
        translated->run_vertex(in, constants, &x);
        native->run_vertex(in, constants, &y);
        const graphics::Vec4* a[5] = {&x.position, &x.varying[0], &x.varying[1], &x.varying[2], &x.varying[3]};
        const graphics::Vec4* b[5] = {&y.position, &y.varying[0], &y.varying[1], &y.varying[2], &y.varying[3]};
        for (unsigned o = 0; o < 5; ++o) same = same && near_value(a[o]->x, b[o]->x) && near_value(a[o]->y, b[o]->y) && near_value(a[o]->z, b[o]->z) && near_value(a[o]->w, b[o]->w);
        if (!same) printf("  %s set %u: position %g %g %g %g against %g %g %g %g\n", name, set, x.position.x, x.position.y, x.position.z, x.position.w, y.position.x, y.position.y, y.position.z, y.position.w);
      } else {
        graphics::Vec4 x[graphics::kMaxColorTargets] = {}, y[graphics::kMaxColorTargets] = {};
        const bool alive_x = translated->run_fragment(in, constants, nullptr, &x[0]), alive_y = native->run_fragment(in, constants, nullptr, &y[0]);
        same = alive_x == alive_y && (!alive_x || (near_value(x[0].x, y[0].x) && near_value(x[0].y, y[0].y) && near_value(x[0].z, y[0].z) && near_value(x[0].w, y[0].w)));
        if (!same) printf("  %s set %u: colour %g %g %g %g against %g %g %g %g\n", name, set, x[0].x, x[0].y, x[0].z, x[0].w, y[0].x, y[0].y, y[0].z, y[0].w);
      }
      CHECK(same);
      ++compared;
    }
    printf("  %s: the translation agrees with the kernel's own compiler on %d input sets\n", name, compared);
  }
}

// ---- shaders that are not right ------------------------------------------------------------------------------------------------------------------------

// Loops (rep, loop with its counter aL, break, breakc), integer constants, and what a pixel shader 3.0 has more: vPos, vFace, texldl and texldd, and the
// lookups in a depth texture (sm_translate_depth). The textures say how they were looked up.
struct HowTextures final : graphics::ITextureSet {
  graphics::Vec4 sample(uint32_t unit, float u, float v) const override { (void)unit; return {u, v, -1.0f, 1.0f}; }
  graphics::Vec4 sample_lod(uint32_t unit, float u, float v, float lod) const override { (void)unit; return {u, v, lod, 2.0f}; }
  graphics::Vec4 sample_volume(uint32_t unit, float u, float v, float w) const override { (void)unit; return {u, v, w, 1.0f}; }
  graphics::Vec4 sample_lod_volume(uint32_t unit, float u, float v, float w, float lod) const override { (void)unit; return {u, v, w, lod}; }
  float sample_compare(uint32_t unit, float u, float v, float w, float reference, bool level_zero) const override {
    (void)unit; (void)w;
    return u + v + reference + (level_zero ? 100.0f : 0.0f);
  }
  bool size(uint32_t unit, uint32_t level, uint32_t* width, uint32_t* height, uint32_t* levels) const override {
    (void)unit; (void)level;
    *width = *height = 64;
    *levels = 7;
    return true;
  }
};
int32_t g_ints[16][4];
bool g_front = true;
Result run_more(HostAllocator& allocator, const Tokens& tokens, unsigned depth_mask = 0) {
  Result r = {};
  if (sm_translate_depth(tokens.data(), tokens.size(), &g_shader, &g_context, depth_mask) != SM_OK) return r;
  UniquePointer<D3d9Program> program = compile_translated(allocator, g_shader);
  if (!program) return r;
  static uint8_t constants[8192];
  memset(constants, 0, sizeof constants);
  if (g_shader.constant_registers * 16 > sizeof constants) return r;
  for (unsigned n = 0; n < g_shader.float_registers; ++n)
    for (unsigned k = 0; k < 4; ++k) { const float v = constant_value(n, k); memcpy(constants + n * 16 + k * 4, &v, 4); }
  if (g_shader.ints_used) memcpy(constants + g_shader.int_register * 16, g_ints, sizeof g_ints);
  put_state(constants);
  graphics::Vec4 in[16] = {};
  for (unsigned i = 0; i < 4; ++i) in[i] = {kIn[i][0], kIn[i][1], kIn[i][2], kIn[i][3]};
  in[4] = {kMore[0][0], kMore[0][1], kMore[0][2], kMore[0][3]};
  in[5] = {kMore[1][0], kMore[1][1], kMore[1][2], kMore[1][3]};
  in[SM_SLOT_TEXCOORD + 8 - 1] = {kFog, 0, 0, 0};
  HowTextures textures;
  if (g_shader.vertex) {
    graphics::ShaderIo io = {};
    graphics::VertexContext context;
    context.textures = &textures;
    program->run_vertex_ex(in, constants, context, &io);
    const float p[4] = {io.position.x, io.position.y, io.position.z, io.position.w};
    const float c[4] = {io.varying[0].x, io.varying[0].y, io.varying[0].z, io.varying[0].w};
    memcpy(r.position, p, sizeof p);
    memcpy(r.colour, c, sizeof c);
    r.alive = true;
  } else {
    graphics::Vec4 colours[graphics::kMaxColorTargets] = {};
    graphics::FragmentContext context;
    context.position = {32.5f, 16.5f, 0.0f, 0.0f};
    context.front_facing = g_front;
    r.has_depth = program->writes_depth();
    context.depth_out = &r.depth[0];
    r.alive = program->run_fragment_ex(in, context, constants, &textures, &colours[0]);
    const float c[4] = {colours[0].x, colours[0].y, colours[0].z, colours[0].w};
    memcpy(r.colour, c, sizeof c);
  }
  r.ok = true;
  return r;
}
void test_loops_and_lookups(HostAllocator& allocator, std::vector<Tokens>* all) {
  constexpr uint32_t kConstInt = 7, kLoop = 15, kMisc = 17;
  auto defi = [](Asm& a, uint32_t number, int32_t x, int32_t y, int32_t z) {
    a.t.insert(a.t.end(), {48u | (5u << 24), dst(kConstInt, number), static_cast<uint32_t>(x), static_cast<uint32_t>(y), static_cast<uint32_t>(z), 0u});
  };
  // a vertex shader 3.0 whose body leaves its result in r0 (which starts at 0): out as COLOR0
  auto vertex = [&](const std::function<void(Asm&)>& body) {
    Asm a(true, 3, 0);
    a.dcl(0, 0, reg(kTexOut, 0)).dcl(10, 0, reg(kTexOut, 1));
    a.def(200, 0, 1, 3, 0.5f);
    body(a);
    a.ins(1, {dst(kTexOut, 0), src(kInput, 0)}).ins(1, {dst(kTexOut, 1), src(kTemp, 0)});
    all->push_back(a.end());
    return run_more(allocator, all->back());
  };
  const uint32_t zero = src(kConst, 200, swz(0, 0, 0, 0)), one = src(kConst, 200, swz(1, 1, 1, 1)), three = src(kConst, 200, swz(2, 2, 2, 2)), half = src(kConst, 200, swz(3, 3, 3, 3));
  // rep by a constant of the shader's own: v1 three times
  CHECK(colour_is(vertex([&](Asm& a) {
    defi(a, 0, 3, 0, 0);
    a.ins(1, {dst(kTemp, 0), zero}).ins(38, {src(kConstInt, 0)}).ins(2, {dst(kTemp, 0), src(kTemp, 0), src(kInput, 1)}).ins(39, {});
  }), 3 * kIn[1][0], 3 * kIn[1][1], 3 * kIn[1][2], 3 * kIn[1][3]));
  CHECK(!g_shader.ints_used);
  // ... by one of the device's: 5 times, no time for a count below 1, 255 times for one above
  auto by_device = [&](Asm& a) { a.ins(1, {dst(kTemp, 0), zero}).ins(38, {src(kConstInt, 2)}).ins(2, {dst(kTemp, 0), src(kTemp, 0), half}).ins(39, {}); };
  memset(g_ints, 0, sizeof g_ints);
  g_ints[2][0] = 5;
  CHECK(colour_is(vertex(by_device), 2.5f, 2.5f, 2.5f, 2.5f));
  CHECK(g_shader.ints_used && g_shader.int_register == g_shader.float_registers && g_shader.state_register == g_shader.int_register + SM_INT_REGISTERS &&
        g_shader.constant_registers == g_shader.state_register + SM_VS_STATE_REGISTERS);
  g_ints[2][0] = -7;
  CHECK(colour_is(vertex(by_device), 0, 0, 0, 0));
  g_ints[2][0] = 100000;
  CHECK(colour_is(vertex(by_device), 127.5f, 127.5f, 127.5f, 127.5f));
  // loop: aL from 2 in steps of 3, four times - c12 + c15 + c18 + c21, addressed through it
  CHECK(colour_is(vertex([&](Asm& a) {
    defi(a, 1, 4, 2, 3);
    a.ins(1, {dst(kTemp, 0), zero}).ins(27, {src(kLoop, 0), src(kConstInt, 1)});
    a.t.insert(a.t.end(), {2u | (4u << 24), dst(kTemp, 0), src(kTemp, 0), src(kConst, 10) | 0x2000u, src(kLoop, 0)});
    a.ins(29, {});
  }), cv(12, 0) + cv(15, 0) + cv(18, 0) + cv(21, 0), cv(12, 1) + cv(15, 1) + cv(18, 1) + cv(21, 1), cv(12, 2) + cv(15, 2) + cv(18, 2) + cv(21, 2),
     cv(12, 3) + cv(15, 3) + cv(18, 3) + cv(21, 3)));
  CHECK(g_shader.relative && g_shader.float_registers == SM_RELATIVE_REGISTERS);
  // ... the same with the device's constant: from 30 in steps of -10, three times
  memset(g_ints, 0, sizeof g_ints);
  g_ints[4][0] = 3; g_ints[4][1] = 30; g_ints[4][2] = -10;
  CHECK(colour_is(vertex([&](Asm& a) {
    a.ins(1, {dst(kTemp, 0), zero}).ins(27, {src(kLoop, 0), src(kConstInt, 4)});
    a.t.insert(a.t.end(), {2u | (4u << 24), dst(kTemp, 0), src(kTemp, 0), src(kConst, 1) | 0x2000u, src(kLoop, 0)});
    a.ins(29, {});
  }), cv(31, 0) + cv(21, 0) + cv(11, 0), cv(31, 1) + cv(21, 1) + cv(11, 1), cv(31, 2) + cv(21, 2) + cv(11, 2), cv(31, 3) + cv(21, 3) + cv(11, 3)));
  // constants above c223 next to ones addressed through a0 (a skinned mesh's shader)
  CHECK(colour_is(vertex([&](Asm& a) {
    a.ins(46, {dst(kAddr, 0, 0x8), three});
    a.t.insert(a.t.end(), {1u | (3u << 24), dst(kTemp, 0), src(kConst, 230) | 0x2000u, src(kAddr, 0, swz(3, 3, 3, 3))});
    a.ins(2, {dst(kTemp, 0), src(kTemp, 0), src(kConst, 250)});
  }), cv(233, 0) + cv(250, 0), cv(233, 1) + cv(250, 1), cv(233, 2) + cv(250, 2), cv(233, 3) + cv(250, 3)));
  // breakc: a count of 10 left when r0.x reaches 3; break inside an if: after the second round
  CHECK(colour_is(vertex([&](Asm& a) {
    defi(a, 0, 10, 0, 0);
    a.ins(1, {dst(kTemp, 0), zero}).ins(38, {src(kConstInt, 0)}).ins(45, {src(kTemp, 0, swz(0, 0, 0, 0)), three}, 3 /* >= */);
    a.ins(2, {dst(kTemp, 0), src(kTemp, 0), one}).ins(39, {});
  }), 3, 3, 3, 3));
  CHECK(colour_is(vertex([&](Asm& a) {
    defi(a, 0, 10, 0, 0);
    a.ins(1, {dst(kTemp, 0), zero}).ins(38, {src(kConstInt, 0)}).ins(2, {dst(kTemp, 0), src(kTemp, 0), one});
    a.ins(41, {src(kTemp, 0, swz(0, 0, 0, 0)), one}, 1 /* > */).ins(44, {}).ins(43, {}).ins(39, {});
  }), 2, 2, 2, 2));
  // loops inside one another: 3 times (2 times + 1)
  CHECK(colour_is(vertex([&](Asm& a) {
    defi(a, 0, 3, 0, 0);
    defi(a, 1, 2, 0, 0);
    a.ins(1, {dst(kTemp, 0), zero}).ins(38, {src(kConstInt, 0)}).ins(38, {src(kConstInt, 1)}).ins(2, {dst(kTemp, 0), src(kTemp, 0), one}).ins(39, {});
    a.ins(2, {dst(kTemp, 0), src(kTemp, 0), one}).ins(39, {});
  }), 9, 9, 9, 9));

  // a pixel shader 3.0: v0 is TEXCOORD0 (0.125, 0.875, 0, 1), s0 two-dimensional
  auto pixel = [&](const std::function<void(Asm&)>& body, unsigned depth_mask = 0) {
    Asm a(false, 3, 0);
    a.dcl(5, 0, reg(kInput, 0)).dcl(2u << 27, 0, reg(kSampler, 0));
    a.def(0, 0.25f, 0.5f, 3, 2);
    body(a);
    all->push_back(a.end());
    return run_more(allocator, all->back(), depth_mask);
  };
  // vPos: the pixel 32, 16 (its middle is at 32.5, 16.5)
  CHECK(colour_is(pixel([&](Asm& a) {
    a.dcl(0, 0, reg(kMisc, 0));
    a.ins(1, {dst(kTemp, 0), src(kConst, 0)}).ins(1, {dst(kTemp, 0, 0x3), src(kMisc, 0)}).ins(1, {dst(kColorOut, 0), src(kTemp, 0)});
  }), 32, 16, 3, 2));
  // vFace: 1 for a front face, -1 for a back one
  auto face = [&](Asm& a) { a.dcl(0, 0, reg(kMisc, 1)); a.ins(1, {dst(kColorOut, 0), src(kMisc, 1, swz(0, 0, 0, 0))}); };
  g_front = true;
  CHECK(colour_is(pixel(face), 1, 1, 1, 1));
  g_front = false;
  CHECK(colour_is(pixel(face), -1, -1, -1, -1));
  g_front = true;
  // texldl: the level is the coordinate's w
  CHECK(colour_is(pixel([&](Asm& a) {
    a.ins(1, {dst(kTemp, 1), src(kInput, 0)}).ins(1, {dst(kTemp, 1, 0x8), src(kConst, 0, swz(2, 2, 2, 2))});
    a.ins(95, {dst(kColorOut, 0), src(kTemp, 1), src(kSampler, 0)});
  }), 0.125f, 0.875f, 3, 2));
  // texldd: the level from the changes given - a quarter of a 64-pixel texture a pixel both ways is 16 texels each way, 22.6 along the diagonal: level 4.5
  CHECK(colour_is(pixel([&](Asm& a) {
    a.ins(93, {dst(kColorOut, 0), src(kInput, 0), src(kSampler, 0), src(kConst, 0, swz(0, 0, 0, 0)), src(kConst, 0, swz(0, 0, 0, 0))});
  }), 0.125f, 0.875f, 4.5f, 2));
  // a depth texture on the sampler: texld and texldp compare the third coordinate (u + v + the reference here), texldl at the top level
  CHECK(colour_is(pixel([&](Asm& a) {
    a.ins(1, {dst(kTemp, 1), src(kInput, 0)}).ins(1, {dst(kTemp, 1, 0x4), src(kConst, 0, swz(1, 1, 1, 1))});
    a.ins(66, {dst(kColorOut, 0), src(kTemp, 1), src(kSampler, 0)});
  }, 1), 1.5f, 1.5f, 1.5f, 1.5f));
  CHECK(colour_is(pixel([&](Asm& a) {
    a.ins(1, {dst(kTemp, 1), src(kInput, 0)}).ins(1, {dst(kTemp, 1, 0xC), src(kConst, 0, swz(1, 1, 1, 3))});      // z 0.5, w 2
    a.ins(66, {dst(kColorOut, 0), src(kTemp, 1), src(kSampler, 0)}, 1);
  }, 1), 0.75f, 0.75f, 0.75f, 0.75f));
  CHECK(colour_is(pixel([&](Asm& a) {
    a.ins(1, {dst(kTemp, 1), src(kInput, 0)}).ins(1, {dst(kTemp, 1, 0x4), src(kConst, 0, swz(1, 1, 1, 1))});
    a.ins(95, {dst(kColorOut, 0), src(kTemp, 1), src(kSampler, 0)});
  }, 1), 101.5f, 101.5f, 101.5f, 101.5f));
  // a loop in a pixel shader (a blur's taps): rep with breakc, looked up with texldl
  CHECK(colour_is(pixel([&](Asm& a) {
    defi(a, 0, 255, 0, 0);
    a.ins(1, {dst(kTemp, 0), src(kConst, 0, swz(0, 0, 0, 0), 0)}).ins(3, {dst(kTemp, 0), src(kTemp, 0), src(kTemp, 0)});      // r0 = 0
    a.ins(1, {dst(kTemp, 1), src(kInput, 0)}).ins(1, {dst(kTemp, 1, 0x8), src(kConst, 0, swz(3, 3, 3, 3))});
    a.ins(38, {src(kConstInt, 0)}).ins(45, {src(kTemp, 0, swz(3, 3, 3, 3)), src(kConst, 0, swz(2, 2, 2, 2))}, 1 /* > */);
    a.ins(95, {dst(kTemp, 2), src(kTemp, 1), src(kSampler, 0)}).ins(2, {dst(kTemp, 0), src(kTemp, 0), src(kTemp, 2)}).ins(39, {});
    a.ins(1, {dst(kColorOut, 0), src(kTemp, 0)});
  }), 0.25f, 1.75f, 4, 4));      // (w adds 2 a round and stops above 3: two rounds)
}

void test_shader_model_gaps(HostAllocator& allocator) {
  constexpr uint32_t kLoop = 15;
  auto defi = [](Asm& a, uint32_t number, int32_t x, int32_t y, int32_t z) {
    a.t.insert(a.t.end(), {48u | (5u << 24), dst(kConstInt, number), static_cast<uint32_t>(x), static_cast<uint32_t>(y), static_cast<uint32_t>(z), 0u});
  };
  auto defb = [](Asm& a, uint32_t number, uint32_t value) { a.t.insert(a.t.end(), {47u | (2u << 24), dst(kConstBool, number), value}); };

  // a pixel shader 3.0 writes oDepth (SV_Depth)
  {
    Asm a(false, 3, 0);
    a.dcl(5, 0, reg(kInput, 0)).dcl(0, 0, reg(kDepthOut, 0));
    a.def(0, 0.25f, 0.5f, 0.75f, 1.0f);
    a.ins(1, {dst(kDepthOut, 0, 0x1), src(kConst, 0, swz(0, 0, 0, 0))});
    a.ins(1, {dst(kColorOut, 0), src(kInput, 0)});
    const Result r = run_tokens(allocator, a.end());
    CHECK(r.ok && g_context.depth_written && r.has_depth && near_value(r.depth[0], 0.25f));
  }
  // a pixel shader 1.4 writes the depth by texdepth r5: r5.r / r5.g, 1 when r5.g is 0, kept between 0 and 1
  {
    Asm a(false, 1, 4);
    a.def(1, 0.25f, 2.0f, 0, 0).ins(1, {dst(kTemp, 5), src(kConst, 1)}).ins(87, {dst(kTemp, 5)}).ins(1, {dst(kTemp, 0), src(kInput, 0)});
    Result r = run_tokens(allocator, a.end());
    CHECK(r.ok && r.has_depth && near_value(r.depth[0], 0.125f));
    Asm b(false, 1, 4);
    b.def(1, 0.5f, 0.0f, 0, 0).ins(1, {dst(kTemp, 5), src(kConst, 1)}).ins(87, {dst(kTemp, 5)}).ins(1, {dst(kTemp, 0), src(kInput, 0)});
    r = run_tokens(allocator, b.end());
    CHECK(r.ok && r.has_depth && near_value(r.depth[0], 1.0f));
    Asm c(false, 1, 4);
    c.def(1, 4.0f, 2.0f, 0, 0).ins(1, {dst(kTemp, 5), src(kConst, 1)}).ins(87, {dst(kTemp, 5)}).ins(1, {dst(kTemp, 0), src(kInput, 0)});
    r = run_tokens(allocator, c.end());
    CHECK(r.ok && r.has_depth && near_value(r.depth[0], 1.0f));      // (kept between 0 and 1)
  }
  // a pixel shader 1.3 writes the depth by texm3x2depth: two rows from texture coordinates 1 and 2 dotted a constant (0, 1, 0), z / w = 0.2 / 0.25
  {
    Asm a(false, 1, 3);
    a.def(0, 0, 1, 0, 0);
    a.ins(71, {dst(kAddr, 1), src(kConst, 0)}).ins(84, {dst(kAddr, 2), src(kConst, 0)}).ins(1, {dst(kTemp, 0), src(kAddr, 2)});
    const Result r = run_tokens(allocator, a.end());
    CHECK(r.ok && r.has_depth && near_value(r.depth[0], 0.8f) && colour_is(r, 0.8f, 0.8f, 0.8f, 0.8f));
  }
  // a pixel shader 1.2 looks up a cube map by three rows (texm3x3tex): the direction is the rows, sampled through a cube sampler 3
  {
    Asm a(false, 1, 2);
    a.def(0, 1, 1, 1, 0);
    a.ins(73, {dst(kAddr, 1), src(kConst, 0)}).ins(73, {dst(kAddr, 2), src(kConst, 0)}).ins(74, {dst(kAddr, 3), src(kConst, 0)});
    a.ins(1, {dst(kTemp, 0), src(kAddr, 3)});
    const Result r = run_more(allocator, a.end());
    CHECK(g_shader.sampler_kind[3] == SM_SAMPLER_CUBE && r.ok);
    CHECK(colour_is(r, 1.4f, -0.25f, 2.5f, 1.0f));
  }
  // texm3x3spec: the rows are the normal N and a constant is the eye vector E; the cube direction is 2 (N.E)/(N.N) N - E
  {
    Asm a(false, 1, 3);
    a.def(0, 0, 0, 1, 0).def(1, 1, 1, 1, 0);
    a.ins(73, {dst(kAddr, 1), src(kConst, 1)}).ins(73, {dst(kAddr, 2), src(kConst, 1)}).ins(76, {dst(kAddr, 3), src(kConst, 1), src(kConst, 0)});
    a.ins(1, {dst(kTemp, 0), src(kAddr, 3)});
    const float n[3] = {1.4f, -0.25f, 2.5f}, e[3] = {0, 0, 1};
    const float ne = n[0] * e[0] + n[1] * e[1] + n[2] * e[2], nn = n[0] * n[0] + n[1] * n[1] + n[2] * n[2], f = 2 * ne / nn;
    const Result r = run_more(allocator, a.end());
    CHECK(g_shader.sampler_kind[3] == SM_SAMPLER_CUBE && r.ok);
    CHECK(colour_is(r, f * n[0] - e[0], f * n[1] - e[1], f * n[2] - e[2], 1.0f));
  }
  // texm3x3vspec: the same, with the eye vector from the fourth coordinates of stages 1, 2 and 3
  {
    Asm a(false, 1, 3);
    a.def(1, 1, 1, 1, 0);
    a.ins(73, {dst(kAddr, 1), src(kConst, 1)}).ins(73, {dst(kAddr, 2), src(kConst, 1)}).ins(77, {dst(kAddr, 3), src(kConst, 1)});
    a.ins(1, {dst(kTemp, 0), src(kAddr, 3)});
    const float n[3] = {1.4f, -0.25f, 2.5f}, e[3] = {kIn[3][3], kMore[0][3], kMore[1][3]};
    const float ne = n[0] * e[0] + n[1] * e[1] + n[2] * e[2], nn = n[0] * n[0] + n[1] * n[1] + n[2] * n[2], f = 2 * ne / nn;
    const Result r = run_more(allocator, a.end());
    CHECK(g_shader.sampler_kind[3] == SM_SAMPLER_CUBE && r.ok);
    CHECK(colour_is(r, f * n[0] - e[0], f * n[1] - e[1], f * n[2] - e[2], 1.0f));
  }

  // subroutines: call l0, label l0, ret; the main program ends before the subroutine
  {
    Asm a(true, 2, 0);
    a.def(200, 0, 0, 0, 0);
    a.ins(1, {dst(kTemp, 0), src(kConst, 200)}).ins(25, {src(kLabel, 0)});
    a.ins(1, {dst(kRastOut, 0), src(kInput, 0)}).ins(1, {dst(kAttrOut, 0), src(kTemp, 0)});
    a.ins(30, {src(kLabel, 0)}).ins(2, {dst(kTemp, 0), src(kTemp, 0), src(kInput, 1)}).ins(28, {});
    Result r = run_tokens(allocator, a.end());
    CHECK(r.ok && colour_is(r, kIn[1][0], kIn[1][1], kIn[1][2], kIn[1][3]));
    CHECK(near_value(r.position[0], kIn[0][0]) && near_value(r.position[1], -kIn[0][1]));      // (the epilogue runs before the main ret)
  }
  // a vertex shader with a subroutine and an explicit main ret before the first label: the epilogue still runs before that ret
  {
    Asm a(true, 2, 0);
    a.def(200, 0, 0, 0, 0);
    a.ins(1, {dst(kTemp, 0), src(kConst, 200)}).ins(25, {src(kLabel, 0)});
    a.ins(1, {dst(kRastOut, 0), src(kInput, 0)}).ins(1, {dst(kAttrOut, 0), src(kTemp, 0)});
    a.ins(28, {});
    a.ins(30, {src(kLabel, 0)}).ins(2, {dst(kTemp, 0), src(kTemp, 0), src(kInput, 1)}).ins(28, {});
    const Result r = run_tokens(allocator, a.end());
    CHECK(r.ok && colour_is(r, kIn[1][0], kIn[1][1], kIn[1][2], kIn[1][3]));
    CHECK(near_value(r.position[0], kIn[0][0]) && near_value(r.position[1], -kIn[0][1]));      // (the epilogue runs before the main ret)
  }
  // a pixel shader with a subroutine and an explicit main ret before the first label: the colour out still runs before that ret
  {
    Asm a(false, 3, 0);
    a.dcl(5, 0, reg(kInput, 0)).dcl(5, 1, reg(kInput, 1));
    a.ins(1, {dst(kTemp, 0), src(kInput, 0)}).ins(25, {src(kLabel, 0)});
    a.ins(1, {dst(kColorOut, 0), src(kTemp, 0)});
    a.ins(28, {});
    a.ins(30, {src(kLabel, 0)}).ins(2, {dst(kTemp, 0), src(kTemp, 0), src(kInput, 1)}).ins(28, {});
    const Result r = run_tokens(allocator, a.end());
    CHECK(r.ok && colour_is(r, kIn[2][0] + kIn[3][0], kIn[2][1] + kIn[3][1], kIn[2][2] + kIn[3][2], kIn[2][3] + kIn[3][3]));
  }
  // callnz l0, b0: call when the bool is true
  {
    Asm a(true, 2, 0);
    defb(a, 0, 1);
    a.def(200, 0, 0, 0, 0);
    a.ins(1, {dst(kTemp, 0), src(kConst, 200)}).ins(26, {src(kLabel, 0), src(kConstBool, 0)});
    a.ins(1, {dst(kRastOut, 0), src(kInput, 0)}).ins(1, {dst(kAttrOut, 0), src(kTemp, 0)});
    a.ins(30, {src(kLabel, 0)}).ins(2, {dst(kTemp, 0), src(kTemp, 0), src(kInput, 1)}).ins(28, {});
    Result r = run_tokens(allocator, a.end());
    CHECK(r.ok && colour_is(r, kIn[1][0], kIn[1][1], kIn[1][2], kIn[1][3]));
    Asm b(true, 2, 0);
    defb(b, 0, 0);
    b.def(200, 0, 0, 0, 0);
    b.ins(1, {dst(kTemp, 0), src(kConst, 200)}).ins(26, {src(kLabel, 0), src(kConstBool, 0)});
    b.ins(1, {dst(kRastOut, 0), src(kInput, 0)}).ins(1, {dst(kAttrOut, 0), src(kTemp, 0)});
    b.ins(30, {src(kLabel, 0)}).ins(2, {dst(kTemp, 0), src(kTemp, 0), src(kInput, 1)}).ins(28, {});
    r = run_tokens(allocator, b.end());
    CHECK(r.ok && colour_is(r, 0, 0, 0, 0));
  }
  // predicates: setp p0, if p0 and callnz l0, p0
  {
    auto predicate_if = [&](float constant) {
      Asm a(false, 3, 0);
      a.dcl(5, 0, reg(kInput, 0)).dcl(5, 1, reg(kInput, 1));
      a.def(0, constant, constant, constant, constant);
      a.ins(94, {dst(kPredicate, 0), src(kInput, 0, swz(0, 0, 0, 0)), src(kConst, 0, swz(0, 0, 0, 0))}, 1 /* > */);
      a.ins(1, {dst(kColorOut, 0), src(kInput, 1)}).ins(40, {src(kPredicate, 0)}).ins(1, {dst(kColorOut, 0), src(kInput, 0)}).ins(43, {});
      return run_tokens(allocator, a.end());
    };
    CHECK(colour_is(predicate_if(0.0f), 0.125f, 0.875f, 0.0f, 1.0f));      // 0.125 > 0
    CHECK(colour_is(predicate_if(1.0f), 1.5f, 0.2f, -0.3f, 0.9f));         // 0.125 > 1 is not so
    Asm c(false, 3, 0);
    c.dcl(5, 0, reg(kInput, 0)).def(0, 0, 0, 0, 0).def(1, 0.5f, 0.5f, 0.5f, 0.5f);
    c.ins(1, {dst(kTemp, 0), src(kConst, 0)});
    c.ins(94, {dst(kPredicate, 0), src(kInput, 0, swz(0, 0, 0, 0)), src(kConst, 0, swz(0, 0, 0, 0))}, 1 /* > */);
    c.ins(26, {src(kLabel, 0), src(kPredicate, 0)}).ins(1, {dst(kColorOut, 0), src(kTemp, 0)});
    c.ins(30, {src(kLabel, 0)}).ins(2, {dst(kTemp, 0), src(kTemp, 0), src(kConst, 1)}).ins(28, {});
    const Result r = run_tokens(allocator, c.end());
    CHECK(colour_is(r, 0.5f, 0.5f, 0.5f, 0.5f));
  }
  // breakp p0: leave a loop when the predicate is set
  {
    Asm a(false, 3, 0);
    a.def(0, 2, 2, 2, 2).def(1, 0, 0, 0, 0).def(2, 1, 1, 1, 1);
    defi(a, 0, 10, 0, 0);
    a.ins(1, {dst(kTemp, 0), src(kConst, 1)});
    a.ins(38, {src(kConstInt, 0)}).ins(2, {dst(kTemp, 0), src(kTemp, 0), src(kConst, 2)});
    a.ins(94, {dst(kPredicate, 0), src(kTemp, 0, swz(0, 0, 0, 0)), src(kConst, 0, swz(0, 0, 0, 0))}, 3 /* >= */);
    a.ins(96, {src(kPredicate, 0)}).ins(39, {}).ins(1, {dst(kColorOut, 0), src(kTemp, 0)});
    CHECK(colour_is(run_tokens(allocator, a.end()), 2, 2, 2, 2));
  }

  // a vertex shader 3.0 samples a texture at a level it names (texldl)
  {
    Asm a(true, 3, 0);
    a.dcl(2u << 27, 0, reg(kSampler, 0)).dcl(0, 0, reg(kTexOut, 0)).dcl(10, 0, reg(kTexOut, 1));
    a.ins(95, {dst(kTemp, 0), src(kInput, 2), src(kSampler, 0)});
    a.ins(1, {dst(kTexOut, 0), src(kInput, 0)}).ins(1, {dst(kTexOut, 1), src(kTemp, 0)});
    const Result r = run_more(allocator, a.end());
    CHECK(r.ok && g_shader.sampler_kind[0] == SM_SAMPLER_2D && g_shader.sampler_mask == 1);
    CHECK(colour_is(r, 0.125f, 0.875f, 1.0f, 2.0f));
    CHECK(near_value(r.position[0], kIn[0][0]) && near_value(r.position[1], -kIn[0][1]));
  }
  // a pixel shader 3.0 reads its inputs through aL (v[aL]): the two texture coordinate inputs are summed in a loop
  {
    Asm a(false, 3, 0);
    a.dcl(5, 0, reg(kInput, 0)).dcl(5, 1, reg(kInput, 1));
    a.def(0, 0, 0, 0, 0);
    defi(a, 0, 2, 0, 1);
    a.ins(1, {dst(kTemp, 0), src(kConst, 0)});
    a.ins(27, {src(kLoop, 0), src(kConstInt, 0)});
    a.t.insert(a.t.end(), {2u | (4u << 24), dst(kTemp, 0), src(kTemp, 0), src(kInput, 0) | 0x2000u, src(kLoop, 0)});
    a.ins(29, {}).ins(1, {dst(kColorOut, 0), src(kTemp, 0)});
    const Result r = run_tokens(allocator, a.end());
    CHECK(r.ok && colour_is(r, kIn[2][0] + kIn[3][0], kIn[2][1] + kIn[3][1], kIn[2][2] + kIn[3][2], kIn[2][3] + kIn[3][3]));
    CHECK((g_shader.varying_mask & ((1u << (SM_SLOT_TEXCOORD + 0)) | (1u << (SM_SLOT_TEXCOORD + 1)))) == ((1u << (SM_SLOT_TEXCOORD + 0)) | (1u << (SM_SLOT_TEXCOORD + 1))));
  }
}

void test_damage(HostAllocator& allocator, const std::vector<Tokens>& shaders) {
  uint64_t truncated = 0, flipped = 0, taken = 0;
  for (const Tokens& whole : shaders) {
    // every length short of the whole: refused (the end is missing), with nothing read past it - the copy is exactly that long
    for (size_t n = 0; n < whole.size(); ++n) {
      const Tokens part(whole.begin(), whole.begin() + static_cast<ptrdiff_t>(n));
      const int status = sm_translate(part.data(), part.size(), &g_shader, &g_context);
      CHECK(status != SM_OK);
      ++truncated;
    }
    // a bit turned, all over the shader: taken or refused; what is taken, the kernel's compiler takes or refuses
    Tokens damaged = whole;
    uint32_t seed = 0x1234567u + static_cast<uint32_t>(whole.size());
    for (unsigned round = 0; round < 3000; ++round) {
      seed = seed * 1664525u + 1013904223u;
      const size_t at = (seed >> 8) % damaged.size();
      const uint32_t bit = 1u << (seed >> 27);
      damaged[at] ^= bit;
      const int status = sm_translate(damaged.data(), damaged.size(), &g_shader, &g_context);
      if (status == SM_OK) {
        CHECK(g_shader.dxbc_size >= 32 && g_shader.dxbc_size <= SM_DXBC_BYTES && g_shader.constant_registers <= 512);
        UniquePointer<D3d9Program> program = compile_translated(allocator, g_shader);
        ++taken;
      }
      damaged[at] ^= bit;
      ++flipped;
    }
  }
  printf("  %llu shortened shaders refused; %llu with a bit turned, of which %llu were still translated\n", static_cast<unsigned long long>(truncated),
         static_cast<unsigned long long>(flipped), static_cast<unsigned long long>(taken));
}

}  // namespace

int main() {
  HostAllocator allocator;
  sm_state_none(g_state);
  std::vector<Tokens> shaders;
  test_instructions(allocator);
  test_pixel_shaders_1(allocator);
  test_bump(allocator);
  test_ps1_projection(allocator);
  test_pixel_state(allocator);
  test_refusals();
  test_loops_and_lookups(allocator, &shaders);
  test_shader_model_gaps(allocator);
  test_fixtures(allocator, &shaders);
  shaders.push_back(pixel_shader_1_sample());
  CHECK(sm_translate(shaders.back().data(), shaders.back().size(), &g_shader, &g_context) == SM_OK && g_shader.sampler_mask == 0x9);
  test_damage(allocator, shaders);
  CHECK(allocator.live == 0);
  if (g_failed) {
    printf("SmToDxbcTest: %d of %d checks failed\n", g_failed, g_checks);
    return 1;
  }
  printf("SmToDxbcTest: all %d checks passed\n", g_checks);
  return 0;
}
