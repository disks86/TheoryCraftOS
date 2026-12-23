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

// Host test of the NV50 shader backend (NvIsaNv50Backend): the legalised IR run on the IR model (FakeNvIsaIrMachine.hpp) against the IR
// before legalisation (16 x 16 multiplies, the wide multiply, three-input logic, in-place texture vectors with cube normalisation and the
// layer clamp, perspective interpolation through 1 / w) with the NV50 operand-form invariants checked on every instruction; whole compiles
// for G80, G84, GT200 and GT215, whose placed instructions run on the NV50 thread model (FakeNvIsaNv50Machine.hpp) and must give what the
// lowered IR gives, through the NV50 attribute and result layout; every compiled word is checked by the envydis-table decoder (no unused
// bit); the metadata words; and the failure paths (generation, stage, cube arrays, register pressure beyond R62, code size, out of memory at
// every allocation).
#include <math.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvIsaIrMachine.hpp"
#include "FakeNvIsaNv50Machine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaInterface.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaIr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Backend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaProgramHeader.hpp"

using namespace hardware::nv_isa;
using fakenvisa::f;
using fakenvisa::IrMachine;
using fakenvisa::Nv50Machine;
using fakenvisa::u;
namespace gpu = hardware::gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena{256ull << 20};

Generation gen_for(uint32_t chipset) {
  Generation g;
  if (!generation_for_chipset(chipset, &g)) printf("no generation for chipset %#x\n", chipset);
  return g;
}

// G80 (SM 1.0), G84 (SM 1.1), GT200 (SM 1.3), GT215 (SM 1.2, native PRERET), MCP79 (SM 1.2 class integrated).
constexpr uint32_t kChipsets[] = {0x50, 0x84, 0xa0, 0xa3};

// --- programs --------------------------------------------------------------------------------------------------------------------------------

const char* const kVertexArithmetic =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "DCL OUT[2], GENERIC[3]\n"
    "DCL CONST[0..3]\n"
    "DCL TEMP[0..1]\n"
    "IMM[0] FLT32 { 2.0, 0.5, -1.0, 4.1 }\n"
    "MUL TEMP[0], IN[0].xxxx, CONST[0]\n"
    "MAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\n"
    "MAD TEMP[0], IN[0].zzzz, -|CONST[2]|, TEMP[0]\n"
    "ADD OUT[0], TEMP[0], |CONST[3]|\n"
    "DP3 TEMP[1].x, IN[1], IN[1]\n"
    "RSQ TEMP[1].y, TEMP[1].xxxx\n"
    "MUL OUT[1].xyz, -|IN[1]|, TEMP[1].yyyy\n"
    "MOV OUT[1].w, -|IMM[0].z|\n"
    "LRP OUT[2].x, IMM[0].yyyy, IMM[0].xxxx, IMM[0].wwww\n"
    "MUL_SAT OUT[2].y, IN[0].xxxx, IMM[0].wwww\n"
    "MAD OUT[2].z, IN[0].xxxx, IMM[0].wwww, IMM[0].wwww\n"
    "MAX OUT[2].w, IN[0].yyyy, IMM[0].wwww\n"
    "END\n";

const char* const kScalarOps =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL OUT[0], GENERIC[0]\n"
    "DCL OUT[1], GENERIC[1]\n"
    "DCL OUT[2], GENERIC[2]\n"
    "DCL OUT[3], GENERIC[3]\n"
    "DCL CONST[0]\n"
    "DCL TEMP[0..2]\n"
    "IMM[0] FLT32 { 0.0, 1.5, -2.5, 8.0 }\n"
    "POW TEMP[0].x, IMM[0].wwww, IMM[0].yyyy\n"
    "EX2 TEMP[0].y, IMM[0].yyyy\n"
    "LG2 TEMP[0].z, IMM[0].wwww\n"
    "SQRT TEMP[0].w, IMM[0].wwww\n"
    "MOV OUT[0], TEMP[0]\n"
    "SIN TEMP[1].x, IN[0].xxxx\n"
    "COS TEMP[1].y, -CONST[0].xxxx\n"
    "FRC TEMP[1].z, IMM[0].zzzz\n"
    "SSG TEMP[1].w, IMM[0].zzzz\n"
    "MOV OUT[1], TEMP[1]\n"
    "SLT TEMP[2].x, IMM[0].zzzz, IMM[0].xxxx\n"
    "SGE TEMP[2].y, IMM[0].zzzz, CONST[0].yyyy\n"
    "CMP TEMP[2].z, IMM[0].zzzz, IMM[0].yyyy, IMM[0].wwww\n"
    "SNE TEMP[2].w, IMM[0].xxxx, IMM[0].xxxx\n"
    "MOV OUT[2], TEMP[2]\n"
    "FLR OUT[3].x, IMM[0].zzzz\n"
    "CEIL OUT[3].y, IMM[0].zzzz\n"
    "ROUND OUT[3].z, IMM[0].zzzz\n"
    "MIN OUT[3].w, CONST[0].zzzz, IMM[0].yyyy\n"
    "END\n";

const char* const kIntegers =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL OUT[0], GENERIC[0]\n"
    "DCL OUT[1], GENERIC[1]\n"
    "DCL OUT[2], GENERIC[2]\n"
    "DCL OUT[3], GENERIC[3]\n"
    "DCL OUT[4], GENERIC[4]\n"
    "DCL TEMP[0..1]\n"
    "IMM[0] INT32 { -7, 3, 255, 4 }\n"
    "IMM[1] INT32 { 1048576, -1048577, 37, 305419896 }\n"
    "F2I TEMP[0].x, IN[0].xxxx\n"
    "F2U TEMP[0].y, IN[0].xxxx\n"
    "UADD TEMP[0].z, TEMP[0].xxxx, IMM[0].yyyy\n"
    "INEG TEMP[0].w, IMM[0].xxxx\n"
    "MOV OUT[0], TEMP[0]\n"
    "UMUL OUT[1].x, IMM[0].xxxx, IMM[0].yyyy\n"
    "UMUL_HI OUT[1].y, IMM[0].xxxx, IMM[1].wwww\n"
    "UMAD OUT[1].z, IMM[0].yyyy, IMM[0].wwww, IMM[0].zzzz\n"
    "IMAX OUT[1].w, IMM[0].xxxx, IMM[0].yyyy\n"
    "AND OUT[2].x, IMM[0].xxxx, IMM[0].zzzz\n"
    "OR OUT[2].y, IMM[0].yyyy, IMM[0].wwww\n"
    "XOR OUT[2].z, IMM[0].zzzz, IMM[0].yyyy\n"
    "NOT OUT[2].w, IMM[0].zzzz\n"
    "SHL OUT[3].x, IMM[0].yyyy, IMM[0].wwww\n"
    "USHR OUT[3].y, IMM[0].xxxx, IMM[0].wwww\n"
    "ISHR OUT[3].z, IMM[0].xxxx, IMM[1].zzzz\n"
    "U2F OUT[3].w, TEMP[0].yyyy\n"
    "UADD TEMP[1].x, TEMP[0].xxxx, IMM[1].wwww\n"
    "IMAX TEMP[1].y, TEMP[0].xxxx, IMM[1].xxxx\n"
    "UMAD TEMP[1].z, TEMP[0].yyyy, IMM[1].yyyy, IMM[1].wwww\n"
    "SHL TEMP[1].w, TEMP[0].zzzz, TEMP[0].wwww\n"
    "MOV OUT[4], TEMP[1]\n"
    "END\n";

const char* const kPixelIfElse =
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
    "END\n";

// The same with the branch conditions false (IN[3] is zero in the seed): the ELSE side and its kill.
const char* const kPixelElse =
    "FRAG\n"
    "DCL IN[0], GENERIC[2], PERSPECTIVE\n"
    "DCL IN[1], GENERIC[9], LINEAR\n"
    "DCL OUT[0], COLOR\n"
    "DCL OUT[1], COLOR[1]\n"
    "DCL TEMP[0]\n"
    "IMM[0] FLT32 { 0.0, 1.0, 0.25, -0.75 }\n"
    "MOV TEMP[0], IN[1]\n"
    "SLT TEMP[0].w, IN[0].xxxx, IMM[0].xxxx\n"
    "IF TEMP[0].wwww\n"
    "  MOV TEMP[0].x, IMM[0].yyyy\n"
    "ELSE\n"
    "  MOV TEMP[0].x, IMM[0].zzzz\n"
    "ENDIF\n"
    "MOV OUT[0], TEMP[0]\n"
    "MOV OUT[1], IN[0]\n"
    "KILL_IF IMM[0].wwww\n"
    "END\n";

// The ELSE side without a kill: the outputs are compared.
const char* const kPixelElseKept =
    "FRAG\n"
    "DCL IN[0], GENERIC[2], PERSPECTIVE\n"
    "DCL IN[1], GENERIC[9], LINEAR\n"
    "DCL OUT[0], COLOR\n"
    "DCL OUT[1], COLOR[1]\n"
    "DCL TEMP[0]\n"
    "IMM[0] FLT32 { 0.0, 1.0, 0.25, -0.75 }\n"
    "MOV TEMP[0], IN[1]\n"
    "SLT TEMP[0].w, IN[0].xxxx, IMM[0].xxxx\n"
    "IF TEMP[0].wwww\n"
    "  MOV TEMP[0].x, IMM[0].yyyy\n"
    "ELSE\n"
    "  MOV TEMP[0].x, IMM[0].zzzz\n"
    "ENDIF\n"
    "MOV OUT[0], TEMP[0]\n"
    "MOV OUT[1], IN[0]\n"
    "KILL_IF IMM[0].zzzz\n"
    "END\n";

const char* const kPixelTextures =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "DCL SAMP[0..3]\n"
    "DCL SVIEW[0], 2D_ARRAY, FLOAT\n"
    "DCL SVIEW[1], 3D, FLOAT\n"
    "DCL SVIEW[2], CUBE, FLOAT\n"
    "DCL SVIEW[3], 1D_ARRAY, FLOAT\n"
    "DCL TEMP[0..3]\n"
    "TEX TEMP[0], IN[0], SAMP[0], 2D_ARRAY\n"
    "TXB TEMP[1], IN[0], SAMP[1], 3D\n"
    "TXL TEMP[2], -IN[0], SAMP[2], CUBE\n"
    "TEX TEMP[3], IN[0], SAMP[3], 1D_ARRAY\n"
    "MOV OUT[0].x, TEMP[0].wwww\n"
    "ADD OUT[0].y, TEMP[1].zzzz, TEMP[3].yyyy\n"
    "ADD OUT[0].z, TEMP[2].xxxx, TEMP[0].xxxx\n"
    "MUL OUT[0].w, TEMP[1].wwww, TEMP[3].xxxx\n"
    "END\n";

const char* const kPixelDepth =
    "FRAG\n"
    "DCL IN[0], GENERIC[0], LINEAR\n"
    "DCL OUT[0], COLOR\n"
    "DCL OUT[1], COLOR[2]\n"
    "DCL OUT[2], POSITION\n"
    "MOV OUT[0], IN[0]\n"
    "MOV OUT[1].xy, IN[0].yxxx\n"
    "MOV OUT[2].z, IN[0].wwww\n"
    "END\n";

const char* const kVertexTexture =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL OUT[0], POSITION\n"
    "DCL SAMP[5]\n"
    "DCL SVIEW[5], 2D, FLOAT\n"
    "DCL TEMP[0]\n"
    "TEX TEMP[0], IN[0], SAMP[5], 2D\n"
    "MOV OUT[0], TEMP[0]\n"
    "END\n";

const char* const kPassThrough =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL OUT[0], POSITION\n"
    "MOV OUT[0], IN[0]\n"
    "END\n";

const char* const kSparseInputs =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL IN[2]\n"
    "DCL IN[3], VERTEXID\n"
    "DCL IN[4], INSTANCEID\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[5]\n"
    "MOV OUT[0], IN[2]\n"
    "U2F OUT[1].x, IN[3].xxxx\n"
    "U2F OUT[1].y, IN[4].xxxx\n"
    "MOV OUT[1].zw, IN[0]\n"
    "END\n";

const char* const kAllPrograms[] = {kVertexArithmetic, kScalarOps, kIntegers, kPixelIfElse, kPixelElse, kPixelElseKept, kPixelTextures,
                                    kPixelDepth, kVertexTexture, kPassThrough, kSparseInputs};

// --- legalisation ------------------------------------------------------------------------------------------------------------------------------

bool parse(const char* text, gcn::TgsiShader& shader) {
  const char* message = nullptr;
  uint32_t line = 0;
  if (!gcn::parse_tgsi(g_arena, StringView(text), &shader, &message, &line)) {
    printf("parse error: %s (line %u)\n", message ? message : "?", line);
    return false;
  }
  return true;
}

bool lower(const char* text, IrProgram& out) {
  gcn::TgsiShader shader(g_arena);
  if (!parse(text, shader)) return false;
  IrError error;
  if (!lower_tgsi(shader, IrLowerOptions{}, out, &error)) {
    printf("lowering error: %s\n", error.message);
    return false;
  }
  return true;
}

bool is_imm(const IrOperand& o) { return o.kind == IrOperand::Kind::Imm; }
bool is_val(const IrOperand& o) { return o.kind == IrOperand::Kind::Value; }
bool plain(const IrOperand& o) { return is_val(o) && !o.neg && !o.abs; }

// The operand forms the emitter relies on (NvIsaNv50Backend.hpp, legalize_nv50).
bool legal(bool vertex, const IrProgram& p, const char** why) {
  for (const IrInst& x : p.code) {
    for (uint32_t k = 0; k < kIrSources; ++k) {
      const IrOperand& o = x.src[k];
      if (is_imm(o) && (o.neg || o.abs)) return *why = "an immediate with modifiers", false;
      // NV50 has no zero register; a two-input logic operation keeps it as its unread source 2.
      if (o.kind == IrOperand::Kind::Zero && !(x.op == IrOp::Lop3 && k == 2)) return *why = "the zero register", false;
    }
    switch (x.op) {
      case IrOp::Mov:
        if (!is_val(x.src[0]) && (x.src[0].neg || x.src[0].abs)) return *why = "a MOV of a constant with modifiers", false;
        break;
      case IrOp::FAdd: case IrOp::FMul:
        if (!is_val(x.src[0]) || x.src[0].abs || x.src[1].abs) return *why = "FADD / FMUL", false;
        break;
      case IrOp::FFma:
        if (!is_val(x.src[0]) || x.src[0].abs || x.src[1].abs || x.src[2].abs || is_imm(x.src[1]) || is_imm(x.src[2]) ||
            (!is_val(x.src[1]) && !is_val(x.src[2]))) {
          return *why = "FMAD", false;
        }
        break;
      case IrOp::FMin: case IrOp::FMax: case IrOp::FSetP:
        if (!is_val(x.src[0]) || is_imm(x.src[1])) return *why = "MIN / MAX / SET", false;
        break;
      case IrOp::ISetP: case IrOp::IMin: case IrOp::IMax:
        if (!plain(x.src[0]) || is_imm(x.src[1]) || (is_val(x.src[1]) && !plain(x.src[1]))) return *why = "integer MIN / MAX / SET", false;
        break;
      case IrOp::Sel:
        if (!plain(x.src[0]) || !plain(x.src[1])) return *why = "SEL", false;
        break;
      case IrOp::IMul: case IrOp::IMad:
        if ((x.sub & kNv50Mul16) == 0 || !plain(x.src[0]) || !plain(x.src[1]) || (x.op == IrOp::IMad && !plain(x.src[2])))
          return *why = "a multiply not split into 16 x 16 halves", false;
        break;
      case IrOp::IMulWide:
        return *why = "a wide multiply left", false;
      case IrOp::IAdd:
        if (!is_val(x.src[0]) || x.src[2].kind != IrOperand::Kind::None || (x.src[0].neg && x.src[1].neg) || x.src[0].abs || x.src[1].abs)
          return *why = "IADD", false;
        break;
      case IrOp::Lop3:
        if (!plain(x.src[0]) || (x.sub & 0x55) != ((x.sub >> 1) & 0x55) || (x.src[1].neg || x.src[1].abs)) return *why = "LOP", false;
        break;
      case IrOp::Shl: case IrOp::Shr:
        if (!plain(x.src[0]) || (is_imm(x.src[1]) && x.src[1].imm >= 32)) return *why = "shift", false;
        break;
      case IrOp::MuFu:
        if (!is_val(x.src[0]) || x.sub == static_cast<uint8_t>(IrMuFu::Sqrt)) return *why = "MUFU", false;
        break;
      case IrOp::FRnd: case IrOp::F2I:
        if (!is_val(x.src[0])) return *why = "a conversion of a non-register", false;
        break;
      case IrOp::I2F: case IrOp::IAbs:
        if (!plain(x.src[0])) return *why = "an integer conversion of a non-plain operand", false;
        break;
      case IrOp::StoreAttr:
        if (!plain(x.src[0])) return *why = "a store of a non-plain operand", false;
        break;
      case IrOp::Interp:
        if (x.sub == static_cast<uint8_t>(IrInterp::Perspective) && !plain(x.src[0])) return *why = "a perspective INTERP without w", false;
        break;
      case IrOp::Tex: {
        if (x.sub != kNv50TexInPlace) return *why = "a texture lookup not in place", false;
        const uint32_t n = x.tex_coords + (x.tex_lod != static_cast<uint8_t>(IrLod::Auto) ? 1u : 0u);
        if (n > 4 || (vertex && x.tex_lod == static_cast<uint8_t>(IrLod::Auto))) return *why = "texture operands", false;
        for (uint32_t k = 0; k < n; ++k)
          if (!is_val(x.src[k]) || x.src[k].value != x.dst || x.src[k].comp != k) return *why = "texture operands not the destination", false;
        break;
      }
      default:
        break;
    }
  }
  return true;
}

void seed(IrMachine& m) {
  for (uint32_t i = 0; i < 256; ++i) m.attributes[i] = u(0.25f + 0.125f * static_cast<float>(i % 13));
  m.attributes[0x80 / 4 + 3] = u(2.0f);
  m.attributes[0x80 / 4 + 2] = u(1.0f);
  m.attributes[0x80 / 4 + 1] = u(3.0f);
  m.attributes[0x7c / 4] = u(0.5f);
  m.attributes[attr::kVertexId / 4] = 1234567;
  m.attributes[attr::kInstanceId / 4] = 89;
  for (uint32_t i = 0; i < 64; ++i) m.constants[kTgsiConstantBuffer][i] = u(-1.5f + 0.5f * static_cast<float>(i % 7));
}

bool same(uint32_t a, uint32_t b) {
  if (a == b) return true;
  const float x = f(a), y = f(b);
  return fabsf(x - y) <= 4e-6f * (1.0f + fabsf(y));
}

bool same_results(const IrMachine& a, const IrMachine& b) {
  bool equal = a.killed == b.killed;
  for (uint32_t i = 0; i < 256; ++i) equal &= a.stored_mask[i] == b.stored_mask[i] && same(b.stored[i], a.stored[i]);
  for (uint32_t i = 0; i < 34; ++i) equal &= a.pixel_mask[i] == b.pixel_mask[i] && same(b.pixel[i], a.pixel[i]);
  return equal;
}

void check_legalisation(const char* text) {
  const bool vertex = text[0] == 'V';
  IrProgram lowered(g_arena), legalised(g_arena);
  if (!lower(text, lowered)) {
    CHECK(!"lowering");
    return;
  }
  CHECK(legalize_nv50(vertex, lowered, legalised));
  const char* why = "";
  const bool ok = legal(vertex, legalised, &why);
  if (!ok) printf("  %.30s: %s\n", text + 5, why);
  CHECK(ok);
  IrMachine before(lowered), after(legalised);
  seed(before);
  seed(after);
  after.ipa_pass = true;
  CHECK(before.run() && after.run());
  const bool equal = same_results(before, after);
  if (!equal) printf("  %.30s: the legalised program computes something else\n", text + 5);
  CHECK(equal);
  IrAllocation allocation(g_arena);
  IrRegisterLimits limits;
  limits.gprs = kNv50MaxGprs;
  limits.predicates = 4;
  limits.reserved_low = vertex ? 0 : 12;
  IrError error;
  CHECK(allocate_registers(legalised, limits, g_arena, allocation, &error));
  IrMachine regs(legalised, &allocation);
  seed(regs);
  regs.ipa_pass = true;
  CHECK(regs.run());
  CHECK(same_results(before, regs));
}

// The 16 x 16 multiplies against the 32- and 64-bit products for operands that stress the carries between the partial products.
void test_multiplies() {
  static const uint32_t kValues[] = {0, 1, 2, 0xffff, 0x10000, 0x12345678, 0x80000000u, 0xffffffffu, 0xfffefffdu, 0x7fffffff, 0xdeadbeef};
  for (const uint32_t a : kValues) {
    for (const uint32_t b : kValues) {
      IrProgram p(g_arena), legal_p(g_arena);
      IrBuilder bld(p);
      uint32_t va = 0, vb = 0, wide = 0, lo = 0, mad = 0;
      bool ok = bld.op(IrOp::Mov, IrOperand::immediate(a), IrOperand::none(), IrOperand::none(), &va) &&
                bld.op(IrOp::Mov, IrOperand::immediate(b), IrOperand::none(), IrOperand::none(), &vb) &&
                bld.new_value(IrFile::Gpr, 2, &wide);
      IrInst w;
      w.op = IrOp::IMulWide;
      w.dst = wide;
      w.src[0] = IrOperand::of(va);
      w.src[1] = IrOperand::of(vb);
      ok = ok && bld.emit(w) && bld.op(IrOp::IMul, IrOperand::of(va), IrOperand::of(vb), IrOperand::none(), &lo) &&
           bld.op(IrOp::IMad, IrOperand::of(vb), IrOperand::of(va), IrOperand::immediate(0x9abcdef0u), &mad);
      CHECK(ok);
      const uint32_t outs[4][2] = {{wide, 0}, {wide, 1}, {lo, 0}, {mad, 0}};
      for (uint32_t k = 0; k < 4; ++k) {
        IrInst st;
        st.op = IrOp::StoreAttr;
        st.addr = static_cast<uint16_t>(0x80 + 4 * k);
        st.src[0] = IrOperand::of(outs[k][0], static_cast<uint8_t>(outs[k][1]));
        CHECK(bld.emit(st));
      }
      CHECK(legalize_nv50(true, p, legal_p));
      const char* why = "";
      const bool is_legal = legal(true, legal_p, &why);
      if (!is_legal) printf("  multiply: %s\n", why);
      CHECK(is_legal);
      IrMachine m(legal_p);
      CHECK(m.run());
      const uint64_t product = static_cast<uint64_t>(a) * b;
      CHECK(m.stored[0x80 / 4] == static_cast<uint32_t>(product) && m.stored[0x84 / 4] == static_cast<uint32_t>(product >> 32));
      CHECK(m.stored[0x88 / 4] == a * b && m.stored[0x8c / 4] == b * a + 0x9abcdef0u);
    }
  }
}

// Every three-input LOP3 table on three values, split into two-input tables that have an AND / OR / XOR form.
void test_logic_tables() {
  const uint32_t a = 0xf0f0a5c3u, b = 0xcc33aa55u, c = 0x96e1d24bu;
  for (uint32_t lut = 0; lut < 256; ++lut) {
    IrProgram p(g_arena), legal_p(g_arena);
    IrBuilder bld(p);
    uint32_t va = 0, vb = 0, vc = 0, r = 0, r2 = 0;
    bool ok = bld.op(IrOp::Mov, IrOperand::immediate(a), IrOperand::none(), IrOperand::none(), &va) &&
              bld.op(IrOp::Mov, IrOperand::immediate(b), IrOperand::none(), IrOperand::none(), &vb) &&
              bld.op(IrOp::Mov, IrOperand::immediate(c), IrOperand::none(), IrOperand::none(), &vc) &&
              bld.op(IrOp::Lop3, IrOperand::of(va), IrOperand::of(vb), IrOperand::of(vc), &r, static_cast<uint8_t>(lut)) &&
              bld.op(IrOp::Lop3, IrOperand::of(va), IrOperand::immediate(b), IrOperand::zero(), &r2, static_cast<uint8_t>(lut));
    CHECK(ok);
    IrInst st;
    st.op = IrOp::StoreAttr;
    st.addr = 0x80;
    st.src[0] = IrOperand::of(r);
    CHECK(bld.emit(st));
    st.addr = 0x84;
    st.src[0] = IrOperand::of(r2);
    CHECK(bld.emit(st));
    CHECK(legalize_nv50(true, p, legal_p));
    IrMachine before(p), after(legal_p);
    CHECK(before.run() && after.run());
    CHECK(after.stored[0x80 / 4] == before.stored[0x80 / 4] && after.stored[0x84 / 4] == before.stored[0x84 / 4]);
  }
}

void test_legalisation() {
  for (const char* text : kAllPrograms) check_legalisation(text);
}

// --- whole compiles -----------------------------------------------------------------------------------------------------------------------------

struct Compile {
  gpu::ShaderBinary binary{g_arena};
  List<Nv50Listed> listing{g_arena};
  gpu::ShaderError error = gpu::ShaderError::None;
};

void compile(Compile& c, const Generation& g, const char* text, gpu::ShaderOptions options = gpu::ShaderOptions{}) {
  gpu::ShaderSource source;
  source.stage = text[0] == 'V' ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  source.text = StringView(text);
  c.error = nv50_compile(g_arena, g, source, options, c.binary, &c.listing);
  if (c.error != gpu::ShaderError::None) printf("  chipset %#x: %s (%s, line %u)\n", g.chipset, gpu::shader_error_name(c.error), c.binary.message, c.binary.line);
}

std::vector<uint32_t> words_of(const gpu::ShaderBinary& b) {
  std::vector<uint32_t> w;
  const ConstByteView v = b.code.view();
  for (uint64_t i = 0; i + 4 <= v.size(); i += 4) w.push_back(uint32_t{v[i]} | uint32_t{v[i + 1]} << 8 | uint32_t{v[i + 2]} << 16 | uint32_t{v[i + 3]} << 24);
  return w;
}

uint32_t textures_in_array_form(const char* text) {
  gcn::TgsiShader shader(g_arena);
  uint32_t mask = 0;
  if (!parse(text, shader)) return 0;
  IrProgram p(g_arena);
  IrError error;
  if (!lower_tgsi(shader, IrLowerOptions{}, p, &error)) return 0;
  for (const IrInst& x : p.code) {
    const IrTexTarget t = static_cast<IrTexTarget>(x.tex_target);
    if (x.op == IrOp::Tex && (t == IrTexTarget::Array1D || t == IrTexTarget::Array2D)) mask |= 1u << x.sampler;
  }
  return mask;
}

// Runs the compiled program on the NV50 model and the lowered IR on the IR model, with the same inputs placed by the NV50 layout.
void check_run(const Generation& g, const char* text) {
  const bool vertex = text[0] == 'V';
  Compile c;
  compile(c, g, text);
  CHECK(c.error == gpu::ShaderError::None);
  if (c.error != gpu::ShaderError::None) return;
  // The code is the listing's words, and every word validates.
  const std::vector<uint32_t> w = words_of(c.binary);
  uint32_t bad = 0;
  bool unused = false;
  CHECK(nv50_validate(ArrayView<const uint32_t>(w.data(), w.size()), g, vertex ? Nv50ProgramType::Vertex : Nv50ProgramType::Fragment, &bad,
                      &unused) == Nv50DecodeStatus::Ok && !unused);
  CHECK(c.listing.count() > 0 && c.listing[c.listing.count() - 1].exit_bit);
  IrProgram lowered(g_arena);
  CHECK(lower(text, lowered));
  Nv50Interface io;
  CHECK(nv50_interface(lowered, &io));
  IrMachine reference(lowered);
  seed(reference);
  CHECK(reference.run());
  std::vector<Nv50Listed> code;
  for (const Nv50Listed& l : c.listing) code.push_back(l);
  Nv50Machine m(code);
  for (uint32_t word = 0; word < 256; ++word) {
    uint32_t address = 0;
    if (nv50_input_address(lowered, io, word * 4, &address)) m.inputs[(address / 4) & 127] = reference.attributes[word];
  }
  for (uint32_t i = 0; i < 64; ++i) m.constants[kTgsiConstantBuffer][i] = reference.constants[kTgsiConstantBuffer][i];
  if (!vertex) CHECK(nv50_input_address(lowered, io, attr::kPosition + 12, &m.position_w));
  m.array_textures = textures_in_array_form(text);
  const bool ran = m.run();
  if (!ran) printf("  chipset %#x %.30s: the model stopped: %s\n", g.chipset, text + 5, m.error ? m.error : "?");
  CHECK(ran);
  CHECK(m.killed == reference.killed);
  bool equal = true;
  const gpu::ShaderMetadata& md = c.binary.metadata;
  if (vertex) {
    uint32_t written = 0, model_written = 0;
    for (uint32_t word = 0; word < 256; ++word) {
      if (!reference.stored_mask[word]) continue;
      ++written;
      uint32_t address = 0;
      if (!nv50_output_address(lowered, io, word * 4, &address)) {
        equal = false;
        continue;
      }
      equal &= m.output_mask[address / 4] && same(m.outputs[address / 4], reference.stored[word]);
    }
    for (const bool b : m.output_mask) model_written += b;
    equal &= written == model_written;
  } else if (!reference.killed) {
    const uint32_t results = md.target[target::kPixelOutputRegisters];
    for (uint32_t slot = 0; slot < 34; ++slot) {
      if (!reference.pixel_mask[slot]) continue;
      const uint32_t reg = slot == kPixelOutputDepth / 4 ? results - 1 : slot;
      equal &= reg < results && same(m.regs[reg], reference.pixel[slot]);
    }
  }
  if (!equal) printf("  chipset %#x %.30s: the NV50 program computes something else\n", g.chipset, text + 5);
  CHECK(equal);
}

void test_runs() {
  for (const uint32_t chipset : kChipsets) {
    const Generation g = gen_for(chipset);
    for (const char* text : kAllPrograms) check_run(g, text);
  }
}

void test_metadata() {
  const Generation g = gen_for(0x84);
  {
    Compile c;
    compile(c, g, kSparseInputs);
    CHECK(c.error == gpu::ShaderError::None);
    const gpu::ShaderMetadata& m = c.binary.metadata;
    // IN[1] is never read: inputs 0 and 2 are enabled and packed, then VERTEXID and INSTANCEID.
    CHECK(m.target[target::kNv50AttrEnable0] == 0xf0f && m.target[target::kNv50AttrEnable1] == 0);
    CHECK(m.target[target::kNv50SystemValues] == 3);
    CHECK(m.attributes_used == 0x5);
    CHECK(m.inputs[0].location == 0 && m.inputs[2].location == 16 && m.inputs[1].location == gpu::ShaderLink::kNoLocation);
    CHECK(m.inputs[3].location == 32 && m.inputs[4].location == 36);
    CHECK(m.outputs[0].location == 0 && m.outputs[1].location == 16 && m.target[target::kNv50Results] == 8);
    CHECK(m.target[target::kNv50CodeTargets] == 0 && m.code_alignment == 8 && m.code_bytes == c.binary.code.size());
    CHECK(m.target[target::kInstructions] == c.listing.count());
  }
  {
    Compile c;
    compile(c, g, kPixelDepth);
    CHECK(c.error == gpu::ShaderError::None);
    const gpu::ShaderMetadata& m = c.binary.metadata;
    // Colour targets 0 and 2: R0-R11 (target 1 unwritten but reserved), the depth in R12.
    CHECK(m.target[target::kPixelOutputRegisters] == 13 && m.target[target::kNv50Results] == 13);
    CHECK(m.target[target::kNv50Flags] == (kNv50FlagMultipleResults | kNv50FlagDepth));
    CHECK(m.color_outputs == 0x5 && m.writes_depth);
    CHECK(m.target[target::kNv50PositionMask] == 0x8);
    CHECK(m.target[target::kNv50Interpolants] == (4u | 4u << 16));
  }
  {
    Compile c;
    compile(c, g, kPixelIfElse);
    CHECK(c.error == gpu::ShaderError::None);
    const gpu::ShaderMetadata& m = c.binary.metadata;
    // Position y and w; GENERIC[2] non-flat then COLOR[0] flat.
    CHECK(m.target[target::kNv50PositionMask] == 0xa);
    CHECK(m.target[target::kNv50Interpolants] == (8u | 4u << 16));
    CHECK(m.inputs[0].location == 8 && m.inputs[1].location == 24);
    CHECK((m.target[target::kNv50Flags] & kNv50FlagKill) != 0 && ((m.target[target::kNv50Flags] >> 8) & 0xff) == 2);
    CHECK(m.target[target::kNv50CodeTargets] == 5);   // two IFs: a JOINAT and a BRA each; the ELSE: a BRA
    // Colour target 0 in R0-R3, the depth (OUT[1].z) in R4.
    CHECK(m.discards && m.color_outputs == 1 && m.writes_depth && m.target[target::kNv50Results] == 5);
    // Relocating the code moves every target by the base.
    std::vector<uint32_t> w = words_of(c.binary);
    CHECK(nv50_relocate(ArrayView<uint32_t>(w.data(), w.size()), 0x200));
    uint32_t bad = 0;
    bool unused = false;
    CHECK(nv50_validate(ArrayView<const uint32_t>(w.data(), w.size()), g, Nv50ProgramType::Fragment, &bad, &unused) == Nv50DecodeStatus::Ok);
  }
  {
    // Open-ended code (standalone = false) has no exit bit.
    Compile c;
    gpu::ShaderOptions o;
    o.standalone = false;
    compile(c, g, kPassThrough, o);
    CHECK(c.error == gpu::ShaderError::None);
    bool exit = false;
    for (const Nv50Listed& l : c.listing) exit |= l.exit_bit || l.appended_exit;
    CHECK(!exit);
  }
}

void test_errors() {
  const Generation g80 = gen_for(0x50);
  {
    const Generation fermi = gen_for(0xc0);
    const NvIsaNv50Backend backend(g_arena, fermi);
    CHECK(!backend.supports(gpu::ShaderBackendStage::Vertex));
    Compile c;
    compile(c, fermi, kPassThrough);
    CHECK(c.error == gpu::ShaderError::BadArgument);
  }
  {
    const NvIsaNv50Backend backend(g_arena, g80);
    CHECK(backend.supports(gpu::ShaderBackendStage::Vertex) && backend.supports(gpu::ShaderBackendStage::Fragment));
    CHECK(!backend.supports(gpu::ShaderBackendStage::Compute));
    CHECK(StringView(backend.name()) == StringView("NVIDIA SM 1.0 (G80)"));
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Compute;
    source.text = StringView(kPassThrough);
    gpu::ShaderBinary binary(g_arena);
    CHECK(backend.compile(source, gpu::ShaderOptions{}, binary) == gpu::ShaderError::BadArgument);
    source.stage = gpu::ShaderBackendStage::Vertex;
    source.text = StringView("VERT\nDCL IN[0]\nBOGUS OUT[0], IN[0]\nEND\n");
    CHECK(backend.compile(source, gpu::ShaderOptions{}, binary) == gpu::ShaderError::Parse && binary.line == 3);
    source.text = StringView(kPassThrough);
    CHECK(backend.compile(source, gpu::ShaderOptions{}, binary) == gpu::ShaderError::None && binary.code.size() > 0);
  }
  {
    Compile c;
    compile(c, g80,
            "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\nDCL SAMP[0]\nDCL SVIEW[0], CUBE_ARRAY, FLOAT\n"
            "TEX OUT[0], IN[0], SAMP[0], CUBE_ARRAY\nEND\n");
    CHECK(c.error == gpu::ShaderError::Unsupported);
  }
  {
    Compile c;
    gpu::ShaderOptions o;
    o.max_code_bytes = 8;
    compile(c, g80, kVertexArithmetic, o);
    CHECK(c.error == gpu::ShaderError::TooLarge);
  }
  // 96 values live at once: beyond R0-R62.
  {
    std::string text = "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nDCL TEMP[0..23]\nIMM[0] FLT32 { 1.0, 2.0, 3.0, 4.0 }\n";
    for (int i = 0; i < 24; ++i) text += "ADD TEMP[" + std::to_string(i) + "], IN[0], IMM[0]\n";
    for (int i = 1; i < 24; ++i) text += "ADD TEMP[0], TEMP[0], TEMP[" + std::to_string(i) + "]\n";
    text += "MOV OUT[0], TEMP[0]\nEND\n";
    Compile c;
    compile(c, g80, text.c_str());
    CHECK(c.error == gpu::ShaderError::TooLarge);
    // 14 at once fit.
    std::string small = "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nDCL TEMP[0..3]\nIMM[0] FLT32 { 1.0, 2.0, 3.0, 4.0 }\n";
    for (int i = 0; i < 4; ++i) small += "ADD TEMP[" + std::to_string(i) + "], IN[0], IMM[0]\n";
    for (int i = 1; i < 4; ++i) small += "ADD TEMP[0], TEMP[0], TEMP[" + std::to_string(i) + "]\n";
    small += "MOV OUT[0], TEMP[0]\nEND\n";
    Compile d;
    compile(d, g80, small.c_str());
    CHECK(d.error == gpu::ShaderError::None);
  }
  // Out of memory at every allocation: OutOfMemory each time, never a crash or a wrong success.
  struct Failing final : allocators::IAllocator {
    uint64_t left = 0;
    void* allocate(uint64_t size) override { return left-- > 0 ? g_arena.allocate(size) : nullptr; }
    void* allocate_aligned(uint64_t size, uint64_t alignment) override { return left-- > 0 ? g_arena.allocate_aligned(size, alignment) : nullptr; }
    void deallocate(void* p) override { g_arena.deallocate(p); }
  };
  gcn::TgsiShader parsed(g_arena);
  CHECK(parse(kPixelIfElse, parsed));
  for (const uint32_t chipset : {0x50u, 0xa3u}) {
    const Generation g = gen_for(chipset);
    bool succeeded = false;
    uint32_t budget = 0;
    for (; budget < 5000 && !succeeded; ++budget) {
      Failing failing;
      failing.left = budget;
      const NvIsaNv50Backend backend(failing, g);
      gpu::ShaderBinary binary(failing);
      gpu::ShaderSource source;
      source.stage = gpu::ShaderBackendStage::Fragment;
      source.parsed = &parsed;
      const gpu::ShaderError e = backend.compile(source, gpu::ShaderOptions{}, binary);
      succeeded = e == gpu::ShaderError::None;
      CHECK(succeeded || e == gpu::ShaderError::OutOfMemory);
      if (!succeeded && e != gpu::ShaderError::OutOfMemory) {
        printf("  budget %u: %s (%s)\n", budget, gpu::shader_error_name(e), binary.message);
        break;
      }
    }
    CHECK(succeeded && budget > 10);
  }
}

}  // namespace

int main() {
  test_multiplies();
  test_logic_tables();
  test_legalisation();
  test_runs();
  test_metadata();
  test_errors();
  if (g_failed == 0) {
    printf("NvIsaNv50BackendTest: all passed\n");
    return 0;
  }
  printf("NvIsaNv50BackendTest: %d failed\n", g_failed);
  return 1;
}
