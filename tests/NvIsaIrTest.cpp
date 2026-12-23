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

// Host test of the unit's scalar IR (NvIsaIr): TGSI programs lowered and run on the one-thread IR model (FakeNvIsaIrMachine.hpp), before
// and after register allocation, against results worked out by hand; the 11.6 integer division over random and edge operands with an exact
// and a one-ulp-off reciprocal; the allocator's limits, alignment and interference; and the failure paths of the lowering.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "DmaArena.hpp"
#include "FakeNvIsaIrMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaIr.hpp"

using namespace hardware::nv_isa;
using fakenvisa::f;
using fakenvisa::IrMachine;
using fakenvisa::u;
namespace gpu = hardware::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena{256ull << 20};

struct Compiled {
  gcn::TgsiShader shader{g_arena};
  IrProgram program{g_arena};
  IrAllocation allocation{g_arena};
  IrError error;
  bool ok = false;
};

bool compile(Compiled& c, const char* text, uint32_t color_targets = 1, bool allocate = true) {
  const char* message = nullptr;
  uint32_t line = 0;
  if (!gcn::parse_tgsi(g_arena, StringView(text), &c.shader, &message, &line)) {
    printf("parse error: %s (line %u)\n", message ? message : "?", line);
    return false;
  }
  IrLowerOptions options;
  options.color_targets = color_targets;
  if (!lower_tgsi(c.shader, options, c.program, &c.error)) return false;
  if (allocate) {
    IrRegisterLimits limits;
    limits.gprs = 253;
    limits.predicates = 7;
    if (!allocate_registers(c.program, limits, g_arena, c.allocation, &c.error)) return false;
  }
  c.ok = true;
  return true;
}

uint32_t word(uint32_t address) { return address / 4; }

bool near(float a, float b, float tolerance = 1e-5f) { return fabsf(a - b) <= tolerance * (1.0f + fabsf(b)); }

// Every pair of values live at the same instruction in different registers; every vector aligned to its width.
bool allocation_sound(const IrProgram& p, const IrAllocation& a) {
  const uint64_t n = p.values.count();
  std::vector<uint32_t> first(n, 0xffffffffu), last(n, 0);
  for (uint64_t i = 0; i < p.code.count(); ++i) {
    const IrInst& x = p.code[i];
    auto touch = [&](uint32_t v) {
      if (v == kIrNoValue) return;
      if (first[v] == 0xffffffffu) first[v] = static_cast<uint32_t>(i);
      last[v] = static_cast<uint32_t>(i);
    };
    touch(x.dst);
    touch(x.pred);
    for (const IrOperand& o : x.src)
      if (o.is_value()) touch(o.value);
  }
  for (uint64_t v = 0; v < n; ++v) {
    if (first[v] == 0xffffffffu) continue;
    if (a.location[v] == kIrUnallocated) return false;
    const uint32_t w = p.values[v].width;
    if (p.values[v].file == IrFile::Gpr && (a.location[v] % (w == 1 ? 1 : w == 2 ? 2 : 4)) != 0) return false;
    for (uint64_t k = v + 1; k < n; ++k) {
      if (first[k] == 0xffffffffu || p.values[k].file != p.values[v].file) continue;
      const bool overlap_time = !(last[v] < first[k] || last[k] < first[v]);
      const uint32_t wk = p.values[k].width;
      const bool overlap_regs = !(a.location[v] + w <= a.location[k] || a.location[k] + wk <= a.location[v]);
      if (overlap_time && overlap_regs) return false;
    }
  }
  return true;
}

// Runs a compiled program twice, on values and on registers, and checks the two agree.
struct Runs {
  explicit Runs(const Compiled& c) : values(c.program), regs(c.program, &c.allocation) {}
  IrMachine values;
  IrMachine regs;
  void input(uint32_t address, float v) {
    values.attributes[word(address)] = u(v);
    regs.attributes[word(address)] = u(v);
  }
  void input_bits(uint32_t address, uint32_t v) {
    values.attributes[word(address)] = v;
    regs.attributes[word(address)] = v;
  }
  void constant(uint32_t row, uint32_t comp, float v) {
    values.constants[kTgsiConstantBuffer][row * 4 + comp] = u(v);
    regs.constants[kTgsiConstantBuffer][row * 4 + comp] = u(v);
  }
  void constant_bits(uint32_t row, uint32_t comp, uint32_t v) {
    values.constants[kTgsiConstantBuffer][row * 4 + comp] = v;
    regs.constants[kTgsiConstantBuffer][row * 4 + comp] = v;
  }
  bool run() {
    if (!values.run() || !regs.run()) return false;
    for (uint32_t i = 0; i < 256; ++i)
      if (values.stored_mask[i] != regs.stored_mask[i] || values.stored[i] != regs.stored[i]) return false;
    for (uint32_t i = 0; i < 34; ++i)
      if (values.pixel_mask[i] != regs.pixel_mask[i] || values.pixel[i] != regs.pixel[i]) return false;
    return values.killed == regs.killed;
  }
  float out(uint32_t address) const { return f(values.stored[word(address)]); }
  uint32_t out_bits(uint32_t address) const { return values.stored[word(address)]; }
  bool written(uint32_t address) const { return values.stored_mask[word(address)]; }
  float pix(uint32_t address) const { return f(values.pixel[word(address)]); }
  uint32_t pix_bits(uint32_t address) const { return values.pixel[word(address)]; }
  bool pix_written(uint32_t address) const { return values.pixel_mask[word(address)]; }
};

constexpr uint32_t kPos = 0x70, kGen0 = 0x80;

void test_vertex_arithmetic() {
  Compiled c;
  CHECK(compile(c,
                "VERT\n"
                "DCL IN[0]\n"
                "DCL IN[1]\n"
                "DCL OUT[0], POSITION\n"
                "DCL OUT[1], GENERIC[0]\n"
                "DCL OUT[2], GENERIC[3]\n"
                "DCL CONST[0..3]\n"
                "DCL TEMP[0..1]\n"
                "IMM[0] FLT32 { 2.0, 0.5, -1.0, 4.0 }\n"
                "MUL TEMP[0], IN[0].xxxx, CONST[0]\n"
                "MAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\n"
                "MAD TEMP[0], IN[0].zzzz, CONST[2], TEMP[0]\n"
                "ADD OUT[0], TEMP[0], CONST[3]\n"
                "DP3 TEMP[1].x, IN[1], IN[1]\n"
                "RSQ TEMP[1].y, TEMP[1].xxxx\n"
                "MUL OUT[1].xyz, IN[1], TEMP[1].yyyy\n"
                "MOV OUT[1].w, -|IMM[0].z|\n"
                "LRP OUT[2].x, IMM[0].yyyy, IMM[0].xxxx, IMM[0].wwww\n"
                "SUB OUT[2].y, IMM[0].xxxx, IN[0].xxxx\n"
                "MAX OUT[2].z, IN[0].zzzz, IMM[0].yyyy\n"
                "MOV_SAT OUT[2].w, IMM[0].wwww\n"
                "END\n"));
  CHECK(c.ok && allocation_sound(c.program, c.allocation));
  Runs r(c);
  r.input(kGen0 + 0, 1.0f);
  r.input(kGen0 + 4, 2.0f);
  r.input(kGen0 + 8, 3.0f);
  r.input(kGen0 + 16, 3.0f);
  r.input(kGen0 + 20, 4.0f);
  r.input(kGen0 + 24, 0.0f);
  for (uint32_t row = 0; row < 4; ++row)
    for (uint32_t k = 0; k < 4; ++k) r.constant(row, k, row == k ? 1.0f : row == 3 ? 10.0f : 0.0f);
  CHECK(r.run());
  CHECK(r.out(kPos + 0) == 11.0f && r.out(kPos + 4) == 12.0f && r.out(kPos + 8) == 13.0f && r.out(kPos + 12) == 1.0f);
  CHECK(near(r.out(kGen0 + 0), 0.6f) && near(r.out(kGen0 + 4), 0.8f) && r.out(kGen0 + 8) == 0.0f && r.out(kGen0 + 12) == -1.0f);
  const uint32_t g3 = kGen0 + 3 * 16;
  CHECK(r.out(g3 + 0) == 3.0f);       // 0.5 * (2 - 4) + 4
  CHECK(r.out(g3 + 4) == 1.0f);       // 2 - 1
  CHECK(r.out(g3 + 8) == 3.0f);
  CHECK(r.out(g3 + 12) == 1.0f);      // saturated 4
  CHECK(c.program.inputs[0].address == kGen0 && c.program.inputs[0].mask == 0x7);
  CHECK(c.program.inputs[1].mask == 0x7);
  CHECK(c.program.outputs[0].address == kPos && c.program.outputs[2].address == g3 && c.program.constant_rows == 4);
}

void test_swizzle_aliasing() {
  // The destination is also a source with a swizzle: every component must read the old values.
  Compiled c;
  CHECK(compile(c,
                "VERT\n"
                "DCL IN[0]\n"
                "DCL OUT[0], GENERIC[0]\n"
                "DCL TEMP[0]\n"
                "MOV TEMP[0], IN[0]\n"
                "ADD TEMP[0].xy, TEMP[0].yxzw, TEMP[0].zzzz\n"
                "MOV TEMP[0].zw, TEMP[0].xxxx\n"
                "RCP TEMP[0].y, TEMP[0].wwww\n"
                "MOV OUT[0], TEMP[0]\n"
                "END\n"));
  Runs r(c);
  r.input(kGen0 + 0, 1.0f);
  r.input(kGen0 + 4, 2.0f);
  r.input(kGen0 + 8, 10.0f);
  r.input(kGen0 + 12, 20.0f);
  CHECK(r.run());
  // TEMP = (12, 11, 10, 20) -> zw = 12 -> y = 1/12.
  CHECK(r.out(kGen0 + 0) == 12.0f && near(r.out(kGen0 + 4), 1.0f / 12.0f) && r.out(kGen0 + 8) == 12.0f && r.out(kGen0 + 12) == 12.0f);
}

void test_scalar_ops_and_compare() {
  Compiled c;
  CHECK(compile(c,
                "VERT\n"
                "DCL IN[0]\n"
                "DCL OUT[0], GENERIC[0]\n"
                "DCL OUT[1], GENERIC[1]\n"
                "DCL OUT[2], GENERIC[2]\n"
                "DCL OUT[3], GENERIC[3]\n"
                "DCL TEMP[0..2]\n"
                "IMM[0] FLT32 { 0.0, 1.5, -2.5, 8.0 }\n"
                "POW TEMP[0].x, IMM[0].wwww, IMM[0].yyyy\n"
                "EX2 TEMP[0].y, IMM[0].yyyy\n"
                "LG2 TEMP[0].z, IMM[0].wwww\n"
                "SQRT TEMP[0].w, IMM[0].wwww\n"
                "MOV OUT[0], TEMP[0]\n"
                "SIN TEMP[1].x, IN[0].xxxx\n"
                "COS TEMP[1].y, IN[0].xxxx\n"
                "FRC TEMP[1].z, IMM[0].zzzz\n"
                "SSG TEMP[1].w, IMM[0].zzzz\n"
                "MOV OUT[1], TEMP[1]\n"
                "SLT TEMP[2].x, IMM[0].zzzz, IMM[0].xxxx\n"
                "SGE TEMP[2].y, IMM[0].zzzz, IMM[0].xxxx\n"
                "CMP TEMP[2].z, IMM[0].zzzz, IMM[0].yyyy, IMM[0].wwww\n"
                "SNE TEMP[2].w, IMM[0].xxxx, IMM[0].xxxx\n"
                "MOV OUT[2], TEMP[2]\n"
                "FLR OUT[3].x, IMM[0].zzzz\n"
                "CEIL OUT[3].y, IMM[0].zzzz\n"
                "ROUND OUT[3].z, IMM[0].zzzz\n"
                "TRUNC OUT[3].w, IMM[0].zzzz\n"
                "END\n"));
  Runs r(c);
  r.input(kGen0, 0.5f);
  CHECK(r.run());
  CHECK(near(r.out(kGen0 + 0), powf(8.0f, 1.5f), 1e-4f) && near(r.out(kGen0 + 4), exp2f(1.5f)) && near(r.out(kGen0 + 8), 3.0f) &&
        near(r.out(kGen0 + 12), sqrtf(8.0f)));
  CHECK(near(r.out(0x90), sinf(0.5f)) && near(r.out(0x94), cosf(0.5f)) && r.out(0x98) == 0.5f && r.out(0x9c) == -1.0f);
  CHECK(r.out(0xa0) == 1.0f && r.out(0xa4) == 0.0f && r.out(0xa8) == 1.5f && r.out(0xac) == 0.0f);
  CHECK(r.out(0xb0) == -3.0f && r.out(0xb4) == -2.0f && r.out(0xb8) == -2.0f && r.out(0xbc) == -2.0f);
}

void test_integers() {
  Compiled c;
  CHECK(compile(c,
                "VERT\n"
                "DCL IN[0]\n"
                "DCL OUT[0], GENERIC[0]\n"
                "DCL OUT[1], GENERIC[1]\n"
                "DCL OUT[2], GENERIC[2]\n"
                "DCL OUT[3], GENERIC[3]\n"
                "DCL TEMP[0..1]\n"
                "IMM[0] INT32 { -7, 3, 255, 4 }\n"
                "F2I TEMP[0].x, IN[0].xxxx\n"
                "F2U TEMP[0].y, IN[0].xxxx\n"
                "UADD TEMP[0].z, TEMP[0].xxxx, IMM[0].yyyy\n"
                "INEG TEMP[0].w, IMM[0].xxxx\n"
                "MOV OUT[0], TEMP[0]\n"
                "UMUL OUT[1].x, IMM[0].xxxx, IMM[0].yyyy\n"
                "UMUL_HI OUT[1].y, IMM[0].xxxx, IMM[0].wwww\n"
                "UMAD OUT[1].z, IMM[0].yyyy, IMM[0].wwww, IMM[0].zzzz\n"
                "IMAX OUT[1].w, IMM[0].xxxx, IMM[0].yyyy\n"
                "AND OUT[2].x, IMM[0].xxxx, IMM[0].zzzz\n"
                "OR OUT[2].y, IMM[0].yyyy, IMM[0].wwww\n"
                "XOR OUT[2].z, IMM[0].zzzz, IMM[0].yyyy\n"
                "NOT OUT[2].w, IMM[0].zzzz\n"
                "SHL OUT[3].x, IMM[0].yyyy, IMM[0].wwww\n"
                "USHR OUT[3].y, IMM[0].xxxx, IMM[0].wwww\n"
                "ISHR OUT[3].z, IMM[0].xxxx, IMM[0].wwww\n"
                "USLT TEMP[1].x, IMM[0].xxxx, IMM[0].yyyy\n"
                "ISLT TEMP[1].y, IMM[0].xxxx, IMM[0].yyyy\n"
                "UCMP OUT[3].w, TEMP[1].yyyy, IMM[0].zzzz, IMM[0].wwww\n"
                "END\n"));
  Runs r(c);
  r.input(kGen0, -2.75f);
  CHECK(r.run());
  CHECK(r.out_bits(0x80) == static_cast<uint32_t>(-2) && r.out_bits(0x84) == 0 && r.out_bits(0x88) == 1 && r.out_bits(0x8c) == 7);
  const uint32_t m7 = static_cast<uint32_t>(-7);
  CHECK(r.out_bits(0x90) == m7 * 3 && r.out_bits(0x94) == static_cast<uint32_t>((static_cast<uint64_t>(m7) * 4) >> 32) &&
        r.out_bits(0x98) == 3 * 4 + 255 && r.out_bits(0x9c) == 3);
  CHECK(r.out_bits(0xa0) == (m7 & 255) && r.out_bits(0xa4) == 7 && r.out_bits(0xa8) == (255u ^ 3u) && r.out_bits(0xac) == ~255u);
  CHECK(r.out_bits(0xb0) == 48 && r.out_bits(0xb4) == (m7 >> 4) && r.out_bits(0xb8) == static_cast<uint32_t>(-7 >> 4) && r.out_bits(0xbc) == 255);
}

void test_if_else_and_pixel() {
  Compiled c;
  CHECK(compile(c,
                "FRAG\n"
                "DCL IN[0], GENERIC[2], PERSPECTIVE\n"
                "DCL IN[1], COLOR[0], CONSTANT\n"
                "DCL IN[2], POSITION\n"
                "DCL OUT[0], COLOR\n"
                "DCL OUT[1], POSITION\n"
                "DCL SAMP[0]\n"
                "DCL SVIEW[0], 2D, FLOAT\n"
                "DCL TEMP[0..1]\n"
                "IMM[0] FLT32 { 0.0, 1.0, 0.25, 0.75 }\n"
                "MOV TEMP[0], IN[1]\n"
                "IF IN[0].xxxx\n"
                "  TEX TEMP[1], IN[0], SAMP[0], 2D\n"
                "  ADD TEMP[0].x, TEMP[1].xxxx, IN[2].yyyy\n"
                "  IF IN[0].yyyy\n"
                "    MOV TEMP[0].y, IMM[0].zzzz\n"
                "  ENDIF\n"
                "ELSE\n"
                "  MOV TEMP[0].x, IMM[0].wwww\n"
                "  KILL_IF -IN[0].wwww\n"
                "ENDIF\n"
                "MOV OUT[0], TEMP[0]\n"
                "MOV OUT[1].z, IMM[0].zzzz\n"
                "END\n"));
  CHECK(c.ok && allocation_sound(c.program, c.allocation));
  const uint32_t g2 = kGen0 + 32, c0 = kGen0 + 30 * 16;
  CHECK(c.program.inputs[0].address == g2 && c.program.inputs[1].address == c0 && c.program.inputs[1].flat);
  CHECK(c.program.color_targets == 1 && c.program.writes_depth && c.program.kills && c.program.samplers_used == 1 && c.program.max_if_depth == 2);
  bool flat_seen = false, screen_seen = false;
  for (const IrInst& x : c.program.code) {
    if (x.op == IrOp::Interp && x.addr == c0) flat_seen = x.sub == static_cast<uint8_t>(IrInterp::Flat);
    if (x.op == IrOp::Interp && x.addr == kPos + 4) screen_seen = x.sub == static_cast<uint8_t>(IrInterp::ScreenLinear);
  }
  CHECK(flat_seen && screen_seen);
  {
    Runs r(c);   // the THEN path with the inner IF taken
    r.input(g2 + 0, 0.5f);
    r.input(g2 + 4, 1.0f);
    r.input(c0 + 0, 9.0f);
    r.input(c0 + 4, 8.0f);
    r.input(c0 + 8, 7.0f);
    r.input(c0 + 12, 6.0f);
    r.input(kPos + 4, 100.0f);
    CHECK(r.run());
    CHECK(r.pix(0) == 100.5f && r.pix(4) == 0.25f && r.pix(8) == 7.0f && r.pix(12) == 6.0f && r.pix(0x84) == 0.25f);
    CHECK(!r.values.killed && r.pix_written(0x84) && !r.pix_written(16));
  }
  {
    Runs r(c);   // the ELSE path, killed
    r.input(g2 + 0, 0.0f);
    r.input(g2 + 12, 2.0f);
    r.input(c0 + 4, 8.0f);
    CHECK(r.run());
    CHECK(r.values.killed);
  }
  {
    Runs r(c);   // the ELSE path, not killed
    r.input(g2 + 0, 0.0f);
    r.input(g2 + 12, -2.0f);
    r.input(c0 + 4, 8.0f);
    CHECK(r.run());
    CHECK(!r.values.killed && r.pix(0) == 0.75f && r.pix(4) == 8.0f);
  }
}

void test_color0_all_targets() {
  Compiled c;
  CHECK(compile(c,
                "FRAG\n"
                "PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\n"
                "DCL OUT[0], COLOR\n"
                "IMM[0] FLT32 { 0.0, 1.0, 0.25, 0.75 }\n"
                "MOV OUT[0], IMM[0]\n"
                "END\n",
                3));
  CHECK(c.program.color_targets == 0x7);
  Runs r(c);
  CHECK(r.run());
  for (uint32_t t = 0; t < 3; ++t) CHECK(r.pix(t * 16 + 4) == 1.0f && r.pix(t * 16 + 12) == 0.75f);
  CHECK(!r.pix_written(3 * 16));
}

void test_textures() {
  Compiled c;
  CHECK(compile(c,
                "FRAG\n"
                "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
                "DCL OUT[0], COLOR\n"
                "DCL SAMP[0..2]\n"
                "DCL SVIEW[0], 2D_ARRAY, FLOAT\n"
                "DCL SVIEW[1], 3D, FLOAT\n"
                "DCL SVIEW[2], CUBE, FLOAT\n"
                "DCL TEMP[0..2]\n"
                "TEX TEMP[0], IN[0], SAMP[0], 2D_ARRAY\n"
                "TXB TEMP[1], IN[0], SAMP[1], 3D\n"
                "TXL TEMP[2], IN[0], SAMP[2], CUBE\n"
                "MOV OUT[0].x, TEMP[0].wwww\n"
                "MOV OUT[0].y, TEMP[1].zzzz\n"
                "MOV OUT[0].z, TEMP[2].xxxx\n"
                "MOV OUT[0].w, TEMP[1].wwww\n"
                "END\n"));
  Runs r(c);
  r.input(kGen0 + 0, 0.5f);
  r.input(kGen0 + 12, 3.0f);
  CHECK(r.run());
  // The cube lookup sees the direction (0.5, 0, 0) scaled to a largest magnitude of 1 (the model's rule): 1.0 + sampler 2.
  CHECK(r.pix(0) == 3.0f && r.pix(4) == 3.0f && r.pix(8) == 3.0f && r.pix(12) == 3.0f);
  CHECK(c.program.samplers_used == 0x7);
  uint32_t lods = 0;
  for (const IrInst& x : c.program.code)
    if (x.op == IrOp::Tex) lods |= 1u << x.tex_lod;
  CHECK(lods == 0x7);
}

// --- 11.6 integer division ------------------------------------------------------------------------------------------------------------------

struct Division {
  IrProgram program{g_arena};
  uint32_t results[4] = {};
};

void build_division(Division& d) {
  IrBuilder b(d.program);
  uint32_t a = 0, n = 0;
  IrInst load;
  load.op = IrOp::LoadAttr;
  CHECK(b.new_value(IrFile::Gpr, 1, &a) && b.new_value(IrFile::Gpr, 1, &n));
  load.dst = a;
  load.addr = 0x80;
  CHECK(b.emit(load));
  load.dst = n;
  load.addr = 0x84;
  CHECK(b.emit(load));
  CHECK(emit_udiv(b, IrOperand::of(a), IrOperand::of(n), false, &d.results[0]));
  CHECK(emit_udiv(b, IrOperand::of(a), IrOperand::of(n), true, &d.results[1]));
  CHECK(emit_idiv(b, IrOperand::of(a), IrOperand::of(n), false, &d.results[2]));
  CHECK(emit_idiv(b, IrOperand::of(a), IrOperand::of(n), true, &d.results[3]));
  for (uint32_t k = 0; k < 4; ++k) {
    IrInst st;
    st.op = IrOp::StoreAttr;
    st.addr = static_cast<uint16_t>(0x90 + 4 * k);
    st.src[0] = IrOperand::of(d.results[k]);
    CHECK(b.emit(st));
  }
}

bool division_matches(IrMachine& m, uint32_t a, uint32_t n) {
  for (bool& s : m.stored_mask) s = false;
  m.attributes[0x20] = a;
  m.attributes[0x21] = n;
  if (!m.run()) return false;
  uint32_t uq = 0xffffffffu, ur = 0xffffffffu, iq = 0xffffffffu, irem = 0xffffffffu;
  if (n != 0) {
    uq = a / n;
    ur = a % n;
    const int32_t sa = static_cast<int32_t>(a), sn = static_cast<int32_t>(n);
    if (sa == INT32_MIN && sn == -1) {
      iq = 0x80000000u;
      irem = 0;
    } else {
      iq = static_cast<uint32_t>(sa / sn);
      irem = static_cast<uint32_t>(sa % sn);
    }
  }
  const bool ok = m.stored[0x24] == uq && m.stored[0x25] == ur && m.stored[0x26] == iq && m.stored[0x27] == irem;
  if (!ok) {
    printf("division %u / %u: got %u %u %u %u, want %u %u %u %u\n", a, n, m.stored[0x24], m.stored[0x25], m.stored[0x26], m.stored[0x27], uq, ur,
           iq, irem);
  }
  return ok;
}

void test_division() {
  Division d;
  build_division(d);
  IrAllocation alloc(g_arena);
  IrError error;
  IrRegisterLimits limits;
  limits.gprs = 253;
  limits.predicates = 7;
  CHECK(allocate_registers(d.program, limits, g_arena, alloc, &error));
  CHECK(allocation_sound(d.program, alloc));
  static const uint32_t kEdges[] = {0, 1, 2, 3, 7, 10, 0x7fffffffu, 0x80000000u, 0x80000001u, 0xfffffffeu, 0xffffffffu, 12345, 65535, 65536,
                                    0x55555555u, 0xaaaaaaaau, 1000000007u, 0xfffffff0u};
  for (const int ulp : {0, 1, -1}) {
    IrMachine on_values(d.program), on_regs(d.program, &alloc);
    on_values.rcp_ulp = ulp;
    on_regs.rcp_ulp = ulp;
    uint32_t bad = 0;
    for (const uint32_t a : kEdges)
      for (const uint32_t n : kEdges) bad += !division_matches(on_values, a, n) + !division_matches(on_regs, a, n);
    uint64_t seed = 0x9e3779b97f4a7c15ull ^ static_cast<uint64_t>(ulp + 5);
    for (uint32_t i = 0; i < 20000 && bad < 10; ++i) {
      seed = seed * 6364136223846793005ull + 1442695040888963407ull;
      uint32_t a = static_cast<uint32_t>(seed >> 32);
      seed = seed * 6364136223846793005ull + 1442695040888963407ull;
      uint32_t n = static_cast<uint32_t>(seed >> 32) >> ((seed >> 20) & 31);   // divisors of every size
      bad += !division_matches(on_values, a, n);
      if ((i & 7) == 0) bad += !division_matches(on_regs, a, n);
    }
    CHECK(bad == 0);
  }
}

// --- allocation -----------------------------------------------------------------------------------------------------------------------------

void test_allocation_limits() {
  // 20 inputs live at once need 20 registers (+1 for the sum): too many for 16, enough for 32; the reserved registers are never given.
  Compiled c;
  CHECK(compile(c,
                "VERT\n"
                "DCL IN[0..4]\n"
                "DCL OUT[0], GENERIC[0]\n"
                "DCL TEMP[0]\n"
                "ADD TEMP[0], IN[0], IN[1]\n"
                "ADD TEMP[0], TEMP[0], IN[2]\n"
                "ADD TEMP[0], TEMP[0], IN[3]\n"
                "ADD OUT[0], TEMP[0], IN[4]\n"
                "END\n",
                1, false));
  IrAllocation small(g_arena), big(g_arena);
  IrError error;
  IrRegisterLimits limits;
  limits.gprs = 16;
  limits.predicates = 7;
  CHECK(!allocate_registers(c.program, limits, g_arena, small, &error) && error.error == gpu::ShaderError::TooLarge);
  limits.gprs = 40;
  limits.reserved_low = 12;
  CHECK(allocate_registers(c.program, limits, g_arena, big, &error) && allocation_sound(c.program, big));
  for (uint64_t v = 0; v < c.program.values.count(); ++v) CHECK(big.location[v] == kIrUnallocated || big.location[v] >= 12);
  CHECK(big.gprs_used <= 40 && big.gprs_used >= 12 + 20);
  limits.gprs = 300;
  CHECK(!allocate_registers(c.program, limits, g_arena, big, &error) && error.error == gpu::ShaderError::BadArgument);
  // Predicates: more than 7 live at once.
  IrProgram p(g_arena);
  IrBuilder b(p);
  uint32_t preds[8] = {};
  for (uint32_t& pr : preds) CHECK(b.setp(IrOp::ISetP, IrCmp::Eq, IrOperand::zero(), IrOperand::zero(), false, &pr));
  for (const uint32_t pr : preds) {
    IrInst k;
    k.op = IrOp::Kill;
    k.pred = pr;
    CHECK(b.emit(k));
  }
  IrAllocation pa(g_arena);
  limits = IrRegisterLimits{};
  limits.gprs = 253;
  limits.predicates = 7;
  CHECK(!allocate_registers(p, limits, g_arena, pa, &error) && error.error == gpu::ShaderError::TooLarge);
  // A named value that does not exist.
  IrInst bad;
  bad.op = IrOp::Mov;
  bad.dst = 999;
  CHECK(p.code.push_back(bad));
  CHECK(!allocate_registers(p, limits, g_arena, pa, &error) && error.error == gpu::ShaderError::BadArgument);
  // Vectors are aligned: a 4-wide value after a scalar.
  IrProgram q(g_arena);
  IrBuilder qb(q);
  uint32_t s = 0, vec = 0;
  CHECK(qb.mov(IrOperand::immediate(1), &s) && qb.new_value(IrFile::Gpr, 4, &vec));
  IrInst t;
  t.op = IrOp::Tex;
  t.dst = vec;
  t.tex_coords = 1;
  t.src[0] = IrOperand::of(s);
  CHECK(qb.emit(t));
  IrInst st;
  st.op = IrOp::StoreAttr;
  st.src[0] = IrOperand::of(s);
  CHECK(qb.emit(st));
  st.src[0] = IrOperand::of(vec, 3);
  CHECK(qb.emit(st));
  IrAllocation qa(g_arena);
  CHECK(allocate_registers(q, limits, g_arena, qa, &error) && qa.location[vec] % 4 == 0 && qa.location[vec] != qa.location[s]);
  CHECK(allocation_sound(q, qa));
}

void test_lowering_errors() {
  struct Case {
    const char* text;
    gpu::ShaderError error;
  };
  static const Case kCases[] = {
      {"VERT\nDCL OUT[0], GENERIC[0]\nMOV OUT[0], IN[0]\nEND\n", gpu::ShaderError::BadArgument},
      {"VERT\nDCL OUT[0], GENERIC[0]\nELSE\nEND\n", gpu::ShaderError::BadArgument},
      {"VERT\nDCL OUT[0], GENERIC[0]\nENDIF\nEND\n", gpu::ShaderError::BadArgument},
      {"VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nIF IN[0].xxxx\nEND\n", gpu::ShaderError::BadArgument},
      {"VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[30]\nMOV OUT[0], IN[0]\nEND\n", gpu::ShaderError::Unsupported},
      {"VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nKILL\nEND\n", gpu::ShaderError::Unsupported},
      {"FRAG\nDCL IN[0], FACE\nDCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n", gpu::ShaderError::Unsupported},
      {"VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nDCL SAMP[0]\nTXB OUT[0], IN[0], SAMP[0], 2D\nEND\n", gpu::ShaderError::Unsupported},
      {"FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE_ARRAY, FLOAT\nTXL OUT[0], IN[0], SAMP[0], CUBE_ARRAY\nEND\n",
       gpu::ShaderError::Unsupported},
      {"FRAG\nDCL OUT[0], COLOR[8]\nIMM[0] FLT32 { 0.0, 1.0, 0.25, 0.75 }\nMOV OUT[0], IMM[0]\nEND\n", gpu::ShaderError::Unsupported},
  };
  for (const Case& k : kCases) {
    Compiled c;
    const bool ok = compile(c, k.text, 1, false);
    CHECK(!ok && c.error.error == k.error && c.error.message[0] != 0);
    if (ok || c.error.error != k.error) printf("  case: %s -> %s\n", k.text, c.error.message);
  }
  // Out of memory at every allocation the lowering makes.
  struct Failing final : allocators::IAllocator {
    uint64_t left = 0;
    void* allocate(uint64_t size) override { return left-- > 0 ? g_arena.allocate(size) : nullptr; }
    void* allocate_aligned(uint64_t size, uint64_t alignment) override { return left-- > 0 ? g_arena.allocate_aligned(size, alignment) : nullptr; }
    void deallocate(void* p) override { g_arena.deallocate(p); }
  };
  gcn::TgsiShader shader(g_arena);
  const char* message = nullptr;
  uint32_t line = 0;
  CHECK(gcn::parse_tgsi(g_arena, StringView("VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nDCL TEMP[0]\nMUL TEMP[0], IN[0], IN[0]\nMOV OUT[0], TEMP[0]\nEND\n"),
                        &shader, &message, &line));
  bool succeeded = false;
  for (uint64_t budget = 0; budget < 200 && !succeeded; ++budget) {
    Failing failing;
    failing.left = budget;
    IrProgram p(failing);
    IrError error;
    succeeded = lower_tgsi(shader, IrLowerOptions{}, p, &error);
    CHECK(succeeded || error.error == gpu::ShaderError::OutOfMemory);
  }
  CHECK(succeeded);
}

}  // namespace

int main() {
  test_vertex_arithmetic();
  test_swizzle_aliasing();
  test_scalar_ops_and_compare();
  test_integers();
  test_if_else_and_pixel();
  test_color0_all_targets();
  test_textures();
  test_division();
  test_allocation_limits();
  test_lowering_errors();
  if (g_failed != 0) {
    printf("NvIsaIrTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaIrTest: all passed\n");
  return 0;
}
