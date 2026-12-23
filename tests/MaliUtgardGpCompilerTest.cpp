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

// Host test of the TGSI to GP compiler (MaliUtgardGpCompiler): vertex programs compiled through the backend, checked with check_gp_program, run on
// the GP model (FakeMaliUtgardGpShader.hpp, which enforces the timing rules of 11.3) and compared with a TGSI interpreter on the host: every float
// operation with modifiers, saturation, swizzles and masks, immediates and CONST rows (several rows in one instruction), IF / ELSE / ENDIF nested,
// the viewport transform of gl_Position, the varying descriptor order (position 0, varyings, point size last), the metadata, the target words and
// the literal uniforms, 400 random programs, the register and instruction limits, every refusal, the backend for both stages, and memory failure
// at every allocation. The model's own checks are tested first on hand-written programs, so that a schedule breaking a rule cannot pass.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliUtgardGpShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGpCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGpIsa.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPpCompiler.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;
using drivertest::DmaArena;
using drivertest::GpShaderModel;
using drivertest::GpVec4;
using drivertest::GpVertexInputs;
using drivertest::GpVertexResult;
using gpu::ShaderError;
using Field = gp_isa::Field;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

DmaArena* g_arena = nullptr;

GpVec4 v4(float x, float y, float z, float w) {
  GpVec4 v;
  v[0] = x, v[1] = y, v[2] = z, v[3] = w;
  return v;
}
float f_of(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}
bool near(float a, float b, float tolerance = 1e-3f) {
  return fabsf(a - b) <= tolerance * (1.0f + fabsf(b)) || (isnan(a) && isnan(b)) || (isinf(a) && a == b);
}

struct Compiled {
  explicit Compiled(allocators::IAllocator& a) : binary(std::make_unique<gpu::ShaderBinary>(a)) {}
  std::unique_ptr<gpu::ShaderBinary> binary;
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
  s.stage = gpu::ShaderBackendStage::Vertex;
  s.text = StringView(text.c_str(), text.size());
  c.error = backend.compile(s, options, *c.binary);
  if (c.error == ShaderError::None) {
    const std::vector<uint32_t> w = c.words();
    GpProgramIssue issue;
    const bool valid = check_gp_program(ArrayView<const uint32_t>(w.data(), w.size()), &issue);
    if (!valid) printf("  check_gp_program: %s at %u\n", gp_program_error_name(issue.error), issue.index);
    CHECK(valid);
    CHECK(c.binary->metadata.code_bytes == w.size() * 4 && c.target(gp_target::kInstructionCount) * 16 == w.size() * 4);
    CHECK(c.binary->metadata.stage == gpu::ShaderBackendStage::Vertex);
  }
  return c;
}

const float kScale[3] = {160.0f, -120.0f, 0.5f}, kTranslate[3] = {160.0f, 120.0f, 0.5f};

// The uniform buffer as the device builds it (11.2): CONST rows, the viewport rows, the literal rows of the binary.
std::vector<GpVec4> uniforms(const Compiled& c, const std::vector<GpVec4>& consts) {
  std::vector<GpVec4> u(consts);
  u.resize(c.target(gp_target::kApplicationVec4));
  CHECK(c.target(gp_target::kViewportVec4) == u.size());
  u.push_back(v4(kScale[0], kScale[1], kScale[2], 0));
  u.push_back(v4(kTranslate[0], kTranslate[1], kTranslate[2], 0));
  std::vector<GpVec4> literal(c.target(gp_target::kConstantVec4));
  CHECK(c.binary->uniforms.count() == literal.size() * 4 && c.binary->metadata.uniform_count == literal.size() * 4);
  for (const gpu::ShaderUniform& x : c.binary->uniforms) {
    CHECK(x.kind == gpu::ShaderUniform::Kind::Literal);
    if (x.index < literal.size()) literal[x.index][x.component] = f_of(x.bits);
  }
  u.insert(u.end(), literal.begin(), literal.end());
  CHECK(u.size() == c.target(gp_target::kUniformVec4));
  return u;
}

// ------------------------------------------------------------------------------------------------------------------ the reference

struct Reference {
  std::vector<GpVec4> outputs;
};

GpVec4 fetch(const gcn::TgsiShader& s, const gcn::TgsiSrc& src, const std::vector<GpVec4>& temps, const std::vector<GpVec4>& outs,
             const std::vector<GpVec4>& attrs, const std::vector<GpVec4>& consts) {
  GpVec4 base;
  switch (src.file) {
    case gcn::TgsiFile::Temp: base = temps[src.index]; break;
    case gcn::TgsiFile::Out: base = outs[src.index]; break;
    case gcn::TgsiFile::In: base = attrs[src.index]; break;
    case gcn::TgsiFile::Const: base = consts[src.index]; break;
    case gcn::TgsiFile::Imm:
      for (uint32_t c = 0; c < 4; ++c) base[c] = s.immediates.get(src.index)->value[c];
      break;
    default: break;
  }
  GpVec4 v;
  for (uint32_t c = 0; c < 4; ++c) {
    float x = base[src.swizzle[c]];
    if (src.absolute) x = fabsf(x);
    if (src.negate) x = -x;
    v[c] = x;
  }
  return v;
}

Reference interpret(const std::string& text, const std::vector<GpVec4>& attrs, const std::vector<GpVec4>& consts) {
  gcn::TgsiShader s(*g_arena);
  const char* error = nullptr;
  uint32_t line = 0;
  Reference r;
  if (!gcn::parse_tgsi(*g_arena, StringView(text.c_str(), text.size()), &s, &error, &line)) {
    printf("  reference parse failed: %s (line %u)\n", error, line);
    ++g_failed;
    return r;
  }
  std::vector<GpVec4> temps(s.temps), outs(s.outputs);
  struct Level {
    bool parent, cond;
  };
  std::vector<Level> stack;
  bool active = true;
  for (const gcn::TgsiInst& in : s.instructions) {
    if (in.op == gcn::TgsiOp::End) break;
    GpVec4 a, b, c;
    if (in.src_count > 0) a = fetch(s, in.src[0], temps, outs, attrs, consts);
    if (in.src_count > 1) b = fetch(s, in.src[1], temps, outs, attrs, consts);
    if (in.src_count > 2) c = fetch(s, in.src[2], temps, outs, attrs, consts);
    if (in.op == gcn::TgsiOp::If) {
      stack.push_back({active, a[0] != 0.0f});
      active = active && a[0] != 0.0f;
      continue;
    }
    if (in.op == gcn::TgsiOp::Else) {
      active = stack.back().parent && !stack.back().cond;
      continue;
    }
    if (in.op == gcn::TgsiOp::EndIf) {
      active = stack.back().parent;
      stack.pop_back();
      continue;
    }
    GpVec4 d;
    for (uint32_t k = 0; k < 4; ++k) {
      const float x = a[k], y = b[k], z = c[k];
      float v = 0;
      switch (in.op) {
        case gcn::TgsiOp::Mov: v = x; break;
        case gcn::TgsiOp::Abs: v = fabsf(x); break;
        case gcn::TgsiOp::Neg: v = -x; break;
        case gcn::TgsiOp::Add: v = x + y; break;
        case gcn::TgsiOp::Sub: v = x - y; break;
        case gcn::TgsiOp::Mul: v = x * y; break;
        case gcn::TgsiOp::Mad: v = x * y + z; break;
        case gcn::TgsiOp::Div: v = x / y; break;
        case gcn::TgsiOp::Lrp: v = x * y + (1 - x) * z; break;
        case gcn::TgsiOp::Max: v = x > y ? x : y; break;
        case gcn::TgsiOp::Min: v = x < y ? x : y; break;
        case gcn::TgsiOp::Frc: v = x - floorf(x); break;
        case gcn::TgsiOp::Flr: v = floorf(x); break;
        case gcn::TgsiOp::Ceil: v = ceilf(x); break;
        case gcn::TgsiOp::Trunc: v = truncf(x); break;
        case gcn::TgsiOp::Round: v = floorf(x + 0.5f); break;
        case gcn::TgsiOp::Ssg: v = x > 0 ? 1.0f : x < 0 ? -1.0f : 0.0f; break;
        case gcn::TgsiOp::Rcp: v = 1.0f / a[0]; break;
        case gcn::TgsiOp::Rsq: v = 1.0f / sqrtf(a[0]); break;
        case gcn::TgsiOp::Sqrt: v = sqrtf(a[0]); break;
        case gcn::TgsiOp::Ex2: v = exp2f(a[0]); break;
        case gcn::TgsiOp::Lg2: v = log2f(a[0]); break;
        case gcn::TgsiOp::Pow: v = powf(a[0], b[0]); break;
        case gcn::TgsiOp::Sin: v = sinf(a[0]); break;
        case gcn::TgsiOp::Cos: v = cosf(a[0]); break;
        case gcn::TgsiOp::Dp2: v = a[0] * b[0] + a[1] * b[1]; break;
        case gcn::TgsiOp::Dp3: v = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; break;
        case gcn::TgsiOp::Dp4: v = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]; break;
        case gcn::TgsiOp::Xpd: {
          const float xp[4] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0], 1.0f};
          v = xp[k];
          break;
        }
        case gcn::TgsiOp::Cmp: v = x < 0 ? y : z; break;
        case gcn::TgsiOp::Seq: v = x == y ? 1.0f : 0.0f; break;
        case gcn::TgsiOp::Sne: v = x != y ? 1.0f : 0.0f; break;
        case gcn::TgsiOp::Sge: v = x >= y ? 1.0f : 0.0f; break;
        case gcn::TgsiOp::Slt: v = x < y ? 1.0f : 0.0f; break;
        case gcn::TgsiOp::Sgt: v = x > y ? 1.0f : 0.0f; break;
        case gcn::TgsiOp::Sle: v = x <= y ? 1.0f : 0.0f; break;
        default: printf("  reference: unknown op\n"); ++g_failed; break;
      }
      if (in.dst.saturate) v = v < 0 ? 0 : v > 1 ? 1 : v;
      d[k] = v;
    }
    if (!active) continue;
    GpVec4& dst = in.dst.file == gcn::TgsiFile::Out ? outs[in.dst.index] : temps[in.dst.index];
    for (uint32_t k = 0; k < 4; ++k)
      if (in.dst.mask & (1u << k)) dst[k] = d[k];
  }
  r.outputs = outs;
  return r;
}

// Compiles and runs `text` on the model for one vertex, then compares every output with the reference. OUT[0] is POSITION.
bool run_and_compare(const std::string& text, const std::vector<GpVec4>& attrs, const std::vector<GpVec4>& consts, float tolerance = 1e-3f,
                     bool quiet = false) {
  const Compiled c = compile(text);
  if (c.error != ShaderError::None) {
    printf("  compile failed: %s (%s)\n%s", gpu::shader_error_name(c.error), c.binary->message, text.c_str());
    return false;
  }
  GpVertexInputs in;
  in.attributes = attrs;
  in.uniforms = uniforms(c, consts);
  const GpVertexResult r = GpShaderModel::run(c.words(), in);
  if (!r.ok) {
    printf("  model: %s at instruction %u\n%s", r.error, r.at, text.c_str());
    return false;
  }
  const Reference ref = interpret(text, attrs, consts);
  bool ok = true;
  for (uint32_t o = 0; o < c.binary->metadata.output_count && o < ref.outputs.size(); ++o) {
    const gpu::ShaderLink& l = c.binary->metadata.outputs[o];
    GpVec4 expected = ref.outputs[o];
    uint32_t components = 4;
    if (l.semantic == gcn::TgsiSemantic::Position) {
      const float w = 1.0f / expected[3];
      expected = v4(expected[0] * w * kScale[0] + kTranslate[0], expected[1] * w * kScale[1] + kTranslate[1], expected[2] * w * kScale[2] + kTranslate[2], w);
    } else if (l.semantic == gcn::TgsiSemantic::PointSize) {
      components = 1;
    }
    const uint32_t loc = l.location;
    if (loc >= 16 || (r.written[loc] & ((1u << components) - 1)) != (1u << components) - 1) {
      if (!quiet) printf("  output %u (location %u) not stored\n", o, loc);
      ok = false;
      continue;
    }
    for (uint32_t k = 0; k < components; ++k) {
      if (!near(r.varyings[loc][k], expected[k], tolerance)) {
        if (!quiet) printf("  output %u.%c: got %.7g, expected %.7g\n", o, "xyzw"[k], r.varyings[loc][k], expected[k]);
        ok = false;
      }
    }
  }
  if (!ok && !quiet) printf("%s", text.c_str());
  return ok;
}

const std::vector<GpVec4> kAttrs = {v4(1.5f, -2.25f, 0.75f, 2.0f), v4(-0.5f, 3.0f, 0.75f, -6.0f), v4(0.3f, 0.6f, 1.7f, 4.5f), v4(0.0f, -0.0f, 2.5f, -1.25f)};
const std::vector<GpVec4> kConsts = {v4(0.25f, -1.0f, 8.0f, 0.5f), v4(2.0f, 3.0f, -4.0f, 1.0f), v4(10.0f, 20.0f, 30.0f, 40.0f), v4(0.125f, 0.0625f, 0.03125f, 2.0f)};

const char* kHead = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL IN[3]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..3]\nDCL TEMP[0..7]\n"
                    "IMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] FLT32 {3.0, 0.25, 100.0, -7.5}\n";

// `body` computes OUT[1]; the position is IN[0].
void expect(const std::string& body, int line, const std::vector<GpVec4>& attrs = kAttrs, float tolerance = 1e-3f) {
  const std::string text = std::string(kHead) + "0: MOV OUT[0], IN[0]\n" + body + "99: END\n";
  if (!run_and_compare(text, attrs, kConsts, tolerance)) {
    printf("FAILED line %d\n", line);
    ++g_failed;
  }
}

// ------------------------------------------------------------------------------------------------------------------ tests

// The model's rules, on programs written by hand: a schedule that breaks one cannot pass the compiler tests.
void test_model_rules() {
  using namespace gp_isa;
  auto program = [](const std::vector<GpInstruction>& list) {
    std::vector<uint32_t> w(list.size() * 4);
    for (size_t i = 0; i < list.size(); ++i) list[i].encode(&w[i * 4]);
    return w;
  };
  GpVertexInputs in;
  in.attributes = {v4(2, 3, 4, 5)};
  in.uniforms = {v4(0, 1, 0.5f, 7)};
  auto mov_attr_to_reg = []() {
    GpInstruction i = GpInstruction::empty();
    CHECK(i.set(Field::Register0Attribute, 1) && i.set(Field::Register0Addr, 0));
    CHECK(i.set(Field::Acc0Src0, src::kAttribX) && i.set(Field::Acc0Src1, src::kIdent) && i.set(Field::Acc0Src1Neg, 1));
    CHECK(i.set(Field::Store0SrcX, store_src::kAcc0) && i.set(Field::Store0Addr, 3));
    return i;
  };
  auto read_reg_to_varying = []() {
    GpInstruction i = GpInstruction::empty();
    CHECK(i.set(Field::Register1Addr, 3) && i.set(Field::Mul0Src0, src::kRegisterX) && i.set(Field::Mul0Src1, src::kIdent));
    CHECK(i.set(Field::Store0SrcX, store_src::kMul0) && i.set(Field::Store0Varying, 1) && i.set(Field::Store0Addr, 1));
    return i;
  };
  const GpInstruction e = GpInstruction::empty();
  // Visible three instructions later, not two.
  GpVertexResult r = GpShaderModel::run(program({mov_attr_to_reg(), e, e, read_reg_to_varying()}), in);
  CHECK(r.ok && r.varyings[1][0] == 2.0f && r.written[1] == 1);
  r = GpShaderModel::run(program({mov_attr_to_reg(), e, read_reg_to_varying()}), in);
  CHECK(!r.ok && r.at == 2 && strstr(r.error, "visible"));
  // One-back and two-back sources; a result of an idle unit.
  GpInstruction fwd = GpInstruction::empty();
  CHECK(fwd.set(Field::Acc1Src0, src::kP2Acc0) && fwd.set(Field::Acc1Src1, src::kIdent) && fwd.set(Field::Store1SrcZ, store_src::kAcc1) &&
        fwd.set(Field::Store1Varying, 1) && fwd.set(Field::Store1Addr, 2));
  r = GpShaderModel::run(program({mov_attr_to_reg(), e, fwd, e, e}), in);
  CHECK(r.ok && r.varyings[2][2] == 2.0f);
  r = GpShaderModel::run(program({mov_attr_to_reg(), fwd, e, e}), in);   // two back reaches before the program
  CHECK(!r.ok && r.at == 1);
  GpInstruction idle = fwd;
  CHECK(idle.set(Field::Acc1Src0, src::kP1Mul0));
  r = GpShaderModel::run(program({mov_attr_to_reg(), idle, e, e}), in);
  CHECK(!r.ok && strstr(r.error, "did nothing"));
  // Select with a condition other than 0/1.
  GpInstruction sel = GpInstruction::empty();
  CHECK(sel.set(Field::MulOp, mul_op::kSelect) && sel.set(Field::LoadAddr, 0) && sel.set(Field::Mul0Src0, src::kLoadX) && sel.set(Field::Mul0Src1, src::kLoadZ) &&
        sel.set(Field::Mul1Src0, src::kLoadY));
  r = GpShaderModel::run(program({sel}), in);
  CHECK(!r.ok && strstr(r.error, "select"));
  CHECK(sel.set(Field::Mul0Src1, src::kLoadY) && sel.set(Field::Store0SrcX, store_src::kMul0) && sel.set(Field::Store0Varying, 1));
  r = GpShaderModel::run(program({sel}), in);
  CHECK(r.ok && r.varyings[0][0] == 1.0f);   // condition 1: the true value (load y = 1)
  // The transcendental sequence: rcp(load w = 7), its result two instructions after complex1.
  GpInstruction n0 = GpInstruction::empty(), n1 = GpInstruction::empty(), n3 = GpInstruction::empty();
  CHECK(n0.set(Field::LoadAddr, 0) && n0.set(Field::Acc0Src0, src::kLoadW) && n0.set(Field::Acc0Src1, src::kIdent) && n0.set(Field::Acc0Src1Neg, 1));
  GpInstruction c0 = GpInstruction::empty();
  CHECK(c0.set(Field::ComplexOp, complex_op::kRcp) && c0.set(Field::ComplexSrc, src::kP1Acc0) && c0.set(Field::MulOp, mul_op::kComplex2) &&
        c0.set(Field::Mul0Src0, src::kP1Acc0) && c0.set(Field::Mul0Src1, src::kP1Acc0) && c0.set(Field::Mul1Src0, src::kP1Acc0) &&
        c0.set(Field::Mul1Src1, src::kP1Acc0));
  CHECK(n1.set(Field::MulOp, mul_op::kComplex1) && n1.set(Field::Mul0Src0, src::kP1Complex) && n1.set(Field::Mul0Src1, src::kP1Mul0) &&
        n1.set(Field::Mul1Src0, src::kP2Acc0) && n1.set(Field::Mul1Src1, src::kP1Mul1));
  CHECK(n3.set(Field::PassSrc, src::kP2Mul0) && n3.set(Field::Store0SrcY, store_src::kPass) && n3.set(Field::Store0Varying, 1) && n3.set(Field::Store0Addr, 4));
  r = GpShaderModel::run(program({n0, c0, n1, e, n3}), in);
  CHECK(r.ok && near(r.varyings[4][1], 1.0f / 7.0f, 1e-6f));
  GpInstruction early = n3;
  CHECK(early.set(Field::PassSrc, src::kP1Mul0));
  r = GpShaderModel::run(program({n0, c0, n1, early}), in);
  CHECK(!r.ok && strstr(r.error, "one instruction later"));
  GpInstruction stored = n1;
  CHECK(stored.set(Field::Store0SrcX, store_src::kMul0));
  r = GpShaderModel::run(program({n0, c0, stored}), in);
  CHECK(!r.ok && strstr(r.error, "complex1"));
  GpInstruction wrong_x = n1;
  CHECK(wrong_x.set(Field::Mul1Src0, src::kIdent));   // the previous complex result, not x
  r = GpShaderModel::run(program({n0, c0, wrong_x, e, n3}), in);
  CHECK(!r.ok);
  // exp2 without preexp2, log2 used without postlog2.
  GpInstruction e2 = c0;
  CHECK(e2.set(Field::ComplexOp, complex_op::kExp2));
  r = GpShaderModel::run(program({n0, e2, n1, e, n3}), in);
  CHECK(!r.ok && strstr(r.error, "kind"));
  GpInstruction l2 = c0;
  CHECK(l2.set(Field::ComplexOp, complex_op::kLog2));
  r = GpShaderModel::run(program({n0, l2, n1, e, n3}), in);
  CHECK(!r.ok && strstr(r.error, "kind"));
  GpInstruction post = n3;
  CHECK(post.set(Field::PassOp, pass_op::kPostlog2));
  r = GpShaderModel::run(program({n0, l2, n1, e, post}), in);
  CHECK(r.ok && near(r.varyings[4][1], log2f(7.0f), 1e-6f));
}

void test_operations() {
  expect("1: ADD OUT[1], IN[1], IN[2]\n", __LINE__);
  expect("1: SUB OUT[1], IN[1], -IN[2].wzyx\n", __LINE__);
  expect("1: MUL OUT[1], IN[1], CONST[1]\n", __LINE__);
  expect("1: MAD OUT[1], IN[1], CONST[1], CONST[2]\n", __LINE__);
  expect("1: MAD OUT[1], IN[1], -CONST[1].yxzw, IN[3]\n", __LINE__);
  expect("1: MOV OUT[1], |IN[1]|\n", __LINE__);
  expect("1: MOV OUT[1], -|IN[1]|\n", __LINE__);
  expect("1: ABS OUT[1], IN[3]\n", __LINE__);
  expect("1: NEG OUT[1], IN[1]\n", __LINE__);
  expect("1: MAX OUT[1], IN[1], IN[2]\n", __LINE__);
  expect("1: MIN OUT[1], IN[1], -IN[2]\n", __LINE__);
  expect("1: SLT OUT[1], IN[1], IN[2]\n", __LINE__);
  expect("1: SGE OUT[1], IN[1], IN[1].xxzz\n", __LINE__);
  expect("1: SGT OUT[1], IN[1], IN[2]\n", __LINE__);
  expect("1: SLE OUT[1], IN[1], IN[1].yxzz\n", __LINE__);
  expect("1: SEQ OUT[1], IN[1], IN[1].xxzw\n", __LINE__);
  expect("1: SNE OUT[1], IN[1], IN[1].xxzw\n", __LINE__);
  expect("1: FLR OUT[1], IN[1]\n", __LINE__);
  expect("1: CEIL OUT[1], IN[1]\n", __LINE__);
  expect("1: FRC OUT[1], IN[1]\n", __LINE__);
  expect("1: TRUNC OUT[1], IN[1]\n", __LINE__);
  expect("1: ROUND OUT[1], IN[2]\n", __LINE__);
  expect("1: SSG OUT[1], IN[3]\n", __LINE__);
  expect("1: RCP OUT[1], IN[2].zzzz\n", __LINE__);
  expect("1: RCP OUT[1].xz, -IN[1].yyyy\n", __LINE__);
  expect("1: RSQ OUT[1], IN[2].wwww\n", __LINE__);
  expect("1: SQRT OUT[1], IN[2].zzzz\n", __LINE__);
  expect("1: SQRT OUT[1], IN[3].xxxx\n", __LINE__);   // sqrt(0) = 0
  expect("1: EX2 OUT[1], IN[1].xxxx\n", __LINE__);
  expect("1: EX2 OUT[1], -IN[1].yyyy\n", __LINE__);
  expect("1: LG2 OUT[1], IN[2].wwww\n", __LINE__);
  expect("1: POW OUT[1], IN[2].zzzz, IN[1].xxxx\n", __LINE__);
  expect("1: DIV OUT[1], IN[1], IN[2]\n", __LINE__);
  expect("1: SIN OUT[1], IN[1].xxxx\n", __LINE__, kAttrs, 2e-4f);
  expect("1: COS OUT[1], IN[1].yyyy\n", __LINE__, kAttrs, 2e-4f);
  expect("1: SIN OUT[1], CONST[2].yyyy\n", __LINE__, kAttrs, 2e-4f);   // 20 radians: the range reduction
  expect("1: COS OUT[1], -CONST[2].wwww\n", __LINE__, kAttrs, 2e-4f);
  expect("1: DP2 OUT[1], IN[1], IN[2]\n", __LINE__);
  expect("1: DP3 OUT[1], IN[1], CONST[1]\n", __LINE__);
  expect("1: DP4 OUT[1], IN[1], -IN[2]\n", __LINE__);
  expect("1: XPD OUT[1], IN[1], IN[2]\n", __LINE__);
  expect("1: CMP OUT[1], IN[1], IN[2], IN[3]\n", __LINE__);
  expect("1: LRP OUT[1], IN[2].xxyy, IN[1], CONST[2]\n", __LINE__);
  expect("1: ADD_SAT OUT[1], IN[1], IN[2]\n", __LINE__);
  expect("1: MUL_SAT OUT[1], -IN[1], CONST[3]\n", __LINE__);
  expect("1: MOV OUT[1], IMM[0]\n", __LINE__);
  expect("1: ADD OUT[1], IMM[0], IMM[1]\n", __LINE__);                 // two literal rows: one moved first
  expect("1: MAD OUT[1], CONST[0], CONST[1], CONST[2]\n", __LINE__);   // three CONST rows
  expect("1: MAD OUT[1], IN[0], IN[1], IN[2]\n", __LINE__);            // three attributes
  expect("1: MOV OUT[1].xw, IN[1]\n2: MOV OUT[1].yz, IN[2].wwzz\n", __LINE__);
  expect("1: MOV TEMP[0], IN[1]\n2: MOV TEMP[0].y, IN[2].x\n3: ADD OUT[1], TEMP[0], TEMP[0].wzyx\n", __LINE__);
  expect("1: MUL TEMP[0], IN[1], IN[2]\n2: MAD TEMP[0], TEMP[0], TEMP[0], IN[1]\n3: RCP TEMP[1].x, TEMP[0].xxxx\n4: MUL OUT[1], TEMP[0], TEMP[1].xxxx\n",
         __LINE__);
  expect("1: MOV OUT[1], TEMP[5]\n", __LINE__);   // never written: 0
}

void test_control_flow() {
  expect("1: IF IN[3].xxxx\n2: MOV OUT[1], IN[1]\n3: ELSE\n4: MOV OUT[1], IN[2]\n5: ENDIF\n", __LINE__);
  expect("1: IF IN[1].xxxx\n2: MOV OUT[1], IN[1]\n3: ELSE\n4: MOV OUT[1], IN[2]\n5: ENDIF\n", __LINE__);
  expect("1: MOV OUT[1], IN[2]\n2: IF IN[1].yyyy\n3: MOV OUT[1].xy, IN[1]\n4: IF IN[3].yyyy\n5: MOV OUT[1].x, CONST[0]\n6: ELSE\n7: ADD OUT[1].z, IN[1], IN[1]\n"
         "8: ENDIF\n9: ENDIF\n",
         __LINE__);
  expect("1: SLT TEMP[0], IN[1], IN[2]\n2: IF TEMP[0].yyyy\n3: RCP TEMP[1], IN[1].xxxx\n4: ELSE\n5: MOV TEMP[1], CONST[1]\n6: ENDIF\n7: MOV OUT[1], TEMP[1]\n", __LINE__);
  // NaN is not 0: the IF is taken.
  std::vector<GpVec4> nan_attrs = kAttrs;
  nan_attrs[3][0] = NAN;
  expect("1: IF IN[3].xxxx\n2: MOV OUT[1], IN[1]\n3: ELSE\n4: MOV OUT[1], IN[2]\n5: ENDIF\n", __LINE__, nan_attrs);
}

void test_position_linkage_metadata() {
  // A transform: CONST[0..3] rows of a matrix, gl_Position = M x IN[0]; two varyings and the point size.
  const std::string text =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], GENERIC[3]\nDCL OUT[1], POSITION\nDCL OUT[2], PSIZE\nDCL OUT[3], COLOR\nDCL CONST[0..3]\n"
      "DCL TEMP[0]\nIMM[0] FLT32 {4.0, 1.0, 0.0, 0.0}\n"
      "0: DP4 TEMP[0].x, CONST[0], IN[0]\n1: DP4 TEMP[0].y, CONST[1], IN[0]\n2: DP4 TEMP[0].z, CONST[2], IN[0]\n3: DP4 TEMP[0].w, CONST[3], IN[0]\n"
      "4: MOV OUT[1], TEMP[0]\n5: MOV OUT[0], IN[2]\n6: MOV OUT[2], IMM[0].xxxx\n7: MOV OUT[3], IN[2].wzyx\n8: END\n";
  const std::vector<GpVec4> matrix = {v4(1.5f, 0, 0.25f, 0.1f), v4(0, 2.0f, 0, -0.3f), v4(0.1f, 0.2f, 1.0f, 0.5f), v4(0, 0, 0.5f, 2.0f)};
  const std::vector<GpVec4> attrs = {v4(1, 2, 3, 1), v4(9, 9, 9, 9), v4(0.5f, 0.25f, -0.75f, 1)};
  CHECK(run_and_compare(text, attrs, matrix));
  const Compiled c = compile(text);
  CHECK(c.error == ShaderError::None);
  if (c.error != ShaderError::None) return;
  const gpu::ShaderMetadata& m = c.binary->metadata;
  printf("  transform: %u instructions, %u registers\n", c.target(gp_target::kInstructionCount), m.vector_registers);
  CHECK(c.target(gp_target::kInstructionCount) <= 20);   // 18 when written: the pipeline sources keep the chains short
  // Descriptor order of 11.1: position 0, the varyings 1..n in declaration order, the point size last.
  CHECK(m.output_count == 4);
  CHECK(m.outputs[0].semantic == gcn::TgsiSemantic::Generic && m.outputs[0].semantic_index == 3 && m.outputs[0].location == 1);
  CHECK(m.outputs[1].semantic == gcn::TgsiSemantic::Position && m.outputs[1].location == 0);
  CHECK(m.outputs[2].semantic == gcn::TgsiSemantic::PointSize && m.outputs[2].location == 3);
  CHECK(m.outputs[3].semantic == gcn::TgsiSemantic::Color && m.outputs[3].location == 2);
  CHECK(c.target(gp_target::kVaryingCount) == 2 && c.target(gp_target::kPointSize) == 1);
  // IN[1] is never read.
  CHECK(m.input_count == 3 && m.inputs[0].location == 0 && m.inputs[1].location == gpu::ShaderLink::kNoLocation && m.inputs[2].location == 2);
  CHECK(m.attributes_used == 5 && c.target(gp_target::kAttributeCount) == 3);
  CHECK(m.constant_rows == 4 && c.target(gp_target::kApplicationVec4) == 4 && c.target(gp_target::kViewportVec4) == 4);
  CHECK(c.target(gp_target::kConstantVec4) >= 1 && c.target(gp_target::kUniformVec4) == 6 + c.target(gp_target::kConstantVec4));
  CHECK(m.code_alignment == 16 && m.vector_registers == c.target(gp_target::kRegistersUsed) && m.vector_registers <= 16);
  // The literal 4.0 is among the literal uniforms, 0 and 1 first (the clamp row).
  bool four = false;
  for (const gpu::ShaderUniform& u : c.binary->uniforms) four |= u.bits == 0x40800000;
  CHECK(four && c.binary->uniforms[0].bits == 0 && c.binary->uniforms[1].bits == 0x3F800000);
  // Prefetch: the last instruction that loads an attribute.
  const std::vector<uint32_t> w = c.words();
  uint32_t last_attribute = 0;
  for (uint32_t i = 0; i < w.size() / 4; ++i)
    if (GpInstruction::decode(&w[i * 4]).get(Field::Register0Attribute)) last_attribute = i;
  CHECK(c.target(gp_target::kPrefetch) == last_attribute && last_attribute > 0);
  // No register store in the last two instructions.
  for (uint32_t i = static_cast<uint32_t>(w.size() / 4) - 2; i < w.size() / 4; ++i) {
    const GpInstruction ins = GpInstruction::decode(&w[i * 4]);
    CHECK((ins.get(Field::Store0SrcX) == gp_isa::store_src::kNone && ins.get(Field::Store0SrcY) == gp_isa::store_src::kNone) || ins.get(Field::Store0Varying));
    CHECK((ins.get(Field::Store1SrcZ) == gp_isa::store_src::kNone && ins.get(Field::Store1SrcW) == gp_isa::store_src::kNone) || ins.get(Field::Store1Varying));
  }
  // Without attributes at all.
  const Compiled none = compile("VERT\nDCL OUT[0], POSITION\nIMM[0] FLT32 {1.0, 2.0, 3.0, 4.0}\n0: MOV OUT[0], IMM[0]\n1: END\n");
  CHECK(none.error == ShaderError::None && none.target(gp_target::kAttributeCount) == 0 && none.target(gp_target::kPrefetch) == 0);
  CHECK(run_and_compare("VERT\nDCL OUT[0], POSITION\nIMM[0] FLT32 {1.0, 2.0, 3.0, 4.0}\n0: MOV OUT[0], IMM[0]\n1: END\n", {}, {}));
  // Twelve varyings is the limit.
  std::string twelve = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n";
  for (uint32_t i = 1; i <= 12; ++i) twelve += "DCL OUT[" + std::to_string(i) + "], GENERIC[" + std::to_string(i) + "]\n";
  twelve += "0: MOV OUT[0], IN[0]\n";
  for (uint32_t i = 1; i <= 12; ++i) twelve += std::to_string(i) + ": MUL OUT[" + std::to_string(i) + "], IN[0], IN[0].wzyx\n";
  CHECK(run_and_compare(twelve + "20: END\n", {v4(1, 2, 3, 4)}, {}));
}

uint32_t g_seed = 0x1234567u;
uint32_t rnd() {
  g_seed ^= g_seed << 13, g_seed ^= g_seed >> 17, g_seed ^= g_seed << 5;
  return g_seed;
}
float rndf() { return static_cast<float>(static_cast<int32_t>(rnd() % 4001) - 2000) / 1000.0f; }

std::string random_source() {
  std::string s;
  const uint32_t m = rnd() % 8;
  if (m == 0) s += "-";
  const bool abs = rnd() % 10 == 0;
  if (abs) s += "|";
  switch (rnd() % 4) {
    case 0: s += "IN[" + std::to_string(rnd() % 4) + "]"; break;
    case 1: s += "CONST[" + std::to_string(rnd() % 4) + "]"; break;
    case 2: s += "IMM[" + std::to_string(rnd() % 2) + "]"; break;
    default: s += "TEMP[" + std::to_string(rnd() % 6) + "]"; break;
  }
  if (rnd() % 2) {
    s += ".";
    for (uint32_t i = 0; i < 4; ++i) s += "xyzw"[rnd() % 4];
  }
  if (abs) s += "|";
  return s;
}

std::string random_program(uint32_t length) {
  std::string t = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL IN[3]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[1]\nDCL CONST[0..3]\n"
                  "DCL TEMP[0..5]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 0.0}\nIMM[1] FLT32 {3.0, 0.25, 1.5, -0.75}\n";
  static const char* kOps2[] = {"ADD", "SUB", "MUL", "MAX", "MIN", "SLT", "SGE", "DP3", "DP4", "DP2", "SNE"};
  static const char* kOps1[] = {"MOV", "ABS", "NEG"};
  static const char* kOps3[] = {"MAD", "CMP", "LRP"};
  uint32_t n = 0, depth = 0;
  bool else_seen[4] = {};
  auto line = [&](const std::string& s) { t += std::to_string(n++) + ": " + s + "\n"; };
  for (uint32_t i = 0; i < length; ++i) {
    const uint32_t kind = rnd() % 12;
    if (kind == 0 && depth < 3) {
      line("SLT TEMP[5], " + random_source() + ", " + random_source());
      line("IF TEMP[5].xxxx");
      else_seen[++depth] = false;
      continue;
    }
    if (kind == 1 && depth > 0) {
      if (!else_seen[depth] && rnd() % 2) {
        line("ELSE");
        else_seen[depth] = true;
      } else {
        line("ENDIF");
        --depth;
      }
      continue;
    }
    std::string dst = "TEMP[" + std::to_string(rnd() % 5) + "]";
    if (rnd() % 3 == 0) {
      dst += ".";
      for (uint32_t c = 0; c < 4; ++c)
        if (rnd() % 2) dst += "xyzw"[c];
      if (dst.back() == '.') dst += "y";
    }
    const char* sat = rnd() % 8 == 0 ? "_SAT" : "";
    const uint32_t arity = rnd() % 3;
    if (arity == 0) line(std::string(kOps1[rnd() % 3]) + sat + " " + dst + ", " + random_source());
    else if (arity == 1) line(std::string(kOps2[rnd() % 11]) + sat + " " + dst + ", " + random_source() + ", " + random_source());
    else line(std::string(kOps3[rnd() % 3]) + sat + " " + dst + ", " + random_source() + ", " + random_source() + ", " + random_source());
  }
  while (depth-- > 0) line("ENDIF");
  line("MOV OUT[0].xyz, TEMP[" + std::to_string(rnd() % 5) + "]");
  line("ADD OUT[0].w, |TEMP[" + std::to_string(rnd() % 5) + "].x|, IMM[0].yyyy");
  line("MOV OUT[1], TEMP[" + std::to_string(rnd() % 5) + "]");
  line("MOV OUT[2], TEMP[" + std::to_string(rnd() % 5) + "].wzyx");
  line("END");
  return t;
}

void test_random_programs() {
  uint32_t failures = 0;
  for (uint32_t p = 0; p < 400; ++p) {
    const std::string text = random_program(4 + rnd() % 14);
    std::vector<GpVec4> attrs(4), consts(4);
    for (GpVec4& a : attrs)
      for (uint32_t c = 0; c < 4; ++c) a[c] = rndf();
    for (GpVec4& k : consts)
      for (uint32_t c = 0; c < 4; ++c) k[c] = rndf();
    if (!run_and_compare(text, attrs, consts, 2e-3f)) {
      if (++failures <= 3) printf("FAILED random program %u\n", p);
    }
  }
  CHECK_EQ(failures, 0);
}

void test_limits() {
  // 100 values that all stay live until a second chain reads them after the first has summed them: more than the 64 register components.
  std::string big = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL CONST[0..49]\nDCL TEMP[0..101]\n";
  uint32_t n = 0;
  auto line = [&](const std::string& s) { big += std::to_string(n++) + ": " + s + "\n"; };
  for (uint32_t i = 0; i < 100; ++i) line("MUL TEMP[" + std::to_string(i) + "].x, IN[" + std::to_string(i % 2) + "].x, CONST[" + std::to_string(i / 2) + "]." + "xy"[i % 2]);
  line("MOV TEMP[100].x, TEMP[0].x");
  for (uint32_t i = 1; i < 100; ++i) line("ADD TEMP[100].x, TEMP[100].x, TEMP[" + std::to_string(i) + "].x");
  line("MOV TEMP[101].x, TEMP[100].x");
  for (uint32_t i = 0; i < 100; ++i) line("MUL TEMP[101].x, TEMP[101].x, TEMP[" + std::to_string(i) + "].x");
  line("MOV OUT[0], TEMP[101].xxxx");
  line("END");
  Compiled c = compile(big);
  CHECK(c.error == ShaderError::TooLarge && strstr(c.binary->message, "64"));
  // The same with 40 values fits.
  std::string fits = "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..19]\nDCL TEMP[0..41]\n";
  n = 0;
  auto fline = [&](const std::string& s) { fits += std::to_string(n++) + ": " + s + "\n"; };
  for (uint32_t i = 0; i < 40; ++i) fline("MUL TEMP[" + std::to_string(i) + "].x, IN[" + std::to_string(i % 2) + "].x, CONST[" + std::to_string(i / 2) + "]." + "xy"[i % 2]);
  fline("MOV TEMP[40].x, TEMP[0].x");
  for (uint32_t i = 1; i < 40; ++i) fline("ADD TEMP[40].x, TEMP[40].x, TEMP[" + std::to_string(i) + "].x");
  fline("MOV TEMP[41].x, TEMP[40].x");
  for (uint32_t i = 0; i < 40; ++i) fline("MAD TEMP[41].x, TEMP[41].x, IMM[0].xxxx, TEMP[" + std::to_string(i) + "].x");
  fline("MOV OUT[0], IN[0]");
  fline("MOV OUT[1], TEMP[41].xxxx");
  fline("END");
  fits.insert(fits.find("0: MUL"), "IMM[0] FLT32 {0.5, 0.5, 0.5, 0.5}\n");
  std::vector<GpVec4> consts(20);
  for (uint32_t i = 0; i < 20; ++i) consts[i] = v4(0.1f * i, -0.05f * i, 0, 0);
  CHECK(run_and_compare(fits, {v4(1.25f, 0.5f, 0, 1), v4(-0.75f, 2, 0, 1)}, consts));
  // A dependent chain longer than 512 instructions.
  std::string chain = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0]\n0: MOV TEMP[0], IN[0]\n";
  for (uint32_t i = 1; i < 600; ++i) chain += std::to_string(i) + ": ADD TEMP[0].x, TEMP[0].x, IN[0].yyyy\n";
  chain += "600: MOV OUT[0], TEMP[0]\n601: END\n";
  c = compile(chain);
  CHECK(c.error == ShaderError::TooLarge && strstr(c.binary->message, "512"));
  // max_code_bytes.
  gpu::ShaderOptions small;
  small.max_code_bytes = 32;
  c = compile(std::string(kHead) + "0: MOV OUT[0], IN[0]\n1: DP4 OUT[1], IN[1], CONST[0]\n2: END\n", small);
  CHECK(c.error == ShaderError::TooLarge && strstr(c.binary->message, "max_code_bytes"));
  // (The 304-row uniform limit cannot be reached from the parsed form: 64 CONST rows, the viewport and at most 128 immediates of four
  // literals each are 195 rows.)
}

void test_refusals_and_backend() {
  auto refused = [](const std::string& text, ShaderError error) {
    const Compiled c = compile(text);
    const bool ok = c.error == error && c.binary->message[0] != 0;
    if (!ok) printf("  got %s (%s)\n", gpu::shader_error_name(c.error), c.binary->message);
    return ok;
  };
  const std::string h = kHead;
  CHECK(refused(h + "0: UADD OUT[1], IN[0], IN[1]\n1: MOV OUT[0], IN[0]\n2: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: F2I OUT[1], IN[0]\n1: MOV OUT[0], IN[0]\n2: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: UIF IN[0].xxxx\n1: ENDIF\n2: END\n", ShaderError::Unsupported));
  CHECK(refused("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL SAMP[0]\n0: TEX OUT[0], IN[0], SAMP[0], 2D\n1: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: KILL_IF IN[0]\n1: MOV OUT[0], IN[0]\n2: END\n", ShaderError::Unsupported));
  CHECK(refused("VERT\nDCL IN[0], INSTANCEID\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused("VERT\nDCL IN[0], VERTEXID\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], FACE\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused("VERT\nDCL IN[0]\nDCL OUT[0]\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused("VERT\nDCL IN[0]\nDCL OUT[0], GENERIC[0]\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported));   // no POSITION
  CHECK(refused("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], PSIZE\nDCL OUT[2], PSIZE\n0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::Unsupported));
  std::string thirteen = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n";
  for (uint32_t i = 1; i <= 13; ++i) thirteen += "DCL OUT[" + std::to_string(i) + "], GENERIC[" + std::to_string(i) + "]\n";
  CHECK(refused(thirteen + "0: MOV OUT[0], IN[0]\n1: END\n", ShaderError::TooLarge));
  CHECK(refused(h + "0: MOV OUT[0], IN[5]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: MOV OUT[0], TEMP[9]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: MOV OUT[0], CONST[4]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: MOV OUT[0], IMM[7]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: MOV OUT[5], IN[0]\n1: END\n", ShaderError::Unsupported));
  CHECK(refused(h + "0: ELSE\n1: END\n", ShaderError::Parse));
  CHECK(refused(h + "0: ENDIF\n1: END\n", ShaderError::Parse));
  CHECK(refused(h + "0: IF IN[0].xxxx\n1: ELSE\n2: ELSE\n3: ENDIF\n4: MOV OUT[0], IN[0]\n5: END\n", ShaderError::Parse));
  CHECK(refused(h + "0: IF IN[0].xxxx\n1: MOV OUT[0], IN[0]\n2: END\n", ShaderError::Parse));
  CHECK(refused("VERT\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0\n1: END\n", ShaderError::Parse));

  MaliUtgardShaderBackend backend(*g_arena);
  CHECK(backend.supports(gpu::ShaderBackendStage::Vertex) && backend.supports(gpu::ShaderBackendStage::Fragment) &&
        !backend.supports(gpu::ShaderBackendStage::Compute) && !backend.supports(gpu::ShaderBackendStage::Geometry));
  gpu::ShaderBinary b(*g_arena);
  gpu::ShaderSource s;
  s.stage = gpu::ShaderBackendStage::Compute;
  const std::string vs = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n";
  s.text = StringView(vs.c_str(), vs.size());
  CHECK(backend.compile(s, gpu::ShaderOptions(), b) == ShaderError::BadArgument);
  s.stage = gpu::ShaderBackendStage::Fragment;
  CHECK(backend.compile(s, gpu::ShaderOptions(), b) == ShaderError::BadArgument);   // a vertex program as a fragment one
  s.stage = gpu::ShaderBackendStage::Vertex;
  CHECK(backend.compile(s, gpu::ShaderOptions(), b) == ShaderError::None && b.code.size() >= 16);
  const std::string fs = "FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n";
  s.text = StringView(fs.c_str(), fs.size());
  CHECK(backend.compile(s, gpu::ShaderOptions(), b) == ShaderError::BadArgument);   // a fragment program as a vertex one
  // The parsed form, and compile_gp_tgsi directly (a fragment program refused).
  gcn::TgsiShader parsed(*g_arena), frag(*g_arena);
  const char* error = nullptr;
  uint32_t line = 0;
  CHECK(gcn::parse_tgsi(*g_arena, StringView(vs.c_str(), vs.size()), &parsed, &error, &line));
  CHECK(gcn::parse_tgsi(*g_arena, StringView(fs.c_str(), fs.size()), &frag, &error, &line));
  s.parsed = &parsed;
  CHECK(backend.compile(s, gpu::ShaderOptions(), b) == ShaderError::None);
  CHECK(compile_gp_tgsi(*g_arena, parsed, gpu::ShaderOptions(), b) == ShaderError::None);
  CHECK(compile_gp_tgsi(*g_arena, frag, gpu::ShaderOptions(), b) == ShaderError::BadArgument);

  // Memory failure at every allocation: an error, nothing kept.
  const uint64_t heap = g_arena->live_heap_allocations();
  const std::string text = h + "0: SLT TEMP[0], IN[0].xxxx, CONST[0].xxxx\n1: IF TEMP[0].xxxx\n2: DIV TEMP[1], IN[0], IN[1]\n3: ELSE\n4: SIN TEMP[1], IN[1].xxxx\n"
                               "5: ENDIF\n6: MOV OUT[0], TEMP[1]\n7: LG2 OUT[1], IN[2].wwww\n8: END\n";
  bool done = false;
  for (uint32_t n = 0; n < 4000 && !done; ++n) {
    gpu::ShaderBinary out(*g_arena);
    gpu::ShaderSource src;
    src.stage = gpu::ShaderBackendStage::Vertex;
    src.text = StringView(text.c_str(), text.size());
    g_arena->fail_after(n);
    const ShaderError e = backend.compile(src, gpu::ShaderOptions(), out);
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
  test_model_rules();
  test_operations();
  test_control_flow();
  test_position_linkage_metadata();
  test_random_programs();
  test_limits();
  test_refusals_and_backend();
  CHECK_EQ(arena.live_heap_allocations(), heap);
  if (g_failed) {
    printf("MaliUtgardGpCompilerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardGpCompilerTest: all passed\n");
  return 0;
}
