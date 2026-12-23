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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaIr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaInterface.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaProgramHeader.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_isa {

using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gcn::TgsiShader;
using gcn::TgsiSrc;
using gpu::ShaderError;

namespace {

constexpr uint32_t kFloatOne = 0x3f800000u;
constexpr uint32_t kFloatNegZero = 0x80000000u;
constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kRcpScale = 0x4f7ffffeu;   // 4294966784.0: the largest float below 2^32 that keeps z below 2^32 (11.6)
constexpr uint32_t kMaxIfDepth = 64;
constexpr uint8_t kLutAnd = 0xc0, kLutOr = 0xfc, kLutXor = 0x3c, kLutNotA = 0x0f;
constexpr uint32_t kGenericLimit = 30;      // GENERIC[0..29]; generics 30 and 31 carry COLOR[0] and COLOR[1]
constexpr uint32_t kVertexIdAddress = 0x2fc, kInstanceIdAddress = 0x2f8, kFogAddress = 0x2e8, kPointSizeAddress = 0x06c;
constexpr uint32_t kPositionAddress = 0x070;

// The bits of an immediate component. TgsiParse keeps immediates as `float` (the integers' bits for UINT32 / INT32); the AArch64 kernel is
// built without floating point, so the four 4-byte values are read as bytes within the object's own size: TgsiImmediate is a trivially
// copyable array of four 4-byte values with no padding, and every target is little-endian.
uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t comp) {
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((comp & 3) * 4, 4);
  return static_cast<uint32_t>(v[0]) | static_cast<uint32_t>(v[1]) << 8 | static_cast<uint32_t>(v[2]) << 16 | static_cast<uint32_t>(v[3]) << 24;
}

// How an operation reads its sources: float (modifiers are the float sign operations) or integer (negate and absolute value in two's
// complement, applied by instructions of their own).
enum class Cls : uint8_t { Float, Int };

// The source channels an instruction reads (before the swizzle), for the inputs it makes the program fetch.
uint8_t channels_read(const TgsiInst& in, uint32_t source) {
  switch (in.op) {
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Sin: case TgsiOp::Cos:
    case TgsiOp::Pow: case TgsiOp::If: case TgsiOp::Uif:
      return 0x1;
    case TgsiOp::Dp2: return 0x3;
    case TgsiOp::Dp3: case TgsiOp::Xpd: return 0x7;
    case TgsiOp::Dp4: case TgsiOp::KillIf: return 0xf;
    case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: return source == 0 ? 0xf : 0;
    case TgsiOp::Kill: return 0;
    default: return static_cast<uint8_t>(in.dst.mask & 0xf);
  }
}

bool is_float_op(TgsiOp op) {
  switch (op) {
    case TgsiOp::Useq: case TgsiOp::Usne: case TgsiOp::Uslt: case TgsiOp::Usge: case TgsiOp::Islt: case TgsiOp::Isge:
    case TgsiOp::Uadd: case TgsiOp::Umul: case TgsiOp::UmulHi: case TgsiOp::Umad: case TgsiOp::Ineg: case TgsiOp::Imax: case TgsiOp::Imin:
    case TgsiOp::Umax: case TgsiOp::Umin: case TgsiOp::And: case TgsiOp::Or: case TgsiOp::Xor: case TgsiOp::Not: case TgsiOp::Shl:
    case TgsiOp::Ushr: case TgsiOp::Ishr: case TgsiOp::I2f: case TgsiOp::U2f: case TgsiOp::Ucmp: case TgsiOp::Uif:
      return false;
    default:
      return true;
  }
}

bool tex_target(uint8_t target, IrTexTarget* out, uint8_t* coords) {
  switch (target) {
    case TgsiShader::kTarget1D: *out = IrTexTarget::T1D; *coords = 1; return true;
    case TgsiShader::kTarget2D: *out = IrTexTarget::T2D; *coords = 2; return true;
    case TgsiShader::kTarget3D: *out = IrTexTarget::T3D; *coords = 3; return true;
    case TgsiShader::kTargetCube: *out = IrTexTarget::Cube; *coords = 3; return true;
    case TgsiShader::kTarget1DArray: *out = IrTexTarget::Array1D; *coords = 2; return true;
    case TgsiShader::kTarget2DArray: *out = IrTexTarget::Array2D; *coords = 3; return true;
    case TgsiShader::kTargetCubeArray: *out = IrTexTarget::ArrayCube; *coords = 4; return true;
    default: return false;
  }
}

class Lowering {
 public:
  Lowering(const TgsiShader& shader, const IrLowerOptions& options, IrProgram& program, IrError* error)
      : s_(shader), options_(options), p_(program), b_(program), error_(error) {}

  bool run();

 private:
  bool fail(ShaderError e, const char* message, uint32_t line = 0) {
    error_->error = e;
    error_->message = message;
    error_->line = line;
    return false;
  }
  bool oom() { return fail(ShaderError::OutOfMemory, "out of memory"); }

  bool scan();
  bool load_inputs();
  bool instruction(const TgsiInst& in);
  bool component(const TgsiInst& in, uint32_t c, IrOperand* result);
  bool scalar_op(const TgsiInst& in, IrOperand* result);
  bool texture(const TgsiInst& in, IrOperand (&results)[4]);
  bool kill(const TgsiInst& in);
  bool write(const TgsiInst& in, IrOperand (&results)[4], uint64_t first);
  bool store_outputs();

  bool src(const TgsiInst& in, uint32_t k, uint32_t c, Cls cls, IrOperand* out);
  bool var(TgsiFile file, uint32_t index, uint32_t comp, uint32_t* out);
  bool alu(IrOp op, IrOperand a, IrOperand b, IrOperand c, IrOperand* out, uint8_t sub = 0, bool is_signed = false) {
    uint32_t v = kIrNoValue;
    if (!b_.op(op, a, b, c, &v, sub, is_signed)) return oom();
    *out = IrOperand::of(v);
    return true;
  }
  bool compare_select(IrOp setp, IrCmp cmp, IrOperand a, IrOperand b, bool is_signed, uint32_t true_bits, IrOperand* out) {
    uint32_t p = kIrNoValue, v = kIrNoValue;
    // pred ? bits : 0 as !pred ? RZ : bits, so that the register source is the zero register.
    if (!b_.setp(setp, cmp, a, b, is_signed, &p) || !b_.sel(p, true, IrOperand::zero(), IrOperand::immediate(true_bits), &v)) return oom();
    *out = IrOperand::of(v);
    return true;
  }

  const TgsiShader& s_;
  const IrLowerOptions& options_;
  IrProgram& p_;
  IrBuilder b_;
  IrError* error_;
  uint32_t temps_[TgsiShader::kMaxTemps * 4];
  uint32_t outs_[TgsiShader::kMaxOutputs * 4];
  IrOperand ins_[TgsiShader::kMaxInputs * 4];
  uint8_t input_mask_[TgsiShader::kMaxInputs] = {};
  uint8_t output_mask_[TgsiShader::kMaxOutputs] = {};
  uint32_t depth_ = 0;
  bool has_else_[kMaxIfDepth] = {};
};

bool Lowering::run() {
  for (uint32_t& t : temps_) t = kIrNoValue;
  for (uint32_t& o : outs_) o = kIrNoValue;
  p_.fragment = s_.fragment;
  if (!scan() || !load_inputs()) return false;
  for (const TgsiInst& in : s_.instructions) {
    b_.line = in.line;
    if (in.op == TgsiOp::End) break;
    if (!instruction(in)) return false;
  }
  if (depth_ != 0) [[unlikely]] return fail(ShaderError::BadArgument, "IF without ENDIF");
  b_.line = 0;
  return store_outputs();
}

// Checks every register against the declarations and collects the input channels read, the constants and samplers used.
bool Lowering::scan() {
  uint32_t depth = 0;
  for (const TgsiInst& in : s_.instructions) {
    if (in.op == TgsiOp::End) break;
    if (in.src_count > 3) [[unlikely]] return fail(ShaderError::BadArgument, "more than three sources", in.line);
    for (uint32_t k = 0; k < in.src_count; ++k) {
      const TgsiSrc& src = in.src[k];
      switch (src.file) {
        case TgsiFile::In: {
          if (src.index >= s_.inputs || src.index >= TgsiShader::kMaxInputs) [[unlikely]] return fail(ShaderError::BadArgument, "an input that is not declared", in.line);
          const uint8_t read = channels_read(in, k);
          for (uint32_t c = 0; c < 4; ++c)
            if ((read >> c) & 1) input_mask_[src.index] |= static_cast<uint8_t>(1u << (src.swizzle[c] & 3));
          break;
        }
        case TgsiFile::Const:
          if (src.index >= TgsiShader::kMaxConsts) [[unlikely]] return fail(ShaderError::BadArgument, "a constant out of range", in.line);
          if (src.index + 1u > p_.constant_rows) p_.constant_rows = src.index + 1u;
          break;
        case TgsiFile::Imm:
          if (src.index >= s_.immediates.count()) [[unlikely]] return fail(ShaderError::BadArgument, "an immediate that is not declared", in.line);
          break;
        case TgsiFile::Temp:
          if (src.index >= TgsiShader::kMaxTemps) [[unlikely]] return fail(ShaderError::BadArgument, "a temporary out of range", in.line);
          break;
        case TgsiFile::Out:
          if (src.index >= s_.outputs || src.index >= TgsiShader::kMaxOutputs) [[unlikely]] return fail(ShaderError::BadArgument, "an output that is not declared", in.line);
          break;
        default:
          return fail(ShaderError::BadArgument, "a source without a register file", in.line);
      }
    }
    const bool writes = in.op != TgsiOp::Kill && in.op != TgsiOp::KillIf && in.op != TgsiOp::If && in.op != TgsiOp::Uif &&
                        in.op != TgsiOp::Else && in.op != TgsiOp::EndIf;
    if (writes) {
      if (in.dst.file == TgsiFile::Out) {
        if (in.dst.index >= s_.outputs || in.dst.index >= TgsiShader::kMaxOutputs) [[unlikely]] return fail(ShaderError::BadArgument, "an output that is not declared", in.line);
        output_mask_[in.dst.index] |= static_cast<uint8_t>(in.dst.mask & 0xf);
      } else if (in.dst.file == TgsiFile::Temp) {
        if (in.dst.index >= TgsiShader::kMaxTemps) [[unlikely]] return fail(ShaderError::BadArgument, "a temporary out of range", in.line);
      } else [[unlikely]] {
        return fail(ShaderError::BadArgument, "a destination that is not a temporary or an output", in.line);
      }
    }
    switch (in.op) {
      case TgsiOp::Tex:
      case TgsiOp::Txb:
      case TgsiOp::Txl:
        if (in.sampler >= TgsiShader::kMaxSamplers) [[unlikely]] return fail(ShaderError::BadArgument, "a sampler out of range", in.line);
        if (in.op == TgsiOp::Txb && !s_.fragment) [[unlikely]] return fail(ShaderError::Unsupported, "TXB in a vertex program", in.line);
        p_.samplers_used |= 1u << in.sampler;
        break;
      case TgsiOp::Kill:
      case TgsiOp::KillIf:
        if (!s_.fragment) [[unlikely]] return fail(ShaderError::Unsupported, "discard in a vertex program", in.line);
        p_.kills = true;
        break;
      case TgsiOp::If:
      case TgsiOp::Uif:
        if (depth >= kMaxIfDepth) [[unlikely]] return fail(ShaderError::Unsupported, "IF nested too deeply", in.line);
        ++depth;
        if (depth > p_.max_if_depth) p_.max_if_depth = depth;
        break;
      case TgsiOp::Else:
        if (depth == 0) [[unlikely]] return fail(ShaderError::BadArgument, "ELSE without IF", in.line);
        break;
      case TgsiOp::EndIf:
        if (depth == 0) [[unlikely]] return fail(ShaderError::BadArgument, "ENDIF without IF", in.line);
        --depth;
        break;
      default:
        break;
    }
  }
  return true;
}

// The inputs, fetched once at the entry: ALD of each attribute word read (vertex), IPA (pixel).
bool Lowering::load_inputs() {
  p_.input_count = s_.inputs < TgsiShader::kMaxInputs ? s_.inputs : TgsiShader::kMaxInputs;
  for (uint32_t i = 0; i < p_.input_count; ++i) {
    IrLink& link = p_.inputs[i];
    link.semantic = s_.input_semantic[i];
    link.semantic_index = s_.input_semantic_index[i];
    link.flat = s_.input_flat[i];
    link.mask = input_mask_[i];
    for (uint32_t c = 0; c < 4; ++c) ins_[i * 4 + c] = IrOperand::immediate(0);
    if (input_mask_[i] == 0) continue;
    const TgsiSemantic sem = link.semantic;
    for (uint32_t c = 0; c < 4; ++c) {
      if (((input_mask_[i] >> c) & 1) == 0) continue;
      uint32_t address = 0;
      IrInterp mode = link.flat ? IrInterp::Flat : IrInterp::Perspective;
      if (!s_.fragment) {
        if (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) {
          if (c != 0) {   // a scalar system value: y, z, w read as 0
            ins_[i * 4 + c] = IrOperand::immediate(0);
            continue;
          }
          address = sem == TgsiSemantic::VertexId ? kVertexIdAddress : kInstanceIdAddress;
        } else if (sem == TgsiSemantic::None || sem == TgsiSemantic::Generic) {
          if (i >= kGenericLimit) [[unlikely]] return fail(ShaderError::Unsupported, "a vertex attribute beyond generic 29");
          address = attr::generic(i, c);
        } else [[unlikely]] {
          return fail(ShaderError::Unsupported, "a vertex input semantic with no attribute address");
        }
      } else {
        if (sem == TgsiSemantic::Face || sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) [[unlikely]] {
          return fail(ShaderError::Unsupported, "a pixel input system value (FACE, VERTEXID, INSTANCEID)");
        }
        if (sem == TgsiSemantic::Position) mode = IrInterp::ScreenLinear;
        if (sem == TgsiSemantic::Fog && c != 0) {   // TGSI's fog input is (f, 0, 0, 1)
          ins_[i * 4 + c] = IrOperand::immediate(c == 3 ? kFloatOne : 0);
          continue;
        }
        const uint32_t index = sem == TgsiSemantic::None ? i : link.semantic_index;
        if (!tgsi_attribute_address(sem == TgsiSemantic::None ? TgsiSemantic::Generic : sem, index, c, &address)) [[unlikely]] {
          return fail(ShaderError::Unsupported, "a pixel input with no attribute address");
        }
      }
      if (c == 0 || link.address == 0xffff) link.address = static_cast<uint16_t>(address - 4 * c);
      uint32_t v = kIrNoValue;
      if (!b_.new_value(IrFile::Gpr, 1, &v)) return oom();
      IrInst inst;
      inst.op = s_.fragment ? IrOp::Interp : IrOp::LoadAttr;
      inst.sub = static_cast<uint8_t>(mode);
      inst.addr = static_cast<uint16_t>(address);
      inst.dst = v;
      if (!b_.emit(inst)) return oom();
      ins_[i * 4 + c] = IrOperand::of(v);
    }
  }
  return true;
}

bool Lowering::var(TgsiFile file, uint32_t index, uint32_t comp, uint32_t* out) {
  uint32_t* slot = nullptr;
  if (file == TgsiFile::Temp && index < TgsiShader::kMaxTemps) slot = &temps_[index * 4 + (comp & 3)];
  else if (file == TgsiFile::Out && index < TgsiShader::kMaxOutputs) slot = &outs_[index * 4 + (comp & 3)];
  if (!slot) [[unlikely]] return fail(ShaderError::BadArgument, "a register that is not a temporary or an output");
  if (*slot == kIrNoValue && !b_.new_value(IrFile::Gpr, 1, slot)) return oom();
  *out = *slot;
  return true;
}

// Component `c` of source `k`, through its swizzle, with TGSI's modifiers (absolute value first, then negate).
bool Lowering::src(const TgsiInst& in, uint32_t k, uint32_t c, Cls cls, IrOperand* out) {
  if (k >= in.src_count) [[unlikely]] return fail(ShaderError::BadArgument, "an instruction with too few sources", in.line);
  const TgsiSrc& s = in.src[k];
  const uint32_t sw = s.swizzle[c & 3] & 3u;
  IrOperand o;
  switch (s.file) {
    case TgsiFile::Temp:
    case TgsiFile::Out: {
      uint32_t v = kIrNoValue;
      if (!var(s.file, s.index, sw, &v)) return false;
      o = IrOperand::of(v);
      break;
    }
    case TgsiFile::In: o = ins_[s.index * 4 + sw]; break;
    case TgsiFile::Const: o = IrOperand::constant(kTgsiConstantBuffer, static_cast<uint16_t>(s.index * 16u + sw * 4u)); break;
    case TgsiFile::Imm: o = IrOperand::immediate(immediate_bits(s_.immediates[s.index], sw)); break;
    default: return fail(ShaderError::BadArgument, "a source without a register file", in.line);
  }
  if (!s.absolute && !s.negate) {
    *out = o;
    return true;
  }
  if (cls == Cls::Float) {
    if (o.kind == IrOperand::Kind::Imm) {
      if (s.absolute) o.imm &= 0x7fffffffu;
      if (s.negate) o.imm ^= 0x80000000u;
    } else {
      if (s.absolute) o = o.absolute();
      if (s.negate) o = o.negated();
    }
    *out = o;
    return true;
  }
  if (o.kind == IrOperand::Kind::Imm) {
    const int32_t v = static_cast<int32_t>(o.imm);
    uint32_t bits = s.absolute && v < 0 ? 0u - o.imm : o.imm;
    if (s.negate) bits = 0u - bits;
    *out = IrOperand::immediate(bits);
    return true;
  }
  if (s.absolute && !alu(IrOp::IAbs, o, IrOperand::none(), IrOperand::none(), &o)) return false;
  if (s.negate && !alu(IrOp::IAdd, IrOperand::zero(), o.negated(), IrOperand::none(), &o)) return false;
  *out = o;
  return true;
}

bool Lowering::instruction(const TgsiInst& in) {
  const uint64_t first = p_.code.count();
  IrOperand results[4];
  switch (in.op) {
    case TgsiOp::If:
    case TgsiOp::Uif: {
      IrOperand a;
      uint32_t p = kIrNoValue;
      if (!src(in, 0, 0, in.op == TgsiOp::If ? Cls::Float : Cls::Int, &a)) return false;
      if (in.op == TgsiOp::If) {
        // TGSI IF: the x component is not 0.0 (a NaN counts as true: unordered not-equal).
        if (!b_.setp(IrOp::FSetP, IrCmp::Ne, a, IrOperand::zero(), false, &p)) return oom();
      } else if (!b_.setp(IrOp::ISetP, IrCmp::Ne, a, IrOperand::zero(), false, &p)) {
        return oom();
      }
      IrInst inst;
      inst.op = IrOp::If;
      inst.pred = p;
      if (!b_.emit(inst)) return oom();
      has_else_[depth_++] = false;
      return true;
    }
    case TgsiOp::Else: {
      if (depth_ == 0 || has_else_[depth_ - 1]) [[unlikely]] return fail(ShaderError::BadArgument, "ELSE without IF", in.line);
      has_else_[depth_ - 1] = true;
      IrInst inst;
      inst.op = IrOp::Else;
      return b_.emit(inst) || oom();
    }
    case TgsiOp::EndIf: {
      if (depth_ == 0) [[unlikely]] return fail(ShaderError::BadArgument, "ENDIF without IF", in.line);
      --depth_;
      IrInst inst;
      inst.op = IrOp::EndIf;
      return b_.emit(inst) || oom();
    }
    case TgsiOp::Kill:
    case TgsiOp::KillIf:
      return kill(in);
    case TgsiOp::Tex:
    case TgsiOp::Txb:
    case TgsiOp::Txl:
      if (!texture(in, results)) return false;
      break;
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Sin: case TgsiOp::Cos:
    case TgsiOp::Pow: case TgsiOp::Dp2: case TgsiOp::Dp3: case TgsiOp::Dp4: {
      if ((in.dst.mask & 0xf) == 0) return true;
      IrOperand v;
      if (!scalar_op(in, &v)) return false;
      for (IrOperand& r : results) r = v;
      break;
    }
    case TgsiOp::Xpd: {   // (a.y b.z - a.z b.y, a.z b.x - a.x b.z, a.x b.y - a.y b.x, 1)
      static constexpr uint8_t kFirst[3] = {1, 2, 0}, kSecond[3] = {2, 0, 1};
      for (uint32_t c = 0; c < 3; ++c) {
        if (((in.dst.mask >> c) & 1) == 0) continue;
        IrOperand a1, b2, a2, b1, t;
        if (!src(in, 0, kFirst[c], Cls::Float, &a1) || !src(in, 1, kSecond[c], Cls::Float, &b2) || !src(in, 0, kSecond[c], Cls::Float, &a2) ||
            !src(in, 1, kFirst[c], Cls::Float, &b1)) {
          return false;
        }
        // The source swizzle is applied per component: read x of a swizzled source as its own channel.
        if (!alu(IrOp::FMul, a2, b1, IrOperand::none(), &t) || !alu(IrOp::FFma, a1, b2, t.negated(), &results[c])) return false;
      }
      if (((in.dst.mask >> 3) & 1) != 0 && !alu(IrOp::Mov, IrOperand::immediate(kFloatOne), IrOperand::none(), IrOperand::none(), &results[3])) return false;
      break;
    }
    default:
      for (uint32_t c = 0; c < 4; ++c)
        if (((in.dst.mask >> c) & 1) != 0 && !component(in, c, &results[c])) return false;
      break;
  }
  return write(in, results, first);
}

bool Lowering::component(const TgsiInst& in, uint32_t c, IrOperand* result) {
  const Cls cls = is_float_op(in.op) ? Cls::Float : Cls::Int;
  const uint32_t n = in.src_count;
  IrOperand a, b, d, t, u;
  if (n > 0 && !src(in, 0, c, in.op == TgsiOp::Ucmp ? Cls::Int : cls, &a)) return false;
  if (n > 1 && !src(in, 1, c, cls, &b)) return false;
  if (n > 2 && !src(in, 2, c, cls, &d)) return false;
  const IrOperand none = IrOperand::none();
  switch (in.op) {
    case TgsiOp::Mov:
      if (a.neg || a.abs) return alu(IrOp::FAdd, a, IrOperand::immediate(kFloatNegZero), none, result);   // x + -0 = x, sign rules kept
      return alu(IrOp::Mov, a, none, none, result);
    case TgsiOp::Abs: return alu(IrOp::FAdd, a.absolute(), IrOperand::immediate(kFloatNegZero), none, result);
    case TgsiOp::Neg: return alu(IrOp::FAdd, a.negated(), IrOperand::immediate(kFloatNegZero), none, result);
    case TgsiOp::Add: return alu(IrOp::FAdd, a, b, none, result);
    case TgsiOp::Sub: return alu(IrOp::FAdd, a, b.negated(), none, result);
    case TgsiOp::Mul: return alu(IrOp::FMul, a, b, none, result);
    case TgsiOp::Mad: return alu(IrOp::FFma, a, b, d, result);
    case TgsiOp::Max: return alu(IrOp::FMax, a, b, none, result);
    case TgsiOp::Min: return alu(IrOp::FMin, a, b, none, result);
    case TgsiOp::Div:
      return alu(IrOp::MuFu, b, none, none, &t, static_cast<uint8_t>(IrMuFu::Rcp)) && alu(IrOp::FMul, a, t, none, result);
    case TgsiOp::Lrp:   // a * b + (1 - a) * c = a * (b - c) + c
      return alu(IrOp::FAdd, b, d.negated(), none, &t) && alu(IrOp::FFma, a, t, d, result);
    case TgsiOp::Frc:   // a - floor(a)
      return alu(IrOp::FRnd, a, none, none, &t, static_cast<uint8_t>(IrRound::Floor)) && alu(IrOp::FAdd, a, t.negated(), none, result);
    case TgsiOp::Flr: return alu(IrOp::FRnd, a, none, none, result, static_cast<uint8_t>(IrRound::Floor));
    case TgsiOp::Ceil: return alu(IrOp::FRnd, a, none, none, result, static_cast<uint8_t>(IrRound::Ceil));
    case TgsiOp::Trunc: return alu(IrOp::FRnd, a, none, none, result, static_cast<uint8_t>(IrRound::Trunc));
    case TgsiOp::Round: return alu(IrOp::FRnd, a, none, none, result, static_cast<uint8_t>(IrRound::Nearest));
    case TgsiOp::Ssg:   // (a > 0) - (a < 0) as 1.0 / 0.0 values
      return compare_select(IrOp::FSetP, IrCmp::Gt, a, IrOperand::zero(), false, kFloatOne, &t) &&
             compare_select(IrOp::FSetP, IrCmp::Lt, a, IrOperand::zero(), false, kFloatOne, &u) && alu(IrOp::FAdd, t, u.negated(), none, result);
    case TgsiOp::Cmp: {   // a < 0 ? b : c
      uint32_t p = kIrNoValue, v = kIrNoValue;
      if (!b_.setp(IrOp::FSetP, IrCmp::Lt, a, IrOperand::zero(), false, &p) || !b_.sel(p, false, b, d, &v)) return oom();
      *result = IrOperand::of(v);
      return true;
    }
    case TgsiOp::Ucmp: {   // a != 0 ? b : c
      uint32_t p = kIrNoValue, v = kIrNoValue;
      if (!b_.setp(IrOp::ISetP, IrCmp::Ne, a, IrOperand::zero(), false, &p) || !b_.sel(p, false, b, d, &v)) return oom();
      *result = IrOperand::of(v);
      return true;
    }
    case TgsiOp::Seq: return compare_select(IrOp::FSetP, IrCmp::Eq, a, b, false, kFloatOne, result);
    case TgsiOp::Sne: return compare_select(IrOp::FSetP, IrCmp::Ne, a, b, false, kFloatOne, result);
    case TgsiOp::Sge: return compare_select(IrOp::FSetP, IrCmp::Ge, a, b, false, kFloatOne, result);
    case TgsiOp::Slt: return compare_select(IrOp::FSetP, IrCmp::Lt, a, b, false, kFloatOne, result);
    case TgsiOp::Sgt: return compare_select(IrOp::FSetP, IrCmp::Gt, a, b, false, kFloatOne, result);
    case TgsiOp::Sle: return compare_select(IrOp::FSetP, IrCmp::Le, a, b, false, kFloatOne, result);
    case TgsiOp::Fseq: return compare_select(IrOp::FSetP, IrCmp::Eq, a, b, false, kAllOnes, result);
    case TgsiOp::Fsne: return compare_select(IrOp::FSetP, IrCmp::Ne, a, b, false, kAllOnes, result);
    case TgsiOp::Fslt: return compare_select(IrOp::FSetP, IrCmp::Lt, a, b, false, kAllOnes, result);
    case TgsiOp::Fsge: return compare_select(IrOp::FSetP, IrCmp::Ge, a, b, false, kAllOnes, result);
    case TgsiOp::Useq: return compare_select(IrOp::ISetP, IrCmp::Eq, a, b, false, kAllOnes, result);
    case TgsiOp::Usne: return compare_select(IrOp::ISetP, IrCmp::Ne, a, b, false, kAllOnes, result);
    case TgsiOp::Uslt: return compare_select(IrOp::ISetP, IrCmp::Lt, a, b, false, kAllOnes, result);
    case TgsiOp::Usge: return compare_select(IrOp::ISetP, IrCmp::Ge, a, b, false, kAllOnes, result);
    case TgsiOp::Islt: return compare_select(IrOp::ISetP, IrCmp::Lt, a, b, true, kAllOnes, result);
    case TgsiOp::Isge: return compare_select(IrOp::ISetP, IrCmp::Ge, a, b, true, kAllOnes, result);
    case TgsiOp::Uadd: return alu(IrOp::IAdd, a, b, none, result);
    case TgsiOp::Umul: return alu(IrOp::IMul, a, b, none, result);
    case TgsiOp::UmulHi: {
      uint32_t w = kIrNoValue;
      IrInst inst;
      inst.op = IrOp::IMulWide;
      inst.src[0] = a;
      inst.src[1] = b;
      if (!b_.new_value(IrFile::Gpr, 2, &w)) return oom();
      inst.dst = w;
      inst.line = in.line;
      if (!b_.emit(inst)) return oom();
      *result = IrOperand::of(w, 1);
      return true;
    }
    case TgsiOp::Umad: return alu(IrOp::IMad, a, b, d, result);
    case TgsiOp::Ineg:
      if (a.kind == IrOperand::Kind::Imm) return alu(IrOp::Mov, IrOperand::immediate(0u - a.imm), none, none, result);
      return alu(IrOp::IAdd, IrOperand::zero(), a.negated(), none, result);
    case TgsiOp::Imax: return alu(IrOp::IMax, a, b, none, result, 0, true);
    case TgsiOp::Imin: return alu(IrOp::IMin, a, b, none, result, 0, true);
    case TgsiOp::Umax: return alu(IrOp::IMax, a, b, none, result, 0, false);
    case TgsiOp::Umin: return alu(IrOp::IMin, a, b, none, result, 0, false);
    case TgsiOp::And: return alu(IrOp::Lop3, a, b, IrOperand::zero(), result, kLutAnd);
    case TgsiOp::Or: return alu(IrOp::Lop3, a, b, IrOperand::zero(), result, kLutOr);
    case TgsiOp::Xor: return alu(IrOp::Lop3, a, b, IrOperand::zero(), result, kLutXor);
    case TgsiOp::Not: return alu(IrOp::Lop3, a, IrOperand::zero(), IrOperand::zero(), result, kLutNotA);
    case TgsiOp::Shl: return alu(IrOp::Shl, a, b, none, result);
    case TgsiOp::Ushr: return alu(IrOp::Shr, a, b, none, result, 0, false);
    case TgsiOp::Ishr: return alu(IrOp::Shr, a, b, none, result, 0, true);
    case TgsiOp::F2i: return alu(IrOp::F2I, a, none, none, result, 0, true);
    case TgsiOp::F2u: return alu(IrOp::F2I, a, none, none, result, 0, false);
    case TgsiOp::I2f: return alu(IrOp::I2F, a, none, none, result, 0, true);
    case TgsiOp::U2f: return alu(IrOp::I2F, a, none, none, result, 0, false);
    default:
      return fail(ShaderError::Unsupported, "an instruction the compiler does not know", in.line);
  }
}

// RCP, RSQ, SQRT, EX2, LG2, SIN, COS, POW and the dot products: one value for every written component.
bool Lowering::scalar_op(const TgsiInst& in, IrOperand* result) {
  IrOperand a, b, t, u;
  const IrOperand none = IrOperand::none();
  if (!src(in, 0, 0, Cls::Float, &a)) return false;
  auto mufu = [&](IrMuFu f, IrOperand x, IrOperand* out) { return alu(IrOp::MuFu, x, none, none, out, static_cast<uint8_t>(f)); };
  switch (in.op) {
    case TgsiOp::Rcp: return mufu(IrMuFu::Rcp, a, result);
    case TgsiOp::Rsq: return mufu(IrMuFu::Rsq, a.absolute(), result);   // 1 / sqrt(|x|)
    case TgsiOp::Sqrt: return mufu(IrMuFu::Sqrt, a, result);
    case TgsiOp::Ex2: return mufu(IrMuFu::Ex2, a, result);
    case TgsiOp::Lg2: return mufu(IrMuFu::Lg2, a, result);
    case TgsiOp::Sin: return mufu(IrMuFu::Sin, a, result);
    case TgsiOp::Cos: return mufu(IrMuFu::Cos, a, result);
    case TgsiOp::Pow:   // exp2(b * log2(a))
      return src(in, 1, 0, Cls::Float, &b) && mufu(IrMuFu::Lg2, a, &t) && alu(IrOp::FMul, t, b, none, &u) && mufu(IrMuFu::Ex2, u, result);
    case TgsiOp::Dp2:
    case TgsiOp::Dp3:
    case TgsiOp::Dp4: {
      const uint32_t n = in.op == TgsiOp::Dp2 ? 2 : in.op == TgsiOp::Dp3 ? 3 : 4;
      if (!src(in, 1, 0, Cls::Float, &b) || !alu(IrOp::FMul, a, b, none, &t)) return false;
      for (uint32_t k = 1; k < n; ++k) {
        if (!src(in, 0, k, Cls::Float, &a) || !src(in, 1, k, Cls::Float, &b) || !alu(IrOp::FFma, a, b, t, &t)) return false;
      }
      *result = t;
      return true;
    }
    default:
      return fail(ShaderError::Unsupported, "an instruction the compiler does not know", in.line);
  }
}

bool Lowering::texture(const TgsiInst& in, IrOperand (&results)[4]) {
  IrTexTarget target = IrTexTarget::T2D;
  uint8_t coords = 0;
  if (!tex_target(s_.sampler_target[in.sampler], &target, &coords)) [[unlikely]] return fail(ShaderError::Unsupported, "a texture target the compiler does not know", in.line);
  const bool lod = in.op != TgsiOp::Tex;
  if (lod && coords == 4) [[unlikely]] return fail(ShaderError::Unsupported, "TXB or TXL on a cube array (the level would be a fifth coordinate)", in.line);
  IrInst inst;
  inst.op = IrOp::Tex;
  inst.sampler = in.sampler;
  inst.tex_target = static_cast<uint8_t>(target);
  inst.tex_coords = coords;
  inst.tex_lod = static_cast<uint8_t>(in.op == TgsiOp::Txb ? IrLod::Bias : in.op == TgsiOp::Txl ? IrLod::Level : IrLod::Auto);
  inst.line = in.line;
  for (uint32_t c = 0; c < coords; ++c)
    if (!src(in, 0, c, Cls::Float, &inst.src[c])) return false;
  if (lod && !src(in, 0, 3, Cls::Float, &inst.src[4])) return false;
  uint32_t v = kIrNoValue;
  if (!b_.new_value(IrFile::Gpr, 4, &v)) return oom();
  inst.dst = v;
  if (!b_.emit(inst)) return oom();
  for (uint32_t c = 0; c < 4; ++c) results[c] = IrOperand::of(v, static_cast<uint8_t>(c));
  return true;
}

// KILL: unconditional; KILL_IF: where any component of the source is negative.
bool Lowering::kill(const TgsiInst& in) {
  IrInst k;
  k.op = IrOp::Kill;
  if (in.op == TgsiOp::Kill) return b_.emit(k) || oom();
  bool seen[4] = {};
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t sw = in.src[0].swizzle[c] & 3u;
    if (seen[sw]) continue;
    seen[sw] = true;
    IrOperand a;
    uint32_t p = kIrNoValue;
    if (!src(in, 0, c, Cls::Float, &a)) return false;
    if (!b_.setp(IrOp::FSetP, IrCmp::Lt, a, IrOperand::zero(), false, &p)) return oom();
    k.pred = p;
    if (!b_.emit(k)) return oom();
  }
  return true;
}

// Writes the results into the destination's values. A result computed by an instruction of this TGSI instruction is written there directly
// when nothing after that instruction reads the result or the old destination value; otherwise it is copied. Saturation is the producing
// instruction's flag where it has one (FADD, FMUL, FFMA), otherwise an FADD.SAT of the result and zero.
bool Lowering::write(const TgsiInst& in, IrOperand (&results)[4], uint64_t first) {
  uint32_t moved_from[4] = {kIrNoValue, kIrNoValue, kIrNoValue, kIrNoValue};
  uint32_t moved_to[4] = {kIrNoValue, kIrNoValue, kIrNoValue, kIrNoValue};
  for (uint32_t c = 0; c < 4; ++c) {
    if (((in.dst.mask >> c) & 1) == 0) continue;
    IrOperand r = results[c];
    if (r.kind == IrOperand::Kind::None) [[unlikely]] return fail(ShaderError::BadArgument, "an instruction without a result", in.line);
    // A value already written into a destination component of this instruction is read from there.
    bool remapped = false;
    for (uint32_t k = 0; k < c && !remapped; ++k) {
      if (r.is_value() && r.value == moved_from[k] && r.comp == 0) {
        r = IrOperand::of(moved_to[k]);
        remapped = true;
      }
    }
    uint32_t dst = kIrNoValue;
    if (!var(in.dst.file, in.dst.index, c, &dst)) return false;
    // The instruction that produced r in this group, and whether r or dst is read after it.
    uint64_t producer = UINT64_MAX;
    if (!remapped && r.is_value() && r.comp == 0 && !r.neg && !r.abs && r.value != dst) {
      for (uint64_t i = p_.code.count(); i > first; --i) {
        if (p_.code[i - 1].dst == r.value) {
          producer = i - 1;
          break;
        }
      }
    }
    bool retarget = producer != UINT64_MAX && p_.values[r.value].width == 1 && p_.values[r.value].file == IrFile::Gpr;
    for (uint64_t i = producer + 1; retarget && i < p_.code.count(); ++i) {
      const IrInst& x = p_.code[i];
      for (const IrOperand& o : x.src)
        if (o.is_value() && (o.value == r.value || o.value == dst)) retarget = false;
      if (x.dst == dst) retarget = false;
    }
    for (uint32_t k = c + 1; retarget && k < 4; ++k)
      if (((in.dst.mask >> k) & 1) != 0 && results[k].is_value() && results[k].value == dst) retarget = false;
    if (retarget) {
      IrInst& x = p_.code[producer];
      if (in.dst.saturate) {
        if (x.op == IrOp::FAdd || x.op == IrOp::FMul || x.op == IrOp::FFma) {
          x.saturate = true;
        } else {
          retarget = false;
        }
      }
      if (retarget) {
        moved_from[c] = r.value;
        moved_to[c] = dst;
        x.dst = dst;
        continue;
      }
    }
    IrInst m;
    m.line = in.line;
    m.dst = dst;
    if (in.dst.saturate) {
      m.op = IrOp::FAdd;
      m.saturate = true;
      m.src[0] = r;
      m.src[1] = IrOperand::zero();
    } else {
      m.op = IrOp::Mov;
      m.src[0] = r;
    }
    if (!b_.emit(m)) return oom();
  }
  return true;
}

bool Lowering::store_outputs() {
  p_.output_count = s_.outputs < TgsiShader::kMaxOutputs ? s_.outputs : TgsiShader::kMaxOutputs;
  for (uint32_t o = 0; o < p_.output_count; ++o) {
    IrLink& link = p_.outputs[o];
    link.semantic = s_.output_semantic[o];
    link.semantic_index = s_.output_semantic_index[o];
    link.mask = output_mask_[o];
    const TgsiSemantic sem = link.semantic;
    for (uint32_t c = 0; c < 4; ++c) {
      if (((output_mask_[o] >> c) & 1) == 0) continue;
      const uint32_t v = outs_[o * 4 + c];
      if (v == kIrNoValue) continue;
      IrInst st;
      st.src[0] = IrOperand::of(v);
      if (!p_.fragment) {
        uint32_t address = 0;
        if ((sem == TgsiSemantic::Fog || sem == TgsiSemantic::PointSize) && c != 0) continue;   // scalar attributes: x only
        if (!tgsi_attribute_address(sem == TgsiSemantic::None ? TgsiSemantic::Generic : sem, sem == TgsiSemantic::None ? o : link.semantic_index,
                                    c, &address)) [[unlikely]] {
          return fail(ShaderError::Unsupported, "a vertex output with no attribute address");
        }
        if (link.address == 0xffff) link.address = static_cast<uint16_t>(address - 4 * c);
        st.op = IrOp::StoreAttr;
        st.addr = static_cast<uint16_t>(address);
        if (!b_.emit(st)) return oom();
        continue;
      }
      st.op = IrOp::PixelOut;
      if (sem == TgsiSemantic::Position) {   // depth: the z component
        if (c != 2) continue;
        st.addr = static_cast<uint16_t>(kPixelOutputDepth);
        link.address = st.addr;
        p_.writes_depth = true;
        if (!b_.emit(st)) return oom();
        continue;
      }
      if (sem != TgsiSemantic::Color) [[unlikely]] return fail(ShaderError::Unsupported, "a pixel output that is not a colour or depth");
      const uint32_t index = link.semantic_index;
      uint32_t first = index, last = index;
      if (s_.color0_writes_all_cbufs && index == 0 && options_.color_targets > 1) last = options_.color_targets - 1;
      if (last >= 8) [[unlikely]] return fail(ShaderError::Unsupported, "a colour output beyond target 7");
      link.address = static_cast<uint16_t>(first * 16);
      for (uint32_t t = first; t <= last; ++t) {
        st.addr = static_cast<uint16_t>(t * 16 + c * 4);
        p_.color_targets |= 1u << t;
        if (!b_.emit(st)) return oom();
      }
    }
  }
  return true;
}

}  // namespace

// --- builder ---------------------------------------------------------------------------------------------------------------------------------

bool IrBuilder::new_value(IrFile file, uint8_t width, uint32_t* out) {
  if (p_.values.count() >= kIrNoValue - 1) [[unlikely]] return false;
  IrValueInfo info;
  info.file = file;
  info.width = file == IrFile::Pred ? 1 : width;
  if (!p_.values.push_back(info)) [[unlikely]] return false;
  *out = static_cast<uint32_t>(p_.values.count() - 1);
  return true;
}

bool IrBuilder::emit(const IrInst& inst) {
  IrInst copy = inst;
  if (copy.line == 0) copy.line = line;
  return p_.code.push_back(copy);
}

bool IrBuilder::op(IrOp op, IrOperand a, IrOperand b, IrOperand c, uint32_t* out, uint8_t sub, bool is_signed) {
  uint32_t v = kIrNoValue;
  if (!new_value(IrFile::Gpr, 1, &v)) [[unlikely]] return false;
  IrInst inst;
  inst.op = op;
  inst.sub = sub;
  inst.is_signed = is_signed;
  inst.dst = v;
  inst.src[0] = a;
  inst.src[1] = b;
  inst.src[2] = c;
  if (!emit(inst)) [[unlikely]] return false;
  *out = v;
  return true;
}

bool IrBuilder::setp(IrOp op, IrCmp cmp, IrOperand a, IrOperand b, bool is_signed, uint32_t* out) {
  uint32_t v = kIrNoValue;
  if (!new_value(IrFile::Pred, 1, &v)) [[unlikely]] return false;
  IrInst inst;
  inst.op = op;
  inst.sub = static_cast<uint8_t>(cmp);
  inst.is_signed = is_signed;
  inst.dst = v;
  inst.src[0] = a;
  inst.src[1] = b;
  if (!emit(inst)) [[unlikely]] return false;
  *out = v;
  return true;
}

bool IrBuilder::sel(uint32_t pred, bool invert, IrOperand a, IrOperand b, uint32_t* out) {
  uint32_t v = kIrNoValue;
  if (!new_value(IrFile::Gpr, 1, &v)) [[unlikely]] return false;
  IrInst inst;
  inst.op = IrOp::Sel;
  inst.pred = pred;
  inst.pred_invert = invert;
  inst.dst = v;
  inst.src[0] = a;
  inst.src[1] = b;
  if (!emit(inst)) [[unlikely]] return false;
  *out = v;
  return true;
}

// --- 11.6 integer division ------------------------------------------------------------------------------------------------------------------

bool emit_udiv(IrBuilder& b, IrOperand a, IrOperand d, bool modulo, uint32_t* out) {
  const IrOperand none = IrOperand::none();
  // Both operands in registers once: every later use is a plain register.
  uint32_t av, dv, fd, r, rs, z, nd, e, w, z1, qw, q, qb, rem;
  if (!b.mov(a, &av) || !b.mov(d, &dv)) return false;
  const IrOperand A = IrOperand::of(av), D = IrOperand::of(dv);
  // z: the float reciprocal of d scaled just below 2^32.
  if (!b.op(IrOp::I2F, D, none, none, &fd, 0, false) || !b.op(IrOp::MuFu, IrOperand::of(fd), none, none, &r, static_cast<uint8_t>(IrMuFu::Rcp)) ||
      !b.op(IrOp::FMul, IrOperand::of(r), IrOperand::immediate(kRcpScale), none, &rs) ||
      !b.op(IrOp::F2I, IrOperand::of(rs), none, none, &z, 0, false)) {
    return false;
  }
  // One Newton step: e = 2^32 - d z (mod 2^32), z += hi(z e).
  if (!b.op(IrOp::IAdd, IrOperand::zero(), D.negated(), none, &nd) || !b.op(IrOp::IMul, IrOperand::of(nd), IrOperand::of(z), none, &e) ||
      !b.new_value(IrFile::Gpr, 2, &w)) {
    return false;
  }
  IrInst wide;
  wide.op = IrOp::IMulWide;
  wide.dst = w;
  wide.src[0] = IrOperand::of(z);
  wide.src[1] = IrOperand::of(e);
  if (!b.emit(wide) || !b.op(IrOp::IAdd, IrOperand::of(z), IrOperand::of(w, 1), none, &z1)) return false;
  // q = hi(a z), r = a - q d.
  if (!b.new_value(IrFile::Gpr, 2, &qw)) return false;
  wide.dst = qw;
  wide.src[0] = A;
  wide.src[1] = IrOperand::of(z1);
  if (!b.emit(wide) || !b.mov(IrOperand::of(qw, 1), &q) || !b.op(IrOp::IMul, IrOperand::of(q), D, none, &qb) ||
      !b.op(IrOp::IAdd, A, IrOperand::of(qb).negated(), none, &rem)) {
    return false;
  }
  // Two corrections: r >= d gives q + 1, r - d.
  for (uint32_t step = 0; step < 2; ++step) {
    uint32_t p, q1, qs, r1, rsel;
    if (!b.setp(IrOp::ISetP, IrCmp::Ge, IrOperand::of(rem), D, false, &p) || !b.op(IrOp::IAdd, IrOperand::of(rem), D.negated(), none, &r1) ||
        !b.sel(p, false, IrOperand::of(r1), IrOperand::of(rem), &rsel)) {
      return false;
    }
    if (!modulo) {
      if (!b.op(IrOp::IAdd, IrOperand::of(q), IrOperand::immediate(1), none, &q1) || !b.sel(p, false, IrOperand::of(q1), IrOperand::of(q), &qs)) return false;
      q = qs;
    }
    rem = rsel;
  }
  // d = 0: 0xffffffff (selected as !(d == 0) ? result : ~0, the register source first).
  uint32_t pz, result;
  if (!b.setp(IrOp::ISetP, IrCmp::Eq, D, IrOperand::zero(), false, &pz) ||
      !b.sel(pz, true, IrOperand::of(modulo ? rem : q), IrOperand::immediate(kAllOnes), &result)) {
    return false;
  }
  *out = result;
  return true;
}

bool emit_idiv(IrBuilder& b, IrOperand a, IrOperand d, bool modulo, uint32_t* out) {
  const IrOperand none = IrOperand::none();
  uint32_t an, ad, u, neg, p, s, signed_result, pz, result;
  if (!b.op(IrOp::IAbs, a, none, none, &an) || !b.op(IrOp::IAbs, d, none, none, &ad) ||
      !emit_udiv(b, IrOperand::of(an), IrOperand::of(ad), modulo, &u) ||
      !b.op(IrOp::IAdd, IrOperand::zero(), IrOperand::of(u).negated(), none, &neg)) {
    return false;
  }
  if (modulo) {   // the remainder takes the sign of the dividend
    if (!b.setp(IrOp::ISetP, IrCmp::Lt, a, IrOperand::zero(), true, &p)) return false;
  } else {        // the quotient is negative when the signs differ
    if (!b.op(IrOp::Lop3, a, d, IrOperand::zero(), &s, kLutXor) || !b.setp(IrOp::ISetP, IrCmp::Lt, IrOperand::of(s), IrOperand::zero(), true, &p)) return false;
  }
  if (!b.sel(p, false, IrOperand::of(neg), IrOperand::of(u), &signed_result) || !b.setp(IrOp::ISetP, IrCmp::Eq, d, IrOperand::zero(), false, &pz) ||
      !b.sel(pz, true, IrOperand::of(signed_result), IrOperand::immediate(kAllOnes), &result)) {
    return false;
  }
  *out = result;
  return true;
}

// --- lowering -------------------------------------------------------------------------------------------------------------------------------

bool tgsi_attribute_address(gcn::TgsiSemantic semantic, uint32_t index, uint32_t component, uint32_t* address) {
  if (component > 3) [[unlikely]] return false;
  switch (semantic) {
    case TgsiSemantic::Position: *address = kPositionAddress + component * 4; return true;
    case TgsiSemantic::Generic:
      if (index >= kGenericLimit) [[unlikely]] return false;
      *address = attr::generic(index, component);
      return true;
    case TgsiSemantic::Color:
      if (index >= 2) [[unlikely]] return false;
      *address = attr::generic(kGenericLimit + index, component);
      return true;
    case TgsiSemantic::Fog:
      if (component != 0) [[unlikely]] return false;
      *address = kFogAddress;
      return true;
    case TgsiSemantic::PointSize:
      if (component != 0) [[unlikely]] return false;
      *address = kPointSizeAddress;
      return true;
    default:
      return false;
  }
}

bool lower_tgsi(const gcn::TgsiShader& shader, const IrLowerOptions& options, IrProgram& out, IrError* error) {
  *error = IrError{};
  Lowering lowering(shader, options, out, error);
  return lowering.run();
}

// --- register allocation --------------------------------------------------------------------------------------------------------------------

namespace {

constexpr uint32_t kMaxRegisters = 256;

struct Interval {
  uint32_t first = kIrNoValue;
  uint32_t last = 0;
};

void touch(List<Interval>& intervals, uint32_t value, uint32_t at) {
  Interval& iv = intervals[value];
  if (iv.first == kIrNoValue) iv.first = at;
  iv.last = at;
}

}  // namespace

bool allocate_registers(const IrProgram& program, const IrRegisterLimits& limits, allocators::IAllocator& allocator, IrAllocation& out, IrError* error) {
  *error = IrError{};
  auto fail = [&](ShaderError e, const char* message, uint32_t line) {
    error->error = e;
    error->message = message;
    error->line = line;
    return false;
  };
  const uint64_t values = program.values.count();
  if (limits.gprs > kMaxRegisters || limits.reserved_low > limits.gprs || limits.predicates > 7) [[unlikely]] {
    return fail(ShaderError::BadArgument, "register limits beyond the register files", 0);
  }
  if (program.code.count() >= kIrNoValue) [[unlikely]] return fail(ShaderError::TooLarge, "too many instructions", 0);
  List<Interval> intervals(allocator);
  if (!intervals.resize(values) || !out.location.resize(values)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory", 0);
  for (Interval& iv : intervals) iv = Interval{};
  for (uint16_t& l : out.location) l = kIrUnallocated;
  // Live ranges: first and last appearance.
  for (uint64_t i = 0; i < program.code.count(); ++i) {
    const IrInst& inst = program.code[i];
    const uint32_t at = static_cast<uint32_t>(i);
    const uint32_t named[2] = {inst.dst, inst.pred};
    for (const uint32_t v : named) {
      if (v == kIrNoValue) continue;
      if (v >= values) [[unlikely]] return fail(ShaderError::BadArgument, "an instruction names a value the program does not have", inst.line);
      touch(intervals, v, at);
    }
    for (const IrOperand& o : inst.src) {
      if (!o.is_value()) continue;
      if (o.value >= values || o.comp >= program.values[o.value].width) [[unlikely]] {
        return fail(ShaderError::BadArgument, "an operand names a value the program does not have", inst.line);
      }
      touch(intervals, o.value, at);
    }
  }
  // Values in order of their first appearance (a counting sort by start).
  const uint64_t n = program.code.count();
  List<uint32_t> start_count(allocator), order(allocator);
  if (!start_count.resize(n + 1) || !order.resize(values)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory", 0);
  for (uint32_t& c : start_count) c = 0;
  uint64_t live_values = 0;
  for (const Interval& iv : intervals)
    if (iv.first != kIrNoValue) {
      ++start_count[iv.first + 1];
      ++live_values;
    }
  for (uint64_t i = 1; i <= n; ++i) start_count[i] += start_count[i - 1];
  for (uint64_t v = 0; v < values; ++v)
    if (intervals[v].first != kIrNoValue) order[start_count[intervals[v].first]++] = static_cast<uint32_t>(v);
  // free_from[r]: the first instruction at which register r is free again.
  uint32_t gpr_free_from[kMaxRegisters] = {};
  uint32_t pred_free_from[8] = {};
  out.gprs_used = limits.reserved_low;
  out.predicates_used = 0;
  for (uint64_t k = 0; k < live_values; ++k) {
    const uint32_t v = order[k];
    const Interval& iv = intervals[v];
    const IrValueInfo& info = program.values[v];
    if (info.file == IrFile::Pred) {
      uint32_t found = kIrNoValue;
      for (uint32_t r = 0; r < limits.predicates; ++r)
        if (pred_free_from[r] <= iv.first) {
          found = r;
          break;
        }
      if (found == kIrNoValue) [[unlikely]] return fail(ShaderError::TooLarge, "more live predicates than the predicate file holds", program.code[iv.first].line);
      pred_free_from[found] = iv.last + 1;
      out.location[v] = static_cast<uint16_t>(found);
      if (found + 1 > out.predicates_used) out.predicates_used = found + 1;
      continue;
    }
    const uint32_t width = info.width;
    const uint32_t align = register_alignment(width);
    if (align == 0) [[unlikely]] return fail(ShaderError::BadArgument, "a value of an unsupported width", program.code[iv.first].line);
    uint32_t found = kIrNoValue;
    for (uint32_t r = (limits.reserved_low + align - 1) / align * align; r + width <= limits.gprs; r += align) {
      bool free = true;
      for (uint32_t j = 0; j < width; ++j) free = free && gpr_free_from[r + j] <= iv.first;
      if (free) {
        found = r;
        break;
      }
    }
    if (found == kIrNoValue) [[unlikely]] return fail(ShaderError::TooLarge, "more live values than the register file holds (no spilling)", program.code[iv.first].line);
    for (uint32_t j = 0; j < width; ++j) gpr_free_from[found + j] = iv.last + 1;
    out.location[v] = static_cast<uint16_t>(found);
    if (found + width > out.gprs_used) out.gprs_used = found + width;
  }
  return true;
}

}  // namespace hardware::nv_isa
