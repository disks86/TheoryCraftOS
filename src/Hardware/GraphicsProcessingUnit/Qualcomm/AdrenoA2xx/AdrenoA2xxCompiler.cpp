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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxInternal.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a2xx {

namespace {

using gcn::TgsiFile;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gpu::ShaderError;

constexpr uint32_t kZeroBits = 0, kOneBits = 0x3F800000u, kHalfBits = 0x3F000000u, kOneAndHalfBits = 0x3FC00000u;
constexpr uint8_t kPredicateTrue = 3;       // pred_select: execute when p0 is set
constexpr uint32_t kOperandScratch = 3;     // S0-S2: one per source operand
constexpr uint32_t kExpansionScratch = 3;   // S3-S5: the multi-instruction lowerings
constexpr uint32_t kMaxIfDepth = 16;
constexpr uint32_t kPsInputRegisters = kMaxParameters;   // R0-R15 receive the interpolators

// The bits of an immediate component. TgsiParse keeps immediates as `float` (the integers' bits for UINT32/INT32); the AArch64 kernel is built
// without floating-point registers, so the four 4-byte values are read as bytes within the object. TgsiImmediate is a trivially copyable array of
// four 4-byte values with no padding, and every target is little-endian.
uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t component) {
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((component & 3u) * 4, 4);
  return static_cast<uint32_t>(v[0]) | static_cast<uint32_t>(v[1]) << 8 | static_cast<uint32_t>(v[2]) << 16 | static_cast<uint32_t>(v[3]) << 24;
}

struct Dst {
  uint8_t reg = 0;
  uint8_t mask = 0;
  bool saturate = false;
  bool export_data = false;
};

class Compiler {
 public:
  Compiler(allocators::IAllocator& allocator, const gcn::TgsiShader& s, const gpu::ShaderOptions& options, gpu::ShaderBinary& out, bool binning)
      : allocator_(allocator), s_(s), options_(options), out_(out), b_(allocator), words_(allocator), fragment_(s.fragment), binning_(binning) {}

  ShaderError run();

 private:
  ShaderError fail(ShaderError error, const char* message, uint32_t line = 0) {
    if (error_ == ShaderError::None) {
      error_ = error;
      out_.message = message;
      out_.line = line;
    }
    return error_;
  }
  bool ok() const { return error_ == ShaderError::None; }

  ShaderError layout();
  bool scan_inputs_outputs();
  void prologue();
  void param_prologue();
  // A source of a pixel-shader POSITION input reads its z or w component (refused: the document does not give their source).
  bool reads_frag_coord_zw(const gcn::TgsiInst& inst, uint32_t k) const;
  void instruction(const gcn::TgsiInst& inst);
  void epilogue();
  void binning_exports(uint8_t position);
  ShaderError finish();

  // Operands.
  isa::AluSource constant_source(uint32_t row, uint8_t swizzle) const {
    isa::AluSource a;
    a.is_register = false;
    a.index = static_cast<uint8_t>(row);
    a.swizzle = swizzle;
    return a;
  }
  isa::AluSource register_source(uint8_t reg, uint8_t swizzle = isa::kAluSwizzleIdentity) const {
    isa::AluSource a;
    a.index = reg;
    a.swizzle = swizzle;
    return a;
  }
  isa::AluSource internal(uint8_t component) const { return constant_source(internal_row_, isa::alu_swizzle(component, component, component, component)); }
  isa::AluSource zero() const { return internal(0); }
  isa::AluSource one() const { return internal(1); }
  uint8_t scratch(uint32_t n) const { return static_cast<uint8_t>(scratch_base_ + n); }
  // The register a source file names, or false.
  bool register_of(gcn::TgsiFile file, uint32_t index, uint8_t& reg, uint32_t line);
  // `src` with `swizzle` (TGSI components per channel) as an ALU operand; an |constant| is first moved into operand scratch `slot`.
  bool operand(const gcn::TgsiSrc& src, const uint8_t (&swizzle)[4], uint32_t slot, uint32_t line, isa::AluSource& out);
  bool operand(const gcn::TgsiSrc& src, uint32_t slot, uint32_t line, isa::AluSource& out) { return operand(src, src.swizzle, slot, line, out); }
  bool dst_of(const gcn::TgsiDst& dst, uint32_t line, Dst& out);

  // Emission.
  void vec(uint8_t opcode, const Dst& d, const isa::AluSource& a, const isa::AluSource& b = isa::AluSource(), const isa::AluSource& c = isa::AluSource());
  // A scalar operation on component `component` of `a` (both scalar operands read it), written to the components of d.mask.
  void sca(uint8_t opcode, const Dst& d, isa::AluSource a, uint8_t component);
  void move(const Dst& d, const isa::AluSource& a) { vec(isa::kVecMaxv, d, a, a); }
  void texture(const gcn::TgsiInst& inst, const Dst& d);
  void if_open(const gcn::TgsiInst& inst);
  void if_else(const gcn::TgsiInst& inst);
  void if_close(const gcn::TgsiInst& inst);
  void set_predicate_from(uint8_t mask_reg);
  uint8_t mask_register(uint32_t level) const { return static_cast<uint8_t>(mask_base_ + level); }

  allocators::IAllocator& allocator_;
  const gcn::TgsiShader& s_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  isa::ProgramBuilder b_;
  List<uint32_t> words_;
  bool fragment_;
  bool binning_;
  ShaderError error_ = ShaderError::None;

  uint32_t input_base_ = 1, temp_base_ = 0, out_base_ = 0, scratch_base_ = 0, mask_base_ = 0, register_count_ = 0;
  uint32_t imm_logical_ = 0, internal_row_ = 0, constant_rows_ = 0;
  uint16_t input_location_[gcn::TgsiShader::kMaxInputs] = {};
  uint8_t input_register_[gcn::TgsiShader::kMaxInputs] = {};   // PS: the register IN[i] is read from (its location, or a param-input register)
  uint16_t output_location_[gcn::TgsiShader::kMaxOutputs] = {};
  bool input_used_[gcn::TgsiShader::kMaxInputs] = {};
  uint32_t fetch_ordinal_[gcn::TgsiShader::kMaxInputs] = {};
  int32_t position_out_ = -1, point_size_out_ = -1, color_out_ = -1, depth_out_ = -1;
  uint32_t parameters_ = 0;
  // PS: the interpolated inputs (R0..R(n-1), n = PARAM_GEN_POS), the TGSI inputs that are POSITION and FACE, and their registers.
  uint32_t interpolated_ = 0, sysval_base_ = 0, sysvals_ = 0;
  int32_t frag_coord_in_ = -1, face_in_ = -1;
  uint32_t depth_ = 0, max_depth_ = 0;
  bool predicated_ = false;
  bool ended_ = false;
};

uint16_t location_or_none(TgsiSemantic semantic, uint32_t index) { return link_location(semantic, index); }

bool Compiler::register_of(gcn::TgsiFile file, uint32_t index, uint8_t& reg, uint32_t line) {
  switch (file) {
    case TgsiFile::Temp:
      if (index >= s_.temps) [[unlikely]] break;
      reg = static_cast<uint8_t>(temp_base_ + index);
      return true;
    case TgsiFile::Out:
      if (index >= s_.outputs) [[unlikely]] break;
      reg = static_cast<uint8_t>(out_base_ + index);
      return true;
    case TgsiFile::In:
      if (index >= s_.inputs) [[unlikely]] break;
      reg = static_cast<uint8_t>(fragment_ ? input_register_[index] : input_base_ + index);
      return true;
    default:
      break;
  }
  fail(ShaderError::Parse, "register outside its declaration", line);
  return false;
}

bool Compiler::operand(const gcn::TgsiSrc& src, const uint8_t (&swizzle)[4], uint32_t slot, uint32_t line, isa::AluSource& out) {
  for (const uint8_t c : swizzle) {
    if (c > 3) [[unlikely]] {
      fail(ShaderError::Parse, "swizzle component out of range", line);
      return false;
    }
  }
  const uint8_t sw = isa::alu_swizzle(swizzle[0], swizzle[1], swizzle[2], swizzle[3]);
  if (src.file == TgsiFile::Const || src.file == TgsiFile::Imm) {
    uint32_t row = 0;
    if (src.file == TgsiFile::Const) {
      if (src.index >= s_.consts) [[unlikely]] {
        fail(ShaderError::Parse, "constant outside its declaration", line);
        return false;
      }
      row = constant_row(src.index);
    } else {
      if (src.index >= s_.immediates.count()) [[unlikely]] {
        fail(ShaderError::Parse, "immediate outside the program", line);
        return false;
      }
      row = constant_row(imm_logical_ + src.index);
    }
    if (!src.absolute) {
      out = constant_source(row, sw);
      out.negate = src.negate;
      return true;
    }
    // Constant operands have no absolute-value bit: |c| = max(c, -c) into a scratch register first.
    isa::AluSource c = constant_source(row, isa::kAluSwizzleIdentity), neg = c;
    neg.negate = true;
    const uint8_t reg = scratch(slot);
    vec(isa::kVecMaxv, Dst{reg, 0xF, false, false}, c, neg);
    out = register_source(reg, sw);
    out.negate = src.negate;
    return true;
  }
  uint8_t reg = 0;
  if (!register_of(src.file, src.index, reg, line)) [[unlikely]] return false;
  out = register_source(reg, sw);
  out.absolute = src.absolute;
  out.negate = src.negate;
  return true;
}

bool Compiler::dst_of(const gcn::TgsiDst& dst, uint32_t line, Dst& out) {
  if (dst.file != TgsiFile::Temp && dst.file != TgsiFile::Out) [[unlikely]] {
    fail(ShaderError::Parse, "destination is not a register", line);
    return false;
  }
  uint8_t reg = 0;
  if (!register_of(dst.file, dst.index, reg, line)) [[unlikely]] return false;
  out = Dst{reg, static_cast<uint8_t>(dst.mask & 0xFu), dst.saturate, false};
  return true;
}

void Compiler::vec(uint8_t opcode, const Dst& d, const isa::AluSource& a, const isa::AluSource& b, const isa::AluSource& c) {
  isa::AluInstruction alu;
  alu.vector_opcode = opcode;
  alu.scalar_opcode = isa::kScaScalarNone;
  alu.vector_dest = d.reg;
  alu.scalar_dest = d.export_data ? d.reg : 0;
  alu.export_data = d.export_data;
  alu.vector_write_mask = d.mask;
  alu.vector_clamp = d.saturate;
  alu.pred_select = predicated_ ? kPredicateTrue : 0;
  const uint8_t n = isa::vector_sources(opcode);
  alu.src[0] = a;
  alu.src[1] = n >= 2 ? b : a;
  alu.src[2] = n >= 3 ? c : a;
  (void)b_.alu(alu);
}

void Compiler::sca(uint8_t opcode, const Dst& d, isa::AluSource a, uint8_t component) {
  isa::AluInstruction alu;
  alu.vector_opcode = isa::kVecVectorNone;
  alu.scalar_opcode = opcode;
  alu.vector_dest = d.export_data ? d.reg : 0;
  alu.scalar_dest = d.reg;
  alu.export_data = d.export_data;
  alu.scalar_write_mask = d.mask;
  alu.scalar_clamp = d.saturate;
  alu.pred_select = predicated_ ? kPredicateTrue : 0;
  // Operand a is the swizzle's W channel and b its X channel: both name the wanted component.
  a.swizzle = isa::alu_swizzle(component, component, component, component);
  alu.src[0] = a;
  alu.src[1] = a;
  alu.src[2] = a;
  (void)b_.alu(alu);
}

ShaderError Compiler::layout() {
  if (s_.inputs > gcn::TgsiShader::kMaxInputs || s_.outputs > gcn::TgsiShader::kMaxOutputs || s_.temps > gcn::TgsiShader::kMaxTemps ||
      s_.consts > gcn::TgsiShader::kMaxConsts || s_.samplers > gcn::TgsiShader::kMaxSamplers) [[unlikely]]
    return fail(ShaderError::BadArgument, "declaration counts beyond the parsed form's limits");
  // The deepest IF nesting, for the mask registers.
  uint32_t depth = 0;
  for (const gcn::TgsiInst& inst : s_.instructions) {
    if (inst.op == TgsiOp::If || inst.op == TgsiOp::Uif) {
      ++depth;
      max_depth_ = depth > max_depth_ ? depth : max_depth_;
    } else if (inst.op == TgsiOp::EndIf) {
      if (depth == 0) [[unlikely]] return fail(ShaderError::Parse, "ENDIF without IF", inst.line);
      --depth;
    } else if (inst.op == TgsiOp::Else && depth == 0) [[unlikely]] {
      return fail(ShaderError::Parse, "ELSE without IF", inst.line);
    }
  }
  if (depth != 0) [[unlikely]] return fail(ShaderError::Parse, "IF without ENDIF");
  if (max_depth_ > kMaxIfDepth) [[unlikely]] return fail(ShaderError::TooLarge, "IF nested too deeply");
  if (binning_ && fragment_) [[unlikely]] return fail(ShaderError::BadArgument, "the binning variant is a vertex shader");
  // The binning variant keeps R1 and R2 for what the hardware preloads (it reads R2.x as the vertex's index).
  input_base_ = binning_ ? kBinningIndexRegister + 1 : 1;
  temp_base_ = fragment_ ? kPsInputRegisters : input_base_ + s_.inputs;
  out_base_ = temp_base_ + s_.temps;
  scratch_base_ = out_base_ + s_.outputs;
  mask_base_ = scratch_base_ + kOperandScratch + kExpansionScratch;
  // PS: one register each for gl_FragCoord and the facing value, computed from the param input by the prologue.
  sysval_base_ = mask_base_ + max_depth_;
  sysvals_ = 0;
  for (uint32_t i = 0; fragment_ && i < s_.inputs; ++i) {
    sysvals_ += s_.input_semantic[i] == TgsiSemantic::Position || s_.input_semantic[i] == TgsiSemantic::Face ? 1u : 0u;
  }
  register_count_ = sysval_base_ + sysvals_;
  if (register_count_ > isa::kRegisters) [[unlikely]] return fail(ShaderError::TooLarge, "more than 64 registers");
  // Constant rows: CONST, the immediates, the internal row.
  imm_logical_ = s_.consts;
  const uint32_t logical = s_.consts + static_cast<uint32_t>(s_.immediates.count()) + 1;
  internal_row_ = constant_row(logical - 1);
  constant_rows_ = internal_row_ + 1;
  if (constant_rows_ > kMaxConstantRows) [[unlikely]] return fail(ShaderError::TooLarge, "more than 128 constant rows");
  if (binning_ && constant_rows_ > kReservedRowFirst) [[unlikely]]
    return fail(ShaderError::Unsupported, "the binning variant needs the constant rows below 64 (the pipe constants take C67-C82)");
  return ShaderError::None;
}

bool Compiler::scan_inputs_outputs() {
  for (uint32_t i = 0; i < s_.inputs; ++i) {
    input_location_[i] = gpu::ShaderLink::kNoLocation;
    if (!fragment_) continue;
    const TgsiSemantic sem = s_.input_semantic[i];
    if (sem == TgsiSemantic::Position || sem == TgsiSemantic::Face) {
      int32_t& which = sem == TgsiSemantic::Position ? frag_coord_in_ : face_in_;
      if (s_.input_semantic_index[i] != 0 || which >= 0) [[unlikely]] {
        fail(ShaderError::Unsupported, "a second pixel-shader POSITION or FACE input");
        return false;
      }
      which = static_cast<int32_t>(i);
      continue;
    }
    const uint16_t loc = location_or_none(sem, s_.input_semantic_index[i]);
    if (loc == gpu::ShaderLink::kNoLocation) [[unlikely]] {
      fail(ShaderError::Unsupported, "a pixel-shader input of a semantic without a link location");
      return false;
    }
    input_location_[i] = loc;
    input_register_[i] = static_cast<uint8_t>(loc);
    interpolated_ = loc + 1u > interpolated_ ? loc + 1u : interpolated_;
  }
  if (frag_coord_in_ >= 0 || face_in_ >= 0) {
    // The param input is R(n) after the n interpolated inputs; PARAM_GEN_POS holds at most 15.
    if (interpolated_ > kMaxParamGenPos) [[unlikely]] {
      fail(ShaderError::TooLarge, "16 interpolated inputs leave no register for the param input (POSITION, FACE)");
      return false;
    }
    uint32_t next = sysval_base_;
    if (frag_coord_in_ >= 0) input_register_[frag_coord_in_] = static_cast<uint8_t>(next++);
    if (face_in_ >= 0) input_register_[face_in_] = static_cast<uint8_t>(next);
    for (const gcn::TgsiInst& inst : s_.instructions) {
      for (uint32_t k = 0; k < inst.src_count && k < 3; ++k) {
        if (reads_frag_coord_zw(inst, k)) [[unlikely]] {
          fail(ShaderError::Unsupported, "gl_FragCoord.z and .w: the document does not say where the A2xx param input or any register holds them",
               inst.line);
          return false;
        }
      }
    }
  }
  for (uint32_t i = 0; i < s_.outputs; ++i) {
    output_location_[i] = gpu::ShaderLink::kNoLocation;
    const TgsiSemantic sem = s_.output_semantic[i];
    const uint32_t index = s_.output_semantic_index[i];
    if (fragment_) {
      if (sem == TgsiSemantic::Color && index == 0) {
        color_out_ = static_cast<int32_t>(i);
        output_location_[i] = 0;
      } else if (sem == TgsiSemantic::Position && index == 0) {
        depth_out_ = static_cast<int32_t>(i);
      } else [[unlikely]] {
        fail(ShaderError::Unsupported, "a pixel-shader output other than COLOR[0] and POSITION (depth): A2xx has one render target");
        return false;
      }
      continue;
    }
    if (sem == TgsiSemantic::Position && index == 0) {
      position_out_ = static_cast<int32_t>(i);
    } else if (sem == TgsiSemantic::PointSize && index == 0) {
      point_size_out_ = static_cast<int32_t>(i);
    } else {
      const uint16_t loc = location_or_none(sem, index);
      if (loc == gpu::ShaderLink::kNoLocation) [[unlikely]] {
        fail(ShaderError::Unsupported, "a vertex-shader output of a semantic without a link location");
        return false;
      }
      output_location_[i] = loc;
      parameters_ = loc + 1u > parameters_ ? loc + 1u : parameters_;
    }
  }
  if (!fragment_ && position_out_ < 0) [[unlikely]] {
    fail(ShaderError::Unsupported, "a vertex shader without a POSITION output");
    return false;
  }
  // The vertex inputs the program reads.
  for (const gcn::TgsiInst& inst : s_.instructions) {
    for (uint32_t k = 0; k < inst.src_count && k < 3; ++k) {
      if (inst.src[k].file == TgsiFile::In && inst.src[k].index < s_.inputs) input_used_[inst.src[k].index] = true;
    }
  }
  return true;
}

bool Compiler::reads_frag_coord_zw(const gcn::TgsiInst& inst, uint32_t k) const {
  const gcn::TgsiSrc& src = inst.src[k];
  if (frag_coord_in_ < 0 || src.file != TgsiFile::In || src.index != static_cast<uint32_t>(frag_coord_in_)) return false;
  // The TGSI channels the operation reads: per destination component for the component-wise operations, x for the scalar ones and IF, xy / xyz
  // for DP2 / DP3 / XPD, all four otherwise (DP4, the texture coordinates, KILL_IF).
  uint8_t channels = 0xF;
  switch (inst.op) {
    case TgsiOp::Mov: case TgsiOp::Add: case TgsiOp::Sub: case TgsiOp::Mul: case TgsiOp::Mad: case TgsiOp::Div: case TgsiOp::Lrp:
    case TgsiOp::Max: case TgsiOp::Min: case TgsiOp::Abs: case TgsiOp::Neg: case TgsiOp::Frc: case TgsiOp::Flr: case TgsiOp::Ceil:
    case TgsiOp::Trunc: case TgsiOp::Round: case TgsiOp::Ssg: case TgsiOp::Cmp: case TgsiOp::Seq: case TgsiOp::Sne: case TgsiOp::Sge:
    case TgsiOp::Slt: case TgsiOp::Sgt: case TgsiOp::Sle:
      channels = static_cast<uint8_t>(inst.dst.mask & 0xFu);
      break;
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Pow: case TgsiOp::Sin:
    case TgsiOp::Cos: case TgsiOp::If:
      channels = 0x1;
      break;
    case TgsiOp::Dp2: channels = 0x3; break;
    case TgsiOp::Dp3: case TgsiOp::Xpd: channels = 0x7; break;
    default: break;
  }
  bool zw = false;
  for (uint32_t c = 0; c < 4; ++c) zw |= ((channels >> c) & 1u) != 0 && src.swizzle[c] >= 2;
  return zw;
}

// gl_FragCoord.xy and the facing value from the param input R(n) (see the header).
void Compiler::param_prologue() {
  const uint8_t param = static_cast<uint8_t>(interpolated_);
  if (frag_coord_in_ >= 0) {
    const uint8_t fc = input_register_[frag_coord_in_];
    isa::AluSource window = register_source(param);
    window.absolute = true;
    vec(isa::kVecAddv, Dst{fc, 0x3, false, false}, window, internal(2));   // |R(n).xy| + 0.5: the pixel centre
    if (options_.target_revision == kRevisionA20x) {
      // A20x: the window offset moved the tile to the origin, and the position does not include it (quirk table): + PS C64 = the tile origin.
      vec(isa::kVecAddv, Dst{fc, 0x3, false, false}, register_source(fc), constant_source(kPsTileOffsetRow, isa::kAluSwizzleIdentity));
    }
  }
  if (face_in_ >= 0) {
    const uint8_t f = input_register_[face_in_];
    // 1 / R(n).x keeps the sign even for a zero (+-0 -> +-infinity); >= 0 is front-facing.
    sca(isa::kScaRecipIeee, Dst{f, 0x1, false, false}, register_source(param), 0);
    isa::AluSource minus_one = one();
    minus_one.negate = true;
    vec(isa::kVecCndgtev, Dst{f, 0x1, false, false}, register_source(f, isa::alu_swizzle(0, 0, 0, 0)), one(), minus_one);
    move(Dst{f, 0xE, false, false}, constant_source(internal_row_, isa::alu_swizzle(0, 0, 0, 1)));   // (., 0, 0, 1)
  }
}

void Compiler::prologue() {
  if (fragment_) {
    param_prologue();
    return;
  }
  namespace sf = reg::e::a2xx_sq_surfaceformat;
  for (uint32_t i = 0; i < s_.inputs; ++i) {
    fetch_ordinal_[i] = kNoFetch;
    if (!input_used_[i]) continue;
    isa::VertexFetch f;
    f.dst_reg = static_cast<uint8_t>(input_base_ + i);
    f.src_reg = 0;   // R0.x: the vertex index
    f.const_index = static_cast<uint8_t>(kFirstVertexStreamSlot + i / 3);
    f.const_index_sel = static_cast<uint8_t>(i % 3);
    f.format = sf::kFmt32_32_32_32Float;
    f.stride = 16;
    f.dst_swizzle = isa::fetch_dst_swizzle(isa::kDstX, isa::kDstY, isa::kDstZ, isa::kDstW);
    fetch_ordinal_[i] = b_.vertex_fetch(f);
  }
}

void Compiler::set_predicate_from(uint8_t mask_reg) {
  sca(isa::kScaPredSetnes, Dst{scratch(kOperandScratch + 2), 0, false, false}, register_source(mask_reg), 0);
}

void Compiler::if_open(const gcn::TgsiInst& inst) {
  isa::AluSource cond;
  if (!operand(inst.src[0], 0, inst.line, cond)) [[unlikely]] return;
  predicated_ = false;   // the masks are computed for every pixel: the parent mask folds in the enclosing blocks
  const uint8_t m = mask_register(depth_);
  sca(isa::kScaSetnes, Dst{m, 0x1, false, false}, cond, isa::alu_swizzle_component(cond.swizzle, 0));
  if (depth_ > 0) vec(isa::kVecMulv, Dst{m, 0x1, false, false}, register_source(m), register_source(mask_register(depth_ - 1)));
  set_predicate_from(m);
  ++depth_;
  predicated_ = true;
}

void Compiler::if_else(const gcn::TgsiInst&) {
  predicated_ = false;
  const uint8_t m = mask_register(depth_ - 1);
  isa::AluSource current = register_source(m);
  current.negate = true;
  vec(isa::kVecAddv, Dst{m, 0x1, false, false}, depth_ > 1 ? register_source(mask_register(depth_ - 2)) : one(), current);
  set_predicate_from(m);
  predicated_ = true;
}

void Compiler::if_close(const gcn::TgsiInst&) {
  --depth_;
  predicated_ = false;
  if (depth_ == 0) return;
  set_predicate_from(mask_register(depth_ - 1));
  predicated_ = true;
}

void Compiler::texture(const gcn::TgsiInst& inst, const Dst& d) {
  const uint32_t sampler = inst.sampler;
  if (sampler >= gcn::TgsiShader::kMaxSamplers || (!fragment_ && sampler >= kMaxVsSamplers)) [[unlikely]] {
    fail(fragment_ ? ShaderError::Parse : ShaderError::TooLarge, "sampler out of range", inst.line);
    return;
  }
  const uint8_t target = s_.sampler_target[sampler];
  uint8_t dimension = isa::kDimension2d;
  if (target == gcn::TgsiShader::kTarget1D) dimension = isa::kDimension1d;
  else if (target == gcn::TgsiShader::kTarget3D) dimension = isa::kDimension3d;
  else if (target == gcn::TgsiShader::kTargetCube) dimension = isa::kDimensionCube;
  else if (target != gcn::TgsiShader::kTarget2D) [[unlikely]] {
    fail(ShaderError::Unsupported, "array textures: A2xx has none", inst.line);
    return;
  }
  out_.metadata.samplers_used |= 1u << sampler;
  // The coordinate in a plain register.
  isa::AluSource coord;
  if (!operand(inst.src[0], 0, inst.line, coord)) [[unlikely]] return;
  uint8_t coord_reg = coord.index;
  uint8_t coord_swizzle[4] = {isa::alu_swizzle_component(coord.swizzle, 0), isa::alu_swizzle_component(coord.swizzle, 1),
                              isa::alu_swizzle_component(coord.swizzle, 2), isa::alu_swizzle_component(coord.swizzle, 3)};
  if (!coord.is_register || coord.absolute || coord.negate) {
    coord_reg = scratch(0);
    move(Dst{coord_reg, 0xF, false, false}, coord);
    for (uint8_t i = 0; i < 4; ++i) coord_swizzle[i] = i;
  }
  isa::TextureFetch t;
  t.const_index = static_cast<uint8_t>(fragment_ ? sampler : kVsSamplerBase + sampler);
  t.dimension = dimension;
  t.src_reg = coord_reg;
  t.src_swizzle = isa::tex_source_swizzle(coord_swizzle[0], coord_swizzle[1], coord_swizzle[2]);
  if (dimension == isa::kDimensionCube) {
    // CUBEv (coord.zzxy, coord.yxzz) -> (t, s, 2 x major axis, face); xy x 1 / |m| + 1.5; fetch (x, y, face).
    const uint8_t cube = scratch(kOperandScratch), inv = scratch(kOperandScratch + 1);
    const isa::AluSource zzxy = register_source(coord_reg, isa::alu_swizzle(coord_swizzle[2], coord_swizzle[2], coord_swizzle[0], coord_swizzle[1]));
    const isa::AluSource yxzz = register_source(coord_reg, isa::alu_swizzle(coord_swizzle[1], coord_swizzle[0], coord_swizzle[2], coord_swizzle[2]));
    vec(isa::kVecCubev, Dst{cube, 0xF, false, false}, zzxy, yxzz);
    isa::AluSource major = register_source(cube);
    major.absolute = true;
    sca(isa::kScaRecipIeee, Dst{inv, 0x8, false, false}, major, 2);
    vec(isa::kVecMuladdv, Dst{cube, 0x3, false, false}, register_source(cube), register_source(inv, isa::alu_swizzle(3, 3, 3, 3)), internal(3));
    t.src_reg = cube;
    t.src_swizzle = isa::tex_source_swizzle(0, 1, 3);
  }
  t.pred_condition = predicated_;
  t.predicated = predicated_;
  if (inst.op == TgsiOp::Txb || inst.op == TgsiOp::Txl) {
    // The LOD (TXL) or the bias (TXB) is coordinate .w.
    isa::TextureFetch lod;
    lod.opcode = isa::kFetchTexSetTexLod;
    lod.src_reg = coord_reg;
    lod.src_swizzle = isa::tex_source_swizzle(coord_swizzle[3], coord_swizzle[3], coord_swizzle[3]);
    lod.dst_swizzle = isa::kDstSwizzleAllMasked;
    lod.const_index = t.const_index;
    lod.predicated = lod.pred_condition = predicated_;
    (void)b_.texture_fetch(lod);
    t.use_reg_lod = 1;
    t.use_comp_lod = inst.op == TgsiOp::Txb && fragment_;
  } else {
    t.use_comp_lod = fragment_;   // derivatives exist in pixel shaders only
  }
  const uint8_t dst_reg = d.saturate ? scratch(kOperandScratch + 2) : d.reg;
  uint8_t sw[4];
  for (uint8_t i = 0; i < 4; ++i) sw[i] = (d.mask >> i & 1u) ? i : isa::kDstMasked;
  t.dst_reg = dst_reg;
  t.dst_swizzle = isa::fetch_dst_swizzle(sw[0], sw[1], sw[2], sw[3]);
  (void)b_.texture_fetch(t);
  if (d.saturate) move(d, register_source(dst_reg));
}

void Compiler::instruction(const gcn::TgsiInst& inst) {
  const uint32_t line = inst.line;
  const TgsiOp op = inst.op;
  switch (op) {
    case TgsiOp::End: ended_ = true; return;
    case TgsiOp::If: if_open(inst); return;
    case TgsiOp::Else: if_else(inst); return;
    case TgsiOp::EndIf: if_close(inst); return;
    case TgsiOp::Kill:
      if (!fragment_) [[unlikely]] {
        fail(ShaderError::Unsupported, "KILL in a vertex shader", line);
        return;
      }
      out_.metadata.discards = true;
      sca(isa::kScaKilles, Dst{scratch(kOperandScratch), 0, false, false}, zero(), 0);
      return;
    case TgsiOp::KillIf: {
      if (!fragment_) [[unlikely]] {
        fail(ShaderError::Unsupported, "KILL_IF in a vertex shader", line);
        return;
      }
      isa::AluSource a;
      if (!operand(inst.src[0], 0, line, a)) [[unlikely]] return;
      out_.metadata.discards = true;
      vec(isa::kVecKillgtv, Dst{scratch(kOperandScratch), 0, false, false}, zero(), a);   // 0 > a in any component
      return;
    }
    default:
      break;
  }
  if (op >= TgsiOp::Fseq || op == TgsiOp::Uif) [[unlikely]] {
    fail(ShaderError::Unsupported, "integer and mask operations: the A2xx ALUs compute in float only", line);
    return;
  }
  Dst d;
  if (!dst_of(inst.dst, line, d)) [[unlikely]] return;
  if (op == TgsiOp::Tex || op == TgsiOp::Txb || op == TgsiOp::Txl) {
    texture(inst, d);
    return;
  }
  isa::AluSource a, b, c;
  const uint32_t n = inst.src_count;
  if (n >= 1 && !operand(inst.src[0], 0, line, a)) [[unlikely]] return;
  if (n >= 2 && !operand(inst.src[1], 1, line, b)) [[unlikely]] return;
  if (n >= 3 && !operand(inst.src[2], 2, line, c)) [[unlikely]] return;
  const auto neg = [](isa::AluSource s) {
    s.negate = !s.negate;
    return s;
  };
  const auto x_of = [](const isa::AluSource& s) { return isa::alu_swizzle_component(s.swizzle, 0); };
  const uint8_t t0 = scratch(kOperandScratch), t1 = scratch(kOperandScratch + 1), t2 = scratch(kOperandScratch + 2);
  const Dst all0{t0, 0xF, false, false}, all1{t1, 0xF, false, false}, all2{t2, 0xF, false, false};
  switch (op) {
    case TgsiOp::Mov: move(d, a); return;
    case TgsiOp::Add: vec(isa::kVecAddv, d, a, b); return;
    case TgsiOp::Sub: vec(isa::kVecAddv, d, a, neg(b)); return;
    case TgsiOp::Mul: vec(isa::kVecMulv, d, a, b); return;
    case TgsiOp::Mad: vec(isa::kVecMuladdv, d, a, b, c); return;
    case TgsiOp::Max: vec(isa::kVecMaxv, d, a, b); return;
    case TgsiOp::Min: vec(isa::kVecMinv, d, a, b); return;
    case TgsiOp::Abs: vec(isa::kVecMaxv, d, a, neg(a)); return;
    case TgsiOp::Neg: move(d, neg(a)); return;
    case TgsiOp::Frc: vec(isa::kVecFracv, d, a); return;
    case TgsiOp::Flr: vec(isa::kVecFloorv, d, a); return;
    case TgsiOp::Trunc: vec(isa::kVecTruncv, d, a); return;
    case TgsiOp::Ceil:
      vec(isa::kVecFloorv, all0, neg(a));
      move(d, neg(register_source(t0)));
      return;
    case TgsiOp::Round: {
      // To nearest, ties to even: f = floor(a + 0.5); a tie (a + 0.5 == f) with f odd (fract(f / 2) == 0.5) takes f - 1.
      vec(isa::kVecAddv, all0, a, internal(2));                                       // t0 = a + 0.5
      vec(isa::kVecFloorv, all1, register_source(t0));                                // t1 = f
      vec(isa::kVecAddv, all0, register_source(t0), neg(register_source(t1)));        // t0 = a + 0.5 - f (0 at a tie)
      vec(isa::kVecMulv, all2, register_source(t1), internal(2));                     // t2 = f / 2
      vec(isa::kVecFracv, all2, register_source(t2));                                 // t2 = 0.5 when f is odd
      vec(isa::kVecCndev, all0, register_source(t0), register_source(t2), zero());    // t0 = tie ? t2 : 0
      vec(isa::kVecAddv, all1, register_source(t1), neg(register_source(t0)));        // f - t0 ...
      vec(isa::kVecAddv, d, register_source(t1), neg(register_source(t0)));           // ... - t0: f - 1 at an odd tie
      return;
    }
    case TgsiOp::Ssg:
      vec(isa::kVecCndgtev, all0, a, zero(), neg(one()));   // a >= 0 ? 0 : -1
      vec(isa::kVecCndgtv, d, a, one(), register_source(t0));
      return;
    case TgsiOp::Rcp: sca(isa::kScaRecipIeee, d, a, x_of(a)); return;
    case TgsiOp::Rsq: sca(isa::kScaRecipsqIeee, d, a, x_of(a)); return;
    case TgsiOp::Sqrt: sca(isa::kScaSqrtIeee, d, a, x_of(a)); return;
    case TgsiOp::Ex2: sca(isa::kScaExpIeee, d, a, x_of(a)); return;
    case TgsiOp::Lg2: sca(isa::kScaLogIeee, d, a, x_of(a)); return;
    case TgsiOp::Sin: sca(isa::kScaSin, d, a, x_of(a)); return;
    case TgsiOp::Cos: sca(isa::kScaCos, d, a, x_of(a)); return;
    case TgsiOp::Pow: {
      // 2^(b.x x log2(a.x)).
      sca(isa::kScaLogIeee, Dst{t0, 0x1, false, false}, a, x_of(a));
      isa::AluSource bx = b;
      bx.swizzle = isa::alu_swizzle(x_of(b), x_of(b), x_of(b), x_of(b));
      vec(isa::kVecMulv, Dst{t0, 0x1, false, false}, register_source(t0), bx);
      sca(isa::kScaExpIeee, d, register_source(t0), 0);
      return;
    }
    case TgsiOp::Div: {
      // a / b per written component: t0.c = 1 / b.c, then a x t0.
      for (uint8_t i = 0; i < 4; ++i) {
        if ((d.mask >> i & 1u) == 0) continue;
        sca(isa::kScaRecipIeee, Dst{t0, static_cast<uint8_t>(1u << i), false, false}, b, isa::alu_swizzle_component(b.swizzle, i));
      }
      vec(isa::kVecMulv, d, a, register_source(t0));
      return;
    }
    case TgsiOp::Dp2: vec(isa::kVecDot2addv, d, a, b, zero()); return;
    case TgsiOp::Dp3: vec(isa::kVecDot3v, d, a, b); return;
    case TgsiOp::Dp4: vec(isa::kVecDot4v, d, a, b); return;
    case TgsiOp::Xpd: {
      // a.yzx x b.zxy - a.zxy x b.yzx; w = 1.
      const auto permuted = [](isa::AluSource s, uint8_t i, uint8_t j, uint8_t k) {
        const uint8_t c0 = isa::alu_swizzle_component(s.swizzle, i), c1 = isa::alu_swizzle_component(s.swizzle, j),
                      c2 = isa::alu_swizzle_component(s.swizzle, k);
        s.swizzle = isa::alu_swizzle(c0, c1, c2, c2);
        return s;
      };
      vec(isa::kVecMulv, all0, permuted(a, 2, 0, 1), permuted(b, 1, 2, 0));
      if (d.mask & 0x7u) {
        vec(isa::kVecMuladdv, Dst{d.reg, static_cast<uint8_t>(d.mask & 0x7u), d.saturate, false}, permuted(a, 1, 2, 0), permuted(b, 2, 0, 1),
            neg(register_source(t0)));
      }
      if (d.mask & 0x8u) move(Dst{d.reg, 0x8, d.saturate, false}, one());
      return;
    }
    case TgsiOp::Lrp:
      // a x (b - c) + c.
      vec(isa::kVecAddv, all0, b, neg(c));
      vec(isa::kVecMuladdv, d, a, register_source(t0), c);
      return;
    case TgsiOp::Cmp: vec(isa::kVecCndgtev, d, a, c, b); return;   // a < 0 ? b : c
    case TgsiOp::Seq: vec(isa::kVecSetev, d, a, b); return;
    case TgsiOp::Sne: vec(isa::kVecSetnev, d, a, b); return;
    case TgsiOp::Sge: vec(isa::kVecSetgtev, d, a, b); return;
    case TgsiOp::Slt: vec(isa::kVecSetgtv, d, b, a); return;
    case TgsiOp::Sgt: vec(isa::kVecSetgtv, d, a, b); return;
    case TgsiOp::Sle: vec(isa::kVecSetgtev, d, b, a); return;
    default:
      fail(ShaderError::Unsupported, "an operation the A2xx backend does not compile", line);
      return;
  }
}

void Compiler::epilogue() {
  predicated_ = false;
  if (fragment_) {
    b_.alloc(isa::kBufferSqParameterPixel, 0);
    if (color_out_ >= 0) move(Dst{0, 0xF, false, true}, register_source(static_cast<uint8_t>(out_base_ + static_cast<uint32_t>(color_out_))));
    else move(Dst{0, 0xF, false, true}, zero());
    if (depth_out_ >= 0) {
      move(Dst{isa::kExportPsDepth, 0xF, false, true},
           register_source(static_cast<uint8_t>(out_base_ + static_cast<uint32_t>(depth_out_)), isa::alu_swizzle(2, 2, 2, 2)));
    }
    return;
  }
  const uint8_t position = static_cast<uint8_t>(out_base_ + static_cast<uint32_t>(position_out_));
  if (binning_) {
    binning_exports(position);
    return;
  }
  b_.alloc(isa::kBufferSqPosition, point_size_out_ >= 0 ? 1 : 0);
  move(Dst{isa::kExportVsPosition, 0xF, false, true}, register_source(position));
  if (point_size_out_ >= 0) {
    move(Dst{isa::kExportVsPointSize, 0x1, false, true}, register_source(static_cast<uint8_t>(out_base_ + static_cast<uint32_t>(point_size_out_))));
  }
  const uint32_t parameters = parameters_ == 0 ? 1 : parameters_;
  b_.alloc(isa::kBufferSqParameterPixel, static_cast<uint8_t>(parameters - 1));
  if (parameters_ == 0) {
    move(Dst{0, 0xF, false, true}, register_source(position));   // a vertex shader always exports a parameter buffer
    return;
  }
  for (uint32_t i = 0; i < s_.outputs; ++i) {
    if (output_location_[i] == gpu::ShaderLink::kNoLocation) continue;
    move(Dst{static_cast<uint8_t>(output_location_[i]), 0xF, false, true}, register_source(static_cast<uint8_t>(out_base_ + i)));
  }
}

void Compiler::binning_exports(uint8_t position) {
  // Position only (VS_EXPORT_MODE 0): the binning pass draws nothing, it writes one byte per vertex through memory export.
  b_.alloc(isa::kBufferSqPosition, 0);
  move(Dst{isa::kExportVsPosition, 0xF, false, true}, register_source(position));
  const uint8_t wincoord = scratch(kOperandScratch), index = scratch(kOperandScratch + 1), w = scratch(kOperandScratch + 2);
  const uint8_t xxxx = isa::alu_swizzle(0, 0, 0, 0);
  // w.x = 1 / max(position.w, 0)
  vec(isa::kVecMaxv, Dst{w, 0x1, false, false}, register_source(position, isa::alu_swizzle(3, 3, 3, 3)), zero());
  sca(isa::kScaRecipIeee, Dst{w, 0x1, false, false}, register_source(w), 0);
  // wincoord.xyz = C66 x (position x w.x) + C65, wincoord.w = 0
  vec(isa::kVecMulv, Dst{wincoord, 0x7, false, false}, register_source(position), register_source(w, xxxx));
  vec(isa::kVecMuladdv, Dst{wincoord, 0x7, false, false}, register_source(wincoord), constant_source(kBinningScaleRow, isa::kAluSwizzleIdentity),
      constant_source(kBinningTranslateRow, isa::kAluSwizzleIdentity));
  move(Dst{wincoord, 0x8, false, false}, zero());
  // index.x = C64.x + R2.x
  vec(isa::kVecAddv, Dst{index, 0x1, false, false}, constant_source(kBinningVertexOffsetRow, xxxx), register_source(kBinningIndexRegister, xxxx));
  for (uint32_t i = 0; i < kBinningPipes; ++i) {
    b_.alloc(isa::kBufferSqMemory, 0);
    // eA = C1.wyww x index + C(3 + i): absolute constants through relative_addr (bit 61), as Mesa sets it.
    isa::AluInstruction address;
    address.vector_opcode = isa::kVecMuladdv;
    address.scalar_opcode = isa::kScaScalarNone;
    address.vector_dest = address.scalar_dest = isa::kExportMemoryAddress;
    address.export_data = true;
    address.vector_write_mask = 0xF;
    address.relative_addr = true;
    address.src[0] = constant_source(kBinningMemoryConstantOne, isa::alu_swizzle(3, 1, 3, 3));
    address.src[1] = register_source(index, xxxx);
    address.src[2] = constant_source(kBinningStreamConstantFirst + i, isa::kAluSwizzleIdentity);
    (void)b_.alu(address);
    // eM0 = C(68 + 2i) x wincoord + C(67 + 2i)
    vec(isa::kVecMuladdv, Dst{isa::kExportMemoryDataFirst, 0xF, false, true},
        constant_source(kBinningPipeConstantFirst + 2 * i + 1, isa::kAluSwizzleIdentity), register_source(wincoord),
        constant_source(kBinningPipeConstantFirst + 2 * i, isa::kAluSwizzleIdentity));
  }
}

// The CF index of the EXEC after the first ALLOC MEMORY of an encoded program (kNoFetch when there is none), or the decoder's error.
isa::ProgramError first_memory_export_cf(allocators::IAllocator& allocator, ArrayView<const uint32_t> words, uint32_t& out) {
  out = kNoFetch;
  isa::Program program(allocator);
  const isa::ProgramError error = isa::decode_program(words, program);
  if (error != isa::ProgramError::None) [[unlikely]] return error;
  for (uint32_t i = 0; i + 1 < program.cf.count(); ++i) {
    const isa::CfInstruction& cf = program.cf[i];
    if (cf.opcode == isa::kCfAlloc && cf.buffer_select == isa::kBufferSqMemory && isa::cf_is_exec(program.cf[i + 1].opcode)) {
      out = i + 1;
      break;
    }
  }
  return isa::ProgramError::None;
}

ShaderError Compiler::finish() {
  isa::ProgramInfo info;
  const isa::ProgramError e = b_.finish(words_, &info);
  if (e == isa::ProgramError::OutOfMemory) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
  if (e == isa::ProgramError::TooLarge) [[unlikely]] return fail(ShaderError::TooLarge, "more than 384 instruction slots");
  if (e != isa::ProgramError::None) [[unlikely]] return fail(ShaderError::BadArgument, isa::program_error_name(e));
  const uint64_t bytes = words_.count() * 4;
  if (options_.max_code_bytes != 0 && bytes > options_.max_code_bytes) [[unlikely]] return fail(ShaderError::TooLarge, "longer than max_code_bytes");
  out_.code.clear();
  if (!gpu::shader_append_words(out_.code, words_.view())) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");

  gpu::ShaderMetadata& m = out_.metadata;
  m.stage = fragment_ ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  m.code_bytes = static_cast<uint32_t>(bytes);
  m.code_alignment = 4;
  m.input_count = s_.inputs;
  m.output_count = s_.outputs;
  uint32_t flat = 0;
  const uint32_t interpolated = interpolated_;
  for (uint32_t i = 0; i < s_.inputs; ++i) {
    gpu::ShaderLink& l = m.inputs[i];
    l.semantic = s_.input_semantic[i];
    l.semantic_index = s_.input_semantic_index[i];
    l.flat = s_.input_flat[i];
    if (fragment_) {
      l.location = input_location_[i];
      if (input_location_[i] != gpu::ShaderLink::kNoLocation) flat |= (l.flat ? 1u : 0u) << input_location_[i];
    } else {
      l.location = input_used_[i] ? static_cast<uint16_t>(i) : gpu::ShaderLink::kNoLocation;
      m.attributes_used |= (input_used_[i] ? 1u : 0u) << i;
    }
  }
  for (uint32_t i = 0; i < s_.outputs; ++i) {
    gpu::ShaderLink& l = m.outputs[i];
    l.semantic = s_.output_semantic[i];
    l.semantic_index = s_.output_semantic_index[i];
    l.location = output_location_[i];
  }
  m.color_outputs = color_out_ >= 0 ? 1u : 0u;
  m.writes_depth = depth_out_ >= 0;
  m.constant_rows = constant_rows_;
  m.vector_registers = static_cast<uint32_t>(info.highest_register + 1);
  m.target[kTargetRegsField] = program_regs_field(info.highest_register);
  m.target[kTargetParameters] = fragment_ ? interpolated : (parameters_ == 0 ? 1u : parameters_);
  m.target[kTargetExportMode] = !fragment_ && point_size_out_ >= 0 ? reg::e::a2xx_sq_ps_vtx_mode::kPosition2VectorsSprite : 0u;
  m.target[kTargetFlatInputs] = flat;
  m.target[kTargetSlots] = info.slots;
  m.target[kTargetCfSlots] = info.cf_slots;
  m.target[kTargetBinningCf] = kNoFetch;
  m.target[kTargetParamGen] = fragment_ && (frag_coord_in_ >= 0 || face_in_ >= 0) ? 1u : 0u;
  if (binning_) {
    m.target[kTargetParameters] = 0;
    m.target[kTargetExportMode] = 0;
    const isa::ProgramError decoded = first_memory_export_cf(allocator_, ArrayView<const uint32_t>(words_.view()), m.target[kTargetBinningCf]);
    if (decoded == isa::ProgramError::OutOfMemory) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
    if (decoded != isa::ProgramError::None || m.target[kTargetBinningCf] == kNoFetch) [[unlikely]]
      return fail(ShaderError::BadArgument, "the binning exports were not laid out");
  }
  for (uint32_t i = 0; i < gcn::TgsiShader::kMaxInputs; ++i) {
    m.target[kTargetFetchSlot + i] = !fragment_ && i < s_.inputs && fetch_ordinal_[i] != kNoFetch ? info.cf_slots + fetch_ordinal_[i] : kNoFetch;
  }

  // The constant rows in order.
  out_.uniforms.clear();
  for (uint32_t row = 0; row < constant_rows_; ++row) {
    for (uint8_t c = 0; c < 4; ++c) {
      gpu::ShaderUniform u;
      u.component = c;
      if (row >= kReservedRowFirst && row < kReservedRowFirst + kReservedRows) {
        u.kind = gpu::ShaderUniform::Kind::Target;
        u.bits = row;
      } else {
        const uint32_t logical = row < kReservedRowFirst ? row : row - kReservedRows;
        if (logical < s_.consts) {
          u.kind = gpu::ShaderUniform::Kind::Constant;
          u.index = static_cast<uint16_t>(logical);
        } else if (logical < imm_logical_ + s_.immediates.count()) {
          u.kind = gpu::ShaderUniform::Kind::Literal;
          u.bits = immediate_bits(s_.immediates[logical - imm_logical_], c);
        } else {
          static constexpr uint32_t kInternal[4] = {kZeroBits, kOneBits, kHalfBits, kOneAndHalfBits};
          u.kind = gpu::ShaderUniform::Kind::Literal;
          u.bits = kInternal[c];
        }
      }
      if (!out_.uniforms.push_back(u)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
    }
  }
  m.uniform_count = static_cast<uint32_t>(out_.uniforms.count());
  return ShaderError::None;
}

ShaderError Compiler::run() {
  out_.metadata = gpu::ShaderMetadata();
  if (layout() != ShaderError::None) [[unlikely]] return error_;
  if (!scan_inputs_outputs()) [[unlikely]] return error_;
  prologue();
  for (const gcn::TgsiInst& inst : s_.instructions) {
    if (ended_ || !ok()) break;
    instruction(inst);
    if (b_.error() != isa::ProgramError::None) break;
  }
  if (!ok()) [[unlikely]] return error_;
  epilogue();
  return finish();
}

}  // namespace

uint16_t link_location(gcn::TgsiSemantic semantic, uint32_t index) {
  if (semantic == TgsiSemantic::Color && index < 2) return static_cast<uint16_t>(index);
  if (semantic == TgsiSemantic::Generic && index < kMaxParameters - 2) return static_cast<uint16_t>(2 + index);
  return gpu::ShaderLink::kNoLocation;
}

ShaderError compile_tgsi(allocators::IAllocator& allocator, const gcn::TgsiShader& program, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  out.message = "";
  out.line = 0;
  Compiler compiler(allocator, program, options, out, false);
  return compiler.run();
}

ShaderError compile_tgsi_binning(allocators::IAllocator& allocator, const gcn::TgsiShader& program, const gpu::ShaderOptions& options,
                                 gpu::ShaderBinary& out) {
  out.message = "";
  out.line = 0;
  Compiler compiler(allocator, program, options, out, true);
  return compiler.run();
}

namespace {
// CF instruction `index` of an encoded program: 2k in the low 48 bits of slot k, 2k + 1 in the high 48 bits (the Isa companion's pairing).
uint64_t cf_word(ArrayView<const uint32_t> words, uint32_t index) {
  const uint64_t at = uint64_t{index / 2} * isa::kSlotDwords;
  const uint32_t w0 = words[at], w1 = words[at + 1], w2 = words[at + 2];
  return (index & 1u) == 0 ? (uint64_t{w0} | uint64_t{w1 & 0xFFFFu} << 32) : (uint64_t{w1 >> 16} | uint64_t{w2} << 16);
}
void put_cf_word(ArrayView<uint32_t> words, uint32_t index, uint64_t bits) {
  const uint64_t at = uint64_t{index / 2} * isa::kSlotDwords;
  if ((index & 1u) == 0) {
    words[at] = static_cast<uint32_t>(bits);
    words[at + 1] = (words[at + 1] & 0xFFFF0000u) | static_cast<uint32_t>((bits >> 32) & 0xFFFFu);
  } else {
    words[at + 1] = (words[at + 1] & 0xFFFFu) | static_cast<uint32_t>(bits << 16);
    words[at + 2] = static_cast<uint32_t>(bits >> 16);
  }
}
}  // namespace

bool patch_binning_pipes(ArrayView<uint32_t> program, uint32_t first_export_cf, uint32_t pipes) {
  if (pipes < 1 || pipes > kBinningPipes || first_export_cf > 0xFFFFu) [[unlikely]] return false;
  const uint32_t index = first_export_cf + 2 * (pipes - 1);
  // The CF program ends where the first exec's slots begin: every instruction up to `index` must lie before the lowest exec address seen.
  uint32_t limit = static_cast<uint32_t>(program.size() / isa::kSlotDwords);
  isa::CfInstruction cf;
  for (uint32_t k = 0; k <= index; ++k) {
    if (k / 2 >= limit) [[unlikely]] return false;
    if (!isa::decode_cf(cf_word(program, k), cf)) [[unlikely]] return false;
    if (isa::cf_is_exec(cf.opcode)) limit = cf.address < limit ? cf.address : limit;
  }
  if (index / 2 >= limit || (cf.opcode != isa::kCfExec && cf.opcode != isa::kCfExecEnd)) [[unlikely]] return false;
  cf.opcode = isa::kCfExecEnd;
  uint64_t bits = 0;
  if (!isa::encode_cf(cf, bits)) [[unlikely]] return false;
  put_cf_word(program, index, bits);
  return true;
}

ShaderError AdrenoA2xxShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  if (!supports(source.stage)) [[unlikely]] {
    out.message = "A2xx has vertex and pixel shaders only";
    return ShaderError::BadArgument;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error = ShaderError::None;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  return compile_tgsi(allocator_, *program, options, out);
}

ShaderError AdrenoA2xxShaderBackend::compile_binning(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  if (source.stage != gpu::ShaderBackendStage::Vertex) [[unlikely]] {
    out.message = "the binning variant is a vertex shader";
    return ShaderError::BadArgument;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error = ShaderError::None;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  return compile_tgsi_binning(allocator_, *program, options, out);
}

}  // namespace hardware::adreno_a2xx
