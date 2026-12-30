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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenIsa.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStateRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_evergreen {

using gpu::ShaderBackendStage;
using gpu::ShaderError;
using isa::AluInst;
using isa::AluOp;
using isa::AluSlots;
using isa::AluSrc;
using isa::IsaStatus;

namespace {

constexpr uint32_t kOneOverTwoPi = 0x3E22F983;   // 1 / (2 pi), the IEEE single bit pattern
constexpr uint32_t kOnePointFive = 0x3FC00000;   // 1.5
constexpr uint8_t kMaskX = 1, kMaskY = 2, kMaskZ = 4, kMaskW = 8, kMaskAll = 15;

uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t component) {
  // TgsiParse keeps the components as `float`; read them as bytes (four 4-byte values without padding, little-endian on every
  // target) so that no floating-point register is used.
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  ByteReader reader(bytes.subview((component & 3u) * 4, 4));
  return reader.le32();
}

// A four-component operand: what each channel of an instruction reads.
struct Val {
  AluSrc c[4];
};
Val gpr_val(uint32_t gpr) {
  Val v;
  for (uint32_t c = 0; c < 4; ++c) v.c[c] = AluSrc::gpr(gpr, c);
  return v;
}
Val splat(const AluSrc& s) {
  Val v;
  for (AluSrc& c : v.c) c = s;
  return v;
}
Val swizzled(const Val& v, uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return Val{{v.c[x], v.c[y], v.c[z], v.c[w]}}; }
Val negated(const Val& v) { return Val{{v.c[0].negated(), v.c[1].negated(), v.c[2].negated(), v.c[3].negated()}}; }
bool all_gpr(const Val& v) {
  for (const AluSrc& s : v.c)
    if (s.kind != AluSrc::Kind::Gpr) return false;
  return true;
}
bool has_abs(const Val& v) {
  for (const AluSrc& s : v.c)
    if (s.abs) return true;
  return false;
}
bool refers(const Val& v, uint32_t gpr) {
  for (const AluSrc& s : v.c)
    if (s.kind == AluSrc::Kind::Gpr && s.index == gpr) return true;
  return false;
}

struct Dst {
  uint32_t gpr = 0;
  uint8_t mask = kMaskAll;
  bool clamp = false;
};

const isa::AluOpInfo& op_info(AluOp op) { return isa::kAluOps[static_cast<uint32_t>(op)]; }

bool is_integer_op(gcn::TgsiOp op) {
  switch (op) {
    case gcn::TgsiOp::Useq: case gcn::TgsiOp::Usne: case gcn::TgsiOp::Uslt: case gcn::TgsiOp::Usge: case gcn::TgsiOp::Islt:
    case gcn::TgsiOp::Isge: case gcn::TgsiOp::Uadd: case gcn::TgsiOp::Umul: case gcn::TgsiOp::UmulHi: case gcn::TgsiOp::Umad:
    case gcn::TgsiOp::Ineg: case gcn::TgsiOp::Imax: case gcn::TgsiOp::Imin: case gcn::TgsiOp::Umax: case gcn::TgsiOp::Umin:
    case gcn::TgsiOp::And: case gcn::TgsiOp::Or: case gcn::TgsiOp::Xor: case gcn::TgsiOp::Not: case gcn::TgsiOp::Shl:
    case gcn::TgsiOp::Ushr: case gcn::TgsiOp::Ishr: case gcn::TgsiOp::I2f: case gcn::TgsiOp::U2f: case gcn::TgsiOp::Ucmp:
    case gcn::TgsiOp::Uif:
      return true;
    default:
      return false;
  }
}

class Compiler {
 public:
  Compiler(allocators::IAllocator& allocator, const AmdEvergreenChip& chip, const gcn::TgsiShader& s, const gpu::ShaderOptions& options,
           gpu::ShaderBinary& out)
      : chip_(chip),
        s_(s),
        options_(options),
        out_(out),
        cayman_(chip.cayman_path()),
        asm_(allocator, chip.cayman_path() ? isa::IsaGeneration::Cayman : isa::IsaGeneration::Evergreen, chip.has_vertex_cache(), !s.fragment) {}

  ShaderError run();

 private:
  // --- failures
  bool fail(ShaderError e, const char* message, uint32_t line) {
    if (error_ == ShaderError::None) {
      error_ = e;
      out_.message = message;
      out_.line = line;
    }
    return false;
  }
  bool isa_fail(IsaStatus st) {
    const ShaderError e = st == IsaStatus::OutOfMemory ? ShaderError::OutOfMemory
                          : st == IsaStatus::TooLarge  ? ShaderError::TooLarge
                                                       : ShaderError::Unsupported;
    return fail(e, isa::isa_status_name(st), line_);
  }

  // --- registers
  uint32_t in_gpr(uint32_t i) const { return 1 + i; }
  uint32_t temp_gpr(uint32_t i) const { return 1 + s_.inputs + i; }
  uint32_t out_gpr(uint32_t i) const { return 1 + s_.inputs + s_.temps + i; }
  uint32_t scratch(uint32_t k) const { return 1 + s_.inputs + s_.temps + s_.outputs + k; }
  // S0, S1: lowering steps; X: splits and trans results; T0, T1: texture coordinates; M0..M3: materialised operands; I0..I2:
  // integer source modifiers.
  uint32_t S0() const { return scratch(0); }
  uint32_t S1() const { return scratch(1); }
  uint32_t X() const { return scratch(2); }
  uint32_t T0() const { return scratch(3); }
  uint32_t T1() const { return scratch(4); }
  uint32_t M(uint32_t k) const { return scratch(5 + k); }
  uint32_t I(uint32_t k) const { return scratch(9 + k); }
  static constexpr uint32_t kScratchCount = 12;

  AluSlots slots(AluOp op) const { return cayman_ ? op_info(op).cayman : op_info(op).evergreen; }

  AluInst make(AluOp op, uint32_t gpr, uint32_t chan, bool clamp, const Val* v, uint32_t n) const {
    AluInst in;
    in.op = op;
    in.dst_gpr = static_cast<uint8_t>(gpr);
    in.dst_chan = static_cast<uint8_t>(chan);
    in.clamp = clamp;
    for (uint32_t j = 0; j < n; ++j) in.src[j] = v[j].c[chan];
    return in;
  }

  // --- emission helpers
  bool group(const AluInst* g, uint32_t n) {
    const IsaStatus st = asm_.alu(ArrayView<const AluInst>(g, n));
    return st == IsaStatus::Ok || isa_fail(st);
  }
  bool materialize(Val* v, uint32_t n, uint32_t avoid, bool abs_only = false);
  bool emit_vec(AluOp op, const Dst& d, Val* v, uint32_t n);
  bool scalar_once(AluOp op, const Dst& d, const AluSrc& a, const AluSrc& b, uint32_t n);
  bool scalar_per_comp(AluOp op, const Dst& d, Val* v, uint32_t n);
  bool emit_op(AluOp op, const Dst& d, Val* v, uint32_t n);
  bool mov(const Dst& d, const Val& v) {
    Val t[1] = {v};
    return emit_vec(AluOp::Mov, d, t, 1);
  }
  template <class Build>
  bool attempt(Val* v, uint32_t n, uint32_t avoid, Build build) {
    IsaStatus st = build(v);
    if (st == IsaStatus::Ok) return true;
    if (!isa::isa_status_retryable(st)) [[unlikely]]
      return isa_fail(st);
    if (!materialize(v, n, avoid)) [[unlikely]]
      return false;
    st = build(v);
    return st == IsaStatus::Ok || isa_fail(st);
  }

  // --- TGSI operands
  bool source(const gcn::TgsiInst& in, uint32_t j, Val* out);
  bool dest(const gcn::TgsiInst& in, Dst* out);
  bool instruction(const gcn::TgsiInst& in);
  bool texture(const gcn::TgsiInst& in, const Dst& d);
  bool prologue();
  bool epilogue();
  bool track_constant(uint32_t index) {
    if (index + 1 > constant_rows_) constant_rows_ = index + 1;
    return true;
  }

  const AmdEvergreenChip& chip_;
  const gcn::TgsiShader& s_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  bool cayman_;
  isa::AmdEvergreenAssembler asm_;
  ShaderError error_ = ShaderError::None;
  uint32_t line_ = 0;
  uint32_t constant_rows_ = 0;
  uint32_t samplers_used_ = 0;
  bool discards_ = false;
  uint32_t depth_ = 0;
  bool saw_else_[isa::kMaxFlowDepth] = {};
};

// Moves the operands that are not plain registers (constants, literals, inline values, or any with |x| when `abs_only`) into M
// registers that no operand reads and that are not `avoid`.
bool Compiler::materialize(Val* v, uint32_t n, uint32_t avoid, bool abs_only) {
  bool used[4] = {};
  for (uint32_t k = 0; k < 4; ++k) {
    used[k] = M(k) == avoid;
    for (uint32_t j = 0; j < n; ++j) used[k] |= refers(v[j], M(k));
  }
  for (uint32_t j = 0; j < n; ++j) {
    if (abs_only ? !has_abs(v[j]) : (all_gpr(v[j]) && !has_abs(v[j]))) continue;
    uint32_t k = 0;
    while (k < 4 && used[k]) ++k;
    if (k == 4) [[unlikely]]
      return fail(ShaderError::TooLarge, "out of operand registers", line_);
    used[k] = true;
    if (!mov(Dst{M(k), kMaskAll, false}, v[j])) [[unlikely]]
      return false;
    v[j] = gpr_val(M(k));
  }
  return true;
}

bool Compiler::emit_vec(AluOp op, const Dst& d, Val* v, uint32_t n) {
  if (d.mask == 0) return true;
  // The three-operand form has no absolute-value bits: such an operand is moved first.
  if (op_info(op).sources == 3 && !materialize(v, n, d.gpr, true)) [[unlikely]]
    return false;
  AluInst g[4];
  uint32_t k = 0;
  for (uint32_t c = 0; c < 4; ++c)
    if (d.mask >> c & 1u) g[k++] = make(op, d.gpr, c, d.clamp, v, n);
  IsaStatus st = asm_.alu(ArrayView<const AluInst>(g, k));
  if (st == IsaStatus::Ok) return true;
  if (!isa::isa_status_retryable(st)) [[unlikely]]
    return isa_fail(st);
  // One channel at a time, through X when a source reads the destination register.
  bool overlap = false;
  for (uint32_t j = 0; j < n; ++j) overlap |= refers(v[j], d.gpr);
  const uint32_t target = overlap ? X() : d.gpr;
  bool materialized = false;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(d.mask >> c & 1u)) continue;
    AluInst one = make(op, target, c, overlap ? false : d.clamp, v, n);
    st = asm_.alu(ArrayView<const AluInst>(&one, 1));
    if (st != IsaStatus::Ok && isa::isa_status_retryable(st) && !materialized) {
      if (!materialize(v, n, target)) [[unlikely]]
        return false;
      materialized = true;
      one = make(op, target, c, overlap ? false : d.clamp, v, n);
      st = asm_.alu(ArrayView<const AluInst>(&one, 1));
    }
    if (st != IsaStatus::Ok) [[unlikely]]
      return isa_fail(st);
  }
  if (!overlap) return true;
  Val from[1] = {gpr_val(X())};
  k = 0;
  for (uint32_t c = 0; c < 4; ++c)
    if (d.mask >> c & 1u) g[k++] = make(AluOp::Mov, d.gpr, c, d.clamp, from, 1);
  return group(g, k);
}

// A scalar-unit instruction on one value, its result written to every channel of `d`.
bool Compiler::scalar_once(AluOp op, const Dst& d, const AluSrc& a, const AluSrc& b, uint32_t n) {
  if (d.mask == 0) return true;
  Val v[2] = {splat(a), splat(b)};
  if (slots(op) != AluSlots::Trans) return emit_vec(op, d, v, n);
  if (!cayman_) {
    if (!attempt(v, n, X(), [&](Val* vals) {
          AluInst one = make(op, X(), 0, false, vals, n);
          return asm_.alu(ArrayView<const AluInst>(&one, 1));
        })) [[unlikely]]
      return false;
    return mov(d, splat(AluSrc::gpr(X(), 0)));
  }
  // Cayman (11.10): copies in x, y and z (and w when w is written) with the same sources.
  const uint32_t copies = (d.mask & kMaskW) ? 4 : 3;
  return attempt(v, n, d.gpr, [&](Val* vals) {
    AluInst g[4];
    for (uint32_t c = 0; c < copies; ++c) {
      g[c] = make(op, d.gpr, c, d.clamp, vals, n);
      g[c].write = (d.mask >> c & 1u) != 0;
    }
    return asm_.alu(ArrayView<const AluInst>(g, copies));
  });
}

// A scalar-unit instruction per component: channel c of `d` gets op(v[0].c, v[1].c), through X.
bool Compiler::scalar_per_comp(AluOp op, const Dst& d, Val* v, uint32_t n) {
  if (d.mask == 0) return true;
  const AluSlots kind = slots(op);
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(d.mask >> c & 1u)) continue;
    Val lane[3];
    for (uint32_t j = 0; j < n; ++j) lane[j] = splat(v[j].c[c]);
    const bool ok = attempt(lane, n, X(), [&](Val* vals) {
      AluInst g[4];
      uint32_t count = 1;
      if (!cayman_) {
        g[0] = make(op, X(), c, false, vals, n);
      } else {
        count = kind == AluSlots::Vector4 || c == 3 ? 4u : 3u;
        for (uint32_t k = 0; k < count; ++k) {
          g[k] = make(op, X(), k, false, vals, n);
          g[k].write = k == c;
        }
      }
      return asm_.alu(ArrayView<const AluInst>(g, count));
    });
    if (!ok) [[unlikely]]
      return false;
  }
  return mov(d, gpr_val(X()));
}

// An instruction the way this family runs it: in the vector slots, or per component on the scalar unit.
bool Compiler::emit_op(AluOp op, const Dst& d, Val* v, uint32_t n) {
  const AluSlots kind = slots(op);
  if (kind == AluSlots::Trans || (cayman_ && kind == AluSlots::Vector4 && op_info(op).evergreen == AluSlots::Trans))
    return scalar_per_comp(op, d, v, n);
  return emit_vec(op, d, v, n);
}

bool Compiler::source(const gcn::TgsiInst& in, uint32_t j, Val* out) {
  const gcn::TgsiSrc& s = in.src[j];
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t comp = s.swizzle[c] & 3u;
    AluSrc a;
    switch (s.file) {
      case gcn::TgsiFile::Temp:
        if (s.index >= s_.temps) [[unlikely]]
          return fail(ShaderError::Parse, "TEMP index not declared", in.line);
        a = AluSrc::gpr(temp_gpr(s.index), comp);
        break;
      case gcn::TgsiFile::In:
        if (s.index >= s_.inputs) [[unlikely]]
          return fail(ShaderError::Parse, "IN index not declared", in.line);
        a = AluSrc::gpr(in_gpr(s.index), comp);
        break;
      case gcn::TgsiFile::Out:
        if (s.index >= s_.outputs) [[unlikely]]
          return fail(ShaderError::Parse, "OUT index not declared", in.line);
        a = AluSrc::gpr(out_gpr(s.index), comp);
        break;
      case gcn::TgsiFile::Const:
        if (s.index >= s_.consts) [[unlikely]]
          return fail(ShaderError::Parse, "CONST index not declared", in.line);
        track_constant(s.index);
        a = AluSrc::constant(0, s.index, comp);
        break;
      case gcn::TgsiFile::Imm:
        if (s.index >= s_.immediates.count()) [[unlikely]]
          return fail(ShaderError::Parse, "IMM index not declared", in.line);
        a = AluSrc::literal(immediate_bits(s_.immediates[s.index], comp));
        break;
      default:
        return fail(ShaderError::Parse, "a source register file that cannot be read", in.line);
    }
    out->c[c] = a;
  }
  if (!is_integer_op(in.op)) {
    for (AluSrc& a : out->c) {
      a.abs = s.absolute;
      a.neg = s.negate;
    }
    return true;
  }
  if (!s.negate && !s.absolute) return true;
  // TGSI integer modifiers are integer negation and absolute value (the hardware NEG and ABS bits are the float ones).
  Val x[2] = {splat(AluSrc::zero()), *out};
  const uint32_t reg = I(j);
  if (!emit_vec(AluOp::SubInt, Dst{reg, kMaskAll, false}, x, 2)) [[unlikely]]
    return false;
  if (s.absolute) {
    Val m[2] = {*out, gpr_val(reg)};
    if (!emit_vec(AluOp::MaxInt, Dst{reg, kMaskAll, false}, m, 2)) [[unlikely]]
      return false;
    if (s.negate) {
      Val ng[2] = {splat(AluSrc::zero()), gpr_val(reg)};
      if (!emit_vec(AluOp::SubInt, Dst{reg, kMaskAll, false}, ng, 2)) [[unlikely]]
        return false;
    }
  }
  *out = gpr_val(reg);
  return true;
}

bool Compiler::dest(const gcn::TgsiInst& in, Dst* out) {
  const gcn::TgsiDst& d = in.dst;
  if (d.file == gcn::TgsiFile::Temp) {
    if (d.index >= s_.temps) [[unlikely]]
      return fail(ShaderError::Parse, "TEMP index not declared", in.line);
    out->gpr = temp_gpr(d.index);
  } else if (d.file == gcn::TgsiFile::Out) {
    if (d.index >= s_.outputs) [[unlikely]]
      return fail(ShaderError::Parse, "OUT index not declared", in.line);
    out->gpr = out_gpr(d.index);
  } else [[unlikely]] {
    return fail(ShaderError::Parse, "a destination that is not TEMP or OUT", in.line);
  }
  out->mask = d.mask & kMaskAll;
  out->clamp = d.saturate;
  if (d.saturate && is_integer_op(in.op)) [[unlikely]]
    return fail(ShaderError::Unsupported, "saturate on an integer instruction", in.line);
  return true;
}

bool Compiler::texture(const gcn::TgsiInst& in, const Dst& d) {
  if (in.sampler >= s_.samplers || in.sampler >= gcn::TgsiShader::kMaxSamplers) [[unlikely]]
    return fail(ShaderError::Parse, "SAMP index not declared", in.line);
  samplers_used_ |= 1u << in.sampler;
  const uint8_t target = s_.sampler_target[in.sampler];
  Val coord;
  if (!source(in, 0, &coord)) [[unlikely]]
    return false;
  isa::TexInst t;
  t.resource = in.sampler;
  t.sampler = in.sampler;
  if (in.op == gcn::TgsiOp::Tex) {
    t.op = s_.fragment ? isa::FetchOp::Sample : isa::FetchOp::SampleLz;   // no derivatives outside the pixel shader
  } else if (in.op == gcn::TgsiOp::Txb) {
    if (!s_.fragment) [[unlikely]]
      return fail(ShaderError::Unsupported, "TXB outside the fragment shader (no derivatives)", in.line);
    t.op = isa::FetchOp::SampleLb;
  } else {
    t.op = isa::FetchOp::SampleL;
  }
  const bool plain = all_gpr(coord) && !has_abs(coord) && coord.c[0].index == coord.c[1].index && coord.c[0].index == coord.c[2].index &&
                     coord.c[0].index == coord.c[3].index && !coord.c[0].neg && !coord.c[1].neg && !coord.c[2].neg && !coord.c[3].neg;
  if (target == gcn::TgsiShader::kTargetCubeArray) [[unlikely]]
    return fail(ShaderError::Unsupported, "cube-map array textures", in.line);
  if (target == gcn::TgsiShader::kTargetCube) {
    // CUBE gives (t, s, 2 * major axis, face) for the coordinate (11.10: four vector slots); then s and t are divided by |major|
    // and offset by 1.5, and the face goes to z of the sample (the bias or LOD of TXB/TXL to w).
    static constexpr uint8_t kCube0[4] = {2, 2, 0, 1}, kCube1[4] = {1, 0, 2, 2};
    Val v[1] = {coord};
    const uint32_t t1 = T1();
    if (!attempt(v, 1, t1, [&](Val* vals) {
          AluInst g[4];
          for (uint32_t i = 0; i < 4; ++i) {
            g[i] = make(AluOp::Cube, t1, i, false, vals, 0);
            g[i].src[0] = vals[0].c[kCube0[i]];
            g[i].src[1] = vals[0].c[kCube1[i]];
          }
          return asm_.alu(ArrayView<const AluInst>(g, 4));
        })) [[unlikely]]
      return false;
    if (!scalar_once(AluOp::RecipIeee, Dst{t1, kMaskZ, false}, AluSrc::gpr(t1, 2).absolute(), AluSrc{}, 1)) [[unlikely]]
      return false;
    Val m[3] = {gpr_val(t1), splat(AluSrc::gpr(t1, 2)), splat(AluSrc::literal(kOnePointFive))};
    if (!emit_vec(AluOp::Muladd, Dst{t1, kMaskX | kMaskY, false}, m, 3)) [[unlikely]]
      return false;
    if (in.op != gcn::TgsiOp::Tex && !mov(Dst{t1, kMaskZ, false}, splat(coord.c[3]))) [[unlikely]]
      return false;
    t.src_gpr = static_cast<uint8_t>(t1);
    t.src_sel[0] = 1;
    t.src_sel[1] = 0;
    t.src_sel[2] = 3;
    t.src_sel[3] = 2;
  } else if (target == gcn::TgsiShader::kTarget1DArray || target == gcn::TgsiShader::kTarget2DArray) {
    // The layer is an unnormalised coordinate (R600R700.md 11.10), rounded to the nearest layer.
    const uint32_t layer = target == gcn::TgsiShader::kTarget1DArray ? 1 : 2;
    if (!mov(Dst{T0(), kMaskAll, false}, coord)) [[unlikely]]
      return false;
    Val r[1] = {gpr_val(T0())};
    if (!emit_vec(AluOp::Rndne, Dst{T0(), static_cast<uint8_t>(1u << layer), false}, r, 1)) [[unlikely]]
      return false;
    t.src_gpr = static_cast<uint8_t>(T0());
    t.normalized[layer] = false;
  } else if (plain) {
    t.src_gpr = static_cast<uint8_t>(coord.c[0].index);
    for (uint32_t c = 0; c < 4; ++c) t.src_sel[c] = coord.c[c].chan;
  } else {
    if (!mov(Dst{T0(), kMaskAll, false}, coord)) [[unlikely]]
      return false;
    t.src_gpr = static_cast<uint8_t>(T0());
  }
  const uint32_t into = d.clamp ? X() : d.gpr;
  t.dst_gpr = static_cast<uint8_t>(into);
  for (uint32_t c = 0; c < 4; ++c) t.dst_sel[c] = (d.mask >> c & 1u) ? static_cast<uint8_t>(c) : isa::kSelMasked;
  const IsaStatus st = asm_.tex(t);
  if (st != IsaStatus::Ok) [[unlikely]]
    return isa_fail(st);
  if (d.clamp) return mov(d, gpr_val(X()));
  return true;
}

bool Compiler::instruction(const gcn::TgsiInst& in) {
  line_ = in.line;
  using T = gcn::TgsiOp;
  switch (in.op) {
    case T::End:
      return true;
    case T::If:
    case T::Uif: {
      Val c;
      if (!source(in, 0, &c)) [[unlikely]]
        return false;
      if (depth_ == isa::kMaxFlowDepth) [[unlikely]]
        return fail(ShaderError::TooLarge, "IF nested too deeply", in.line);
      AluInst p;
      p.op = in.op == T::If ? AluOp::PredSetne : AluOp::PredSetneInt;
      p.dst_gpr = static_cast<uint8_t>(X());
      p.write = false;
      p.src[0] = c.c[0];
      p.src[1] = AluSrc::zero();
      p.update_exec_mask = true;
      p.update_pred = true;
      const IsaStatus st = asm_.if_begin(p);
      if (st != IsaStatus::Ok) [[unlikely]]
        return isa_fail(st);
      saw_else_[depth_++] = false;
      return true;
    }
    case T::Else: {
      if (depth_ == 0 || saw_else_[depth_ - 1]) [[unlikely]]
        return fail(ShaderError::Parse, "ELSE without IF", in.line);
      saw_else_[depth_ - 1] = true;
      const IsaStatus st = asm_.if_else();
      return st == IsaStatus::Ok || isa_fail(st);
    }
    case T::EndIf: {
      if (depth_ == 0) [[unlikely]]
        return fail(ShaderError::Parse, "ENDIF without IF", in.line);
      --depth_;
      const IsaStatus st = asm_.if_end();
      return st == IsaStatus::Ok || isa_fail(st);
    }
    case T::Kill: {
      if (!s_.fragment) [[unlikely]]
        return fail(ShaderError::Unsupported, "KILL outside the fragment shader", in.line);
      discards_ = true;
      AluInst k;
      k.op = AluOp::Killgt;
      k.dst_gpr = static_cast<uint8_t>(X());
      k.write = false;
      k.src[0] = AluSrc::one();
      k.src[1] = AluSrc::zero();
      return group(&k, 1);
    }
    case T::KillIf: {
      if (!s_.fragment) [[unlikely]]
        return fail(ShaderError::Unsupported, "KILL_IF outside the fragment shader", in.line);
      discards_ = true;
      Val v[1];
      if (!source(in, 0, &v[0])) [[unlikely]]
        return false;
      return attempt(v, 1, X(), [&](Val* vals) {
        AluInst g[4];
        for (uint32_t c = 0; c < 4; ++c) {
          g[c] = make(AluOp::Killgt, X(), c, false, vals, 0);
          g[c].write = false;
          g[c].src[0] = AluSrc::zero();
          g[c].src[1] = vals[0].c[c];   // kill when 0 > value
        }
        return asm_.alu(ArrayView<const AluInst>(g, 4));
      });
    }
    default:
      break;
  }
  Dst d;
  if (!dest(in, &d)) [[unlikely]]
    return false;
  if (in.op == T::Tex || in.op == T::Txb || in.op == T::Txl) return texture(in, d);
  Val v[3];
  for (uint32_t j = 0; j < in.src_count && j < 3; ++j)
    if (!source(in, j, &v[j])) [[unlikely]]
      return false;
  auto two = [&](AluOp op, uint32_t a, uint32_t b) {
    Val t[2] = {v[a], v[b]};
    return emit_op(op, d, t, 2);
  };
  switch (in.op) {
    case T::Mov: return emit_vec(AluOp::Mov, d, v, 1);
    case T::Abs: { Val a[1] = {v[0]}; for (AluSrc& s : a[0].c) s = s.absolute(); return emit_vec(AluOp::Mov, d, a, 1); }
    case T::Neg: { Val a[1] = {negated(v[0])}; return emit_vec(AluOp::Mov, d, a, 1); }
    case T::Add: return emit_vec(AluOp::Add, d, v, 2);
    case T::Sub: { Val a[2] = {v[0], negated(v[1])}; return emit_vec(AluOp::Add, d, a, 2); }
    case T::Mul: return emit_vec(AluOp::MulIeee, d, v, 2);
    case T::Mad: return emit_vec(AluOp::MuladdIeee, d, v, 3);
    case T::Max: return emit_vec(AluOp::MaxDx10, d, v, 2);
    case T::Min: return emit_vec(AluOp::MinDx10, d, v, 2);
    case T::Frc: return emit_vec(AluOp::Fract, d, v, 1);
    case T::Flr: return emit_vec(AluOp::Floor, d, v, 1);
    case T::Ceil: return emit_vec(AluOp::Ceil, d, v, 1);
    case T::Trunc: return emit_vec(AluOp::Trunc, d, v, 1);
    case T::Round: return emit_vec(AluOp::Rndne, d, v, 1);
    case T::Seq: return two(AluOp::Sete, 0, 1);
    case T::Sne: return two(AluOp::Setne, 0, 1);
    case T::Sge: return two(AluOp::Setge, 0, 1);
    case T::Sgt: return two(AluOp::Setgt, 0, 1);
    case T::Slt: return two(AluOp::Setgt, 1, 0);
    case T::Sle: return two(AluOp::Setge, 1, 0);
    case T::Cmp: { Val a[3] = {v[0], v[2], v[1]}; return emit_vec(AluOp::Cndge, d, a, 3); }   // src0 >= 0 ? src2 : src1
    case T::Lrp: {
      // a * (b - c) + c
      const uint8_t mask = d.mask;
      Val t[2] = {v[1], negated(v[2])};
      if (!emit_vec(AluOp::Add, Dst{S0(), mask, false}, t, 2)) [[unlikely]]
        return false;
      Val m[3] = {v[0], gpr_val(S0()), v[2]};
      return emit_vec(AluOp::MuladdIeee, d, m, 3);
    }
    case T::Ssg: {
      // (x > 0 ? 1 : x), then (-t > 0 ? -1 : t)
      Val a[3] = {v[0], splat(AluSrc::one()), v[0]};
      if (!emit_vec(AluOp::Cndgt, Dst{S0(), d.mask, false}, a, 3)) [[unlikely]]
        return false;
      Val b[3] = {negated(gpr_val(S0())), splat(AluSrc::one().negated()), gpr_val(S0())};
      return emit_vec(AluOp::Cndgt, d, b, 3);
    }
    case T::Dp2:
    case T::Dp3:
    case T::Dp4: {
      const uint32_t used = in.op == T::Dp2 ? 2 : in.op == T::Dp3 ? 3 : 4;
      if (d.mask == 0) return true;
      return attempt(v, 2, d.gpr, [&](Val* vals) {
        AluInst g[4];
        for (uint32_t c = 0; c < 4; ++c) {
          g[c] = make(AluOp::Dot4Ieee, d.gpr, c, d.clamp, vals, 2);
          g[c].write = (d.mask >> c & 1u) != 0;
          if (c >= used) g[c].src[0] = g[c].src[1] = AluSrc::zero();
        }
        return asm_.alu(ArrayView<const AluInst>(g, 4));
      });
    }
    case T::Xpd: {
      // a.yzx * b.zxy - a.zxy * b.yzx
      Val a[2] = {swizzled(v[0], 2, 0, 1, 0), swizzled(v[1], 1, 2, 0, 0)};
      if (!emit_vec(AluOp::MulIeee, Dst{S0(), kMaskX | kMaskY | kMaskZ, false}, a, 2)) [[unlikely]]
        return false;
      Val b[3] = {swizzled(v[0], 1, 2, 0, 0), swizzled(v[1], 2, 0, 1, 0), negated(gpr_val(S0()))};
      if (!emit_vec(AluOp::MuladdIeee, Dst{d.gpr, static_cast<uint8_t>(d.mask & 7u), d.clamp}, b, 3)) [[unlikely]]
        return false;
      return (d.mask & kMaskW) == 0 || mov(Dst{d.gpr, kMaskW, d.clamp}, splat(AluSrc::one()));
    }
    case T::Div: {
      Val r[1] = {v[1]};
      if (!scalar_per_comp(AluOp::RecipIeee, Dst{S1(), d.mask, false}, r, 1)) [[unlikely]]
        return false;
      Val m[2] = {v[0], gpr_val(S1())};
      return emit_vec(AluOp::MulIeee, d, m, 2);
    }
    case T::Rcp: return scalar_once(AluOp::RecipIeee, d, v[0].c[0], AluSrc{}, 1);
    case T::Rsq: return scalar_once(AluOp::RecipsqrtIeee, d, v[0].c[0].absolute(), AluSrc{}, 1);
    case T::Sqrt: return scalar_once(AluOp::SqrtIeee, d, v[0].c[0], AluSrc{}, 1);
    case T::Ex2: return scalar_once(AluOp::ExpIeee, d, v[0].c[0], AluSrc{}, 1);
    case T::Lg2: return scalar_once(AluOp::LogIeee, d, v[0].c[0], AluSrc{}, 1);
    case T::Pow: {
      if (!scalar_once(AluOp::LogIeee, Dst{S0(), kMaskX, false}, v[0].c[0], AluSrc{}, 1)) [[unlikely]]
        return false;
      Val m[2] = {gpr_val(S0()), splat(v[1].c[0])};
      if (!emit_vec(AluOp::Mul, Dst{S0(), kMaskX, false}, m, 2)) [[unlikely]]   // 0 x -inf = 0, so pow(0, 0) = 1
        return false;
      return scalar_once(AluOp::ExpIeee, d, AluSrc::gpr(S0(), 0), AluSrc{}, 1);
    }
    case T::Sin:
    case T::Cos: {
      // Range reduction to [-0.5, 0.5) turns: fract(x / (2 pi) + 0.5) - 0.5.
      Val a[3] = {splat(v[0].c[0]), splat(AluSrc::literal(kOneOverTwoPi)), splat(AluSrc::half())};
      if (!emit_vec(AluOp::Muladd, Dst{S0(), kMaskX, false}, a, 3)) [[unlikely]]
        return false;
      Val f[1] = {gpr_val(S0())};
      if (!emit_vec(AluOp::Fract, Dst{S0(), kMaskX, false}, f, 1)) [[unlikely]]
        return false;
      Val b[3] = {gpr_val(S0()), splat(AluSrc::one()), splat(AluSrc::half().negated())};
      if (!emit_vec(AluOp::Muladd, Dst{S0(), kMaskX, false}, b, 3)) [[unlikely]]
        return false;
      return scalar_once(in.op == T::Sin ? AluOp::Sin : AluOp::Cos, d, AluSrc::gpr(S0(), 0), AluSrc{}, 1);
    }
    // Masks and integers.
    case T::Fseq: return two(AluOp::SeteDx10, 0, 1);
    case T::Fsne: return two(AluOp::SetneDx10, 0, 1);
    case T::Fslt: return two(AluOp::SetgtDx10, 1, 0);
    case T::Fsge: return two(AluOp::SetgeDx10, 0, 1);
    case T::Useq: return two(AluOp::SeteInt, 0, 1);
    case T::Usne: return two(AluOp::SetneInt, 0, 1);
    case T::Uslt: return two(AluOp::SetgtUint, 1, 0);
    case T::Usge: return two(AluOp::SetgeUint, 0, 1);
    case T::Islt: return two(AluOp::SetgtInt, 1, 0);
    case T::Isge: return two(AluOp::SetgeInt, 0, 1);
    case T::Uadd: return two(AluOp::AddInt, 0, 1);
    case T::Umul: return two(AluOp::MulloUint, 0, 1);
    case T::UmulHi: return two(AluOp::MulhiUint, 0, 1);
    case T::Umad: {
      Val m[2] = {v[0], v[1]};
      if (!emit_op(AluOp::MulloUint, Dst{S0(), d.mask, false}, m, 2)) [[unlikely]]
        return false;
      Val a[2] = {gpr_val(S0()), v[2]};
      return emit_vec(AluOp::AddInt, d, a, 2);
    }
    case T::Ineg: { Val a[2] = {splat(AluSrc::zero()), v[0]}; return emit_vec(AluOp::SubInt, d, a, 2); }
    case T::Imax: return two(AluOp::MaxInt, 0, 1);
    case T::Imin: return two(AluOp::MinInt, 0, 1);
    case T::Umax: return two(AluOp::MaxUint, 0, 1);
    case T::Umin: return two(AluOp::MinUint, 0, 1);
    case T::And: return two(AluOp::AndInt, 0, 1);
    case T::Or: return two(AluOp::OrInt, 0, 1);
    case T::Xor: return two(AluOp::XorInt, 0, 1);
    case T::Not: return emit_vec(AluOp::NotInt, d, v, 1);
    case T::Shl: return two(AluOp::LshlInt, 0, 1);
    case T::Ushr: return two(AluOp::LshrInt, 0, 1);
    case T::Ishr: return two(AluOp::AshrInt, 0, 1);
    case T::F2i:
    case T::F2u: {
      // Truncate first: the conversion itself rounds.
      if (!emit_vec(AluOp::Trunc, Dst{S0(), d.mask, false}, v, 1)) [[unlikely]]
        return false;
      Val t[1] = {gpr_val(S0())};
      return emit_op(in.op == T::F2i ? AluOp::FltToInt : AluOp::FltToUint, d, t, 1);
    }
    case T::I2f: return emit_op(AluOp::IntToFlt, d, v, 1);
    case T::U2f: return emit_op(AluOp::UintToFlt, d, v, 1);
    case T::Ucmp: { Val a[3] = {v[0], v[2], v[1]}; return emit_vec(AluOp::CndeInt, d, a, 3); }   // src0 == 0 ? src2 : src1
    default:
      return fail(ShaderError::Unsupported, "an instruction this backend does not compile", in.line);
  }
}

bool Compiler::prologue() {
  gpu::ShaderMetadata& m = out_.metadata;
  m.input_count = s_.inputs;
  if (!s_.fragment) {
    // Vertex fetches (one clause), then the system values from GPR 0.
    uint32_t fetches = 0;
    for (uint32_t i = 0; i < s_.inputs; ++i) {
      const gcn::TgsiSemantic sem = s_.input_semantic[i];
      m.inputs[i].semantic = sem;
      m.inputs[i].semantic_index = s_.input_semantic_index[i];
      if (sem == gcn::TgsiSemantic::VertexId || sem == gcn::TgsiSemantic::Instance) continue;
      if (sem == gcn::TgsiSemantic::Face) [[unlikely]]
        return fail(ShaderError::Unsupported, "FACE in a vertex shader", 0);
      isa::VtxInst f;
      f.buffer = static_cast<uint8_t>(kVertexBufferResource + i);
      f.src_gpr = 0;
      f.src_chan = 0;
      f.dst_gpr = static_cast<uint8_t>(in_gpr(i));
      const IsaStatus st = asm_.vtx(f);
      if (st != IsaStatus::Ok) [[unlikely]]
        return isa_fail(st);
      m.inputs[i].location = static_cast<uint16_t>(i);
      m.attributes_used |= 1u << i;
      ++fetches;
    }
    for (uint32_t i = 0; i < s_.inputs; ++i) {
      const gcn::TgsiSemantic sem = s_.input_semantic[i];
      if (sem != gcn::TgsiSemantic::VertexId && sem != gcn::TgsiSemantic::Instance) continue;
      if (!mov(Dst{in_gpr(i), kMaskAll, false}, splat(AluSrc::gpr(0, sem == gcn::TgsiSemantic::VertexId ? 0 : 3)))) [[unlikely]]
        return false;
    }
    m.target[shader_target::kVertexFetches] = fetches;
    return true;
  }
  // Fragment: interpolation from the parameters, flat inputs, the position.
  uint32_t params = 0;
  bool interpolated = false;
  uint32_t control0 = 0;
  for (uint32_t i = 0; i < s_.inputs; ++i) {
    const gcn::TgsiSemantic sem = s_.input_semantic[i];
    m.inputs[i].semantic = sem;
    m.inputs[i].semantic_index = s_.input_semantic_index[i];
    m.inputs[i].flat = s_.input_flat[i];
    const uint32_t gpr = in_gpr(i);
    if (sem == gcn::TgsiSemantic::None) continue;
    if (sem == gcn::TgsiSemantic::Position) {
      control0 |= reg::st::kSpiPsInControl0_PositionEna.place(1) | reg::st::kSpiPsInControl0_PositionAddr.place(gpr);
      // The SPI writes the clip-space w; gl_FragCoord.w is 1 / w, computed here (as Mesa does on these chips).
      if (!scalar_once(AluOp::RecipIeee, Dst{gpr, kMaskW, false}, AluSrc::gpr(gpr, 3), AluSrc{}, 1)) [[unlikely]]
        return false;
      continue;
    }
    if (sem == gcn::TgsiSemantic::Face || sem == gcn::TgsiSemantic::Instance || sem == gcn::TgsiSemantic::VertexId) [[unlikely]]
      return fail(ShaderError::Unsupported, "FACE and system values in a fragment shader", 0);
    if (params == 16) [[unlikely]]
      return fail(ShaderError::TooLarge, "more than 16 interpolated inputs", 0);
    const uint32_t p = params++;
    m.inputs[i].location = static_cast<uint16_t>(p);
    m.target[shader_target::kSpiPsInputCntl0 + p] =
        reg::st::kSpiPsInputCntl0_Semantic.place(semantic_id(sem, s_.input_semantic_index[i])) |
        reg::st::kSpiPsInputCntl0_DefaultVal.place(sem == gcn::TgsiSemantic::Color ? 3 : 0) |
        reg::st::kSpiPsInputCntl0_FlatShade.place(s_.input_flat[i]);
    AluInst g[4];
    if (s_.input_flat[i]) {
      for (uint32_t c = 0; c < 4; ++c) {
        g[c] = AluInst{};
        g[c].op = AluOp::InterpLoadP0;
        g[c].dst_gpr = static_cast<uint8_t>(gpr);
        g[c].dst_chan = static_cast<uint8_t>(c);
        g[c].src[0] = AluSrc::param(p, c);
      }
      if (!group(g, 4)) [[unlikely]]
        return false;
      continue;
    }
    interpolated = true;
    // INTERP_ZW then INTERP_XY, each in the four vector slots, j (GPR 0.y) in the even slots and i (GPR 0.x) in the odd ones; only
    // the slots of the half each one computes write.
    for (uint32_t half = 0; half < 2; ++half) {
      for (uint32_t c = 0; c < 4; ++c) {
        g[c] = AluInst{};
        g[c].op = half == 0 ? AluOp::InterpZw : AluOp::InterpXy;
        g[c].dst_gpr = static_cast<uint8_t>(gpr);
        g[c].dst_chan = static_cast<uint8_t>(c);
        g[c].write = half == 0 ? c >= 2 : c < 2;
        g[c].src[0] = AluSrc::gpr(0, 1 - (c & 1u));
        g[c].src[1] = AluSrc::param(p, 0);
        g[c].force_swizzle = isa::kVec210;
      }
      if (!group(g, 4)) [[unlikely]]
        return false;
    }
  }
  control0 |= reg::st::kSpiPsInControl0_NumInterp.place(params) | reg::st::kSpiPsInControl0_PerspGradientEna.place(interpolated);
  m.target[shader_target::kSpiPsInControl0] = control0;
  m.target[shader_target::kSpiBarycCntl] = reg::st::kSpiBarycCntl_PerspCenterEna.place(interpolated);
  m.target[shader_target::kParamCount] = params;
  return true;
}

bool Compiler::epilogue() {
  gpu::ShaderMetadata& m = out_.metadata;
  m.output_count = s_.outputs;
  static constexpr uint8_t kXyzw[4] = {0, 1, 2, 3};
  auto exp = [&](isa::ExportType type, uint32_t base, uint32_t gpr, const uint8_t sel[4]) {
    const IsaStatus st = asm_.exp(type, base, gpr, sel);
    return st == IsaStatus::Ok || isa_fail(st);
  };
  if (!s_.fragment) {
    int32_t position = -1, point_size = -1;
    uint32_t params = 0;
    for (uint32_t o = 0; o < s_.outputs; ++o) {
      const gcn::TgsiSemantic sem = s_.output_semantic[o];
      m.outputs[o].semantic = sem;
      m.outputs[o].semantic_index = s_.output_semantic_index[o];
      if (sem == gcn::TgsiSemantic::Position) position = static_cast<int32_t>(o);
      if (sem == gcn::TgsiSemantic::PointSize) point_size = static_cast<int32_t>(o);
      if (sem == gcn::TgsiSemantic::Face || sem == gcn::TgsiSemantic::Instance || sem == gcn::TgsiSemantic::VertexId) [[unlikely]]
        return fail(ShaderError::Unsupported, "a system value as a vertex output", 0);
    }
    static constexpr uint8_t kZeroOne[4] = {isa::kSelZero, isa::kSelZero, isa::kSelZero, isa::kSelOne};
    if (!(position >= 0 ? exp(isa::ExportType::Position, 60, out_gpr(static_cast<uint32_t>(position)), kXyzw)
                        : exp(isa::ExportType::Position, 60, 0, kZeroOne))) [[unlikely]]
      return false;
    if (point_size >= 0) {
      static constexpr uint8_t kSizeX[4] = {0, isa::kSelMasked, isa::kSelMasked, isa::kSelMasked};
      if (!exp(isa::ExportType::Position, 61, out_gpr(static_cast<uint32_t>(point_size)), kSizeX)) [[unlikely]]
        return false;
      m.target[shader_target::kPaClVsOutCntl] =
          reg::st::kPaClVsOutCntl_UseVtxPointSize.place(1) | reg::st::kPaClVsOutCntl_VsOutMiscVecEna.place(1);
    }
    for (uint32_t o = 0; o < s_.outputs; ++o) {
      const gcn::TgsiSemantic sem = s_.output_semantic[o];
      if (sem != gcn::TgsiSemantic::Color && sem != gcn::TgsiSemantic::Generic && sem != gcn::TgsiSemantic::Fog) continue;
      if (params == 32) [[unlikely]]
        return fail(ShaderError::TooLarge, "more than 32 vertex outputs", 0);
      const uint32_t p = params++;
      m.outputs[o].location = static_cast<uint16_t>(p);
      m.target[shader_target::kSpiVsOutId0 + p / 4] |= uint32_t{semantic_id(sem, s_.output_semantic_index[o])} << (8 * (p % 4));
      if (!exp(isa::ExportType::Parameter, p, out_gpr(o), kXyzw)) [[unlikely]]
        return false;
    }
    if (params == 0) {
      static constexpr uint8_t kNone[4] = {isa::kSelMasked, isa::kSelMasked, isa::kSelMasked, isa::kSelMasked};
      if (!exp(isa::ExportType::Parameter, 0, 0, kNone)) [[unlikely]]   // a vertex shader exports at least one parameter
        return false;
    }
    m.target[shader_target::kParamCount] = params;
    m.target[shader_target::kSpiVsOutConfig] = reg::st::kSpiVsOutConfig_VsExportCount.place(params ? params - 1 : 0);
    return true;
  }
  int32_t depth = -1;
  uint32_t exported = 0, cb_mask = 0;
  for (uint32_t o = 0; o < s_.outputs; ++o) {
    const gcn::TgsiSemantic sem = s_.output_semantic[o];
    const uint32_t index = s_.output_semantic_index[o];
    m.outputs[o].semantic = sem;
    m.outputs[o].semantic_index = static_cast<uint8_t>(index);
    if (sem == gcn::TgsiSemantic::None) continue;
    if (sem == gcn::TgsiSemantic::Position) {
      depth = static_cast<int32_t>(o);
      continue;
    }
    if (sem != gcn::TgsiSemantic::Color) [[unlikely]]
      return fail(ShaderError::Unsupported, "a fragment output that is not COLOR or POSITION", 0);
    if (index >= 8) [[unlikely]]
      return fail(ShaderError::TooLarge, "COLOR index above 7", 0);
    const uint32_t targets = s_.color0_writes_all_cbufs && index == 0 ? (options_.color_targets ? options_.color_targets : 1) : 1;
    if (targets > 8) [[unlikely]]
      return fail(ShaderError::BadArgument, "more than 8 colour targets", 0);
    for (uint32_t t = 0; t < targets; ++t) {
      const uint32_t base = index + t;
      if (!exp(isa::ExportType::Pixel, base, out_gpr(o), kXyzw)) [[unlikely]]
        return false;
      exported |= 1u << base;
      cb_mask |= 0xFu << (4 * base);
    }
  }
  if (depth >= 0) {
    static constexpr uint8_t kDepthZ[4] = {2, isa::kSelMasked, isa::kSelMasked, isa::kSelMasked};
    if (!exp(isa::ExportType::Pixel, 61, out_gpr(static_cast<uint32_t>(depth)), kDepthZ)) [[unlikely]]
      return false;
  }
  if (exported == 0 && depth < 0) {
    static constexpr uint8_t kNone[4] = {isa::kSelMasked, isa::kSelMasked, isa::kSelMasked, isa::kSelMasked};
    if (!exp(isa::ExportType::Pixel, 0, 0, kNone)) [[unlikely]]   // a pixel shader exports at least one colour
      return false;
  }
  m.color_outputs = exported;
  m.writes_depth = depth >= 0;
  m.target[shader_target::kCbShaderMask] = cb_mask;
  m.target[shader_target::kDbShaderControl] =
      reg::st::kDbShaderControl_ZExportEnable.place(depth >= 0) | reg::st::kDbShaderControl_KillEnable.place(discards_);
  return true;
}

ShaderError Compiler::run() {
  gpu::ShaderMetadata& m = out_.metadata;
  m = gpu::ShaderMetadata{};
  m.stage = s_.fragment ? ShaderBackendStage::Fragment : ShaderBackendStage::Vertex;
  if (!options_.standalone) [[unlikely]]
    return fail(ShaderError::Unsupported, "a program piece without its end (the control-flow program is always complete)", 0), error_;
  if (s_.inputs > gcn::TgsiShader::kMaxInputs || s_.outputs > gcn::TgsiShader::kMaxOutputs) [[unlikely]]
    return fail(ShaderError::BadArgument, "more inputs or outputs than the parsed form holds", 0), error_;
  if (scratch(kScratchCount) > isa::kGprCount) [[unlikely]]
    return fail(ShaderError::TooLarge, "more registers than the 124 GPRs", 0), error_;
  if (!prologue()) [[unlikely]]
    return error_;
  for (const gcn::TgsiInst& in : s_.instructions) {
    if (!instruction(in)) [[unlikely]]
      return error_;
    if (in.op == gcn::TgsiOp::End) break;
  }
  if (depth_ != 0) [[unlikely]]
    return fail(ShaderError::Parse, "IF without ENDIF", line_), error_;
  if (s_.fragment) m.discards = discards_;
  if (!epilogue()) [[unlikely]]
    return error_;
  isa::IsaProgramInfo info;
  const uint64_t before = out_.code.size();
  const IsaStatus st = asm_.finish(out_.code, &info);
  if (st != IsaStatus::Ok) [[unlikely]]
    return isa_fail(st), error_;
  const uint64_t bytes = out_.code.size() - before;
  if (options_.max_code_bytes != 0 && bytes > options_.max_code_bytes) [[unlikely]]
    return fail(ShaderError::TooLarge, "the program is larger than max_code_bytes", 0), error_;
  m.code_bytes = static_cast<uint32_t>(bytes);
  m.code_alignment = 256;   // 11.6: program addresses are 256-byte aligned
  m.samplers_used = samplers_used_;
  m.constant_rows = constant_rows_;
  m.vector_registers = info.num_gprs;
  m.target[shader_target::kNumGprs] = info.num_gprs;
  m.target[shader_target::kStackSize] = info.stack_size;
  m.target[shader_target::kPgmResources] = (info.num_gprs & 0xFFu) | (info.stack_size & 0xFFu) << 8 | 1u << 21;   // DX10_CLAMP
  (void)chip_;
  return ShaderError::None;
}

}  // namespace

uint8_t semantic_id(gcn::TgsiSemantic semantic, uint32_t index) {
  switch (semantic) {
    case gcn::TgsiSemantic::Color: return static_cast<uint8_t>(1 + (index & 1u));
    case gcn::TgsiSemantic::Fog: return 3;
    case gcn::TgsiSemantic::Generic: return static_cast<uint8_t>(4 + (index < 250 ? index : 250));
    default: return 0;
  }
}

AmdEvergreenShaderBackend::AmdEvergreenShaderBackend(allocators::IAllocator& allocator, const AmdEvergreenChip& chip)
    : allocator_(allocator), chip_(chip) {}

const char* AmdEvergreenShaderBackend::name() const {
  return chip_.cayman_path() ? "TeraScale 3 VLIW4 (Cayman, Aruba)" : "TeraScale 2 VLIW5 (Evergreen, Barts/Turks/Caicos, Fusion)";
}

bool AmdEvergreenShaderBackend::supports(gpu::ShaderBackendStage stage) const {
  return stage == ShaderBackendStage::Vertex || stage == ShaderBackendStage::Fragment;
}

ShaderError AmdEvergreenShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                               gpu::ShaderBinary& out) const {
  if (!supports(source.stage)) [[unlikely]] {
    out.message = "only vertex and fragment programs (the parsed form has no other stage)";
    return ShaderError::BadArgument;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error = ShaderError::None;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]]
    return error;
  Compiler compiler(allocator_, chip_, *program, options, out);
  return compiler.run();
}

}  // namespace hardware::amd_evergreen
