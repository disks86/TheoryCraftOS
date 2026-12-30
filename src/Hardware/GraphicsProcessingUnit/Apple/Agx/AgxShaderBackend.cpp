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

#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::agx {
namespace {

using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gcn::TgsiShader;
using gcn::TgsiSrc;
using gpu::ShaderError;

constexpr uint32_t kRegisters = 128;              // 32-bit general registers r0..r127 (256 halves, Agx.md 11.9)
constexpr uint32_t kUniformHalves = 512;
constexpr uint16_t kUnset = 0xFFFF;
constexpr uint8_t kNoRegister = 0xFF;

// Value numbers of the components the allocator places: TGSI temporaries, vertex outputs, vertex inputs.
constexpr uint32_t kTempValues = TgsiShader::kMaxTemps * 4;
constexpr uint32_t kOutBase = kTempValues;
constexpr uint32_t kInBase = kOutBase + TgsiShader::kMaxOutputs * 4;
constexpr uint32_t kValueCount = kInBase + TgsiShader::kMaxInputs * 4;

// IEEE single-precision bit patterns (nothing here computes in floating point).
constexpr uint32_t kOne = 0x3F800000u, kMinusOne = 0xBF800000u, kHalf = 0x3F000000u, kQuarter = 0x3E800000u, kFour = 0x40800000u;
constexpr uint32_t kInverseTwoPi = 0x3E22F983u;   // 1 / (2 pi)
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// The scratch block (offsets from its base, 32-bit registers; the base is a multiple of 4 so the vectors and the 64-bit pair are aligned).
constexpr uint32_t kScratchCoords = 0;    // 4: texture coordinates
constexpr uint32_t kScratchTexel = 4;     // 4: texture results, the three values of ldcf
constexpr uint32_t kScratchResult = 8;    // 4: per-component results of an instruction whose destination is also a source
constexpr uint32_t kScratchSource = 12;   // 3: immediates and modified sources, one per source operand
constexpr uint32_t kScratchTemp = 15;     // 4: intermediate values of a lowering
constexpr uint32_t kScratchZero = 19;     // 1: holds 0 for the whole program
constexpr uint32_t kScratchHalf = 20;     // 1: 16-bit values (special registers, the texture LOD)
constexpr uint32_t kScratchSink = 21;     // 1: components written to nowhere (the x, y and w of a depth output)
constexpr uint32_t kScratchPair = 22;     // 2: 64-bit products
constexpr uint32_t kScratchCount = 24;

struct Value {
  uint16_t first = kUnset;
  uint16_t last = 0;
  uint8_t reg = kNoRegister;
  uint8_t fixed = kNoRegister;   // a register the value must take (vertex attributes from the prolog)
};

constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }
constexpr bool is_array_target(uint8_t t) {
  return t == TgsiShader::kTarget2DArray || t == TgsiShader::kTarget1DArray || t == TgsiShader::kTargetCubeArray;
}

uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t component) {
  // The immediate's floats are read as the bytes the parser stored: the bit patterns go into the code unchanged.
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((component & 3u) * 4, 4);
  return static_cast<uint32_t>(v[0]) | static_cast<uint32_t>(v[1]) << 8 | static_cast<uint32_t>(v[2]) << 16 | static_cast<uint32_t>(v[3]) << 24;
}

AgxOperand r32(uint32_t reg) { return AgxOperand::reg(reg * 2, 32); }
AgxOperand modified(AgxOperand o, bool abs, bool neg) {
  o.abs = abs;
  o.neg = neg;
  return o;
}
AgxOperand negated(AgxOperand o) {
  o.neg = !o.neg;
  return o;
}

bool is_float_op(TgsiOp op) {
  switch (op) {
    case TgsiOp::Fseq: case TgsiOp::Fsne: case TgsiOp::Fslt: case TgsiOp::Fsge: case TgsiOp::Useq: case TgsiOp::Usne: case TgsiOp::Uslt:
    case TgsiOp::Usge: case TgsiOp::Islt: case TgsiOp::Isge: case TgsiOp::Uadd: case TgsiOp::Umul: case TgsiOp::UmulHi: case TgsiOp::Umad:
    case TgsiOp::Ineg: case TgsiOp::Imax: case TgsiOp::Imin: case TgsiOp::Umax: case TgsiOp::Umin: case TgsiOp::And: case TgsiOp::Or:
    case TgsiOp::Xor: case TgsiOp::Not: case TgsiOp::Shl: case TgsiOp::Ushr: case TgsiOp::Ishr: case TgsiOp::F2i: case TgsiOp::F2u:
    case TgsiOp::I2f: case TgsiOp::U2f: case TgsiOp::Ucmp: case TgsiOp::Uif:
      return false;
    default:
      return true;
  }
}

// Ops whose result is one value written to every enabled component.
bool is_scalar_op(TgsiOp op) {
  switch (op) {
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Pow: case TgsiOp::Sin:
    case TgsiOp::Cos: case TgsiOp::Dp2: case TgsiOp::Dp3: case TgsiOp::Dp4:
      return true;
    default:
      return false;
  }
}

class Compiler {
 public:
  Compiler(allocators::IAllocator& allocator, const TgsiShader& program, const gpu::ShaderOptions& options, gpu::ShaderBinary& out)
      : p_(program), options_(options), out_(out), writer_(out.code), values_(allocator), order_(allocator), active_(allocator) {}

  ShaderError run();

 private:
  ShaderError fail(ShaderError e, const char* message, uint32_t line = 0) {
    if (error_ == ShaderError::None) {
      error_ = e;
      out_.message = message;
      out_.line = line;
    }
    return error_;
  }

  ShaderError scan();
  ShaderError layout();
  ShaderError allocate();
  void prologue();
  void body();
  void epilogue();
  ShaderError finish();

  void touch(uint32_t value, uint32_t at);
  void touch_source(const TgsiSrc& s, uint32_t at, uint32_t line);
  uint32_t reg_of(uint32_t value) const { return values_[value].reg; }
  uint32_t scratch(uint32_t offset) const { return scratch_base_ + offset; }
  void use_reg(uint32_t reg) { highest_reg_ = reg > highest_reg_ ? reg : highest_reg_; }

  // Emission.
  template <uint64_t N>
  void emit(AgxOp op, const AgxOperand (&operands)[N]) {
    (void)writer_.emit(op, ArrayView<const AgxOperand>(operands));
  }
  template <uint64_t N, uint64_t M>
  void emit(AgxOp op, const AgxOperand (&operands)[N], const AgxFieldValue (&fields)[M]) {
    (void)writer_.emit(op, ArrayView<const AgxOperand>(operands), ArrayView<const AgxFieldValue>(fields));
  }
  template <uint64_t M>
  void emit_fields(AgxOp op, const AgxFieldValue (&fields)[M]) {
    (void)writer_.emit(op, ArrayView<const AgxOperand>(), ArrayView<const AgxFieldValue>(fields));
  }
  void ldimm(uint32_t reg, uint32_t bits) { emit(AgxOp::Ldimm32, {r32(reg)}, {{AgxField::Imm, bits}}); }
  void ldimm16(uint32_t half, uint32_t bits) { emit(AgxOp::Ldimm16, {AgxOperand::reg(half, 16)}, {{AgxField::Imm, bits}}); }
  void mov(uint32_t reg, AgxOperand src) { emit(AgxOp::Mov, {r32(reg), src}); }
  AgxOperand neg_zero() const { return modified(r32(scratch(kScratchZero)), false, true); }
  void fmov(uint32_t reg, AgxOperand src) { emit(AgxOp::Fadd, {r32(reg), src, neg_zero()}); }
  void saturate(uint32_t reg) {
    const AgxFieldValue sat[] = {{AgxField::Saturate, 1}};
    emit(AgxOp::Fadd, {r32(reg), r32(reg), neg_zero()}, sat);
  }
  void fcsel(uint32_t reg, AgxOperand a, AgxOperand b, AgxOperand x, AgxOperand y, AgxFcond cond) {
    const AgxFieldValue f[] = {{AgxField::Condition, static_cast<uint32_t>(cond)}};
    emit(AgxOp::Fcsel, {r32(reg), a, b, x, y}, f);
  }
  void icsel(uint32_t reg, AgxOperand a, AgxOperand b, AgxOperand x, AgxOperand y, AgxIcond cond) {
    const AgxFieldValue f[] = {{AgxField::Condition, static_cast<uint32_t>(cond)}};
    emit(AgxOp::Icsel, {r32(reg), a, b, x, y}, f);
  }
  void convert(AgxOp op, uint32_t reg, AgxOperand src, AgxRound round) {
    const AgxFieldValue f[] = {{AgxField::Round, static_cast<uint32_t>(round)}};
    emit(op, {r32(reg), src}, f);
  }

  // Sources. `slot` (0..2) picks the scratch register an immediate or a modified value is placed in.
  AgxOperand plain(const TgsiSrc& s, uint32_t component, uint32_t slot);
  AgxOperand fsrc(const TgsiSrc& s, uint32_t c, uint32_t slot) {
    return modified(plain(s, s.swizzle[c] & 3, slot), s.absolute, s.negate);
  }
  AgxOperand fsrc_plain(const TgsiSrc& s, uint32_t c, uint32_t slot);   // a float source in a slot without modifiers (compare-select)
  AgxOperand isrc(const TgsiSrc& s, uint32_t c, uint32_t slot);         // an integer source: negate and absolute as integer operations
  uint32_t input_reg(uint32_t index, uint32_t component) const;
  uint32_t dest_reg(const TgsiInst& in, uint32_t component) const;

  void lower(const TgsiInst& in);
  void lower_component(const TgsiInst& in, uint32_t c, uint32_t t);
  void lower_scalar(const TgsiInst& in, uint32_t q);
  void lower_texture(const TgsiInst& in);
  void lower_kill(const TgsiInst& in);

  const TgsiShader& p_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  AgxProgramWriter writer_;
  ShaderError error_ = ShaderError::None;
  bool fragment_ = false;

  List<Value> values_;
  List<uint16_t> order_;
  List<uint16_t> active_;
  uint32_t end_ = 0;              // instructions up to END
  uint32_t scratch_base_ = 0;
  uint32_t const_base_ = 0;
  uint32_t highest_reg_ = 0;
  uint32_t highest_const_ = 0;
  bool reads_const_ = false;
  uint32_t array_samplers_ = 0;   // SAMP indices sampled as array textures (they need a layer count uniform)
  uint32_t layer_base_ = 0;       // the uniform half of SAMP[0]'s layer count
  bool branches_ = false;
  bool discards_ = false;
  uint32_t attributes_ = 0;       // vertex: the highest attribute read + 1
  uint32_t attribute_mask_ = 0;
  uint32_t samplers_ = 0;
  uint32_t sampler_mask_ = 0;
  uint32_t system_values_ = 0;

  // Vertex outputs.
  uint32_t position_output_ = kAgxNoSlot;
  uint32_t psize_output_ = kAgxNoSlot;
  uint32_t output_slot_[TgsiShader::kMaxOutputs] = {};
  uint32_t vertex_slots_ = 0;
  uint32_t psize_slot_ = kAgxNoSlot;

  // Fragment inputs and outputs.
  uint8_t input_read_[TgsiShader::kMaxInputs] = {};      // components read (after swizzles)
  uint8_t input_base_[TgsiShader::kMaxInputs] = {};      // first register of the input's block
  uint8_t input_cf_[TgsiShader::kMaxInputs] = {};        // first coefficient register
  uint8_t input_count_[TgsiShader::kMaxInputs] = {};     // coefficient registers (components) of the input
  uint32_t coefficients_ = 0;
  bool reads_z_ = false;
  uint8_t color_of_output_[TgsiShader::kMaxOutputs] = {};
  uint32_t depth_output_ = kAgxNoSlot;
  uint32_t color_targets_ = 0;    // colour register blocks reserved
  uint32_t colors_written_ = 0;
};

void Compiler::touch(uint32_t value, uint32_t at) {
  Value& v = values_[value];
  if (v.first == kUnset) v.first = static_cast<uint16_t>(at);
  if (at > v.last) v.last = static_cast<uint16_t>(at);
}

void Compiler::touch_source(const TgsiSrc& s, uint32_t at, uint32_t line) {
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t k = s.swizzle[c] & 3;
    switch (s.file) {
      case TgsiFile::Temp:
        if (s.index >= TgsiShader::kMaxTemps) [[unlikely]] {
          fail(ShaderError::Parse, "TEMP index out of range", line);
          return;
        }
        touch(s.index * 4 + k, at);
        break;
      case TgsiFile::Out:
        if (s.index >= p_.outputs || s.index >= TgsiShader::kMaxOutputs) [[unlikely]] {
          fail(ShaderError::Parse, "OUT index past its declaration", line);
          return;
        }
        if (!fragment_) touch(kOutBase + s.index * 4 + k, at);
        break;
      case TgsiFile::In: {
        if (s.index >= p_.inputs || s.index >= TgsiShader::kMaxInputs) [[unlikely]] {
          fail(ShaderError::Parse, "IN index past its declaration", line);
          return;
        }
        const TgsiSemantic sem = p_.input_semantic[s.index];
        if (fragment_) {
          input_read_[s.index] |= static_cast<uint8_t>(1u << k);
        } else if (sem == TgsiSemantic::VertexId) {
          system_values_ |= 1;
        } else if (sem == TgsiSemantic::Instance) {
          system_values_ |= 2;
        } else {
          if (s.index >= kAgxMaxAttributes) [[unlikely]] {
            fail(ShaderError::TooLarge, "more vertex attributes than the prolog convention has", line);
            return;
          }
          attribute_mask_ |= 1u << s.index;
          attributes_ = s.index + 1u > attributes_ ? s.index + 1u : attributes_;
          touch(kInBase + s.index * 4 + k, at);
        }
        break;
      }
      case TgsiFile::Const:
        if (s.index >= p_.consts || s.index >= TgsiShader::kMaxConsts) [[unlikely]] {
          fail(ShaderError::Parse, "CONST index past its declaration", line);
          return;
        }
        reads_const_ = true;
        highest_const_ = s.index > highest_const_ ? s.index : highest_const_;
        break;
      case TgsiFile::Imm:
        if (s.index >= p_.immediates.count()) [[unlikely]] {
          fail(ShaderError::Parse, "IMM index past its declaration", line);
          return;
        }
        break;
      case TgsiFile::None:
        fail(ShaderError::Parse, "a source without a register file", line);
        return;
    }
  }
}

ShaderError Compiler::scan() {
  if (p_.inputs > TgsiShader::kMaxInputs || p_.outputs > TgsiShader::kMaxOutputs || p_.temps > TgsiShader::kMaxTemps) [[unlikely]]
    return fail(ShaderError::Parse, "declaration counts past the parser's limits");
  if (!values_.resize(kValueCount)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");

  // Outputs.
  uint32_t next_slot = 4;
  for (uint32_t o = 0; o < p_.outputs; ++o) {
    const TgsiSemantic sem = p_.output_semantic[o];
    const uint32_t index = p_.output_semantic_index[o];
    if (fragment_) {
      if (sem == TgsiSemantic::Color) {
        if (index >= kAgxMaxRenderTargets) [[unlikely]] return fail(ShaderError::Unsupported, "a colour output past the eight render targets");
        color_of_output_[o] = static_cast<uint8_t>(index);
        color_targets_ = index + 1 > color_targets_ ? index + 1 : color_targets_;
      } else if (sem == TgsiSemantic::Position) {
        if (depth_output_ != kAgxNoSlot) [[unlikely]] return fail(ShaderError::Unsupported, "two depth outputs");
        depth_output_ = o;
      } else {
        return fail(ShaderError::Unsupported, "a fragment output other than a colour or the depth");
      }
    } else {
      if (sem == TgsiSemantic::Position) {
        if (position_output_ != kAgxNoSlot) [[unlikely]] return fail(ShaderError::Unsupported, "two position outputs");
        position_output_ = o;
        output_slot_[o] = 0;
      } else if (sem == TgsiSemantic::PointSize) {
        if (psize_output_ != kAgxNoSlot) [[unlikely]] return fail(ShaderError::Unsupported, "two point size outputs");
        psize_output_ = o;
      } else if (sem == TgsiSemantic::Color || sem == TgsiSemantic::Generic || sem == TgsiSemantic::Fog || sem == TgsiSemantic::None) {
        output_slot_[o] = next_slot;
        next_slot += 4;
      } else {
        return fail(ShaderError::Unsupported, "a vertex output the varying layout has no slot for");
      }
    }
  }
  if (!fragment_) {
    if (psize_output_ != kAgxNoSlot) {
      psize_slot_ = next_slot;
      output_slot_[psize_output_] = next_slot;
      next_slot += 1;
    }
    vertex_slots_ = next_slot;
  }
  if (fragment_ && p_.color0_writes_all_cbufs) {
    const uint32_t targets = options_.color_targets == 0 ? 1 : options_.color_targets;
    if (targets > kAgxMaxRenderTargets) [[unlikely]] return fail(ShaderError::Unsupported, "more than eight render targets");
    color_targets_ = targets > color_targets_ ? targets : color_targets_;
  }

  // Instructions.
  int32_t depth = 0;
  end_ = static_cast<uint32_t>(p_.instructions.count());
  for (uint32_t i = 0; i < p_.instructions.count(); ++i) {
    const TgsiInst& in = p_.instructions[i];
    if (in.op == TgsiOp::End) {
      end_ = i;
      break;
    }
    for (uint32_t s = 0; s < in.src_count && s < 3; ++s) touch_source(in.src[s], i, in.line);
    if (error_ != ShaderError::None) [[unlikely]] return error_;
    switch (in.op) {
      case TgsiOp::If: case TgsiOp::Uif:
        ++depth;
        branches_ = true;
        break;
      case TgsiOp::Else:
        if (depth == 0) [[unlikely]] return fail(ShaderError::Parse, "ELSE outside IF", in.line);
        break;
      case TgsiOp::EndIf:
        if (depth == 0) [[unlikely]] return fail(ShaderError::Parse, "ENDIF outside IF", in.line);
        --depth;
        break;
      case TgsiOp::Kill: case TgsiOp::KillIf:
        if (!fragment_) [[unlikely]] return fail(ShaderError::Unsupported, "KILL in a vertex program", in.line);
        discards_ = true;
        branches_ |= in.op == TgsiOp::KillIf;
        break;
      case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: {
        if (in.sampler >= TgsiShader::kMaxSamplers) [[unlikely]] return fail(ShaderError::Parse, "SAMP index out of range", in.line);
        const uint8_t target = p_.sampler_target[in.sampler];
        if (target > TgsiShader::kTargetCubeArray) [[unlikely]] return fail(ShaderError::Parse, "an unknown texture target", in.line);
        // A cube array's bias or level would be a fifth coordinate (TGSI's TXB2/TXL2, which the parser does not have).
        if (target == TgsiShader::kTargetCubeArray && in.op != TgsiOp::Tex) [[unlikely]]
          return fail(ShaderError::Unsupported, "a biased or explicit-level cube array lookup (TXB2/TXL2)", in.line);
        if (is_array_target(target)) array_samplers_ |= 1u << in.sampler;
        sampler_mask_ |= 1u << in.sampler;
        samplers_ = in.sampler + 1u > samplers_ ? in.sampler + 1u : samplers_;
        break;
      }
      default:
        break;
    }
    if (in.dst.saturate && !is_float_op(in.op)) [[unlikely]] return fail(ShaderError::Unsupported, "saturate on an integer instruction", in.line);
    if (in.dst.file == TgsiFile::None) continue;
    for (uint32_t c = 0; c < 4; ++c) {
      if (!(in.dst.mask & (1u << c))) continue;
      if (in.dst.file == TgsiFile::Temp) {
        if (in.dst.index >= TgsiShader::kMaxTemps) [[unlikely]] return fail(ShaderError::Parse, "TEMP index out of range", in.line);
        touch(in.dst.index * 4 + c, i);
      } else if (in.dst.file == TgsiFile::Out) {
        if (in.dst.index >= p_.outputs) [[unlikely]] return fail(ShaderError::Parse, "OUT index past its declaration", in.line);
        if (!fragment_) {
          touch(kOutBase + in.dst.index * 4 + c, i);
        } else if (in.dst.index == depth_output_) {
          if (c == 2) out_.metadata.writes_depth = true;
        } else {
          colors_written_ |= 1u << color_of_output_[in.dst.index];
        }
      } else {
        return fail(ShaderError::Parse, "a destination that is not TEMP or OUT", in.line);
      }
    }
  }
  if (depth != 0) [[unlikely]] return fail(ShaderError::Parse, "IF without ENDIF");
  // Vertex outputs live to the end, where st_var stores them.
  if (!fragment_)
    for (uint32_t v = kOutBase; v < kInBase; ++v)
      if (values_[v].first != kUnset) values_[v].last = static_cast<uint16_t>(end_);
  if (fragment_ && p_.color0_writes_all_cbufs && (colors_written_ & 1))
    colors_written_ |= (1u << color_targets_) - 1;
  return ShaderError::None;
}

ShaderError Compiler::layout() {
  // Fixed registers: r0 (nesting counter, r0l) and r1 (fragment sample mask in r1l, the link register otherwise); fragment r2 (depth) and r3
  // (stencil, written-samples mask), r4 + 4i the colours; vertex r4..r7 (vertex id as compute, vertex id, instance id) and the attributes.
  uint32_t fixed_end;
  if (fragment_) {
    fixed_end = kAgxColorRegisterBase + 4 * color_targets_;
  } else {
    fixed_end = 8 + 4 * attributes_;
    for (uint32_t a = 0; a < attributes_; ++a)
      for (uint32_t c = 0; c < 4; ++c) {
        Value& v = values_[kInBase + a * 4 + c];
        if (v.first == kUnset) continue;
        v.first = 0;   // fetched by the prolog before the program starts
        v.fixed = static_cast<uint8_t>(8 + 4 * a + c);
      }
  }
  scratch_base_ = align_up(fixed_end, 4);
  uint32_t next = scratch_base_ + kScratchCount;
  if (next > kRegisters) [[unlikely]] return fail(ShaderError::TooLarge, "the fixed registers leave no room");

  if (fragment_) {
    // Coefficient registers: W, Z when the position's z is read, then each input's components from x to the last read.
    coefficients_ = 1;
    for (uint32_t i = 0; i < p_.inputs; ++i) {
      if (p_.input_semantic[i] == TgsiSemantic::Position && (input_read_[i] & 0x4)) reads_z_ = true;
    }
    if (reads_z_) coefficients_ = 2;
    for (uint32_t i = 0; i < p_.inputs; ++i) {
      const uint8_t read = input_read_[i];
      if (read == 0) continue;
      const TgsiSemantic sem = p_.input_semantic[i];
      const uint32_t count = sem == TgsiSemantic::Position || sem == TgsiSemantic::Face ? 4 : 32 - static_cast<uint32_t>(__builtin_clz(read));
      input_count_[i] = static_cast<uint8_t>(count);
      input_base_[i] = static_cast<uint8_t>(next);
      next += 4;
      if (next > kRegisters) [[unlikely]] return fail(ShaderError::TooLarge, "more fragment inputs than registers");
      if (sem == TgsiSemantic::Position) {
        system_values_ |= 1;
      } else if (sem == TgsiSemantic::Face) {
        system_values_ |= 2;
      } else if (sem == TgsiSemantic::Instance || sem == TgsiSemantic::VertexId) {
        return fail(ShaderError::Unsupported, "a vertex system value read by a fragment program");
      } else {
        input_cf_[i] = static_cast<uint8_t>(coefficients_);
        coefficients_ += count;
        if (coefficients_ > 255) [[unlikely]] return fail(ShaderError::TooLarge, "more coefficient registers than the binding table counts");
      }
    }
    const_base_ = kAgxFragmentUniformHalves;
  } else {
    const_base_ = align_up(6 * attributes_ + 5, 8);
  }
  if (reads_const_ && const_base_ + 8 * (highest_const_ + 1) > kUniformHalves) [[unlikely]]
    return fail(ShaderError::TooLarge, "more constants than uniform registers");
  // The layer counts follow the constants, one 32-bit uniform per SAMP index up to the highest array sampler.
  layer_base_ = reads_const_ ? const_base_ + 8 * (highest_const_ + 1) : fragment_ ? kAgxFragmentUniformHalves : 6 * attributes_ + 5;
  layer_base_ = align_up(layer_base_, 2);
  if (array_samplers_ != 0 && layer_base_ + 2 * (32 - __builtin_clz(array_samplers_)) > kUniformHalves) [[unlikely]]
    return fail(ShaderError::TooLarge, "more constants and layer counts than uniform registers");
  highest_reg_ = next - 1;
  return ShaderError::None;
}

ShaderError Compiler::allocate() {
  // Values in order of their first access; at each start, the values whose last access lies before it give their register back.
  for (uint32_t v = 0; v < kValueCount; ++v)
    if (values_[v].first != kUnset)
      if (!order_.push_back(static_cast<uint16_t>(v))) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
  // Insertion sort by (first, fixed first): at most kValueCount entries.
  for (uint32_t i = 1; i < order_.count(); ++i) {
    const uint16_t key = order_[i];
    const Value& kv = values_[key];
    uint32_t j = i;
    while (j > 0) {
      const Value& pv = values_[order_[j - 1]];
      const bool after = pv.first > kv.first || (pv.first == kv.first && pv.fixed == kNoRegister && kv.fixed != kNoRegister);
      if (!after) break;
      order_[j] = order_[j - 1];
      --j;
    }
    order_[j] = key;
  }
  uint64_t busy[2] = {0, 0};
  auto set = [&](uint32_t r, bool on) {
    const uint64_t bit = uint64_t{1} << (r & 63);
    busy[r >> 6] = on ? busy[r >> 6] | bit : busy[r >> 6] & ~bit;
  };
  // Everything below the allocatable range is taken, except the attribute registers, which the fixed values hold.
  const uint32_t first_free = highest_reg_ + 1;
  for (uint32_t r = 0; r < first_free; ++r) set(r, true);
  if (!fragment_)
    for (uint32_t r = 8; r < 8 + 4 * attributes_; ++r) set(r, false);
  for (const uint16_t id : order_) {
    Value& v = values_[id];
    for (uint32_t k = 0; k < active_.count();) {
      const Value& a = values_[active_[k]];
      if (a.last < v.first) {
        set(a.reg, false);
        (void)active_.remove_at(k);
      } else {
        ++k;
      }
    }
    uint32_t reg = kRegisters;
    if (v.fixed != kNoRegister) {
      reg = v.fixed;
    } else {
      for (uint32_t r = first_free; r < kRegisters; ++r)
        if (!((busy[r >> 6] >> (r & 63)) & 1)) {
          reg = r;
          break;
        }
      if (reg == kRegisters) [[unlikely]] return fail(ShaderError::TooLarge, "more live values than registers");
    }
    v.reg = static_cast<uint8_t>(reg);
    set(reg, true);
    use_reg(reg);
    if (!active_.push_back(id)) [[unlikely]] return fail(ShaderError::OutOfMemory, "out of memory");
  }
  return ShaderError::None;
}

uint32_t Compiler::input_reg(uint32_t index, uint32_t component) const {
  if (fragment_) return input_base_[index] + component;
  const TgsiSemantic sem = p_.input_semantic[index];
  if (sem == TgsiSemantic::VertexId) return 5;
  if (sem == TgsiSemantic::Instance) return 6;
  return reg_of(kInBase + index * 4 + component);
}

AgxOperand Compiler::plain(const TgsiSrc& s, uint32_t component, uint32_t slot) {
  switch (s.file) {
    case TgsiFile::Temp:
      return r32(reg_of(s.index * 4 + component));
    case TgsiFile::Out:
      if (!fragment_) return r32(reg_of(kOutBase + s.index * 4 + component));
      if (s.index == depth_output_) return r32(component == 2 ? kAgxDepthRegister : scratch(kScratchSink));
      return r32(kAgxColorRegisterBase + 4 * color_of_output_[s.index] + component);
    case TgsiFile::In:
      if (!fragment_ && p_.input_semantic[s.index] != TgsiSemantic::VertexId && p_.input_semantic[s.index] != TgsiSemantic::Instance &&
          reg_of(kInBase + s.index * 4 + component) == kNoRegister)
        return r32(scratch(kScratchZero));
      return r32(input_reg(s.index, component));
    case TgsiFile::Const:
      return AgxOperand::uniform(const_base_ + 8 * s.index + 2 * component, 32);
    case TgsiFile::Imm:
      ldimm(scratch(kScratchSource + slot), immediate_bits(p_.immediates[s.index], component));
      return r32(scratch(kScratchSource + slot));
    case TgsiFile::None:
      break;
  }
  return r32(scratch(kScratchZero));
}

AgxOperand Compiler::fsrc_plain(const TgsiSrc& s, uint32_t c, uint32_t slot) {
  const AgxOperand o = fsrc(s, c, slot);
  if (!o.abs && !o.neg) return o;
  const uint32_t reg = scratch(kScratchSource + slot);
  fmov(reg, o);
  return r32(reg);
}

AgxOperand Compiler::isrc(const TgsiSrc& s, uint32_t c, uint32_t slot) {
  AgxOperand o = plain(s, s.swizzle[c] & 3, slot);
  if (!s.absolute && !s.negate) return o;
  const uint32_t reg = scratch(kScratchSource + slot);
  if (s.absolute) {
    // |x| = x < 0 ? 0 - x : x
    const uint32_t t = scratch(kScratchTemp + 3);
    emit(AgxOp::Isub, {r32(t), AgxOperand::imm(0), o});
    icsel(reg, o, AgxOperand::imm(0), r32(t), o, AgxIcond::Slt);
    o = r32(reg);
  }
  if (s.negate) emit(AgxOp::Isub, {r32(reg), AgxOperand::imm(0), o});
  return r32(reg);
}

uint32_t Compiler::dest_reg(const TgsiInst& in, uint32_t c) const {
  if (in.dst.file == TgsiFile::Temp) return reg_of(in.dst.index * 4 + c);
  if (!fragment_) return reg_of(kOutBase + in.dst.index * 4 + c);
  if (in.dst.index == depth_output_) return c == 2 ? kAgxDepthRegister : scratch(kScratchSink);
  return kAgxColorRegisterBase + 4 * color_of_output_[in.dst.index] + c;
}

void Compiler::prologue() {
  if (branches_) ldimm16(0, 0);   // r0l: the nesting counter starts at 0
  ldimm(scratch(kScratchZero), 0);
  if (!fragment_) return;
  if (discards_) ldimm16(kAgxSampleMaskHalf, 0xFF);
  const AgxFieldValue center[] = {{AgxField::Interpolation, static_cast<uint32_t>(AgxInterpolation::Center)}};
  for (uint32_t i = 0; i < p_.inputs; ++i) {
    if (input_read_[i] == 0) continue;
    const uint32_t base = input_base_[i];
    const TgsiSemantic sem = p_.input_semantic[i];
    if (sem == TgsiSemantic::Position) {
      // x, y: the pixel's position (16-bit thread position in the grid) plus one half; z: fragment Z; w: the W coefficient.
      const uint32_t half = scratch(kScratchHalf) * 2;
      const AgxSr sr[2] = {AgxSr::ThreadInGridX, AgxSr::ThreadInGridY};
      ldimm(scratch(kScratchTemp), kHalf);
      for (uint32_t k = 0; k < 2; ++k) {
        const AgxFieldValue f[] = {{AgxField::Sr, static_cast<uint32_t>(sr[k])}};
        emit(AgxOp::Mfsr, {AgxOperand::reg(half, 16)}, f);
        convert(AgxOp::U16ToF, base + k, AgxOperand::reg(half, 16), AgxRound::Rte);
        emit(AgxOp::Fadd, {r32(base + k), r32(base + k), r32(scratch(kScratchTemp))});
      }
      AgxOperand d = r32(base + 2);
      d.count_field = 1;
      if (reads_z_) {
        emit(AgxOp::Iter, {d, AgxOperand::of(AgxValueKind::Cf, kAgxZCoefficient), AgxOperand::none()}, center);
      } else {
        mov(base + 2, r32(scratch(kScratchZero)));
      }
      d = r32(base + 3);
      d.count_field = 1;
      emit(AgxOp::Iter, {d, AgxOperand::of(AgxValueKind::Cf, kAgxWCoefficient), AgxOperand::none()}, center);
      continue;
    }
    if (sem == TgsiSemantic::Face) {
      // +1 for front faces, -1 for back faces; y and z 0, w 1.
      const uint32_t half = scratch(kScratchHalf) * 2;
      const AgxFieldValue f[] = {{AgxField::Sr, static_cast<uint32_t>(AgxSr::Backfacing)}};
      emit(AgxOp::Mfsr, {AgxOperand::reg(half, 16)}, f);
      ldimm(scratch(kScratchTemp), kOne);
      ldimm(scratch(kScratchTemp + 1), kMinusOne);
      icsel(base, AgxOperand::reg(half, 16), AgxOperand::imm(0), r32(scratch(kScratchTemp)), r32(scratch(kScratchTemp + 1)), AgxIcond::Ieq);
      mov(base + 1, r32(scratch(kScratchZero)));
      mov(base + 2, r32(scratch(kScratchZero)));
      mov(base + 3, r32(scratch(kScratchTemp)));
      continue;
    }
    const uint32_t count = input_count_[i];
    if (p_.input_flat[i]) {
      // ldcf loads the three coefficients of one component; the third is the constant term, the value of a flat input.
      for (uint32_t k = 0; k < count; ++k) {
        AgxOperand d = r32(scratch(kScratchTexel));
        d.count = 3;
        emit(AgxOp::Ldcf, {d, AgxOperand::of(AgxValueKind::Cf, input_cf_[i] + k), AgxOperand::none()});
        mov(base + k, r32(scratch(kScratchTexel) + 2));
      }
    } else {
      AgxOperand d = r32(base);
      d.count_field = static_cast<uint8_t>(count & 3);
      emit(AgxOp::Iterproj,
           {d, AgxOperand::of(AgxValueKind::Cf, input_cf_[i]), AgxOperand::of(AgxValueKind::Cf, kAgxWCoefficient), AgxOperand::none()},
           center);
    }
    for (uint32_t k = count; k < 4; ++k) mov(base + k, r32(scratch(kScratchZero)));   // components past those interpolated
  }
}

void Compiler::lower_component(const TgsiInst& in, uint32_t c, uint32_t t) {
  const TgsiSrc& s0 = in.src[0];
  const TgsiSrc& s1 = in.src[1];
  const TgsiSrc& s2 = in.src[2];
  const uint32_t t0 = scratch(kScratchTemp), t1 = scratch(kScratchTemp + 1);
  const AgxOperand zero = r32(scratch(kScratchZero));
  switch (in.op) {
    case TgsiOp::Mov: {
      const AgxOperand o = fsrc(s0, c, 0);
      if (o.abs || o.neg) fmov(t, o);
      else mov(t, o);
      break;
    }
    case TgsiOp::Add: emit(AgxOp::Fadd, {r32(t), fsrc(s0, c, 0), fsrc(s1, c, 1)}); break;
    case TgsiOp::Sub: emit(AgxOp::Fadd, {r32(t), fsrc(s0, c, 0), negated(fsrc(s1, c, 1))}); break;
    case TgsiOp::Mul: emit(AgxOp::Fmul, {r32(t), fsrc(s0, c, 0), fsrc(s1, c, 1)}); break;
    case TgsiOp::Mad: emit(AgxOp::Ffma, {r32(t), fsrc(s0, c, 0), fsrc(s1, c, 1), fsrc(s2, c, 2)}); break;
    case TgsiOp::Div:
      emit(AgxOp::Rcp, {r32(t0), fsrc(s1, c, 1)});
      emit(AgxOp::Fmul, {r32(t), fsrc(s0, c, 0), r32(t0)});
      break;
    case TgsiOp::Lrp:   // s0 * s1 + (1 - s0) * s2 = s0 * (s1 - s2) + s2
      emit(AgxOp::Fadd, {r32(t0), fsrc(s1, c, 1), negated(fsrc(s2, c, 2))});
      emit(AgxOp::Ffma, {r32(t), fsrc(s0, c, 0), r32(t0), fsrc(s2, c, 2)});
      break;
    case TgsiOp::Max: case TgsiOp::Min: {
      // The "n" conditions return the other operand when one is NaN (Mesa's fmin/fmax).
      const AgxOperand a = fsrc_plain(s0, c, 0), b = fsrc_plain(s1, c, 1);
      fcsel(t, a, b, a, b, in.op == TgsiOp::Max ? AgxFcond::Fgtn : AgxFcond::Fltn);
      break;
    }
    case TgsiOp::Abs: fmov(t, modified(plain(s0, s0.swizzle[c] & 3, 0), true, false)); break;
    case TgsiOp::Neg: fmov(t, negated(fsrc(s0, c, 0))); break;
    case TgsiOp::Frc:
      emit(AgxOp::Floor, {r32(t0), fsrc(s0, c, 0)});
      emit(AgxOp::Fadd, {r32(t), fsrc(s0, c, 0), modified(r32(t0), false, true)});
      break;
    case TgsiOp::Flr: emit(AgxOp::Floor, {r32(t), fsrc(s0, c, 0)}); break;
    case TgsiOp::Ceil: emit(AgxOp::Ceil, {r32(t), fsrc(s0, c, 0)}); break;
    case TgsiOp::Trunc: emit(AgxOp::Trunc, {r32(t), fsrc(s0, c, 0)}); break;
    case TgsiOp::Round: emit(AgxOp::Rint, {r32(t), fsrc(s0, c, 0)}); break;   // to nearest, ties to even
    case TgsiOp::Ssg: {
      const AgxOperand a = fsrc(s0, c, 0);
      ldimm(t0, kOne);
      ldimm(t1, kMinusOne);
      fcsel(scratch(kScratchTemp + 2), a, zero, r32(t0), zero, AgxFcond::Fgt);
      fcsel(t, a, zero, r32(t1), r32(scratch(kScratchTemp + 2)), AgxFcond::Flt);
      break;
    }
    case TgsiOp::Cmp: {
      const AgxOperand x = fsrc_plain(s1, c, 1), y = fsrc_plain(s2, c, 2);
      fcsel(t, fsrc(s0, c, 0), zero, x, y, AgxFcond::Flt);
      break;
    }
    case TgsiOp::Seq: case TgsiOp::Sne: case TgsiOp::Sge: case TgsiOp::Slt: case TgsiOp::Sgt: case TgsiOp::Sle:
    case TgsiOp::Fseq: case TgsiOp::Fsne: case TgsiOp::Fslt: case TgsiOp::Fsge: {
      const bool mask = in.op == TgsiOp::Fseq || in.op == TgsiOp::Fsne || in.op == TgsiOp::Fslt || in.op == TgsiOp::Fsge;
      ldimm(t0, mask ? kAllOnes : kOne);
      const AgxOperand a = fsrc(s0, c, 0), b = fsrc(s1, c, 1), yes = r32(t0);
      switch (in.op) {
        case TgsiOp::Seq: case TgsiOp::Fseq: fcsel(t, a, b, yes, zero, AgxFcond::Feq); break;
        case TgsiOp::Sne: case TgsiOp::Fsne: fcsel(t, a, b, zero, yes, AgxFcond::Feq); break;   // unordered: NaN gives true
        case TgsiOp::Sge: case TgsiOp::Fsge: fcsel(t, a, b, yes, zero, AgxFcond::Fgte); break;
        case TgsiOp::Slt: case TgsiOp::Fslt: fcsel(t, a, b, yes, zero, AgxFcond::Flt); break;
        case TgsiOp::Sgt: fcsel(t, a, b, yes, zero, AgxFcond::Fgt); break;
        default: fcsel(t, a, b, yes, zero, AgxFcond::Flte); break;
      }
      break;
    }
    case TgsiOp::Useq: case TgsiOp::Usne: case TgsiOp::Uslt: case TgsiOp::Usge: case TgsiOp::Islt: case TgsiOp::Isge: {
      ldimm(t0, kAllOnes);
      const AgxOperand a = isrc(s0, c, 0), b = isrc(s1, c, 1), yes = r32(t0);
      switch (in.op) {
        case TgsiOp::Useq: icsel(t, a, b, yes, zero, AgxIcond::Ieq); break;
        case TgsiOp::Usne: icsel(t, a, b, zero, yes, AgxIcond::Ieq); break;
        case TgsiOp::Uslt: icsel(t, a, b, yes, zero, AgxIcond::Ult); break;
        case TgsiOp::Usge: icsel(t, a, b, zero, yes, AgxIcond::Ult); break;
        case TgsiOp::Islt: icsel(t, a, b, yes, zero, AgxIcond::Slt); break;
        default: icsel(t, a, b, zero, yes, AgxIcond::Slt); break;
      }
      break;
    }
    case TgsiOp::Uadd: emit(AgxOp::Iadd, {r32(t), isrc(s0, c, 0), isrc(s1, c, 1)}); break;
    case TgsiOp::Umul: emit(AgxOp::Imul, {r32(t), isrc(s0, c, 0), isrc(s1, c, 1)}); break;
    case TgsiOp::UmulHi: {
      // The 64-bit product of the zero-extended sources; its high half is the result.
      const uint32_t pair = scratch(kScratchPair);
      emit(AgxOp::Imul, {AgxOperand::reg(pair * 2, 64), isrc(s0, c, 0), isrc(s1, c, 1)});
      mov(t, r32(pair + 1));
      break;
    }
    case TgsiOp::Umad: emit(AgxOp::Imadd, {r32(t), isrc(s0, c, 0), isrc(s1, c, 1), isrc(s2, c, 2)}); break;
    case TgsiOp::Ineg: emit(AgxOp::Isub, {r32(t), AgxOperand::imm(0), isrc(s0, c, 0)}); break;
    case TgsiOp::Imax: case TgsiOp::Imin: case TgsiOp::Umax: case TgsiOp::Umin: {
      const AgxOperand a = isrc(s0, c, 0), b = isrc(s1, c, 1);
      const AgxIcond cond = in.op == TgsiOp::Imax ? AgxIcond::Sgt : in.op == TgsiOp::Imin ? AgxIcond::Slt : in.op == TgsiOp::Umax ? AgxIcond::Ugt
                                                                                                                                    : AgxIcond::Ult;
      icsel(t, a, b, a, b, cond);
      break;
    }
    case TgsiOp::And: emit(AgxOp::And, {r32(t), isrc(s0, c, 0), isrc(s1, c, 1)}); break;
    case TgsiOp::Or: emit(AgxOp::Or, {r32(t), isrc(s0, c, 0), isrc(s1, c, 1)}); break;
    case TgsiOp::Xor: emit(AgxOp::Xor, {r32(t), isrc(s0, c, 0), isrc(s1, c, 1)}); break;
    case TgsiOp::Not: emit(AgxOp::Not, {r32(t), isrc(s0, c, 0)}); break;
    case TgsiOp::Shl: case TgsiOp::Ushr: case TgsiOp::Ishr: {
      // The count's low five bits (TGSI); the hardware's handling of larger counts is not documented.
      emit(AgxOp::And, {r32(t0), isrc(s1, c, 1), AgxOperand::imm(31)});
      const AgxOperand a = isrc(s0, c, 0);
      if (in.op == TgsiOp::Shl) emit(AgxOp::Shl, {r32(t), a, r32(t0)});
      else if (in.op == TgsiOp::Ushr) emit(AgxOp::Shr, {r32(t), a, r32(t0)});
      else emit(AgxOp::Asr, {r32(t), a, r32(t0), AgxOperand::imm(0)});
      break;
    }
    case TgsiOp::F2i: convert(AgxOp::FToS32, t, fsrc_plain(s0, c, 0), AgxRound::Rtz); break;
    case TgsiOp::F2u: convert(AgxOp::FToU32, t, fsrc_plain(s0, c, 0), AgxRound::Rtz); break;
    case TgsiOp::I2f: convert(AgxOp::S32ToF, t, isrc(s0, c, 0), AgxRound::Rte); break;
    case TgsiOp::U2f: convert(AgxOp::U32ToF, t, isrc(s0, c, 0), AgxRound::Rte); break;
    case TgsiOp::Ucmp: {
      const AgxOperand a = isrc(s0, c, 0), x = isrc(s1, c, 1), y = isrc(s2, c, 2);
      icsel(t, a, AgxOperand::imm(0), y, x, AgxIcond::Ieq);
      break;
    }
    case TgsiOp::Xpd: {
      // x = s0.y s1.z - s0.z s1.y, y = s0.z s1.x - s0.x s1.z, z = s0.x s1.y - s0.y s1.x, w = 1.
      static constexpr uint8_t kA[3] = {1, 2, 0}, kB[3] = {2, 0, 1};
      if (c == 3) {
        ldimm(t, kOne);
        break;
      }
      emit(AgxOp::Fmul, {r32(t0), fsrc(s0, kB[c], 0), fsrc(s1, kA[c], 1)});
      emit(AgxOp::Ffma, {r32(t), fsrc(s0, kA[c], 0), fsrc(s1, kB[c], 1), modified(r32(t0), false, true)});
      break;
    }
    default:
      fail(ShaderError::Unsupported, "an instruction this backend does not translate", in.line);
      break;
  }
}

void Compiler::lower_scalar(const TgsiInst& in, uint32_t q) {
  const TgsiSrc& s0 = in.src[0];
  const TgsiSrc& s1 = in.src[1];
  const uint32_t t0 = scratch(kScratchTemp), t1 = scratch(kScratchTemp + 1), t2 = scratch(kScratchTemp + 2);
  switch (in.op) {
    case TgsiOp::Rcp: emit(AgxOp::Rcp, {r32(q), fsrc(s0, 0, 0)}); break;
    case TgsiOp::Rsq: emit(AgxOp::Rsqrt, {r32(q), fsrc(s0, 0, 0)}); break;
    case TgsiOp::Sqrt:   // 1 / (1 / sqrt(x)): exact at 0 (1/inf) and at infinity
      emit(AgxOp::Rsqrt, {r32(q), fsrc(s0, 0, 0)});
      emit(AgxOp::Rcp, {r32(q), r32(q)});
      break;
    case TgsiOp::Ex2: emit(AgxOp::Exp2, {r32(q), fsrc(s0, 0, 0)}); break;
    case TgsiOp::Lg2: emit(AgxOp::Log2, {r32(q), fsrc(s0, 0, 0)}); break;
    case TgsiOp::Pow:
      emit(AgxOp::Log2, {r32(q), fsrc(s0, 0, 0)});
      emit(AgxOp::Fmul, {r32(q), r32(q), fsrc(s1, 0, 1)});
      emit(AgxOp::Exp2, {r32(q), r32(q)});
      break;
    case TgsiOp::Sin: case TgsiOp::Cos:
      // Mesa's sequence: turns = x / (2 pi) (+ 1/4 for the cosine), quadrants = fract(turns) * 4, then sinr gives the fixup and sinc the
      // sinc of the first quadrant; their product is the sine.
      ldimm(t0, kInverseTwoPi);
      emit(AgxOp::Fmul, {r32(q), fsrc(s0, 0, 0), r32(t0)});
      if (in.op == TgsiOp::Cos) {
        ldimm(t0, kQuarter);
        emit(AgxOp::Fadd, {r32(q), r32(q), r32(t0)});
      }
      emit(AgxOp::Floor, {r32(t1), r32(q)});
      emit(AgxOp::Fadd, {r32(q), r32(q), modified(r32(t1), false, true)});
      ldimm(t0, kFour);
      emit(AgxOp::Fmul, {r32(q), r32(q), r32(t0)});
      emit(AgxOp::Sinr, {r32(t1), r32(q)});
      emit(AgxOp::Sinc, {r32(t2), r32(t1)});
      emit(AgxOp::Fmul, {r32(q), r32(t2), r32(t1)});
      break;
    default: {   // Dp2, Dp3, Dp4
      const uint32_t n = in.op == TgsiOp::Dp2 ? 2 : in.op == TgsiOp::Dp3 ? 3 : 4;
      emit(AgxOp::Fmul, {r32(q), fsrc(s0, 0, 0), fsrc(s1, 0, 1)});
      for (uint32_t k = 1; k < n; ++k) emit(AgxOp::Ffma, {r32(q), fsrc(s0, k, 0), fsrc(s1, k, 1), r32(q)});
      break;
    }
  }
}

void Compiler::lower_texture(const TgsiInst& in) {
  static constexpr AgxDim kDim[7] = {AgxDim::V2d, AgxDim::V3d, AgxDim::Cube, AgxDim::V2dArray, AgxDim::V1d, AgxDim::V1dArray, AgxDim::CubeArray};
  static constexpr uint8_t kCoords[7] = {2, 3, 3, 3, 1, 2, 4};
  const uint8_t target = p_.sampler_target[in.sampler];
  const uint32_t coords = scratch(kScratchCoords), texel = scratch(kScratchTexel);
  for (uint32_t k = 0; k < kCoords[target]; ++k) {
    const AgxOperand o = fsrc(in.src[0], k, 0);
    if (o.abs || o.neg) fmov(coords + k, o);
    else mov(coords + k, o);
  }
  if (is_array_target(target)) {
    // The layer (the last coordinate) becomes an integer: rounded to nearest even, negative and NaN to 0, clamped to the layer count
    // - 1 (the uniform of this sampler; a cube array counts cubes), in the low 16 bits of its 32-bit register (Mesa's lowering).
    const uint32_t layer = coords + kCoords[target] - 1;
    const uint32_t t0 = scratch(kScratchTemp);
    emit(AgxOp::Rint, {r32(layer), r32(layer)});
    fcsel(layer, r32(layer), r32(scratch(kScratchZero)), r32(layer), r32(scratch(kScratchZero)), AgxFcond::Fgt);
    convert(AgxOp::FToU32, layer, r32(layer), AgxRound::Rtz);
    emit(AgxOp::Isub, {r32(t0), AgxOperand::uniform(layer_base_ + 2 * in.sampler, 32), AgxOperand::imm(1)});
    icsel(layer, r32(layer), r32(t0), r32(t0), r32(layer), AgxIcond::Ugt);
    ldimm(t0, 0xFFFF);
    emit(AgxOp::And, {r32(layer), r32(layer), r32(t0)});
  }
  AgxOperand lod = AgxOperand::imm(0);
  AgxLodType lod_type = AgxLodType::AutoLod;
  if (in.op != TgsiOp::Tex) {
    // The bias or level is read as fp16 (Mesa narrows it): a float add with a 16-bit destination rounds it.
    const uint32_t half = scratch(kScratchHalf) * 2;
    emit(AgxOp::Fadd, {AgxOperand::reg(half, 16), fsrc(in.src[0], 3, 1), neg_zero()});
    lod = AgxOperand::reg(half, 16);
    // The lod operand's cases 9 (bits 0101: automatic level plus a register bias) and 8 (0110: an explicit level from a register).
    lod.force_case = in.op == TgsiOp::Txb ? 8 : 7;
    lod_type = in.op == TgsiOp::Txb ? AgxLodType::AutoLodBias5 : AgxLodType::LodMin6;
  }
  AgxOperand dest = r32(texel);
  dest.mask = 0xF;
  const AgxFieldValue fields[] = {{AgxField::Dim, static_cast<uint32_t>(kDim[target])},
                                  {AgxField::Mask, 0xF},
                                  {AgxField::LodType, static_cast<uint32_t>(lod_type)}};
  emit(AgxOp::Smpf,
       {dest, AgxOperand::none(), AgxOperand::of(AgxValueKind::Ts, in.sampler), AgxOperand::of(AgxValueKind::Ss, in.sampler), r32(coords), lod,
        AgxOperand::none()},
       fields);
  emit_fields(AgxOp::Wait, {{AgxField::Group, static_cast<uint32_t>(AgxGroup::A)}});
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(in.dst.mask & (1u << c))) continue;
    const uint32_t d = dest_reg(in, c);
    if (in.dst.saturate) emit(AgxOp::Fadd, {r32(d), r32(texel + c), neg_zero()}, {{AgxField::Saturate, 1}});
    else mov(d, r32(texel + c));
  }
}

void Compiler::lower_kill(const TgsiInst& in) {
  if (in.op == TgsiOp::Kill) {
    ldimm16(kAgxSampleMaskHalf, 0);
    return;
  }
  // KILL_IF: every sample of the pixel goes when any component is below zero.
  for (uint32_t c = 0; c < 4; ++c) {
    const AgxFieldValue f[] = {{AgxField::Nest, 1}, {AgxField::Cond, static_cast<uint32_t>(AgxFcond::Flt)}};
    emit(AgxOp::IfFcmp, {fsrc(in.src[0], c, 0), r32(scratch(kScratchZero))}, f);
    ldimm16(kAgxSampleMaskHalf, 0);
    emit_fields(AgxOp::PopExec, {{AgxField::Nest, 1}});
  }
}

void Compiler::lower(const TgsiInst& in) {
  switch (in.op) {
    case TgsiOp::If: {
      // Threads where src.x != 0.0 stay active (Fneq is Feq inverted: NaN counts as true).
      const AgxFieldValue f[] = {{AgxField::Nest, 1}, {AgxField::Cond, static_cast<uint32_t>(AgxFcond::Fneq)}};
      emit(AgxOp::IfFcmp, {fsrc(in.src[0], 0, 0), r32(scratch(kScratchZero))}, f);
      return;
    }
    case TgsiOp::Uif: {
      const AgxFieldValue f[] = {{AgxField::Nest, 1}, {AgxField::Cond, static_cast<uint32_t>(AgxIcond::Ine)}};
      emit(AgxOp::IfIcmp, {isrc(in.src[0], 0, 0), AgxOperand::imm(0)}, f);
      return;
    }
    case TgsiOp::Else: {
      // An unconditional else: 0.0 == 0.0 (the form Mesa and Apple's compiler emit).
      const AgxFieldValue f[] = {{AgxField::Nest, 1}, {AgxField::Cond, static_cast<uint32_t>(AgxFcond::Feq)}};
      emit(AgxOp::ElseFcmp, {r32(scratch(kScratchZero)), r32(scratch(kScratchZero))}, f);
      return;
    }
    case TgsiOp::EndIf:
      emit_fields(AgxOp::PopExec, {{AgxField::Nest, 1}});
      return;
    case TgsiOp::Kill: case TgsiOp::KillIf:
      lower_kill(in);
      return;
    case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl:
      lower_texture(in);
      return;
    default:
      break;
  }
  if (in.dst.file == TgsiFile::None || in.dst.mask == 0) return;
  if (is_scalar_op(in.op)) {
    const uint32_t q = scratch(kScratchResult);
    lower_scalar(in, q);
    if (in.dst.saturate) saturate(q);
    for (uint32_t c = 0; c < 4; ++c)
      if (in.dst.mask & (1u << c)) mov(dest_reg(in, c), r32(q));
    return;
  }
  // A destination that is also a source (or XPD, which reads across components) is computed into scratch first, so that writing one
  // component cannot change a source another component still reads.
  bool alias = in.op == TgsiOp::Xpd;
  for (uint32_t s = 0; s < in.src_count && s < 3; ++s)
    alias |= in.src[s].file == in.dst.file && in.src[s].index == in.dst.index;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(in.dst.mask & (1u << c))) continue;
    const uint32_t t = alias ? scratch(kScratchResult + c) : dest_reg(in, c);
    lower_component(in, c, t);
    if (in.dst.saturate) saturate(t);
  }
  if (alias)
    for (uint32_t c = 0; c < 4; ++c)
      if (in.dst.mask & (1u << c)) mov(dest_reg(in, c), r32(scratch(kScratchResult + c)));
}

void Compiler::body() {
  for (uint32_t i = 0; i < end_ && error_ == ShaderError::None; ++i) lower(p_.instructions[i]);
}

void Compiler::epilogue() {
  if (fragment_) {
    if (p_.color0_writes_all_cbufs && (colors_written_ & 1))
      for (uint32_t t = 1; t < color_targets_; ++t)
        for (uint32_t c = 0; c < 4; ++c) mov(kAgxColorRegisterBase + 4 * t + c, r32(kAgxColorRegisterBase + c));
    return;
  }
  // Every vertex output slot in order (11.5); components never written store 0. The last st_var says so.
  uint32_t slot_reg[TgsiShader::kMaxOutputs * 4 + 1];
  for (uint32_t s = 0; s < vertex_slots_; ++s) slot_reg[s] = scratch(kScratchZero);
  for (uint32_t o = 0; o < p_.outputs; ++o) {
    const uint32_t comps = o == psize_output_ ? 1 : 4;
    for (uint32_t c = 0; c < comps; ++c) {
      const uint32_t r = reg_of(kOutBase + o * 4 + c);
      if (r != kNoRegister) slot_reg[output_slot_[o] + c] = r;
    }
  }
  for (uint32_t s = 0; s < vertex_slots_; ++s) {
    const AgxFieldValue f[] = {{AgxField::Last, s + 1 == vertex_slots_ ? 1u : 0u}};
    emit(AgxOp::StVar, {r32(slot_reg[s]), AgxOperand::imm(s)}, f);
  }
}

ShaderError Compiler::finish() {
  if (!writer_.ok()) [[unlikely]] {
    if (writer_.out_of_memory()) return fail(ShaderError::OutOfMemory, "out of memory");
    return fail(ShaderError::Unsupported, agx_opcode(writer_.failed_op()).mnemonic);
  }
  const uint32_t bytes = writer_.offset();
  if (options_.max_code_bytes != 0 && bytes > options_.max_code_bytes) [[unlikely]] return fail(ShaderError::TooLarge, "more code than allowed");
  gpu::ShaderMetadata& m = out_.metadata;
  m.stage = fragment_ ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  m.code_bytes = bytes;
  m.code_alignment = 4;
  m.input_count = p_.inputs;
  m.output_count = p_.outputs;
  for (uint32_t i = 0; i < p_.inputs; ++i) {
    gpu::ShaderLink& l = m.inputs[i];
    l.semantic = p_.input_semantic[i];
    l.semantic_index = p_.input_semantic_index[i];
    l.flat = p_.input_flat[i];
    const bool system = l.semantic == TgsiSemantic::VertexId || l.semantic == TgsiSemantic::Instance || l.semantic == TgsiSemantic::Position ||
                        l.semantic == TgsiSemantic::Face;
    if (fragment_) {
      l.location = !system && input_read_[i] ? input_cf_[i] : gpu::ShaderLink::kNoLocation;
      if (!system && input_read_[i]) m.target[kAgxTargetInputComponents] |= (input_count_[i] - 1u) << (2 * i);
    } else {
      l.location = !system ? static_cast<uint16_t>(i) : gpu::ShaderLink::kNoLocation;
    }
  }
  for (uint32_t o = 0; o < p_.outputs; ++o) {
    gpu::ShaderLink& l = m.outputs[o];
    l.semantic = p_.output_semantic[o];
    l.semantic_index = p_.output_semantic_index[o];
    if (fragment_) l.location = o == depth_output_ ? gpu::ShaderLink::kNoLocation : color_of_output_[o];
    else l.location = static_cast<uint16_t>(output_slot_[o]);
  }
  m.attributes_used = attribute_mask_;
  m.samplers_used = sampler_mask_;
  m.color_outputs = fragment_ ? colors_written_ : 0;
  m.constant_rows = reads_const_ ? highest_const_ + 1 : 0;
  m.uniform_count = 0;
  m.discards = discards_;
  m.target[kAgxTargetGeneralHalves] = align_up(2 * (highest_reg_ + 1), 8);
  m.target[kAgxTargetConstantBase] = const_base_;
  m.target[kAgxTargetUniformHalves] = reads_const_ ? const_base_ + 8 * (highest_const_ + 1) : fragment_ ? kAgxFragmentUniformHalves : 6 * attributes_ + 5;
  m.target[kAgxTargetLayerCountBase] = array_samplers_ != 0 ? layer_base_ : kAgxNoSlot;
  m.target[kAgxTargetArraySamplers] = array_samplers_;
  if (array_samplers_ != 0) m.target[kAgxTargetUniformHalves] = layer_base_ + 2 * (32 - static_cast<uint32_t>(__builtin_clz(array_samplers_)));
  m.target[kAgxTargetTextureStates] = samplers_;
  m.target[kAgxTargetSamplerStates] = samplers_;
  m.target[kAgxTargetSystemValues] = system_values_;
  if (fragment_) {
    m.target[kAgxTargetCoefficientRegisters] = coefficients_;
    m.target[kAgxTargetReadsZ] = reads_z_;
    m.target[kAgxTargetWritesSampleMask] = discards_;
    m.target[kAgxTargetColorRegisters] = colors_written_;
    m.target[kAgxTargetWritesDepth] = m.writes_depth;
    m.target[kAgxTargetPointSizeSlot] = kAgxNoSlot;
  } else {
    m.target[kAgxTargetAttributeCount] = attributes_;
    m.target[kAgxTargetVertexOutputs] = vertex_slots_;
    m.target[kAgxTargetPointSizeSlot] = psize_slot_;
  }
  return ShaderError::None;
}

ShaderError Compiler::run() {
  fragment_ = p_.fragment;
  if (fragment_ && options_.standalone) [[unlikely]]
    return fail(ShaderError::Unsupported, "a fragment program needs its epilog: compile with standalone = false and append agx_fragment_epilog");
  if (scan() != ShaderError::None || layout() != ShaderError::None || allocate() != ShaderError::None) [[unlikely]] return error_;
  prologue();
  body();
  if (error_ != ShaderError::None) [[unlikely]] return error_;
  epilogue();
  if (!fragment_ && options_.standalone) (void)writer_.end();
  return finish();
}

}  // namespace

gpu::ShaderError AgxShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  if (!supports(source.stage)) [[unlikely]] {
    out.message = "AGX compiles vertex and fragment programs";
    return ShaderError::BadArgument;
  }
  TgsiShader storage(allocator_);
  ShaderError error;
  const TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] return error;
  out.code.clear();
  out.metadata = gpu::ShaderMetadata{};
  Compiler compiler(allocator_, *program, options, out);
  return compiler.run();
}

}  // namespace hardware::agx
