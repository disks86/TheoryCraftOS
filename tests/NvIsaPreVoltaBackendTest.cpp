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

// Host test of the SM 2.x - 6.x shader backend (NvIsaPreVoltaBackend): the LOP3-to-LOP mapping for all 256 tables; the legalised IR run on
// the IR model (FakeNvIsaIrMachine.hpp) against the IR before legalisation for Fermi, Kepler A, Kepler B, Maxwell (no MUFU.SQRT) and Pascal,
// with the operand-form invariants of the 64-bit encodings checked on every instruction (and random LOP3 tables of three values); then whole
// compiles: the program header, the framing (Kepler scheduling words with their fixed bits, Maxwell control words with every branch target
// at the first instruction of a bundle, nothing on Fermi), SSY / BRA / SYNC targets of IF / ELSE, RRO before MUFU.SIN, TEXDEPBAR on Kepler,
// the metadata words, and the failure paths (generation, stage, register pressure on the 63-register files, code size, out of memory at every
// allocation).
#include <math.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvIsaDecodeCheck.hpp"
#include "FakeNvIsaIrMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaFraming.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaIr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPreVoltaBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaProgramHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaShaderInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Encoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50Encoder.hpp"

using namespace hardware::nv_isa;
using fakenvisa::f;
using fakenvisa::IrMachine;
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

// Fermi GF100, Kepler A GK104, Kepler B GK110, Maxwell GM107 (SM 5.0), GM204 (SM 5.2), Pascal GP104, GP10B.
constexpr uint32_t kChipsets[] = {0x0c0, 0x0c1, 0x0e4, 0x0f0, 0x108, 0x117, 0x124, 0x134, 0x13b};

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
    "UMUL_HI OUT[1].y, IMM[0].xxxx, IMM[0].wwww\n"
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

const char* const kSine =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL OUT[0], GENERIC[0]\n"
    "SIN OUT[0].x, IN[0].xxxx\n"
    "MOV OUT[0].yzw, IN[0]\n"
    "END\n";

const char* const kAllPrograms[] = {kVertexArithmetic, kScalarOps, kIntegers, kPixelIfElse, kPixelTextures, kVertexTexture, kPassThrough, kSine};

// --- LOP mapping ---------------------------------------------------------------------------------------------------------------------------------

uint32_t lop_eval(const PreVoltaLop& l, uint32_t a, uint32_t b) {
  const uint32_t in[3] = {a, b, 0};
  const uint32_t x = in[l.src0] ^ (l.invert0 ? 0xffffffffu : 0u), y = in[l.src1] ^ (l.invert1 ? 0xffffffffu : 0u);
  switch (static_cast<Sm50LogicOp>(l.op)) {
    case Sm50LogicOp::And: return x & y;
    case Sm50LogicOp::Or: return x | y;
    case Sm50LogicOp::Xor: return x ^ y;
    case Sm50LogicOp::PassB: return y;
  }
  return 0;
}

uint32_t lut_eval(uint8_t lut, uint32_t a, uint32_t b, uint32_t c) {
  uint32_t r = 0;
  for (uint32_t bit = 0; bit < 32; ++bit) {
    const uint32_t idx = ((a >> bit) & 1) << 2 | ((b >> bit) & 1) << 1 | ((c >> bit) & 1);
    r |= ((lut >> idx) & 1u) << bit;
  }
  return r;
}

void test_lop_mapping() {
  uint32_t mapped = 0;
  for (uint32_t lut = 0; lut < 256; ++lut) {
    PreVoltaLop l;
    const bool ignores_c = (lut & 0x55) == ((lut >> 1) & 0x55);
    const bool ok = pre_volta_lop(static_cast<uint8_t>(lut), &l);
    CHECK(ok == ignores_c);
    if (!ok) continue;
    ++mapped;
    CHECK(l.src0 != 1 && !(l.src0 == 2 && l.invert0));   // b may be an immediate: never source 0; RZ is not inverted there
    const uint32_t a = 0xf0f0a5c3u, b = 0xcc33aa55u;
    CHECK(lop_eval(l, a, b) == lut_eval(static_cast<uint8_t>(lut), a, b, 0) && lop_eval(l, a, b) == lut_eval(static_cast<uint8_t>(lut), a, b, ~0u));
    // PassB only where no other operation does it: never with b itself as the passed operand (LOP32I has no PassB).
    if (l.op == static_cast<uint8_t>(Sm50LogicOp::PassB)) CHECK(l.src1 != 1);
  }
  CHECK(mapped == 16);
}

// --- legalisation ------------------------------------------------------------------------------------------------------------------------------

bool lower(const char* text, IrProgram& out) {
  gcn::TgsiShader shader(g_arena);
  const char* message = nullptr;
  uint32_t line = 0;
  if (!gcn::parse_tgsi(g_arena, StringView(text), &shader, &message, &line)) {
    printf("parse error: %s (line %u)\n", message ? message : "?", line);
    return false;
  }
  IrError error;
  if (!lower_tgsi(shader, IrLowerOptions{}, out, &error)) {
    printf("lowering error: %s\n", error.message);
    return false;
  }
  return true;
}

bool reg_operand(const IrOperand& o) { return o.kind == IrOperand::Kind::Value || o.kind == IrOperand::Kind::Zero; }
bool imm(const IrOperand& o) { return o.kind == IrOperand::Kind::Imm; }
bool float20(const IrOperand& o) { return !imm(o) || (o.imm & 0xfff) == 0; }
bool int20(const IrOperand& o) { return !imm(o) || sm50_int_imm_fits(o.imm); }

// The operand forms the emitter relies on (NvIsaPreVoltaBackend.hpp).
bool legal(const Generation& g, const IrProgram& p, const char** why) {
  for (const IrInst& x : p.code) {
    for (const IrOperand& o : x.src)
      if (imm(o) && (o.neg || o.abs)) return *why = "an immediate with modifiers", false;
    switch (x.op) {
      case IrOp::Mov:
        if (x.src[0].neg || x.src[0].abs) return *why = "a MOV with modifiers", false;
        break;
      case IrOp::FAdd:
        if (!reg_operand(x.src[0]) || (x.saturate && !float20(x.src[1]))) return *why = "FADD", false;
        break;
      case IrOp::FMul:
        if (!reg_operand(x.src[0]) || x.src[0].abs || x.src[1].abs || (x.saturate && !float20(x.src[1]))) return *why = "FMUL", false;
        if (imm(x.src[1]) && x.src[0].neg) return *why = "FMUL product sign with an immediate", false;
        break;
      case IrOp::FFma:
        if (!reg_operand(x.src[0]) || x.src[0].abs || x.src[1].abs || x.src[2].abs || !float20(x.src[1]) || imm(x.src[2]) ||
            (!reg_operand(x.src[1]) && !reg_operand(x.src[2]))) {
          return *why = "FFMA", false;
        }
        break;
      case IrOp::FMin: case IrOp::FMax: case IrOp::FSetP:
        if (!reg_operand(x.src[0]) || !float20(x.src[1])) return *why = "FMNMX / FSETP", false;
        break;
      case IrOp::ISetP: case IrOp::IMin: case IrOp::IMax: case IrOp::IMulWide: case IrOp::Sel:
        if (!reg_operand(x.src[0]) || !int20(x.src[1])) return *why = "ISETP / IMNMX / IMUL.HI / SEL", false;
        if (x.op == IrOp::Sel && (x.src[0].neg || x.src[0].abs || x.src[1].neg || x.src[1].abs)) return *why = "SEL with modifiers", false;
        break;
      case IrOp::IMul:
        if (!reg_operand(x.src[0])) return *why = "IMUL", false;
        break;
      case IrOp::IMad:
        if (!reg_operand(x.src[0]) || !int20(x.src[1]) || imm(x.src[2]) || (!reg_operand(x.src[1]) && !reg_operand(x.src[2]))) return *why = "IMAD", false;
        break;
      case IrOp::IAdd:
        if (!reg_operand(x.src[0]) || x.src[2].kind != IrOperand::Kind::None || (x.src[0].neg && x.src[1].neg)) return *why = "IADD", false;
        break;
      case IrOp::Lop3:
        if (!reg_operand(x.src[0]) || x.src[0].neg || x.src[2].kind != IrOperand::Kind::Zero || (x.sub & 0x55) != ((x.sub >> 1) & 0x55))
          return *why = "LOP", false;
        break;
      case IrOp::Shl: case IrOp::Shr:
        if (!reg_operand(x.src[0]) || (imm(x.src[1]) && x.src[1].imm >= 32) || x.src[1].kind == IrOperand::Kind::Const) return *why = "shift", false;
        break;
      case IrOp::MuFu:
        if (!reg_operand(x.src[0])) return *why = "MUFU source", false;
        if (x.sub == static_cast<uint8_t>(IrMuFu::Sqrt) && g.sm < 52) return *why = "MUFU.SQRT before SM 5.2", false;
        break;
      case IrOp::FRnd: case IrOp::F2I: case IrOp::I2F: case IrOp::IAbs:
        if (!reg_operand(x.src[0])) return *why = "a conversion of a non-register", false;
        break;
      case IrOp::Interp:
        if (x.sub == static_cast<uint8_t>(IrInterp::Perspective) && !x.src[0].is_value()) return *why = "a perspective IPA without w", false;
        break;
      case IrOp::Tex: {
        const uint8_t want = g.encoder == Encoder::Sm50 ? kPreVoltaTexMaxwell : g.family == Family::Fermi ? kPreVoltaTexFermi : kPreVoltaTexKepler;
        if (x.sub != want || !x.src[0].is_value() || x.src[2].kind != IrOperand::Kind::None) return *why = "a texture lookup not packed", false;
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
  for (uint32_t i = 0; i < 64; ++i) m.constants[kTgsiConstantBuffer][i] = u(-1.5f + 0.5f * static_cast<float>(i % 7));
  for (uint32_t i = 0; i < 16; ++i) m.constants[kTgsiTextureHandleBuffer][i] = i;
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

void check_legalisation(const Generation& g, const char* text) {
  const bool vertex = text[0] == 'V';
  IrProgram lowered(g_arena), legalised(g_arena);
  if (!lower(text, lowered)) {
    CHECK(!"lowering");
    return;
  }
  CHECK(legalize_pre_volta(g, vertex, lowered, legalised));
  const char* why = "";
  const bool ok = legal(g, legalised, &why);
  if (!ok) printf("  chipset %#x %.30s: %s\n", g.chipset, text + 5, why);
  CHECK(ok);
  IrMachine before(lowered), after(legalised);
  seed(before);
  seed(after);
  after.ipa_pass = true;
  CHECK(before.run() && after.run());
  const bool equal = same_results(before, after);
  if (!equal) printf("  chipset %#x %.30s: the legalised program computes something else\n", g.chipset, text + 5);
  CHECK(equal);
  IrAllocation allocation(g_arena);
  IrRegisterLimits limits;
  limits.gprs = register_files(g).gprs;
  limits.predicates = 7;
  limits.reserved_low = vertex ? 0 : 8;
  IrError error;
  CHECK(allocate_registers(legalised, limits, g_arena, allocation, &error));
  IrMachine regs(legalised, &allocation);
  seed(regs);
  regs.ipa_pass = true;
  CHECK(regs.run());
  CHECK(same_results(before, regs));
}

void test_legalisation() {
  for (const uint32_t chipset : kChipsets) {
    const Generation g = gen_for(chipset);
    for (const char* text : kAllPrograms) check_legalisation(g, text);
  }
  // MUFU.SQRT from SM 5.2 only; RSQ + RCP before.
  for (const uint32_t chipset : {0x117u, 0x124u}) {
    const Generation g = gen_for(chipset);
    IrProgram lowered(g_arena), legalised(g_arena);
    CHECK(lower(kScalarOps, lowered) && legalize_pre_volta(g, true, lowered, legalised));
    uint32_t sqrts = 0;
    for (const IrInst& x : legalised.code) sqrts += x.op == IrOp::MuFu && x.sub == static_cast<uint8_t>(IrMuFu::Sqrt);
    CHECK(sqrts == (g.sm >= 52 ? 1u : 0u));
  }
  // Textures: the handle comes from c[2][4 sampler] on Kepler and later; Fermi binds by slot and loads no handle.
  for (const uint32_t chipset : {0x0c0u, 0x0e4u, 0x0f0u, 0x124u}) {
    const Generation g = gen_for(chipset);
    IrProgram lowered(g_arena), legalised(g_arena);
    CHECK(lower(kVertexTexture, lowered) && legalize_pre_volta(g, true, lowered, legalised));
    uint32_t handles = 0;
    for (const IrInst& x : legalised.code) {
      if (x.op == IrOp::Tex) CHECK((x.tex_lod & kSm70TexLodZero) != 0 && x.sampler == 5);
      if (x.op == IrOp::Mov && x.sub == kSm70MovTextureHandle) {
        CHECK(x.src[0].kind == IrOperand::Kind::Const && x.src[0].cb == kTgsiTextureHandleBuffer && x.src[0].offset == 5 * 4);
        ++handles;
      }
    }
    CHECK(handles == (g.family == Family::Fermi ? 0u : 1u));
  }
}

// Random LOP3 tables over three values (the IR's own lowering only makes two-input tables): built directly, legalised, run.
void test_lop3_tables() {
  const Generation g = gen_for(0x124);
  uint32_t state = 0x2545f491u;
  auto next = [&]() {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
  };
  for (uint32_t round = 0; round < 64; ++round) {
    IrProgram p(g_arena);
    IrBuilder b(p);
    uint32_t a = 0, c = 0, d = 0, r = 0;
    const uint8_t lut = static_cast<uint8_t>(next());
    CHECK(b.mov(IrOperand::immediate(next()), &a) && b.mov(IrOperand::immediate(next()), &c) && b.mov(IrOperand::immediate(next()), &d));
    // Operand kinds vary: values, an immediate in either of the first two places, a constant.
    IrOperand s0 = IrOperand::of(a), s1 = IrOperand::of(c), s2 = IrOperand::of(d);
    if (round % 4 == 1) s0 = IrOperand::immediate(next());
    if (round % 4 == 2) s1 = IrOperand::constant(kTgsiConstantBuffer, 8);
    if (round % 4 == 3) s2 = IrOperand::immediate(next());
    CHECK(b.op(IrOp::Lop3, s0, s1, s2, &r, lut));
    IrInst st;
    st.op = IrOp::StoreAttr;
    st.addr = 0x80;
    st.src[0] = IrOperand::of(r);
    CHECK(b.emit(st));
    IrProgram legalised(g_arena);
    CHECK(legalize_pre_volta(g, true, p, legalised));
    const char* why = "";
    CHECK(legal(g, legalised, &why));
    IrMachine before(p), after(legalised);
    seed(before);
    seed(after);
    CHECK(before.run() && after.run());
    CHECK(before.stored[0x80 / 4] == after.stored[0x80 / 4]);
  }
}

// --- compiled code ---------------------------------------------------------------------------------------------------------------------------

struct Compile {
  gpu::ShaderBinary binary{g_arena};
  gpu::ShaderError error = gpu::ShaderError::None;
};

void compile(Compile& c, const Generation& g, const char* text, gpu::ShaderOptions options = {}) {
  const NvIsaPreVoltaBackend backend(g_arena, g);
  gpu::ShaderSource source;
  source.stage = text[0] == 'F' ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  source.text = StringView(text);
  c.error = backend.compile(source, options, c.binary);
  // Every compiled program must validate with the table-built decoder (NvIsaDecoder: SM 2.x to SM 6.x and SM 7.0+), which works from the document's
  // tables and not from the unit's encoders.
  if (c.error == gpu::ShaderError::None) {
    ShaderInfo info;
    if (!unpack_shader_info(ArrayView<const uint32_t>(c.binary.metadata.target, gpu::ShaderMetadata::kTargetWords), &info) ||
        !nvisa_test::program_validates(g, c.binary.code.view(), info.header_bytes, __LINE__)) {
      ++g_failed;
    }
  }
  if (c.error != gpu::ShaderError::None && c.error != gpu::ShaderError::OutOfMemory)
    printf("  chipset %#x compile: %s (%s, line %u)\n", g.chipset, gpu::shader_error_name(c.error), c.binary.message, c.binary.line);
}

// The code after the 0x50-byte header as 64-bit words, each marked as a scheduling word or an instruction (byte address from the code start).
struct Word {
  uint64_t address = 0;
  uint64_t bits = 0;
  bool sched = false;
};

std::vector<Word> words_of(const Generation& g, const gpu::ShaderBinary& b) {
  std::vector<Word> out;
  const ConstByteView v = b.code.view();
  for (uint64_t at = 0x50; at + 8 <= v.size(); at += 8) {
    Word w;
    w.address = at - 0x50;
    for (uint32_t k = 0; k < 8; ++k) w.bits |= uint64_t{v[at + k]} << (8 * k);
    const uint64_t index = w.address / 8;
    w.sched = g.framing == Framing::Maxwell ? index % 4 == 0 : (g.framing == Framing::KeplerSm30 || g.framing == Framing::KeplerSm32) ? index % 8 == 0 : false;
    out.push_back(w);
  }
  return out;
}

// Reference encodings with the generation's encoder.
template <typename Op>
uint64_t encoded(const Generation& g, const Op& op) {
  InstructionBits bits;
  Sm70Status s = Sm70Status::Ok;
  switch (g.encoder) {
    case Encoder::Sm20: s = Sm20Encoder(g).encode(op, &bits); break;
    case Encoder::Sm32: s = Sm32Encoder(g).encode(op, &bits); break;
    default: s = Sm50Encoder(g).encode(op, &bits); break;
  }
  if (s != Sm70Status::Ok) printf("reference encoding failed: %s\n", sm70_status_name(s));
  return bits.low();
}

// The branch offset field (6.2-6.4): 24 signed bits at 26 (SM 2.x), 23 (SM 3.2), 20 (SM 5.x).
uint32_t offset_bit(const Generation& g) { return g.encoder == Encoder::Sm20 ? 26 : g.encoder == Encoder::Sm32 ? 23 : 20; }
uint64_t offset_mask(const Generation& g) { return ((uint64_t{1} << 24) - 1) << offset_bit(g); }
int64_t branch_target(const Generation& g, const Word& w) {
  uint64_t raw = (w.bits >> offset_bit(g)) & ((uint64_t{1} << 24) - 1);
  if ((raw >> 23) & 1) raw |= ~uint64_t{0} << 24;
  return static_cast<int64_t>(w.address) + 8 + static_cast<int64_t>(raw);
}
uint64_t guard_mask(const Generation& g) {
  GuardField gf;
  if (!guard_field(g, &gf)) return 0;
  return uint64_t{7} << gf.predicate_bit | uint64_t{1} << gf.invert_bit;
}

struct Reference {
  uint64_t exit, sync, nop, ssy, bra;
  uint64_t tex_mask, tex, rro_mask, rro, mufu_sin;
  explicit Reference(const Generation& g) {
    Sm50Flow e;
    e.op = Sm50FlowOp::Exit;
    exit = encoded(g, e);
    e.op = Sm50FlowOp::Sync;
    sync = encoded(g, e);
    nop = encoded(g, Sm50Nop{});
    Sm50Branch s;
    s.op = Sm50BranchOp::Ssy;
    ssy = encoded(g, s);
    s.op = Sm50BranchOp::Bra;
    bra = encoded(g, s);
    // An opcode mask per encoding: unit and opcode (SM 2.x 63:59 and 2:0: TEX's level-of-detail mode is at 58:57), opcode and selector (SM 3.2
    // 63:52, 1:0), the opcode (SM 5.x 63:51).
    tex_mask = g.encoder == Encoder::Sm20 ? 0xf800000000000007ull : g.encoder == Encoder::Sm32 ? 0xfff0000000000003ull : 0xfff8000000000000ull;
    rro_mask = tex_mask;
    Sm50Tex t;
    t.tex = g.family == Family::Fermi ? Sm50TexRef::bound(0) : Sm50TexRef::handle_in_register();
    t.dst = Sm70Dst::r(4);
    t.src0 = Sm70Src::r(8);
    tex = encoded(g, t) & tex_mask;
    Sm50Rro r;
    r.dst = Sm70Dst::r(1);
    r.src = Sm70Src::r(2);
    rro = encoded(g, r) & rro_mask;
    Sm50MuFu m;
    m.dst = Sm70Dst::r(1);
    m.src = Sm70Src::r(1);
    m.op = Sm70MuFuOp::Sin;
    mufu_sin = encoded(g, m);
  }
};

void test_compiles_all_generations() {
  for (const uint32_t chipset : kChipsets) {
    const Generation g = gen_for(chipset);
    const NvIsaPreVoltaBackend backend(g_arena, g);
    CHECK(backend.supports(gpu::ShaderBackendStage::Vertex) && backend.supports(gpu::ShaderBackendStage::Fragment));
    CHECK(!backend.supports(gpu::ShaderBackendStage::Compute));
    CHECK(backend.name()[0] == 'N');
    const Reference ref(g);
    for (const char* text : kAllPrograms) {
      const bool pixel = text[0] == 'F';
      Compile c;
      compile(c, g, text);
      CHECK(c.error == gpu::ShaderError::None);
      if (c.error != gpu::ShaderError::None) {
        printf("  chipset %#x program %.40s\n", chipset, text);
        continue;
      }
      const gpu::ShaderMetadata& m = c.binary.metadata;
      ShaderInfo info;
      CHECK(unpack_shader_info(ArrayView<const uint32_t>(m.target, gpu::ShaderMetadata::kTargetWords), &info));
      CHECK(info.header_bytes == 0x50);
      CHECK(info.gpr_count >= 4 && info.gpr_count <= register_files(g).gprs + 1u);
      CHECK(m.code_bytes == c.binary.code.size() && (m.code_bytes - 0x50) % 8 == 0);
      CHECK(m.code_alignment == (g.family == Family::Fermi ? 0x10u : 0x80u));   // the first instruction (place_program)
      const ConstByteView v = c.binary.code.view();
      const uint32_t w0 = uint32_t{v[0]} | uint32_t{v[1]} << 8 | uint32_t{v[2]} << 16 | uint32_t{v[3]} << 24;
      CHECK((w0 & 0x1f) == (pixel ? 2u : 1u) && ((w0 >> 5) & 0x1f) == 3u);
      const std::vector<Word> words = words_of(g, c.binary);
      // Framing: Kepler scheduling words carry their fixed bits; Maxwell control words have bit 63 clear; the instruction count matches.
      uint32_t instructions = 0;
      bool framing_ok = true;
      for (const Word& w : words) {
        if (!w.sched) {
          ++instructions;
          continue;
        }
        if (g.framing == Framing::KeplerSm30) framing_ok &= (w.bits & 0xf) == 7 && (w.bits >> 60) == 2;
        if (g.framing == Framing::KeplerSm32) framing_ok &= (w.bits & 3) == 0 && (w.bits >> 58) == 2;
        if (g.framing == Framing::Maxwell) framing_ok &= (w.bits >> 63) == 0;
      }
      CHECK(framing_ok);
      // The last group is padded with NOPs after the counted instructions.
      CHECK(instructions >= m.target[target::kInstructions] && instructions - m.target[target::kInstructions] < (g.group_instructions == 0 ? 1u : g.group_instructions));
      // EXIT appears once and is the last instruction that is not a padding NOP.
      uint32_t exits = 0;
      const Word* last = nullptr;
      for (const Word& w : words) {
        if (w.sched) continue;
        exits += w.bits == ref.exit;
        if (w.bits != ref.nop) last = &w;
      }
      CHECK(exits == 1 && last != nullptr && last->bits == ref.exit);
      // Every branch (SSY, BRA) lands on an instruction, never a scheduling word; on Maxwell on the first instruction of a bundle.
      for (const Word& w : words) {
        if (w.sched) continue;
        const bool ssy = (w.bits & ~offset_mask(g)) == ref.ssy;
        const bool bra = (w.bits & ~offset_mask(g) & ~guard_mask(g)) == (ref.bra & ~guard_mask(g));
        if (!ssy && !bra) continue;
        const int64_t t = branch_target(g, w);
        CHECK(t > static_cast<int64_t>(w.address) && t < static_cast<int64_t>(words.size() * 8) && t % 8 == 0);
        if (t >= 0 && t < static_cast<int64_t>(words.size() * 8)) CHECK(!words[static_cast<size_t>(t / 8)].sched);
        if (g.framing == Framing::Maxwell) CHECK(t % 32 == 8);
      }
      // Texture lookups.
      uint32_t texes = 0;
      for (const Word& w : words) texes += !w.sched && (w.bits & ref.tex_mask) == ref.tex;
      CHECK(texes == (text == kPixelTextures ? 4u : text == kPixelIfElse || text == kVertexTexture ? 1u : 0u));
      if (texes != (text == kPixelTextures ? 4u : text == kPixelIfElse || text == kVertexTexture ? 1u : 0u)) printf("  chipset %#x %.30s: %u texes\n", chipset, text + 5, texes);
      CHECK(m.target[target::kConstantBuffer] == kTgsiConstantBuffer && m.target[target::kTextureHandleBuffer] == kTgsiTextureHandleBuffer);
      CHECK(info.uses_kill == m.discards && info.writes_depth == m.writes_depth);
    }
  }
}

// SIN: RRO.SINCOS into the destination, then MUFU.SIN of it (the same register in source and destination).
void test_sine_range_reduction() {
  for (const uint32_t chipset : {0x0c0u, 0x0f0u, 0x117u}) {
    const Generation g = gen_for(chipset);
    const Reference ref(g);
    Compile c;
    compile(c, g, kSine);
    CHECK(c.error == gpu::ShaderError::None);
    if (c.error != gpu::ShaderError::None) continue;
    const std::vector<Word> words = words_of(g, c.binary);
    int rro = -1, mufu = -1;
    for (size_t i = 0; i < words.size(); ++i) {
      if (words[i].sched) continue;
      if ((words[i].bits & ref.rro_mask) == ref.rro && rro < 0) rro = static_cast<int>(i);
      // MUFU.SIN with any registers: compare without the register fields (both encodings put them in bits below the opcode).
      if (rro >= 0 && mufu < 0 && (words[i].bits & ref.tex_mask) == (ref.mufu_sin & ref.tex_mask) && static_cast<int>(i) > rro) mufu = static_cast<int>(i);
    }
    CHECK(rro >= 0 && mufu > rro);
  }
}

void test_if_else() {
  for (const uint32_t chipset : {0x0c0u, 0x0e4u, 0x0f0u, 0x117u, 0x134u}) {
    const Generation g = gen_for(chipset);
    const Reference ref(g);
    Compile c;
    compile(c, g, kPixelIfElse);
    CHECK(c.error == gpu::ShaderError::None);
    if (c.error != gpu::ShaderError::None) continue;
    const std::vector<Word> words = words_of(g, c.binary);
    std::vector<size_t> ssy, bra, sync;
    for (size_t i = 0; i < words.size(); ++i) {
      if (words[i].sched) continue;
      if ((words[i].bits & ~offset_mask(g)) == ref.ssy) ssy.push_back(i);
      else if ((words[i].bits & ~offset_mask(g) & ~guard_mask(g)) == (ref.bra & ~guard_mask(g))) bra.push_back(i);
      else if (words[i].bits == ref.sync) sync.push_back(i);
    }
    // Two IFs: two SSY, two guarded BRA; the outer IF with an ELSE has two SYNCs, the inner without one two as well.
    CHECK(ssy.size() == 2 && bra.size() == 2 && sync.size() == 4);
    if (ssy.size() != 2 || bra.size() != 2 || sync.size() != 4) continue;
    auto next_real = [&](int64_t address) {
      size_t i = static_cast<size_t>(address / 8);
      while (i < words.size() && (words[i].sched || words[i].bits == ref.nop)) ++i;
      return i;
    };
    // The outer SSY's merge point follows the last SYNC; the inner's follows the second.
    CHECK(next_real(branch_target(g, words[ssy[0]])) > sync[3]);
    CHECK(next_real(branch_target(g, words[ssy[1]])) == sync[2]);   // the inner merge point is the SYNC that ends the outer THEN
    // The inner BRA skips to the SYNC of the empty ELSE; the outer one to the ELSE part (after the inner region's merge).
    CHECK(next_real(branch_target(g, words[bra[1]])) == sync[1]);
    CHECK(next_real(branch_target(g, words[bra[0]])) > sync[2] && next_real(branch_target(g, words[bra[0]])) < sync[3]);
    // Both BRAs are guarded (guard not PT).
    CHECK((words[bra[0]].bits & guard_mask(g)) != (ref.bra & guard_mask(g)) && (words[bra[1]].bits & guard_mask(g)) != (ref.bra & guard_mask(g)));
    const gpu::ShaderMetadata& m = c.binary.metadata;
    CHECK(m.color_outputs == 1 && m.target[target::kPixelOutputRegisters] == 6 && m.target[target::kColorOutputMasks] == 0xf);
    CHECK(m.discards && m.writes_depth);
    ShaderInfo info;
    CHECK(unpack_shader_info(ArrayView<const uint32_t>(m.target, gpu::ShaderMetadata::kTargetWords), &info));
    CHECK(info.crs_bytes == crs_bytes_for_depth(2));
  }
}

// Kepler: a TEXDEPBAR between a texture lookup and the first use of its result; never on Fermi or Maxwell.
void test_texdepbar() {
  for (const uint32_t chipset : {0x0c0u, 0x0e4u, 0x0f0u, 0x117u}) {
    const Generation g = gen_for(chipset);
    Compile c;
    compile(c, g, kPixelTextures);
    CHECK(c.error == gpu::ShaderError::None);
    if (c.error != gpu::ShaderError::None) continue;
    uint64_t texdepbar = 0;
    bool kepler = g.framing == Framing::KeplerSm30 || g.framing == Framing::KeplerSm32;
    if (kepler) {
      Sm32TexDepBar t;
      t.textures_left = 0;
      InstructionBits bits;
      const Sm70Status st = g.encoder == Encoder::Sm20 ? Sm20Encoder(g).encode(t, &bits) : Sm32Encoder(g).encode(t, &bits);
      CHECK(st == Sm70Status::Ok);
      texdepbar = bits.low();
    }
    const uint64_t mask = g.encoder == Encoder::Sm20 ? 0xfc00000000000007ull : 0xfff0000000000003ull;
    uint32_t bars = 0;
    for (const Word& w : words_of(g, c.binary)) bars += kepler && !w.sched && (w.bits & mask) == (texdepbar & mask);
    CHECK(kepler ? bars >= 1 : bars == 0);
  }
}


// The pass-through vertex program: four ALD, four AST (in that order, register MOVs and NOPs aside), EXIT; the attribute addresses as the
// encoder places them.
void test_passthrough() {
  for (const uint32_t chipset : {0x0c0u, 0x0e4u, 0x0f0u, 0x117u, 0x134u}) {
    const Generation g = gen_for(chipset);
    const Reference ref(g);
    Compile c;
    compile(c, g, kPassThrough);
    CHECK(c.error == gpu::ShaderError::None);
    if (c.error != gpu::ShaderError::None) continue;
    Sm50ALd ald;
    ald.dst = Sm70Dst::r(3);
    ald.addr = 0x84;
    Sm50ASt ast;
    ast.data = Sm70Src::r(3);
    ast.addr = 0x74;
    Sm50Mov mov;
    mov.dst = Sm70Dst::r(3);
    mov.src = Sm70Src::r(4);
    const uint64_t ald_word = encoded(g, ald), ast_word = encoded(g, ast), mov_op = encoded(g, mov) & ref.tex_mask;
    // Where the address field is: the bits of 0x84 in the ALD word that an ALD of 0x80 does not have.
    ald.addr = 0x80;
    const uint64_t addr_bit = static_cast<uint64_t>(__builtin_ctzll(ald_word ^ encoded(g, ald))) - 2;   // 0x84 differs from 0x80 in bit 2
    ast.addr = 0x70;
    const uint64_t ast_addr_bit = static_cast<uint64_t>(__builtin_ctzll(ast_word ^ encoded(g, ast))) - 2;
    std::vector<uint64_t> real;
    for (const Word& w : words_of(g, c.binary))
      if (!w.sched && w.bits != ref.nop && (w.bits & ref.tex_mask) != mov_op) real.push_back(w.bits);
    CHECK(real.size() == 9);
    if (real.size() != 9) continue;
    uint32_t ald_addrs = 0, ast_addrs = 0;
    for (size_t k = 0; k < 4; ++k) {
      CHECK((real[k] & ref.tex_mask) == (ald_word & ref.tex_mask));
      CHECK((real[4 + k] & ref.tex_mask) == (ast_word & ref.tex_mask));
      ald_addrs |= 1u << ((((real[k] >> addr_bit) & 0x3ff) - 0x80) / 4 & 31);
      ast_addrs |= 1u << ((((real[4 + k] >> ast_addr_bit) & 0x3ff) - 0x70) / 4 & 31);
    }
    CHECK(ald_addrs == 0xf && ast_addrs == 0xf);
    CHECK(real[8] == ref.exit);
    const gpu::ShaderMetadata& m = c.binary.metadata;
    CHECK(m.input_count == 1 && m.inputs[0].location == 0x80 && m.attributes_used == 1);
    CHECK(m.output_count == 1 && m.outputs[0].location == 0x70);
    // The header is the unit's own builder's for these maps.
    ProgramHeaderDesc desc;
    desc.stage = ShaderStage::Vertex;
    CHECK(desc.inputs.add_range(0x80, 4) && desc.outputs.add_range(0x70, 4));
    uint32_t header[32] = {}, n = 0;
    CHECK(build_program_header(g, desc, ArrayView<uint32_t>(header, 32), &n) == HeaderError::None && n == 20);
    const ConstByteView v = c.binary.code.view();
    bool header_same = true;
    for (uint32_t i = 0; i < n * 4; ++i) header_same &= v[i] == static_cast<uint8_t>(header[i / 4] >> (8 * (i % 4)));
    CHECK(header_same);
  }
}

void test_errors() {
  const Generation maxwell = gen_for(0x117);
  {
    const Generation volta = gen_for(0x140);
    const NvIsaPreVoltaBackend backend(g_arena, volta);
    CHECK(!backend.supports(gpu::ShaderBackendStage::Vertex));
    Compile c;
    compile(c, volta, kPassThrough);
    CHECK(c.error == gpu::ShaderError::BadArgument);
    const Generation tesla = gen_for(0x50);
    Compile d;
    compile(d, tesla, kPassThrough);
    CHECK(d.error == gpu::ShaderError::BadArgument);
  }
  {
    const NvIsaPreVoltaBackend backend(g_arena, maxwell);
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Compute;
    source.text = StringView(kPassThrough);
    gpu::ShaderBinary binary(g_arena);
    CHECK(backend.compile(source, gpu::ShaderOptions{}, binary) == gpu::ShaderError::BadArgument);
    source.stage = gpu::ShaderBackendStage::Vertex;
    source.text = StringView("VERT\nDCL IN[0]\nBOGUS OUT[0], IN[0]\nEND\n");
    CHECK(backend.compile(source, gpu::ShaderOptions{}, binary) == gpu::ShaderError::Parse && binary.line == 3);
  }
  {
    Compile c;
    gpu::ShaderOptions o;
    o.max_code_bytes = 0x60;
    compile(c, maxwell, kPassThrough, o);
    CHECK(c.error == gpu::ShaderError::TooLarge);
  }
  // 96 values live at once: within 255 registers (Maxwell, Kepler B), beyond the 63 of Fermi and Kepler A.
  {
    std::string text = "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nDCL TEMP[0..23]\nIMM[0] FLT32 { 1.0, 2.0, 3.0, 4.0 }\n";
    for (int i = 0; i < 24; ++i) text += "ADD TEMP[" + std::to_string(i) + "], IN[0], IMM[0]\n";
    for (int i = 1; i < 24; ++i) text += "ADD TEMP[0], TEMP[0], TEMP[" + std::to_string(i) + "]\n";
    text += "MOV OUT[0], TEMP[0]\nEND\n";
    for (const uint32_t chipset : {0x0c0u, 0x0e4u, 0x0f0u, 0x117u}) {
      const Generation g = gen_for(chipset);
      Compile c;
      compile(c, g, text.c_str());
      CHECK(c.error == (register_files(g).gprs < 96 ? gpu::ShaderError::TooLarge : gpu::ShaderError::None));
    }
  }
  // Out of memory at every allocation: OutOfMemory each time, never a crash or a wrong success.
  struct Failing final : allocators::IAllocator {
    uint64_t left = 0;
    void* allocate(uint64_t size) override { return left-- > 0 ? g_arena.allocate(size) : nullptr; }
    void* allocate_aligned(uint64_t size, uint64_t alignment) override { return left-- > 0 ? g_arena.allocate_aligned(size, alignment) : nullptr; }
    void deallocate(void* p) override { g_arena.deallocate(p); }
  };
  gcn::TgsiShader parsed(g_arena);
  const char* parse_message = nullptr;
  uint32_t parse_line = 0;
  CHECK(gcn::parse_tgsi(g_arena, StringView(kPixelIfElse), &parsed, &parse_message, &parse_line));
  for (const uint32_t chipset : {0x0c0u, 0x0f0u, 0x117u}) {
    const Generation g = gen_for(chipset);
    bool succeeded = false;
    uint32_t budget = 0;
    for (; budget < 5000 && !succeeded; ++budget) {
      Failing failing;
      failing.left = budget;
      const NvIsaPreVoltaBackend backend(failing, g);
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
  test_lop_mapping();
  test_legalisation();
  test_lop3_tables();
  test_compiles_all_generations();
  test_sine_range_reduction();
  test_if_else();
  test_texdepbar();
  test_passthrough();
  test_errors();
  if (g_failed == 0) {
    printf("NvIsaPreVoltaBackendTest: all passed\n");
    return 0;
  }
  printf("NvIsaPreVoltaBackendTest: %d failed\n", g_failed);
  return 1;
}
