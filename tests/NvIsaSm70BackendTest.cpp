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

// Host test of the SM 7.0+ shader backend (NvIsaSm70Backend): the legalised IR run on the IR model (FakeNvIsaIrMachine.hpp) against the
// IR before legalisation, with the operand-form invariants of the 128-bit encodings checked on every instruction; then whole compiles for
// every SM 7.x-12.x generation: the program header and code layout, the instruction stream (by the opcodes the unit's own encoder gives),
// the uniform-datapath handle load from SM 7.3, the branch and BSSY offsets of IF / ELSE, the pixel output registers, the metadata words,
// and the failure paths (stage, generation, nesting, register pressure, code size, out of memory at every allocation).
#include <math.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvIsaDecodeCheck.hpp"
#include "FakeNvIsaIrMachine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaInterface.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaIr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaProgramHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaShaderInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Backend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Encoder.hpp"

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
    "IMM[0] FLT32 { 2.0, 0.5, -1.0, 4.0 }\n"
    "MUL TEMP[0], IN[0].xxxx, CONST[0]\n"
    "MAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\n"
    "MAD TEMP[0], IN[0].zzzz, -CONST[2], TEMP[0]\n"
    "ADD OUT[0], TEMP[0], |CONST[3]|\n"
    "DP3 TEMP[1].x, IN[1], IN[1]\n"
    "RSQ TEMP[1].y, TEMP[1].xxxx\n"
    "MUL OUT[1].xyz, IN[1], TEMP[1].yyyy\n"
    "MOV OUT[1].w, -|IMM[0].z|\n"
    "LRP OUT[2].x, IMM[0].yyyy, IMM[0].xxxx, IMM[0].wwww\n"
    "SUB OUT[2].y, IMM[0].xxxx, IN[0].xxxx\n"
    "MOV OUT[2].z, -CONST[1].yyyy\n"
    "MOV_SAT OUT[2].w, IMM[0].wwww\n"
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
    "U2F OUT[3].w, TEMP[0].yyyy\n"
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

// The operand forms the emitter relies on.
bool legal(const IrProgram& p, const char** why) {
  for (const IrInst& x : p.code) {
    for (const IrOperand& o : x.src)
      if (o.kind == IrOperand::Kind::Imm && (o.neg || o.abs)) return *why = "an immediate with modifiers", false;
    switch (x.op) {
      case IrOp::Mov:
        if (x.src[0].neg || x.src[0].abs) return *why = "a MOV with modifiers", false;
        break;
      case IrOp::FAdd: case IrOp::FMul: case IrOp::FMin: case IrOp::FMax: case IrOp::IMul: case IrOp::IMulWide: case IrOp::IMin:
      case IrOp::IMax: case IrOp::FSetP: case IrOp::ISetP: case IrOp::Shl: case IrOp::Shr: case IrOp::StoreAttr: case IrOp::Sel:
        if (!reg_operand(x.src[0])) return *why = "a two-source form with source 0 not a register", false;
        break;
      case IrOp::FFma: case IrOp::IMad: case IrOp::IAdd: case IrOp::Lop3:
        if (!reg_operand(x.src[0])) return *why = "a three-source form with source 0 not a register", false;
        if (!reg_operand(x.src[1]) && !reg_operand(x.src[2])) return *why = "two non-register sources", false;
        break;
      case IrOp::MuFu:
        if (x.sub == static_cast<uint8_t>(IrMuFu::Sin) || x.sub == static_cast<uint8_t>(IrMuFu::Cos)) {
          // The source must come from the 1 / (2 pi) multiply just before.
          if (!x.src[0].is_value()) return *why = "SIN / COS not scaled", false;
        }
        break;
      case IrOp::Tex:
        if (x.sub != kSm70TexPacked || !x.src[0].is_value() || !x.src[1].is_value() || x.src[2].kind != IrOperand::Kind::None)
          return *why = "a texture lookup not packed", false;
        break;
      default:
        break;
    }
  }
  return true;
}

void seed(IrMachine& m) {
  for (uint32_t i = 0; i < 256; ++i) m.attributes[i] = u(0.25f + 0.125f * static_cast<float>(i % 13));
  m.attributes[0x80 / 4 + 3] = u(2.0f);   // an integral array layer for IN[0].w / .z
  m.attributes[0x80 / 4 + 2] = u(1.0f);
  m.attributes[0x80 / 4 + 1] = u(3.0f);   // the layer of a 1D array
  m.attributes[0x7c / 4] = u(0.5f);        // a pixel's interpolated 1/w
  for (uint32_t i = 0; i < 64; ++i) m.constants[kTgsiConstantBuffer][i] = u(-1.5f + 0.5f * static_cast<float>(i % 7));
  for (uint32_t i = 0; i < 16; ++i) m.constants[kTgsiTextureHandleBuffer][i] = i;   // handle i: sampler i in the texture model
}

bool same(uint32_t a, uint32_t b) {
  if (a == b) return true;
  const float x = f(a), y = f(b);
  return fabsf(x - y) <= 2e-6f * (1.0f + fabsf(y));
}

void check_legalisation(const char* name, const char* text, bool vertex) {
  IrProgram lowered(g_arena), legalised(g_arena);
  if (!lower(text, lowered)) {
    CHECK(!"lowering");
    return;
  }
  CHECK(legalize_sm70(vertex, lowered, legalised));
  const char* why = "";
  const bool ok = legal(legalised, &why);
  if (!ok) printf("  %s: %s\n", name, why);
  CHECK(ok);
  IrMachine before(lowered), after(legalised);
  seed(before);
  seed(after);
  after.mufu_turns = true;
  after.ipa_pass = true;
  CHECK(before.run() && after.run());
  bool equal = before.killed == after.killed;
  for (uint32_t i = 0; i < 256; ++i) equal &= before.stored_mask[i] == after.stored_mask[i] && same(after.stored[i], before.stored[i]);
  for (uint32_t i = 0; i < 34; ++i) equal &= before.pixel_mask[i] == after.pixel_mask[i] && same(after.pixel[i], before.pixel[i]);
  if (!equal) {
    printf("  %s: the legalised program computes something else\n", name);
    for (uint32_t i = 0; i < 256; ++i)
      if (before.stored_mask[i] != after.stored_mask[i] || !same(after.stored[i], before.stored[i]))
        printf("    a[%#x]: %g / %g\n", i * 4, f(before.stored[i]), f(after.stored[i]));
    for (uint32_t i = 0; i < 34; ++i)
      if (before.pixel_mask[i] != after.pixel_mask[i] || !same(after.pixel[i], before.pixel[i]))
        printf("    pixel %#x: %g / %g\n", i * 4, f(before.pixel[i]), f(after.pixel[i]));
  }
  CHECK(equal);
  // And with registers allocated as compile allocates them.
  IrAllocation allocation(g_arena);
  IrRegisterLimits limits;
  limits.gprs = 253;
  limits.predicates = 7;
  limits.reserved_low = vertex ? 0 : 8;
  IrError error;
  CHECK(allocate_registers(legalised, limits, g_arena, allocation, &error));
  IrMachine regs(legalised, &allocation);
  seed(regs);
  regs.mufu_turns = true;
  regs.ipa_pass = true;
  CHECK(regs.run());
  bool equal_regs = regs.killed == before.killed;
  for (uint32_t i = 0; i < 256; ++i) equal_regs &= same(regs.stored[i], before.stored[i]);
  for (uint32_t i = 0; i < 34; ++i) equal_regs &= same(regs.pixel[i], before.pixel[i]);
  CHECK(equal_regs);
}

void test_legalisation() {
  check_legalisation("vertex arithmetic", kVertexArithmetic, true);
  check_legalisation("scalar ops", kScalarOps, true);
  check_legalisation("integers", kIntegers, true);
  check_legalisation("pixel if/else", kPixelIfElse, false);
  check_legalisation("pixel textures", kPixelTextures, false);
  check_legalisation("vertex texture", kVertexTexture, true);
  // The vertex lookup reads level 0; the pixel ones keep their lod.
  IrProgram lowered(g_arena), legalised(g_arena);
  CHECK(lower(kVertexTexture, lowered) && legalize_sm70(true, lowered, legalised));
  uint32_t handles = 0;
  for (const IrInst& x : legalised.code) {
    if (x.op == IrOp::Tex) CHECK((x.tex_lod & kSm70TexLodZero) != 0);
    if (x.op == IrOp::Mov && x.sub == kSm70MovTextureHandle) {
      CHECK(x.src[0].kind == IrOperand::Kind::Const && x.src[0].cb == kTgsiTextureHandleBuffer && x.src[0].offset == 5 * 4);
      ++handles;
    }
  }
  CHECK(handles == 1);
}

// --- compiled code ---------------------------------------------------------------------------------------------------------------------------

struct Code {
  std::vector<uint64_t> lo, hi;   // the instructions
  uint32_t header_bytes = 0;
};

Code split(const gpu::ShaderBinary& b, uint32_t header_bytes) {
  Code c;
  c.header_bytes = header_bytes;
  const ConstByteView v = b.code.view();
  for (uint64_t at = header_bytes; at + 16 <= v.size(); at += 16) {
    uint64_t w[2] = {0, 0};
    for (uint32_t k = 0; k < 16; ++k) w[k / 8] |= uint64_t{v[at + k]} << (8 * (k % 8));
    c.lo.push_back(w[0]);
    c.hi.push_back(w[1]);
  }
  return c;
}

uint64_t field(const Code& c, size_t i, uint32_t start, uint32_t width) {
  uint64_t v = 0;
  for (uint32_t k = 0; k < width; ++k) {
    const uint32_t bit = start + k;
    const uint64_t word = bit < 64 ? c.lo[i] : c.hi[i];
    v |= ((word >> (bit % 64)) & 1) << k;
  }
  return v;
}

// The opcode bits of an encoded instruction: 11:0 and the uniform bit 91.
uint32_t opcode_of(uint64_t lo, uint64_t hi) { return static_cast<uint32_t>(lo & 0xfff) | static_cast<uint32_t>(((hi >> 27) & 1) << 12); }
uint32_t opcode(const Code& c, size_t i) { return opcode_of(c.lo[i], c.hi[i]); }

template <typename Op>
uint32_t opcode_for(const Generation& g, const Op& op) {
  InstructionBits bits;
  const Sm70Status s = Sm70Encoder(g).encode(op, &bits);
  if (s != Sm70Status::Ok) printf("reference encoding failed: %s\n", sm70_status_name(s));
  return opcode_of(bits.low(), bits.high());
}

struct Opcodes {
  uint32_t nop, exit, mov, mov_imm, ald, ast, bra, bssy, bsync, tex, ldc_uniform, kill, ipa, ffma;
  explicit Opcodes(const Generation& g) {
    nop = opcode_for(g, Sm70Nop{});
    exit = opcode_for(g, Sm70Exit{});
    Sm70Mov m;
    m.dst = Sm70Dst::r(1);
    m.src = Sm70Src::r(2);
    mov = opcode_for(g, m);
    m.src = Sm70Src::immediate(0x3e800000u);
    mov_imm = opcode_for(g, m);
    Sm70ALd a;
    a.dst = Sm70Dst::r(1);
    a.addr = 0x80;
    ald = opcode_for(g, a);
    Sm70ASt s;
    s.data = Sm70Src::r(1);
    s.addr = 0x70;
    ast = opcode_for(g, s);
    bra = opcode_for(g, Sm70Bra{});
    bssy = opcode_for(g, Sm70BSsy{});
    bsync = opcode_for(g, Sm70BSync{});
    Sm70Tex t;
    t.tex = Sm70TexRef::handle_in_register();
    t.dst0 = Sm70Dst::r(4);
    t.dst1 = Sm70Dst::r(6);
    t.src0 = Sm70Src::r(8);
    t.src1 = Sm70Src::r(10);
    tex = opcode_for(g, t);
    if (g.uniform_datapath) {
      Sm70Ldc l;
      l.uniform = true;
      l.dst = Sm70Dst::r(0);
      l.cb = Sm70Src::cbuf(2, 0);
      ldc_uniform = opcode_for(g, l);
    } else {
      ldc_uniform = 0xffffffffu;
    }
    kill = opcode_for(g, Sm70Kill{});
    Sm70Ipa i;
    i.dst = Sm70Dst::r(1);
    i.addr = 0x80;
    ipa = opcode_for(g, i);
    Sm70FFma ff;
    ff.dst = Sm70Dst::r(1);
    ff.src0 = Sm70Src::r(1);
    ff.src1 = Sm70Src::r(2);
    ff.src2 = Sm70Src::r(3);
    ffma = opcode_for(g, ff);
  }
};

struct Compile {
  gpu::ShaderBinary binary{g_arena};
  gpu::ShaderError error = gpu::ShaderError::None;
};

void compile(Compile& c, const Generation& g, const char* text, gpu::ShaderBackendStage stage, gpu::ShaderOptions options = {}) {
  const NvIsaSm70Backend backend(g_arena, g);
  gpu::ShaderSource source;
  source.stage = stage;
  source.text = StringView(text);
  c.error = backend.compile(source, options, c.binary);
  // Every compiled program must validate with the table-built decoder (NvIsaDecoder: SM 5.x/6.x and SM 7.0+), which works from the document's
  // tables and not from the unit's encoders.
  if (c.error == gpu::ShaderError::None) {
    ShaderInfo info;
    if (!unpack_shader_info(ArrayView<const uint32_t>(c.binary.metadata.target, gpu::ShaderMetadata::kTargetWords), &info) ||
        !nvisa_test::program_validates(g, c.binary.code.view(), info.header_bytes, __LINE__)) {
      ++g_failed;
    }
  }
  if (c.error != gpu::ShaderError::None && c.error != gpu::ShaderError::OutOfMemory)
    printf("  compile: %s (%s, line %u)\n", gpu::shader_error_name(c.error), c.binary.message, c.binary.line);
}

constexpr uint32_t kChipsets[] = {0x140, 0x14b, 0x162, 0x172, 0x17b, 0x180, 0x192, 0x1a0, 0x1b0};

void test_layout_all_generations() {
  for (const uint32_t chipset : kChipsets) {
    const Generation g = gen_for(chipset);
    CHECK(g.encoder == Encoder::Sm70);
    const NvIsaSm70Backend backend(g_arena, g);
    CHECK(backend.supports(gpu::ShaderBackendStage::Vertex) && backend.supports(gpu::ShaderBackendStage::Fragment));
    CHECK(!backend.supports(gpu::ShaderBackendStage::Compute) && !backend.supports(gpu::ShaderBackendStage::Geometry));
    CHECK(backend.name()[0] == 'N');
    const Opcodes op(g);
    const char* const programs[] = {kVertexArithmetic, kScalarOps, kIntegers, kPixelIfElse, kPixelTextures, kVertexTexture, kPassThrough};
    for (const char* text : programs) {
      const bool pixel = text[0] == 'F';
      Compile c;
      compile(c, g, text, pixel ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex);
      CHECK(c.error == gpu::ShaderError::None);
      if (c.error != gpu::ShaderError::None) {
        printf("  chipset %#x program %.40s\n", chipset, text);
        continue;
      }
      const gpu::ShaderMetadata& m = c.binary.metadata;
      ShaderInfo info;
      CHECK(unpack_shader_info(ArrayView<const uint32_t>(m.target, gpu::ShaderMetadata::kTargetWords), &info));
      const uint32_t header = g.sm >= 73 ? 0x80u : 0x50u;
      CHECK(info.header_bytes == header);
      CHECK(info.gpr_count >= 4 && info.gpr_count <= 255);
      CHECK(m.code_bytes == c.binary.code.size() && (m.code_bytes - header) % 16 == 0);
      CHECK(m.code_alignment == 0x80);
      const Code code = split(c.binary, header);
      CHECK(code.lo.size() == m.target[target::kInstructions]);
      // The header: SPH type 1 vertex / 2 pixel in bits 4:0 of word 0, version 3 or 4 in 9:5 (the unit's own builder made it).
      const ConstByteView v = c.binary.code.view();
      const uint32_t w0 = uint32_t{v[0]} | uint32_t{v[1]} << 8 | uint32_t{v[2]} << 16 | uint32_t{v[3]} << 24;
      CHECK((w0 & 0x1f) == (pixel ? 2u : 1u));
      CHECK(((w0 >> 5) & 0x1f) == (g.sm >= 73 ? 4u : 3u));
      CHECK(info.uses_kill == m.discards && info.writes_depth == m.writes_depth);
      // The last instruction that is not a NOP is EXIT, and EXIT appears once.
      size_t last = code.lo.size();
      uint32_t exits = 0;
      for (size_t i = 0; i < code.lo.size(); ++i) {
        exits += opcode(code, i) == op.exit;
        if (opcode(code, i) != op.nop) last = i;
      }
      CHECK(exits == 1 && last < code.lo.size() && opcode(code, last) == op.exit);
      // Every instruction carries a stall in its control field (105-108) of at most 15, and the scoreboard fields are in range.
      bool control_ok = true;
      for (size_t i = 0; i < code.lo.size(); ++i) {
        const uint64_t wbar = field(code, i, 110, 3), rbar = field(code, i, 113, 3);
        control_ok &= (wbar <= 5 || wbar == 7) && (rbar <= 5 || rbar == 7);
      }
      CHECK(control_ok);
      // Texture lookups: on SM 7.3 and later the handle comes through ULDC, before it never does.
      uint32_t texes = 0, uldcs = 0;
      for (size_t i = 0; i < code.lo.size(); ++i) {
        texes += opcode(code, i) == op.tex;
        uldcs += opcode(code, i) == op.ldc_uniform;
      }
      uint32_t samplers = 0;
      for (uint32_t s = m.samplers_used; s != 0; s &= s - 1) ++samplers;
      CHECK(texes == (text == kPixelTextures ? 4u : text == kPixelIfElse || text == kVertexTexture ? 1u : 0u));
      CHECK(uldcs == (g.uniform_datapath ? texes : 0u));
      CHECK(samplers <= texes);
    }
  }
}

void test_passthrough_stream() {
  const Generation g = gen_for(0x162);
  const Opcodes op(g);
  Compile c;
  compile(c, g, kPassThrough, gpu::ShaderBackendStage::Vertex);
  CHECK(c.error == gpu::ShaderError::None);
  const Code code = split(c.binary, 0x80);
  // ALD x4, AST x4 (to 0x70-0x7c), EXIT: in that order, NOPs and register MOVs (the lowering's output copies) aside.
  std::vector<size_t> real;
  for (size_t i = 0; i < code.lo.size(); ++i)
    if (opcode(code, i) != op.nop && opcode(code, i) != op.mov) real.push_back(i);
  CHECK(real.size() == 9);
  if (real.size() == 9) {
    uint32_t ast_addrs = 0, ald_addrs = 0;
    for (size_t k = 0; k < 4; ++k) {
      CHECK(opcode(code, real[k]) == op.ald);
      CHECK(opcode(code, real[4 + k]) == op.ast);
    }
    // The attribute address sits at 49:40 in ALD / AST (doc 6.5); compare with the encoder's placement of a known address.
    Sm70ALd probe;
    probe.dst = Sm70Dst::r(1);
    probe.addr = 0x88;
    InstructionBits bits;
    CHECK(Sm70Encoder(g).encode(probe, &bits) == Sm70Status::Ok);
    uint32_t addr_lo = 0;
    for (uint32_t b = 0; b < 64; ++b)
      if (((bits.low() >> b) & 0x3ff) == 0x88) {
        addr_lo = b;
        break;
      }
    CHECK(addr_lo != 0);
    for (size_t k = 0; k < 4; ++k) {
      ald_addrs |= 1u << ((field(code, real[k], addr_lo, 10) - 0x80) / 4);
      ast_addrs |= 1u << ((field(code, real[4 + k], addr_lo, 10) - 0x70) / 4);
    }
    CHECK(ald_addrs == 0xf && ast_addrs == 0xf);
  }
  const gpu::ShaderMetadata& m = c.binary.metadata;
  CHECK(m.input_count == 1 && m.inputs[0].location == 0x80 && m.attributes_used == 1);
  CHECK(m.output_count == 1 && m.outputs[0].location == 0x70);
  CHECK(m.target[target::kConstantBuffer] == kTgsiConstantBuffer && m.target[target::kTextureHandleBuffer] == kTgsiTextureHandleBuffer);
  // The header's output map has the position (bit 0x70 / 4 of the attribute words) and the input map generic 0: rebuild and compare.
  ProgramHeaderDesc desc;
  desc.stage = ShaderStage::Vertex;
  CHECK(desc.inputs.add_range(0x80, 4) && desc.outputs.add_range(0x70, 4));
  uint32_t words[32] = {}, n = 0;
  CHECK(build_program_header(g, desc, ArrayView<uint32_t>(words, 32), &n) == HeaderError::None && n == 32);
  const ConstByteView v = c.binary.code.view();
  bool header_same = true;
  for (uint32_t i = 0; i < n * 4; ++i) header_same &= v[i] == static_cast<uint8_t>(words[i / 4] >> (8 * (i % 4)));
  CHECK(header_same);
}

// The BRA offset is 81:34 (signed, in 4-byte units from the next instruction; from SM 10.0 56 bits, 7:0 at 23:16 and 55:8 at 81:34), the
// BSSY offset 63:34 (doc 6.5).
int64_t branch_target(const Code& c, size_t i, bool bssy, bool sm100 = false) {
  const uint32_t width = bssy ? 30 : sm100 ? 56 : 48;
  uint64_t raw = bssy ? field(c, i, 34, 30) : sm100 ? field(c, i, 16, 8) | field(c, i, 34, 48) << 8 : field(c, i, 34, 48);
  if ((raw >> (width - 1)) & 1) raw |= ~uint64_t{0} << width;
  const int64_t offset = static_cast<int64_t>(raw) * 4;
  return (static_cast<int64_t>(i) * 16 + 16 + offset) / 16;
}

size_t skip_nops(const Code& c, const Opcodes& op, size_t i) {
  while (i < c.lo.size() && opcode(c, i) == op.nop) ++i;
  return i;
}

void test_if_else_branches() {
  for (const uint32_t chipset : {0x140u, 0x172u, 0x1a0u}) {
    const Generation g = gen_for(chipset);
    const Opcodes op(g);
    Compile c;
    compile(c, g, kPixelIfElse, gpu::ShaderBackendStage::Fragment);
    CHECK(c.error == gpu::ShaderError::None);
    if (c.error != gpu::ShaderError::None) continue;
    const Code code = split(c.binary, g.sm >= 73 ? 0x80 : 0x50);
    std::vector<size_t> bssy, bra, bsync, kill;
    for (size_t i = 0; i < code.lo.size(); ++i) {
      const uint32_t o = opcode(code, i);
      if (o == op.bssy) bssy.push_back(i);
      if (o == op.bra) bra.push_back(i);
      if (o == op.bsync) bsync.push_back(i);
      if (o == op.kill) kill.push_back(i);
    }
    // Two IFs: two BSSY / BSYNC pairs; three BRA (two conditional skips, one jump over the ELSE); one KILL.
    CHECK(bssy.size() == 2 && bsync.size() == 2 && bra.size() == 3 && kill.size() == 1);
    if (bssy.size() != 2 || bsync.size() != 2 || bra.size() != 3) continue;
    // The outer BSSY's target is the outer BSYNC (the last one), the inner's the inner (the first); their barriers 0 and 1.
    CHECK(skip_nops(code, op, static_cast<size_t>(branch_target(code, bssy[0], true))) == bsync[1]);
    CHECK(skip_nops(code, op, static_cast<size_t>(branch_target(code, bssy[1], true))) == bsync[0]);
    // The barrier number: BSSY 19:16 (doc 6.5), checked against the encoder.
    Sm70BSsy probe;
    probe.barrier = 5;
    InstructionBits bits;
    CHECK(Sm70Encoder(g).encode(probe, &bits) == Sm70Status::Ok);
    CHECK(((bits.low() >> 16) & 0xf) == 5);
    CHECK(field(code, bssy[0], 16, 4) == 0 && field(code, bssy[1], 16, 4) == 1);
    CHECK(field(code, bsync[0], 16, 4) == 1 && field(code, bsync[1], 16, 4) == 0);
    // Every branch goes forward to a real instruction; the jump over the ELSE (unguarded: guard PT at 14:12) reaches the outer BSYNC.
    size_t over_else = code.lo.size();
    for (const size_t b : bra) {
      const int64_t t = branch_target(code, b, false, g.sm >= 100);
      CHECK(t > static_cast<int64_t>(b) && t < static_cast<int64_t>(code.lo.size()));
      if (field(code, b, 12, 4) == 7) over_else = b;
    }
    CHECK(over_else < code.lo.size());
    if (over_else < code.lo.size()) CHECK(skip_nops(code, op, static_cast<size_t>(branch_target(code, over_else, false, g.sm >= 100))) == bsync[1]);
    // The KILL sits between the jump over the ELSE and the outer BSYNC, guarded.
    CHECK(kill[0] > over_else && kill[0] < bsync[1] && field(code, kill[0], 12, 4) != 7);
    // The colour outputs end in R0-R3, the depth (POSITION.z of a pixel program) in R5 after the sample-mask register (11.3): MOVs after the
    // outer BSYNC.
    const gpu::ShaderMetadata& m = c.binary.metadata;
    CHECK(m.color_outputs == 1 && m.target[target::kPixelOutputRegisters] == 6 && m.target[target::kColorOutputMasks] == 0xf);
    CHECK(m.discards && m.writes_depth);
    uint32_t out_regs = 0;
    for (size_t i = bsync[1]; i < code.lo.size(); ++i)
      if ((opcode(code, i) == op.mov || opcode(code, i) == op.mov_imm) && field(code, i, 16, 8) < 6) out_regs |= 1u << field(code, i, 16, 8);
    CHECK(out_regs == 0x2f);   // R4, the sample mask, is reserved but not written

    // Inputs: generic 2 perspective, colour 0 (generic 30) flat, the position.
    CHECK(m.input_count == 3 && m.inputs[0].location == 0x80 + 32 && m.inputs[1].location == 0x80 + 30 * 16 && m.inputs[1].flat);
  }
}

void test_errors() {
  const Generation volta = gen_for(0x140);
  // Wrong stage, no text, a parse error, a pre-Volta generation.
  {
    Compile c;
    compile(c, volta, kPixelIfElse, gpu::ShaderBackendStage::Vertex);
    CHECK(c.error == gpu::ShaderError::BadArgument);
  }
  {
    Compile c;
    compile(c, volta, "", gpu::ShaderBackendStage::Vertex);
    CHECK(c.error == gpu::ShaderError::BadArgument);
  }
  {
    Compile c;
    compile(c, volta, "VERT\nDCL IN[0]\nBOGUS OUT[0], IN[0]\nEND\n", gpu::ShaderBackendStage::Vertex);
    CHECK(c.error == gpu::ShaderError::Parse && c.binary.line == 3);
  }
  {
    Compile c;
    compile(c, volta, kPassThrough, gpu::ShaderBackendStage::Compute);
    CHECK(c.error == gpu::ShaderError::BadArgument);
  }
  {
    const Generation maxwell = gen_for(0x120);
    const NvIsaSm70Backend backend(g_arena, maxwell);
    CHECK(!backend.supports(gpu::ShaderBackendStage::Vertex));
    Compile c;
    compile(c, maxwell, kPassThrough, gpu::ShaderBackendStage::Vertex);
    CHECK(c.error == gpu::ShaderError::BadArgument);
  }
  // A code-size limit.
  {
    Compile c;
    gpu::ShaderOptions o;
    o.max_code_bytes = 0x90;
    compile(c, volta, kPassThrough, gpu::ShaderBackendStage::Vertex, o);
    CHECK(c.error == gpu::ShaderError::TooLarge);
  }
  // Seventeen nested IFs: more than the 16 convergence barriers.
  {
    std::string text = "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\n";
    for (int i = 0; i < 17; ++i) text += "IF IN[0].xxxx\n";
    text += "MOV OUT[0], IN[0]\n";
    for (int i = 0; i < 17; ++i) text += "ENDIF\n";
    text += "END\n";
    Compile c;
    compile(c, volta, text.c_str(), gpu::ShaderBackendStage::Vertex);
    CHECK(c.error == gpu::ShaderError::Unsupported);
    // Sixteen fit.
    std::string ok = "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\n";
    for (int i = 0; i < 16; ++i) ok += "IF IN[0].xxxx\n";
    ok += "MOV OUT[0], IN[0]\n";
    for (int i = 0; i < 16; ++i) ok += "ENDIF\n";
    ok += "END\n";
    Compile d;
    compile(d, volta, ok.c_str(), gpu::ShaderBackendStage::Vertex);
    CHECK(d.error == gpu::ShaderError::None);
  }
  // 512 values live at once: more than 253 registers, and no spilling.
  {
    std::string text = "VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\nDCL TEMP[0..127]\nIMM[0] FLT32 { 1.0, 2.0, 3.0, 4.0 }\n";
    for (int i = 0; i < 128; ++i) text += "ADD TEMP[" + std::to_string(i) + "], IN[0], IMM[0]\n";
    for (int i = 1; i < 128; ++i) text += "ADD TEMP[0], TEMP[0], TEMP[" + std::to_string(i) + "]\n";
    text += "MOV OUT[0], TEMP[0]\nEND\n";
    Compile c;
    compile(c, volta, text.c_str(), gpu::ShaderBackendStage::Vertex);
    CHECK(c.error == gpu::ShaderError::TooLarge);
  }
  // Out of memory at every allocation the compile makes: OutOfMemory each time, never a crash or a wrong success.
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
  for (const uint32_t chipset : {0x140u, 0x162u}) {
    const Generation g = gen_for(chipset);
    bool succeeded = false;
    uint32_t budget = 0;
    for (; budget < 4000 && !succeeded; ++budget) {
      Failing failing;
      failing.left = budget;
      const NvIsaSm70Backend backend(failing, g);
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
  test_legalisation();
  test_layout_all_generations();
  test_passthrough_stream();
  test_if_else_branches();
  test_errors();
  if (g_failed == 0) {
    printf("NvIsaSm70BackendTest: all passed\n");
    return 0;
  }
  printf("NvIsaSm70BackendTest: %d failed\n", g_failed);
  return 1;
}
