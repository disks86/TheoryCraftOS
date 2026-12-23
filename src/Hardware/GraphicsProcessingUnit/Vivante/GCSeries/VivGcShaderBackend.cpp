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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIsa.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::viv_gc {

namespace {

using gcn::TgsiFile;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gpu::ShaderError;
using isa::IsaField;

// --- The forms the backend emits, looked up by mnemonic once per backend.
enum Form : uint8_t {
  kNop, kAdd, kMad, kMul, kDp3, kDp4, kMov, kRcp, kRsq, kSelect, kSet, kExp, kLog, kFrc, kBranch, kBranchBinary, kBranchUnary,
  kTexkill, kTexkillUnary, kTexld, kTexldb, kTexldl, kSqrt, kSin, kCos, kFloor, kCeil, kSign, kI2f, kF2i, kCmp, kImullo0, kImulhi0,
  kIabs, kLshift, kRshift, kOr, kAnd, kXor, kNot, kFormCount
};
constexpr const char* kFormNames[kFormCount] = {
    "nop", "add", "mad", "mul", "dp3", "dp4", "mov", "rcp", "rsq", "select", "set", "exp", "log", "frc", "branch", "branch_binary",
    "branch_unary", "texkill", "texkill_unary", "texld", "texldb", "texldl", "sqrt", "sin", "cos", "floor", "ceil", "sign", "i2f", "f2i",
    "cmp", "imullo0", "imulhi0", "iabs", "lshift", "rshift", "or", "and", "xor", "not"};

// Conditions (GCSeries.Isa.md "cond").
constexpr uint8_t kCondGt = 1, kCondLt = 2, kCondGe = 3, kCondLe = 4, kCondEq = 5, kCondNe = 6, kCondNot = 10, kCondNz = 11, kCondGz = 13,
                  kCondLz = 15;

// Float bit patterns of the constants the lowerings use (no floating point in this file: the kernels have none).
constexpr uint32_t kF0 = 0x00000000u, kHalf = 0x3F000000u, kThreeQuarters = 0x3F400000u, kOne = 0x3F800000u, kTwo = 0x40000000u,
                   kFour = 0x40800000u, kInvTwoPi = 0x3E22F983u, kInvPi = 0x3EA2F983u, kTwoOverPi = 0x3F22F983u,
                   kSinRefine = 0x3E666666u;   // 0.225
constexpr uint32_t kSignBit = 0x80000000u;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kShiftMask = 31;

constexpr uint32_t kMaxNativeTemps = 128;        // DST REG is 7 bits
constexpr uint32_t kMaxBranchDepth = 32;
constexpr uint32_t kMaxRenderTargets = 8;
constexpr uint32_t kTexIdLimit = 32;              // TEX_ID is 5 bits
// Sampler numbering (section 11 "Textures"): TE 8 fragment + 4 vertex (GC400: none), NTE 16 + 16 with vertex samplers from 16, HALTI5
// descriptors 16 + 16 with the vertex base in VS_SAMPLER_BASE (TEX_ID 0-based), likewise with unified samplers.
constexpr uint32_t kTeFragment = 8, kTeVertex = 4, kNteFragment = 16, kNteVertex = 16;

constexpr uint8_t swz(uint8_t x, uint8_t y, uint8_t z, uint8_t w) { return static_cast<uint8_t>(x | y << 2 | z << 4 | w << 6); }
constexpr uint8_t broadcast(uint32_t c) { return swz(c & 3, c & 3, c & 3, c & 3); }
constexpr uint32_t swz_component(uint8_t s, uint32_t c) { return (s >> (2 * c)) & 3; }
// `outer` applied to an operand already swizzled by `inner`: component c reads inner[outer[c]].
constexpr uint8_t compose(uint8_t inner, uint8_t outer) {
  uint8_t out = 0;
  for (uint32_t c = 0; c < 4; ++c) out = static_cast<uint8_t>(out | swz_component(inner, swz_component(outer, c)) << (2 * c));
  return out;
}

// The bits of an immediate component. TgsiParse keeps immediates as `float` (the integers' bits for UINT32 / INT32); the kernels are built
// without floating point, so the four 4-byte values are read as bytes within the object's own size. TgsiImmediate is a trivially copyable
// array of four 4-byte values without padding (the static_assert), and every target is little-endian.
uint32_t immediate_word(const gcn::TgsiImmediate& imm, uint32_t component) {
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((component & 3) * 4, 4);
  return static_cast<uint32_t>(v[0]) | static_cast<uint32_t>(v[1]) << 8 | static_cast<uint32_t>(v[2]) << 16 | static_cast<uint32_t>(v[3]) << 24;
}

// --- Machine instructions on virtual registers.
enum class Kind : uint8_t { None, Vreg, Uniform, Immediate, Internal, Imm /* a TGSI IMM operand, resolved when emitted */ };

struct MSrc {
  Kind kind = Kind::None;
  uint16_t index = 0;   // vreg, uniform row, internal register, TGSI IMM index
  uint8_t swizzle = kIsaSwizzleIdentity;
  bool neg = false, abs = false;
  IsaImmediate imm_kind = IsaImmediate::F20;
  uint32_t imm_bits = 0;    // the encoded 20 bits
  uint32_t imm_value = 0;   // the 32-bit value they stand for (an immediate has no modifiers: emit() folds neg / abs into it)

  MSrc swizzled(uint8_t outer) const {
    MSrc s = *this;
    s.swizzle = compose(swizzle, outer);
    return s;
  }
  MSrc negated() const {
    MSrc s = *this;
    s.neg = !s.neg;
    return s;
  }
  MSrc absolute() const {
    MSrc s = *this;
    s.abs = true;
    s.neg = false;
    return s;
  }
};

MSrc vreg_src(uint16_t v, uint8_t swizzle = kIsaSwizzleIdentity) {
  MSrc s;
  s.kind = Kind::Vreg;
  s.index = v;
  s.swizzle = swizzle;
  return s;
}

struct MInst {
  uint8_t form = kNop;
  bool has_dst = false;
  uint16_t dst = 0;
  uint8_t mask = 0;
  MSrc src[3];
  uint8_t cond = 0;
  IsaType type = IsaType::F32;
  bool sat = false;
  uint8_t rmode = 0;
  bool tex = false;
  uint8_t tex_id = 0;
  int16_t label = -1;
};

constexpr bool integer_type(IsaType t) { return t != IsaType::F32 && t != IsaType::F16; }

struct VregInfo {
  int16_t fixed = -1;       // a native register the value must be in (inputs)
  bool live_in = false;     // written by the hardware before the program starts
  bool live_out = false;    // read by the hardware after it ends (outputs)
  int32_t first = INT32_MAX, last = -1;
  int16_t native = -1;
};

struct Frame {
  int16_t else_label = -1, end_label = -1;
};

class Compiler {
 public:
  Compiler(allocators::IAllocator& allocator, const VivGc3dCaps& caps, const uint16_t* forms, const gcn::TgsiShader& program,
           const gpu::ShaderOptions& options, gpu::ShaderBinary& out)
      : allocator_(allocator), caps_(caps), forms_(forms), p_(program), options_(options), out_(out), code_(allocator), labels_(allocator),
        vregs_(allocator), literals_(allocator) {}

  ShaderError run();

 private:
  // --- errors
  ShaderError fail(ShaderError e, const char* message, uint32_t line) {
    if (error_ == ShaderError::None) {
      error_ = e;
      out_.message = message;
      out_.line = line;
    }
    return e;
  }
  // fail() for the functions that return whether they succeeded.
  bool refuse(ShaderError e, const char* message, uint32_t line) {
    fail(e, message, line);
    return false;
  }
  bool ok() const { return error_ == ShaderError::None; }
  bool oom() {
    fail(ShaderError::OutOfMemory, "out of memory", line_);
    return false;
  }

  // --- capabilities
  bool immediates() const { return caps_.halti_at_least(2); }
  bool integers() const { return caps_.halti_at_least(2); }
  bool one_const_limit() const { return !caps_.has(MesaFeature::ShNoOneconstLimit); }
  bool fast_transcendentals() const { return caps_.has(MesaFeature::HasFastTranscendentals); }
  bool sqrt_trig() const { return caps_.has(MesaFeature::HasSqrtTrig); }
  bool sign_floor_ceil() const { return caps_.has(MesaFeature::HasSignFloorCeil); }

  // --- virtual registers
  uint16_t temp_vreg(uint32_t i) const { return static_cast<uint16_t>(i); }
  uint16_t in_vreg(uint32_t i) const { return static_cast<uint16_t>(p_.temps + i); }
  uint16_t out_vreg(uint32_t i) const { return static_cast<uint16_t>(p_.temps + p_.inputs + i); }
  uint16_t id_vreg() const { return static_cast<uint16_t>(p_.temps + p_.inputs + p_.outputs); }
  bool scratch(uint16_t* v) {
    if (vregs_.count() >= 0xFFFF) [[unlikely]] {
      fail(ShaderError::TooLarge, "too many values", line_);
      return false;
    }
    if (!vregs_.push_back(VregInfo{})) [[unlikely]] return oom();
    *v = static_cast<uint16_t>(vregs_.count() - 1);
    return true;
  }

  // --- labels
  bool new_label(int16_t* l) {
    if (labels_.count() >= 0x7FFF) [[unlikely]] {
      fail(ShaderError::TooLarge, "too many branches", line_);
      return false;
    }
    if (!labels_.push_back(-1)) [[unlikely]] return oom();
    *l = static_cast<int16_t>(labels_.count() - 1);
    return true;
  }
  void place(int16_t l) { labels_[static_cast<uint32_t>(l)] = static_cast<int32_t>(code_.count()); }

  // --- uniforms: CONST rows first, then literal rows
  uint32_t literal_rows() const { return static_cast<uint32_t>(literals_.count() / 4); }
  bool literal_row(const uint32_t words[4], uint16_t* row) {
    for (uint32_t r = 0; r < literal_rows(); ++r) {
      // The row single constants are still being packed into is not shared: its unfilled components are placeholders.
      if (static_cast<int32_t>(r) == scalar_row_) continue;
      bool same = true;
      for (uint32_t c = 0; c < 4; ++c) same &= literals_[r * 4 + c] == words[c];
      if (same) {
        *row = static_cast<uint16_t>(p_.consts + r);
        return true;
      }
    }
    if (p_.consts + literal_rows() >= 0x1FF) [[unlikely]] {
      fail(ShaderError::TooLarge, "too many uniforms", line_);
      return false;
    }
    for (uint32_t c = 0; c < 4; ++c)
      if (!literals_.push_back(words[c])) [[unlikely]] return oom();
    *row = static_cast<uint16_t>(p_.consts + literal_rows() - 1);
    return true;
  }
  // A single 32-bit value: an existing literal word, the open scalar row, or a new one.
  bool literal_scalar(uint32_t bits, MSrc* out) {
    for (uint32_t i = 0; i < literals_.count(); ++i) {
      if (literals_[i] == bits) {
        out->kind = Kind::Uniform;
        out->index = static_cast<uint16_t>(p_.consts + i / 4);
        out->swizzle = broadcast(i % 4);
        return true;
      }
    }
    if (scalar_row_ < 0 || scalar_fill_ >= 4) {
      // A new row; the components not filled yet repeat the value (placeholders, never read before they are filled).
      const uint32_t row_words[4] = {bits, bits, bits, bits};
      uint16_t row;
      scalar_row_ = -1;
      if (!literal_row(row_words, &row)) return false;
      scalar_row_ = static_cast<int32_t>(row - p_.consts);
      scalar_fill_ = 1;
      out->kind = Kind::Uniform;
      out->index = row;
      out->swizzle = broadcast(0);
      return true;
    }
    const uint32_t at = static_cast<uint32_t>(scalar_row_) * 4 + scalar_fill_;
    literals_[at] = bits;
    out->kind = Kind::Uniform;
    out->index = static_cast<uint16_t>(p_.consts + static_cast<uint32_t>(scalar_row_));
    out->swizzle = broadcast(scalar_fill_);
    ++scalar_fill_;
    return true;
  }

  // A value as an immediate of an instruction of `type` when the core has immediates and it fits; else empty.
  Optional<MSrc> immediate_for(uint32_t bits, IsaType type) const {
    if (!immediates()) return {};
    MSrc s;
    s.kind = Kind::Immediate;
    s.imm_value = bits;
    if (!integer_type(type)) {
      const Optional<uint32_t> f = immediate_f20(bits);
      if (!f.has_value()) return {};
      s.imm_kind = IsaImmediate::F20;
      s.imm_bits = f.value();
      return s;
    }
    if (const Optional<uint32_t> u = immediate_u20(bits); u.has_value()) {
      s.imm_kind = IsaImmediate::U20;
      s.imm_bits = u.value();
      return s;
    }
    if (const Optional<uint32_t> i = immediate_s20(static_cast<int32_t>(bits)); i.has_value()) {
      s.imm_kind = IsaImmediate::S20;
      s.imm_bits = i.value();
      return s;
    }
    return {};
  }
  // A constant operand for an instruction of `type`.
  bool constant(uint32_t bits, IsaType type, MSrc* out) {
    if (const Optional<MSrc> imm = immediate_for(bits, type); imm.has_value()) {
      *out = imm.value();
      return true;
    }
    *out = MSrc{};
    return literal_scalar(bits, out);
  }

  // --- emission
  uint32_t read_mask(const MInst& m) const {
    if (m.form == kDp3) return 0x7;
    if (m.form == kDp4 || !m.has_dst || m.tex) return 0xF;
    return m.mask;
  }
  static uint32_t apply_modifiers(uint32_t v, bool neg, bool abs, bool integer) {
    if (integer) {
      if (abs && static_cast<int32_t>(v) < 0) v = 0u - v;
      if (neg) v = 0u - v;
      return v;
    }
    if (abs) v &= ~kSignBit;
    if (neg) v ^= kSignBit;
    return v;
  }
  // A TGSI IMM operand: an immediate when every component read holds one value that fits, else its literal row (the modifiers applied
  // into a row of its own when they cannot stay on the operand: integer modifiers).
  bool resolve_imm(MSrc* s, uint32_t mask, IsaType type) {
    const gcn::TgsiImmediate& imm = p_.immediates[s->index];
    const bool integer = integer_type(type);
    uint32_t value = 0;
    bool first = true, same = true;
    for (uint32_t c = 0; c < 4; ++c) {
      if (!((mask >> c) & 1)) continue;
      const uint32_t v = apply_modifiers(immediate_word(imm, swz_component(s->swizzle, c)), s->neg, s->abs, integer);
      same &= first || v == value;
      value = v;
      first = false;
    }
    if (same && !first) {
      if (const Optional<MSrc> i = immediate_for(value, type); i.has_value()) {
        *s = i.value();
        return true;
      }
    }
    uint32_t words[4];
    const bool fold = integer && (s->neg || s->abs);
    for (uint32_t c = 0; c < 4; ++c) words[c] = fold ? apply_modifiers(immediate_word(imm, c), s->neg, s->abs, true) : immediate_word(imm, c);
    uint16_t row;
    if (!literal_row(words, &row)) return false;
    s->kind = Kind::Uniform;
    s->index = row;
    if (fold) s->neg = s->abs = false;
    return true;
  }

  bool append(const MInst& m) {
    if (!code_.push_back(m)) [[unlikely]] return oom();
    return true;
  }

  // Emits `m`, resolving TGSI IMM operands and the one-uniform limit (extra uniform rows copied into scratch registers first).
  bool emit(MInst m) {
    if (!ok()) return false;
    for (MSrc& s : m.src) {
      if (s.kind == Kind::Imm && !resolve_imm(&s, read_mask(m), m.type)) return false;
      if (s.kind == Kind::Immediate && (s.neg || s.abs)) {   // a lowering negated a constant: a constant of its own
        const uint32_t value = apply_modifiers(s.imm_value, s.neg, s.abs, integer_type(m.type));
        if (!constant(value, m.type, &s)) return false;
      }
    }
    if (one_const_limit()) {
      int32_t kept = -1;
      for (MSrc& s : m.src) {
        if (s.kind != Kind::Uniform) continue;
        if (kept < 0) {
          kept = s.index;
          continue;
        }
        if (s.index == kept) continue;
        uint16_t t;
        if (!scratch(&t)) return false;
        MInst mov;
        mov.form = kMov;
        mov.has_dst = true;
        mov.dst = t;
        mov.mask = 0xF;
        mov.src[2].kind = Kind::Uniform;
        mov.src[2].index = s.index;
        if (!append(mov)) return false;
        s.kind = Kind::Vreg;
        s.index = t;
      }
    }
    return append(m);
  }

  // Builders.
  static MInst alu(uint8_t form, uint16_t dst, uint8_t mask) {
    MInst m;
    m.form = form;
    m.has_dst = true;
    m.dst = dst;
    m.mask = mask;
    return m;
  }
  bool op1(uint8_t form, uint16_t dst, uint8_t mask, const MSrc& a, bool sat = false, IsaType type = IsaType::F32) {   // slot 2
    MInst m = alu(form, dst, mask);
    m.src[2] = a;
    m.sat = sat;
    m.type = type;
    return emit(m);
  }
  bool op02(uint8_t form, uint16_t dst, uint8_t mask, const MSrc& a, const MSrc& b, bool sat = false, IsaType type = IsaType::F32) {
    MInst m = alu(form, dst, mask);
    m.src[0] = a;
    m.src[2] = b;
    m.sat = sat;
    m.type = type;
    return emit(m);
  }
  bool op01(uint8_t form, uint16_t dst, uint8_t mask, const MSrc& a, const MSrc& b, bool sat = false, IsaType type = IsaType::F32, uint8_t cond = 0) {
    MInst m = alu(form, dst, mask);
    m.src[0] = a;
    m.src[1] = b;
    m.sat = sat;
    m.type = type;
    m.cond = cond;
    return emit(m);
  }
  bool op012(uint8_t form, uint16_t dst, uint8_t mask, const MSrc& a, const MSrc& b, const MSrc& c, bool sat = false, IsaType type = IsaType::F32,
             uint8_t cond = 0) {
    MInst m = alu(form, dst, mask);
    m.src[0] = a;
    m.src[1] = b;
    m.src[2] = c;
    m.sat = sat;
    m.type = type;
    m.cond = cond;
    return emit(m);
  }
  bool op0(uint8_t form, uint16_t dst, uint8_t mask, const MSrc& a, IsaType type) {   // slot 0 only (I2F, F2I)
    MInst m = alu(form, dst, mask);
    m.src[0] = a;
    m.type = type;
    return emit(m);
  }

  // --- TGSI operands
  bool source(const gcn::TgsiSrc& s, bool integer, MSrc* out);
  bool dest(const gcn::TgsiDst& d, uint16_t* vreg, uint8_t* mask);

  // --- lowerings
  bool scalar_transcendental(uint8_t form, uint16_t dst, uint8_t mask, const MSrc& a, bool split, bool sat);
  bool trig(bool cosine, uint16_t dst, uint8_t mask, const MSrc& a, bool sat);
  bool floor_of(uint16_t dst, uint8_t mask, const MSrc& a, bool sat);
  bool instruction(const gcn::TgsiInst& in);
  bool integer_instruction(const gcn::TgsiInst& in, uint16_t dst, uint8_t mask, const MSrc* s);

  // --- after selection
  bool declare_interface();
  bool z_fix();
  bool allocate();
  bool encode();
  bool fill_metadata();

  allocators::IAllocator& allocator_;
  const VivGc3dCaps& caps_;
  const uint16_t* forms_;
  const gcn::TgsiShader& p_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  ShaderError error_ = ShaderError::None;
  uint32_t line_ = 0;

  List<MInst> code_;
  List<int32_t> labels_;
  List<VregInfo> vregs_;
  List<uint32_t> literals_;
  int32_t scalar_row_ = -1;
  uint32_t scalar_fill_ = 0;
  Frame frames_[kMaxBranchDepth];
  uint32_t depth_ = 0;

  uint32_t max_const_row_ = 0;   // highest CONST row read + 1
  uint32_t samplers_used_ = 0;
  uint32_t sampler_base_ = 0;
  bool discards_ = false;
  uint32_t flags_ = 0;
  uint32_t attributes_ = 0;
  uint32_t varyings_ = 0;
  uint8_t varying_slot_[gcn::TgsiShader::kMaxInputs] = {};
};

// --- operands

bool Compiler::source(const gcn::TgsiSrc& s, bool integer, MSrc* out) {
  MSrc r;
  r.swizzle = swz(s.swizzle[0] & 3, s.swizzle[1] & 3, s.swizzle[2] & 3, s.swizzle[3] & 3);
  r.neg = s.negate;
  r.abs = s.absolute;
  switch (s.file) {
    case TgsiFile::Temp:
      if (s.index >= p_.temps) [[unlikely]] return refuse(ShaderError::BadArgument, "a TEMP that is not declared", line_);
      r.kind = Kind::Vreg;
      r.index = temp_vreg(s.index);
      break;
    case TgsiFile::In: {
      if (s.index >= p_.inputs) [[unlikely]] return refuse(ShaderError::BadArgument, "an IN that is not declared", line_);
      const TgsiSemantic sem = p_.input_semantic[s.index];
      if (p_.fragment && sem == TgsiSemantic::Face) {
        // The front-facing flag is register group INTERNAL, i0, non-zero for a front face; TGSI's FACE is +1 front, -1 back. Converted
        // at every use (a use may sit in a branch, so one conversion could not serve the others): SELECT.NZ t, i0.x, 1.0, -1.0.
        flags_ |= shader_target::kFlagFaceInput;
        uint16_t t;
        MSrc flag, one;
        flag.kind = Kind::Internal;
        flag.index = 0;
        flag.swizzle = broadcast(0);
        if (!scratch(&t) || !constant(kOne, IsaType::F32, &one) || !op012(kSelect, t, 0xF, flag, one, one.negated(), false, IsaType::F32, kCondNz))
          return false;
        r.kind = Kind::Vreg;
        r.index = t;
        break;
      }
      if (!p_.fragment && (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance)) {
        if (!caps_.halti_at_least(5)) [[unlikely]]
          return refuse(ShaderError::Unsupported, "the vertex and instance id need a HALTI5 core", line_);
        r.kind = Kind::Vreg;
        r.index = id_vreg();   // vertex id in .x, instance id in .y (FE_HALTI5_ID_CONFIG)
        r.swizzle = broadcast(sem == TgsiSemantic::VertexId ? 0 : 1);
        flags_ |= sem == TgsiSemantic::VertexId ? shader_target::kFlagVertexId : shader_target::kFlagInstanceId;
        break;
      }
      if (p_.fragment && sem == TgsiSemantic::Position) flags_ |= shader_target::kFlagPositionInput;
      r.kind = Kind::Vreg;
      r.index = in_vreg(s.index);
      break;
    }
    case TgsiFile::Const:
      if (s.index >= p_.consts) [[unlikely]] return refuse(ShaderError::BadArgument, "a CONST that is not declared", line_);
      r.kind = Kind::Uniform;
      r.index = s.index;
      max_const_row_ = max_const_row_ > s.index + 1u ? max_const_row_ : s.index + 1u;
      break;
    case TgsiFile::Imm:
      if (s.index >= p_.immediates.count()) [[unlikely]] return refuse(ShaderError::BadArgument, "an IMM that is not declared", line_);
      r.kind = Kind::Imm;
      r.index = s.index;
      break;
    default:
      return refuse(ShaderError::BadArgument, "a source of an unknown file", line_);
  }
  // Integer modifiers on a register cannot ride on the operand: IABS and two's complement into a scratch register.
  if (integer && r.kind != Kind::Imm && (r.neg || r.abs)) {
    MSrc plain = r;
    plain.neg = plain.abs = false;
    if (r.abs) {
      uint16_t t;
      if (!scratch(&t) || !op1(kIabs, t, 0xF, plain, false, IsaType::S32)) return false;
      plain = vreg_src(t);
    }
    if (r.neg) {
      uint16_t t;
      MSrc one;
      if (!scratch(&t) || !op1(kNot, t, 0xF, plain, false, IsaType::U32) || !constant(1, IsaType::S32, &one) ||
          !op02(kAdd, t, 0xF, vreg_src(t), one, false, IsaType::S32))
        return false;
      plain = vreg_src(t);
    }
    r = plain;
  }
  *out = r;
  return true;
}

bool Compiler::dest(const gcn::TgsiDst& d, uint16_t* vreg, uint8_t* mask) {
  *mask = d.mask & 0xF;
  if (d.file == TgsiFile::Temp) {
    if (d.index >= p_.temps) [[unlikely]] return refuse(ShaderError::BadArgument, "a TEMP that is not declared", line_);
    *vreg = temp_vreg(d.index);
    return true;
  }
  if (d.file == TgsiFile::Out) {
    if (d.index >= p_.outputs) [[unlikely]] return refuse(ShaderError::BadArgument, "an OUT that is not declared", line_);
    *vreg = out_vreg(d.index);
    return true;
  }
  return refuse(ShaderError::BadArgument, "a destination that is not TEMP or OUT", line_);
}

// --- lowerings

// RCP, RSQ, EXP, LOG, SQRT: one value from the source's first swizzled component, to every component written. `split`: the fast
// transcendental form (LOG): the result is .x * .y of a two-component result computed with RMODE 1.
bool Compiler::scalar_transcendental(uint8_t form, uint16_t dst, uint8_t mask, const MSrc& a, bool split, bool sat) {
  const MSrc x = a.swizzled(broadcast(0));
  if (!split) return op1(form, dst, mask, x, sat);
  uint16_t t;
  if (!scratch(&t)) return false;
  MInst m = alu(form, t, 0x3);
  m.src[2] = x;
  m.rmode = 1;
  if (!emit(m)) return false;
  return op01(kMul, dst, mask, vreg_src(t, broadcast(0)), vreg_src(t, broadcast(1)), sat);
}

bool Compiler::trig(bool cosine, uint16_t dst, uint8_t mask, const MSrc& a, bool sat) {
  const MSrc x = a.swizzled(broadcast(0));
  const uint8_t form = cosine ? kCos : kSin;
  uint16_t t;
  if (!scratch(&t)) return false;
  MSrc k;
  if (fast_transcendentals()) {
    // Angle in units of pi, RMODE 1, result split over .x and .y.
    if (!constant(kInvPi, IsaType::F32, &k) || !op01(kMul, t, 0x4, x, k)) return false;
    MInst m = alu(form, t, 0x3);
    m.src[2] = vreg_src(t, broadcast(2));
    m.rmode = 1;
    if (!emit(m)) return false;
    return op01(kMul, dst, mask, vreg_src(t, broadcast(0)), vreg_src(t, broadcast(1)), sat);
  }
  if (sqrt_trig()) {
    // Angle in units of pi/2; source and destination different registers.
    if (!constant(kTwoOverPi, IsaType::F32, &k) || !op01(kMul, t, 0xF, x, k)) return false;
    return op1(form, dst, mask, vreg_src(t), sat);
  }
  // No trigonometric instructions: one period mapped onto a in [-1, 1) (a = 2 frac(x / 2pi + offset) - 1, offset 0.5 for sine, 0.75 for
  // cosine since cos x = sin(x + pi/2)), the parabola p = 4a(1 - |a|) that matches sin(pi a) at 0, +-1/2 and +-1, then one refinement
  // step p + 0.225 (p|p| - p). Error below 0.001 over the period.
  MSrc inv, off, two, one, four, refine;
  if (!constant(kInvTwoPi, IsaType::F32, &inv) || !constant(cosine ? kThreeQuarters : kHalf, IsaType::F32, &off) ||
      !constant(kTwo, IsaType::F32, &two) || !constant(kOne, IsaType::F32, &one) || !constant(kFour, IsaType::F32, &four) ||
      !constant(kSinRefine, IsaType::F32, &refine))
    return false;
  const MSrc tx = vreg_src(t, broadcast(0)), ty = vreg_src(t, broadcast(1)), tz = vreg_src(t, broadcast(2));
  return op012(kMad, t, 0x1, x, inv, off) &&                                  // t.x = x / 2pi + offset
         op1(kFrc, t, 0x1, tx) &&                                             // t.x = frac
         op012(kMad, t, 0x1, tx, two, one.negated()) &&                       // t.x = a = 2 frac - 1
         op01(kMul, t, 0x4, tx, four) &&                                      // t.z = 4a
         op012(kMad, t, 0x2, tz, tx.absolute().negated(), tz) &&              // t.y = p = 4a - 4a|a|
         op012(kMad, t, 0x4, ty, ty.absolute(), ty.negated()) &&              // t.z = p|p| - p
         op012(kMad, dst, mask, tz, refine, ty, sat);                         // p + 0.225 (p|p| - p)
}

bool Compiler::floor_of(uint16_t dst, uint8_t mask, const MSrc& a, bool sat) {
  if (sign_floor_ceil()) return op1(kFloor, dst, mask, a, sat);
  uint16_t t;
  if (!scratch(&t) || !op1(kFrc, t, mask, a)) return false;
  return op02(kAdd, dst, mask, a, vreg_src(t).negated(), sat);   // x - frac(x)
}

bool Compiler::integer_instruction(const gcn::TgsiInst& in, uint16_t dst, uint8_t mask, const MSrc* s) {
  if (in.dst.saturate) [[unlikely]] return refuse(ShaderError::Unsupported, "saturation of an integer result", in.line);
  MSrc all_ones;
  const auto compare = [&](IsaType type, uint8_t cond) {
    return constant(kAllOnes, type, &all_ones) && op012(kCmp, dst, mask, s[0], s[1], all_ones, false, type, cond);
  };
  // The 32-bit multiplies are scalar: one component at a time into a scratch register.
  const auto per_component = [&](uint8_t form, IsaType type, uint16_t* t) {
    if (!scratch(t)) return false;
    for (uint32_t c = 0; c < 4; ++c) {
      if (!((mask >> c) & 1)) continue;
      if (!op01(form, *t, static_cast<uint8_t>(1u << c), s[0].swizzled(broadcast(c)), s[1].swizzled(broadcast(c)), false, type)) return false;
    }
    return true;
  };
  uint16_t t;
  MSrc k;
  switch (in.op) {
    case TgsiOp::Fseq: return compare(IsaType::F32, kCondEq);
    case TgsiOp::Fsne: return compare(IsaType::F32, kCondNe);
    case TgsiOp::Fslt: return compare(IsaType::F32, kCondLt);
    case TgsiOp::Fsge: return compare(IsaType::F32, kCondGe);
    case TgsiOp::Useq: return compare(IsaType::U32, kCondEq);
    case TgsiOp::Usne: return compare(IsaType::U32, kCondNe);
    case TgsiOp::Uslt: return compare(IsaType::U32, kCondLt);
    case TgsiOp::Usge: return compare(IsaType::U32, kCondGe);
    case TgsiOp::Islt: return compare(IsaType::S32, kCondLt);
    case TgsiOp::Isge: return compare(IsaType::S32, kCondGe);
    case TgsiOp::Uadd: return op02(kAdd, dst, mask, s[0], s[1], false, IsaType::S32);
    case TgsiOp::Umul: return per_component(kImullo0, IsaType::S32, &t) && op1(kMov, dst, mask, vreg_src(t));
    case TgsiOp::UmulHi: return per_component(kImulhi0, IsaType::U32, &t) && op1(kMov, dst, mask, vreg_src(t));
    case TgsiOp::Umad: return per_component(kImullo0, IsaType::S32, &t) && op02(kAdd, dst, mask, vreg_src(t), s[2], false, IsaType::S32);
    case TgsiOp::Ineg:   // two's complement: ~x + 1
      return scratch(&t) && op1(kNot, t, mask, s[0], false, IsaType::U32) && constant(1, IsaType::S32, &k) &&
             op02(kAdd, dst, mask, vreg_src(t), k, false, IsaType::S32);
    case TgsiOp::Imax: return op012(kSelect, dst, mask, s[0], s[1], s[0], false, IsaType::S32, kCondLt);
    case TgsiOp::Imin: return op012(kSelect, dst, mask, s[0], s[1], s[0], false, IsaType::S32, kCondGt);
    case TgsiOp::Umax: return op012(kSelect, dst, mask, s[0], s[1], s[0], false, IsaType::U32, kCondLt);
    case TgsiOp::Umin: return op012(kSelect, dst, mask, s[0], s[1], s[0], false, IsaType::U32, kCondGt);
    case TgsiOp::And: return op02(kAnd, dst, mask, s[0], s[1], false, IsaType::U32);
    case TgsiOp::Or: return op02(kOr, dst, mask, s[0], s[1], false, IsaType::U32);
    case TgsiOp::Xor: return op02(kXor, dst, mask, s[0], s[1], false, IsaType::U32);
    case TgsiOp::Not: return op1(kNot, dst, mask, s[0], false, IsaType::U32);
    case TgsiOp::Shl:
    case TgsiOp::Ushr:
    case TgsiOp::Ishr: {
      // The count is taken modulo 32 explicitly: what the shifter does with larger counts is not documented.
      if (!scratch(&t) || !constant(kShiftMask, IsaType::U32, &k) || !op02(kAnd, t, mask, s[1], k, false, IsaType::U32)) return false;
      const uint8_t form = in.op == TgsiOp::Shl ? kLshift : kRshift;
      const IsaType type = in.op == TgsiOp::Ishr ? IsaType::S32 : IsaType::U32;
      return op02(form, dst, mask, s[0], vreg_src(t), false, type);
    }
    case TgsiOp::F2i: return op0(kF2i, dst, mask, s[0], IsaType::S32);
    case TgsiOp::F2u: return op0(kF2i, dst, mask, s[0], IsaType::U32);
    case TgsiOp::I2f: return op0(kI2f, dst, mask, s[0], IsaType::S32);
    case TgsiOp::U2f: return op0(kI2f, dst, mask, s[0], IsaType::U32);
    case TgsiOp::Ucmp: return op012(kSelect, dst, mask, s[0], s[1], s[2], false, IsaType::U32, kCondNz);
    default: break;
  }
  return refuse(ShaderError::Unsupported, "an instruction this backend does not know", in.line);
}

bool is_integer_op(TgsiOp op) {
  switch (op) {
    case TgsiOp::Fseq: case TgsiOp::Fsne: case TgsiOp::Fslt: case TgsiOp::Fsge: case TgsiOp::Useq: case TgsiOp::Usne: case TgsiOp::Uslt:
    case TgsiOp::Usge: case TgsiOp::Islt: case TgsiOp::Isge: case TgsiOp::Uadd: case TgsiOp::Umul: case TgsiOp::UmulHi: case TgsiOp::Umad:
    case TgsiOp::Ineg: case TgsiOp::Imax: case TgsiOp::Imin: case TgsiOp::Umax: case TgsiOp::Umin: case TgsiOp::And: case TgsiOp::Or:
    case TgsiOp::Xor: case TgsiOp::Not: case TgsiOp::Shl: case TgsiOp::Ushr: case TgsiOp::Ishr: case TgsiOp::F2i: case TgsiOp::F2u:
    case TgsiOp::I2f: case TgsiOp::U2f: case TgsiOp::Ucmp: case TgsiOp::Uif:
      return true;
    default:
      return false;
  }
}
// Whether the sources are read as integers (the modifiers are integer negation and absolute value). F2I/F2U and the float comparisons
// that give masks read floats.
bool integer_sources(TgsiOp op) {
  switch (op) {
    case TgsiOp::Fseq: case TgsiOp::Fsne: case TgsiOp::Fslt: case TgsiOp::Fsge: case TgsiOp::F2i: case TgsiOp::F2u:
      return false;
    default:
      return is_integer_op(op);
  }
}

bool Compiler::instruction(const gcn::TgsiInst& in) {
  line_ = in.line;
  const bool integer = is_integer_op(in.op);
  if (integer && !integers()) [[unlikely]] return refuse(ShaderError::Unsupported, "integer instructions need a HALTI2 core", in.line);
  MSrc s[3];
  for (uint32_t i = 0; i < in.src_count && i < 3; ++i)
    if (!source(in.src[i], integer_sources(in.op), &s[i])) return false;
  // Control flow and kills have no destination.
  switch (in.op) {
    case TgsiOp::If:
    case TgsiOp::Uif: {
      if (depth_ >= kMaxBranchDepth) [[unlikely]] return refuse(ShaderError::TooLarge, "IF nested too deep", in.line);
      Frame& f = frames_[depth_++];
      f = Frame{};
      if (!new_label(&f.else_label)) return false;
      MInst m;
      m.has_dst = false;
      m.label = f.else_label;
      m.src[0] = s[0].swizzled(broadcast(0));
      if (in.op == TgsiOp::Uif) {   // taken when the value is zero
        m.form = kBranchUnary;
        m.cond = kCondNot;
        m.type = IsaType::U32;
      } else {   // taken when the float equals 0.0 (either sign)
        m.form = kBranchBinary;
        m.cond = kCondEq;
        if (!constant(kF0, IsaType::F32, &m.src[1])) return false;
      }
      return emit(m);
    }
    case TgsiOp::Else: {
      if (depth_ == 0 || frames_[depth_ - 1].end_label >= 0) [[unlikely]] return refuse(ShaderError::BadArgument, "ELSE without IF", in.line);
      Frame& f = frames_[depth_ - 1];
      if (!new_label(&f.end_label)) return false;
      MInst m;
      m.form = kBranch;
      m.label = f.end_label;
      if (!emit(m)) return false;
      place(f.else_label);
      return true;
    }
    case TgsiOp::EndIf: {
      if (depth_ == 0) [[unlikely]] return refuse(ShaderError::BadArgument, "ENDIF without IF", in.line);
      const Frame& f = frames_[--depth_];
      place(f.end_label >= 0 ? f.end_label : f.else_label);
      return true;
    }
    case TgsiOp::Kill: {
      if (!p_.fragment) [[unlikely]] return refuse(ShaderError::BadArgument, "KILL in a vertex shader", in.line);
      discards_ = true;
      MInst m;
      m.form = kTexkill;
      return emit(m);
    }
    case TgsiOp::KillIf: {
      if (!p_.fragment) [[unlikely]] return refuse(ShaderError::BadArgument, "KILL_IF in a vertex shader", in.line);
      discards_ = true;
      // Kill when any component is below zero: one conditional kill per distinct component.
      uint32_t done = 0;
      for (uint32_t c = 0; c < 4; ++c) {
        const uint32_t comp = swz_component(s[0].swizzle, c);
        if ((done >> comp) & 1) continue;
        done |= 1u << comp;
        MInst m;
        m.form = kTexkillUnary;
        m.cond = kCondLz;
        m.src[0] = s[0];
        m.src[0].swizzle = broadcast(comp);
        if (!emit(m)) return false;
      }
      return true;
    }
    case TgsiOp::End:
      return true;
    default:
      break;
  }
  uint16_t dst;
  uint8_t mask;
  if (!dest(in.dst, &dst, &mask)) return false;
  if (mask == 0) return true;   // writes nothing
  const bool sat = in.dst.saturate;
  if (integer) return integer_instruction(in, dst, mask, s);
  uint16_t t;
  MSrc k;
  switch (in.op) {
    case TgsiOp::Mov: return op1(kMov, dst, mask, s[0], sat);
    case TgsiOp::Abs: return op1(kMov, dst, mask, s[0].absolute(), sat);
    case TgsiOp::Neg: return op1(kMov, dst, mask, s[0].negated(), sat);
    case TgsiOp::Add: return op02(kAdd, dst, mask, s[0], s[1], sat);
    case TgsiOp::Sub: return op02(kAdd, dst, mask, s[0], s[1].negated(), sat);
    case TgsiOp::Mul: return op01(kMul, dst, mask, s[0], s[1], sat);
    case TgsiOp::Mad: return op012(kMad, dst, mask, s[0], s[1], s[2], sat);
    case TgsiOp::Lrp:   // a b + (1 - a) c = a (b - c) + c
      return scratch(&t) && op02(kAdd, t, mask, s[1], s[2].negated()) && op012(kMad, dst, mask, s[0], vreg_src(t), s[2], sat);
    case TgsiOp::Max: return op012(kSelect, dst, mask, s[0], s[1], s[0], sat, IsaType::F32, kCondLt);
    case TgsiOp::Min: return op012(kSelect, dst, mask, s[0], s[1], s[0], sat, IsaType::F32, kCondGt);
    case TgsiOp::Frc: return op1(kFrc, dst, mask, s[0], sat);
    case TgsiOp::Flr: return floor_of(dst, mask, s[0], sat);
    case TgsiOp::Ceil:
      if (sign_floor_ceil()) return op1(kCeil, dst, mask, s[0], sat);
      return scratch(&t) && op1(kFrc, t, mask, s[0].negated()) && op02(kAdd, dst, mask, s[0], vreg_src(t), sat);   // x + frac(-x)
    case TgsiOp::Trunc:   // sign(x) floor(|x|)
      return scratch(&t) && floor_of(t, mask, s[0].absolute(), false) &&
             op012(kSelect, dst, mask, s[0], vreg_src(t).negated(), vreg_src(t), sat, IsaType::F32, kCondLz);
    case TgsiOp::Round:   // half away from zero: sign(x) floor(|x| + 0.5)
      return scratch(&t) && constant(kHalf, IsaType::F32, &k) && op02(kAdd, t, mask, s[0].absolute(), k) && floor_of(t, mask, vreg_src(t), false) &&
             op012(kSelect, dst, mask, s[0], vreg_src(t).negated(), vreg_src(t), sat, IsaType::F32, kCondLz);
    case TgsiOp::Ssg:
      if (sign_floor_ceil()) return op1(kSign, dst, mask, s[0], sat);
      // x > 0 ? 1 : x, then < 0 ? -1 : itself
      return scratch(&t) && constant(kOne, IsaType::F32, &k) && op012(kSelect, t, mask, s[0], k, s[0], false, IsaType::F32, kCondGz) &&
             op012(kSelect, dst, mask, vreg_src(t), k.negated(), vreg_src(t), sat, IsaType::F32, kCondLz);
    case TgsiOp::Rcp: return scalar_transcendental(kRcp, dst, mask, s[0], false, sat);
    case TgsiOp::Rsq: return scalar_transcendental(kRsq, dst, mask, s[0], false, sat);
    case TgsiOp::Sqrt:
      if (sqrt_trig()) return scalar_transcendental(kSqrt, dst, mask, s[0], false, sat);
      // 1 / (1 / sqrt x): sqrt 0 = 1 / inf = 0
      return scratch(&t) && scalar_transcendental(kRsq, t, 0xF, s[0], false, false) && op1(kRcp, dst, mask, vreg_src(t, broadcast(0)), sat);
    case TgsiOp::Ex2: return scalar_transcendental(kExp, dst, mask, s[0], false, sat);
    case TgsiOp::Lg2: return scalar_transcendental(kLog, dst, mask, s[0], fast_transcendentals(), sat);
    case TgsiOp::Pow:   // 2^(log2(a) b)
      return scratch(&t) && scalar_transcendental(kLog, t, 0x1, s[0], fast_transcendentals(), false) &&
             op01(kMul, t, 0x1, vreg_src(t, broadcast(0)), s[1].swizzled(broadcast(0))) && op1(kExp, dst, mask, vreg_src(t, broadcast(0)), sat);
    case TgsiOp::Sin: return trig(false, dst, mask, s[0], sat);
    case TgsiOp::Cos: return trig(true, dst, mask, s[0], sat);
    case TgsiOp::Div: {   // per component: a * (1 / b)
      if (!scratch(&t)) return false;
      for (uint32_t c = 0; c < 4; ++c)
        if (((mask >> c) & 1) && !op1(kRcp, t, static_cast<uint8_t>(1u << c), s[1].swizzled(broadcast(c)))) return false;
      return op01(kMul, dst, mask, s[0], vreg_src(t), sat);
    }
    case TgsiOp::Dp2:
      return scratch(&t) && op01(kMul, t, 0x3, s[0], s[1]) && op02(kAdd, dst, mask, vreg_src(t, broadcast(0)), vreg_src(t, broadcast(1)), sat);
    case TgsiOp::Dp3: return op01(kDp3, dst, mask, s[0], s[1], sat);
    case TgsiOp::Dp4: return op01(kDp4, dst, mask, s[0], s[1], sat);
    case TgsiOp::Xpd: {   // xyz = a.yzx b.zxy - a.zxy b.yzx, w = 1
      const uint8_t yzx = swz(1, 2, 0, 3), zxy = swz(2, 0, 1, 3);
      if (mask & 0x7) {
        if (!scratch(&t) || !op01(kMul, t, 0x7, s[0].swizzled(yzx), s[1].swizzled(zxy)) ||
            !op012(kMad, dst, static_cast<uint8_t>(mask & 0x7), s[0].swizzled(zxy), s[1].swizzled(yzx).negated(), vreg_src(t), sat))
          return false;
      }
      if (mask & 0x8) return constant(kOne, IsaType::F32, &k) && op1(kMov, dst, 0x8, k, sat);
      return true;
    }
    case TgsiOp::Cmp: return op012(kSelect, dst, mask, s[0], s[1], s[2], sat, IsaType::F32, kCondLz);
    case TgsiOp::Seq: return op01(kSet, dst, mask, s[0], s[1], sat, IsaType::F32, kCondEq);
    case TgsiOp::Sne: return op01(kSet, dst, mask, s[0], s[1], sat, IsaType::F32, kCondNe);
    case TgsiOp::Sge: return op01(kSet, dst, mask, s[0], s[1], sat, IsaType::F32, kCondGe);
    case TgsiOp::Slt: return op01(kSet, dst, mask, s[0], s[1], sat, IsaType::F32, kCondLt);
    case TgsiOp::Sgt: return op01(kSet, dst, mask, s[0], s[1], sat, IsaType::F32, kCondGt);
    case TgsiOp::Sle: return op01(kSet, dst, mask, s[0], s[1], sat, IsaType::F32, kCondLe);
    case TgsiOp::Tex:
    case TgsiOp::Txb:
    case TgsiOp::Txl: {
      const uint32_t limit = p_.fragment ? (caps_.halti_at_least(1) ? kNteFragment : kTeFragment)
                                         : (caps_.halti_at_least(1) ? kNteVertex : (caps_.model == kModelGc400 ? 0 : kTeVertex));
      if (in.sampler >= p_.samplers) [[unlikely]] return refuse(ShaderError::BadArgument, "a SAMP that is not declared", in.line);
      if (in.sampler >= limit) [[unlikely]] return refuse(ShaderError::Unsupported, "a sampler beyond the core's samplers for the stage", in.line);
      const uint32_t id = in.sampler + sampler_base_;
      if (id >= kTexIdLimit) [[unlikely]] return refuse(ShaderError::Unsupported, "a sampler beyond TEX_ID", in.line);
      samplers_used_ |= 1u << in.sampler;
      MInst m = alu(in.op == TgsiOp::Tex ? kTexld : (in.op == TgsiOp::Txb ? kTexldb : kTexldl), dst, mask);
      m.src[0] = s[0];   // the coordinate; TXB / TXL carry the bias / LOD in its .w
      m.sat = sat;
      m.tex = true;
      m.tex_id = static_cast<uint8_t>(id);
      return emit(m);
    }
    default:
      break;
  }
  return refuse(ShaderError::Unsupported, "an instruction this backend does not know", in.line);
}

// --- interface

bool Compiler::declare_interface() {
  const uint32_t total = p_.temps + p_.inputs + p_.outputs + 1;   // + the vertex/instance id register
  if (!vregs_.reserve(total + 64)) [[unlikely]] return oom();
  for (uint32_t i = 0; i < total; ++i)
    if (!vregs_.push_back(VregInfo{})) [[unlikely]] return oom();
  if (p_.fragment) {
    sampler_base_ = 0;
    uint32_t slot = 0;
    for (uint32_t i = 0; i < p_.inputs; ++i) {
      VregInfo& v = vregs_[in_vreg(i)];
      v.live_in = true;
      const TgsiSemantic sem = p_.input_semantic[i];
      if (sem == TgsiSemantic::Position) {
        v.fixed = 0;   // the fragment position arrives in t0
        continue;
      }
      if (sem == TgsiSemantic::Face) continue;   // i0, not a temporary
      if (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) [[unlikely]]
        return refuse(ShaderError::BadArgument, "a vertex input in a fragment shader", 0);
      if (slot >= caps_.max_varyings || slot >= kMaxVaryings) [[unlikely]] return refuse(ShaderError::TooLarge, "more varyings than the core has", 0);
      varying_slot_[i] = static_cast<uint8_t>(slot);
      v.fixed = static_cast<int16_t>(slot + 1);   // varying n arrives in t(n + 1)
      ++slot;
    }
    varyings_ = slot;
    for (uint32_t i = 0; i < p_.outputs; ++i) {
      const TgsiSemantic sem = p_.output_semantic[i];
      if (sem == TgsiSemantic::Position) [[unlikely]]
        return refuse(ShaderError::Unsupported, "a fragment shader that writes depth (no source gives the state for it)", 0);
      if (sem != TgsiSemantic::Color) [[unlikely]] return refuse(ShaderError::Unsupported, "a fragment output other than COLOR", 0);
      if (p_.output_semantic_index[i] >= kMaxRenderTargets) [[unlikely]] return refuse(ShaderError::TooLarge, "a colour output beyond 8 targets", 0);
      vregs_[out_vreg(i)].live_out = true;
    }
    if (p_.color0_writes_all_cbufs) flags_ |= shader_target::kFlagColor0AllTargets;
    return true;
  }
  // Vertex shader: attributes in t0.. in IN order, the id register after them.
  sampler_base_ = (caps_.halti_at_least(5) || caps_.unified_samplers || caps_.has(MesaFeature::UnifiedSamplers))
                      ? 0
                      : (caps_.halti_at_least(1) ? kNteFragment : kTeFragment);
  uint32_t attribute = 0;
  for (uint32_t i = 0; i < p_.inputs; ++i) {
    const TgsiSemantic sem = p_.input_semantic[i];
    if (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) continue;
    VregInfo& v = vregs_[in_vreg(i)];
    v.live_in = true;
    v.fixed = static_cast<int16_t>(attribute++);
  }
  if (attribute > kMaxVsInputs || attribute > caps_.vertex_elements) [[unlikely]]
    return refuse(ShaderError::TooLarge, "more attributes than the core has", 0);
  attributes_ = attribute;
  VregInfo& id = vregs_[id_vreg()];
  id.live_in = true;
  id.fixed = static_cast<int16_t>(attribute);
  uint32_t vec4_outputs = 0;
  for (uint32_t i = 0; i < p_.outputs; ++i) {
    const TgsiSemantic sem = p_.output_semantic[i];
    if (sem == TgsiSemantic::Face || sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance || sem == TgsiSemantic::None) [[unlikely]]
      return refuse(ShaderError::BadArgument, "a vertex output of no varying kind", 0);
    vregs_[out_vreg(i)].live_out = true;
    if (sem != TgsiSemantic::PointSize) ++vec4_outputs;
  }
  if (vec4_outputs > caps_.vs_outputs) [[unlikely]] return refuse(ShaderError::TooLarge, "more vertex outputs than the core has", 0);
  return true;
}

// Cores whose clipper does not do it (vs_needs_z_div): z = (z + w) / 2 at the end of the vertex shader.
bool Compiler::z_fix() {
  if (p_.fragment || !vs_needs_z_div(caps_)) return true;
  for (uint32_t i = 0; i < p_.outputs; ++i) {
    if (p_.output_semantic[i] != TgsiSemantic::Position) continue;
    const uint16_t pos = out_vreg(i);
    MSrc half;
    if (!op02(kAdd, pos, 0x4, vreg_src(pos, broadcast(2)), vreg_src(pos, broadcast(3))) || !constant(kHalf, IsaType::F32, &half) ||
        !op01(kMul, pos, 0x4, vreg_src(pos, broadcast(2)), half))
      return false;
    flags_ |= shader_target::kFlagZFix;
    return true;
  }
  return true;
}

// --- register allocation

bool Compiler::allocate() {
  const int32_t end = static_cast<int32_t>(code_.count());
  const auto touch = [&](uint16_t v, int32_t at) {
    VregInfo& info = vregs_[v];
    info.first = at < info.first ? at : info.first;
    info.last = at > info.last ? at : info.last;
  };
  for (uint32_t i = 0; i < code_.count(); ++i) {
    const MInst& m = code_[i];
    if (m.has_dst) touch(m.dst, static_cast<int32_t>(i));
    for (const MSrc& s : m.src)
      if (s.kind == Kind::Vreg) touch(s.index, static_cast<int32_t>(i));
  }
  // Inputs live from before the start, outputs to after the end (an output never written still gets a register the linker can name).
  for (VregInfo& v : vregs_) {
    if (v.live_in && v.last >= 0) v.first = -1;
    if (v.live_out) {
      if (v.first == INT32_MAX) v.first = end;
      v.last = INT32_MAX;
    }
  }
  List<uint16_t> order(allocator_);
  if (!order.reserve(vregs_.count())) [[unlikely]] return oom();
  for (uint32_t v = 0; v < vregs_.count(); ++v)
    if (vregs_[v].last >= 0 && !order.push_back(static_cast<uint16_t>(v))) [[unlikely]] return oom();
  // Insertion sort by start; fixed registers first among equal starts.
  for (uint32_t i = 1; i < order.count(); ++i) {
    const uint16_t v = order[i];
    uint32_t j = i;
    const auto before = [&](uint16_t a, uint16_t b) {
      const VregInfo &x = vregs_[a], &y = vregs_[b];
      return x.first < y.first || (x.first == y.first && x.fixed >= 0 && y.fixed < 0);
    };
    while (j > 0 && before(v, order[j - 1])) {
      order[j] = order[j - 1];
      --j;
    }
    order[j] = v;
  }
  const uint32_t limit = caps_.register_max == 0 ? 0 : (caps_.register_max < kMaxNativeTemps ? caps_.register_max : kMaxNativeTemps);
  int32_t busy_until[kMaxNativeTemps];
  for (int32_t& b : busy_until) b = INT32_MIN;
  for (const uint16_t v : order) {
    VregInfo& info = vregs_[v];
    int32_t chosen = -1;
    if (info.fixed >= 0) {
      if (static_cast<uint32_t>(info.fixed) >= limit) [[unlikely]] {
        fail(ShaderError::TooLarge, "more temporaries than the core has (register_max)", 0);
        return false;
      }
      chosen = info.fixed;
      if (busy_until[chosen] >= info.first) [[unlikely]] {
        fail(ShaderError::BadArgument, "two inputs in one register", 0);
        return false;
      }
    } else {
      for (uint32_t r = 0; r < limit; ++r) {
        if (busy_until[r] < info.first) {
          chosen = static_cast<int32_t>(r);
          break;
        }
      }
      if (chosen < 0) [[unlikely]] {
        fail(ShaderError::TooLarge, "more temporaries than the core has (register_max)", 0);
        return false;
      }
    }
    busy_until[chosen] = info.last;
    info.native = static_cast<int16_t>(chosen);
  }
  return true;
}

// --- encoding

bool Compiler::encode() {
  const uint32_t count = static_cast<uint32_t>(code_.count());
  if (!caps_.has(MesaFeature::InstructionCache) && !caps_.halti_at_least(5) && count > caps_.instruction_count) [[unlikely]]
    return refuse(ShaderError::TooLarge, "more instructions than the core's instruction memory holds", 0);
  const uint64_t bytes = uint64_t{count} * kIsaInstructionWords * 4;
  if (options_.max_code_bytes != 0 && bytes > options_.max_code_bytes) [[unlikely]]
    return refuse(ShaderError::TooLarge, "more code than max_code_bytes", 0);
  for (const MInst& m : code_) {
    VivGcInstruction ins = isa_instruction(forms_[m.form]);
    const isa::IsaOpcode& op = ins.opcode();
    ins.set_type(m.type);
    if (m.sat) ins.set(IsaField::Sat, 1);
    if (m.cond) ins.set(IsaField::Cond, m.cond);
    if (m.rmode) ins.set(IsaField::Rmode, m.rmode);
    if (m.has_dst) ins.set_dest(static_cast<uint32_t>(vregs_[m.dst].native), m.mask);
    for (uint32_t slot = 0; slot < 3; ++slot) {
      const MSrc& s = m.src[slot];
      switch (s.kind) {
        case Kind::None: break;
        case Kind::Vreg: ins.set_source(slot, kIsaRegGroupTemp, static_cast<uint32_t>(vregs_[s.index].native), s.swizzle, s.neg, s.abs); break;
        case Kind::Uniform: ins.set_source(slot, kIsaRegGroupUniform0, s.index, s.swizzle, s.neg, s.abs); break;
        case Kind::Internal: ins.set_source(slot, kIsaRegGroupInternal, s.index, s.swizzle, s.neg, s.abs); break;
        case Kind::Immediate: ins.set_immediate(slot, s.imm_kind, s.imm_bits); break;
        case Kind::Imm: return refuse(ShaderError::BadArgument, "an unresolved immediate", 0);
      }
    }
    if (m.tex) {
      ins.set(IsaField::TexId, m.tex_id);
      ins.set(IsaField::TexSwiz, kIsaSwizzleIdentity);
    }
    if (m.label >= 0) ins.set(IsaField::Target, static_cast<uint32_t>(labels_[static_cast<uint32_t>(m.label)]));
    (void)op;
    uint32_t words[kIsaInstructionWords];
    if (!isa_encode(ins, ArrayView<uint32_t>(words))) [[unlikely]]
      return refuse(ShaderError::BadArgument, "an instruction the encoder refused", 0);
    if (!gpu::shader_append_words(out_.code, ArrayView<const uint32_t>(words))) [[unlikely]] return oom();
  }
  return true;
}

bool Compiler::fill_metadata() {
  gpu::ShaderMetadata& md = out_.metadata;
  md.stage = p_.fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  md.code_bytes = static_cast<uint32_t>(out_.code.size());
  md.code_alignment = kShaderCodeAlignment;
  md.input_count = p_.inputs;
  md.output_count = p_.outputs;
  md.samplers_used = samplers_used_;
  md.discards = discards_;
  md.writes_depth = false;
  md.constant_rows = max_const_row_;
  uint32_t temps = 0;
  for (const VregInfo& v : vregs_)
    if (v.native >= 0 && static_cast<uint32_t>(v.native) + 1 > temps) temps = static_cast<uint32_t>(v.native) + 1;
  for (uint32_t i = 0; i < p_.inputs; ++i) {
    gpu::ShaderLink& l = md.inputs[i];
    l.semantic = p_.input_semantic[i];
    l.semantic_index = p_.input_semantic_index[i];
    l.flat = p_.input_flat[i];
    const VregInfo& v = vregs_[in_vreg(i)];
    if (p_.fragment) {
      if (l.semantic != TgsiSemantic::Position && l.semantic != TgsiSemantic::Face) l.location = varying_slot_[i];
    } else if (v.fixed >= 0) {
      l.location = static_cast<uint16_t>(v.fixed);
      if (v.last >= 0) md.attributes_used |= 1u << i;
      temps = temps > static_cast<uint32_t>(v.fixed) + 1 ? temps : static_cast<uint32_t>(v.fixed) + 1;   // the hardware writes it
    }
  }
  uint32_t colour_regs[kMaxRenderTargets];
  for (uint32_t& c : colour_regs) c = kNoTargetRegister;
  md.target[shader_target::kPositionRegister] = kNoTargetRegister;
  md.target[shader_target::kPointSizeRegister] = kNoTargetRegister;
  for (uint32_t i = 0; i < p_.outputs; ++i) {
    gpu::ShaderLink& l = md.outputs[i];
    l.semantic = p_.output_semantic[i];
    l.semantic_index = p_.output_semantic_index[i];
    const uint32_t reg = static_cast<uint32_t>(vregs_[out_vreg(i)].native);
    if (p_.fragment) {
      l.location = static_cast<uint16_t>(reg);
      colour_regs[l.semantic_index] = reg;
      md.color_outputs |= 1u << l.semantic_index;
    } else if (l.semantic == TgsiSemantic::Position) {
      md.target[shader_target::kPositionRegister] = reg;
    } else if (l.semantic == TgsiSemantic::PointSize) {
      md.target[shader_target::kPointSizeRegister] = reg;
    } else {
      l.location = static_cast<uint16_t>(reg);
    }
  }
  if (p_.fragment && p_.color0_writes_all_cbufs && colour_regs[0] != kNoTargetRegister) {
    const uint32_t targets = options_.color_targets < kMaxRenderTargets ? options_.color_targets : kMaxRenderTargets;
    for (uint32_t t = 1; t < targets; ++t) colour_regs[t] = colour_regs[0];
    md.color_outputs = targets == 0 ? 1u : (1u << targets) - 1;
  }
  const VregInfo& id = vregs_[id_vreg()];
  md.target[shader_target::kIdRegister] = (!p_.fragment && id.native >= 0) ? static_cast<uint32_t>(id.native) : kNoTargetRegister;
  if (!p_.fragment && id.native >= 0) temps = temps > static_cast<uint32_t>(id.native) + 1 ? temps : static_cast<uint32_t>(id.native) + 1;
  const uint32_t rows = p_.consts + literal_rows();
  const uint32_t limit = p_.fragment ? caps_.ps_uniforms : caps_.vs_uniforms;
  if (rows > limit) [[unlikely]] return refuse(ShaderError::TooLarge, "more uniforms than the core has for the stage", 0);
  if (!out_.uniforms.reserve(uint64_t{rows} * 4)) [[unlikely]] return oom();
  for (uint32_t r = 0; r < rows; ++r) {
    for (uint32_t c = 0; c < 4; ++c) {
      gpu::ShaderUniform u;
      if (r < p_.consts) {
        u.kind = gpu::ShaderUniform::Kind::Constant;
        u.index = static_cast<uint16_t>(r);
        u.component = static_cast<uint8_t>(c);
      } else {
        u.kind = gpu::ShaderUniform::Kind::Literal;
        u.bits = literals_[(r - p_.consts) * 4 + c];
      }
      if (!out_.uniforms.push_back(u)) [[unlikely]] return oom();
    }
  }
  md.uniform_count = rows * 4;
  md.target[shader_target::kInstructions] = static_cast<uint32_t>(code_.count());
  md.target[shader_target::kTemps] = temps == 0 ? 1 : temps;
  md.target[shader_target::kUniformRows] = rows;
  md.target[shader_target::kSamplerBase] = sampler_base_;
  md.target[shader_target::kFlags] = flags_;
  md.target[shader_target::kVaryings] = varyings_;
  md.target[shader_target::kColorRegisters0] = 0;
  md.target[shader_target::kColorRegisters1] = 0;
  for (uint32_t t = 0; t < kMaxRenderTargets; ++t)
    md.target[t < 4 ? shader_target::kColorRegisters0 : shader_target::kColorRegisters1] |= (colour_regs[t] & 0xFF) << (8 * (t % 4));
  md.target[shader_target::kAttributes] = attributes_;
  return true;
}

ShaderError Compiler::run() {
  if (options_.write_depth) [[unlikely]]
    return fail(ShaderError::Unsupported, "a fragment shader that writes depth (no source gives the state for it)", 0);
  if (!declare_interface()) return error_;
  for (const gcn::TgsiInst& in : p_.instructions) {
    if (!instruction(in)) return error_ == ShaderError::None ? fail(ShaderError::OutOfMemory, "out of memory", in.line) : error_;
    if (in.op == TgsiOp::End) break;
  }
  if (depth_ != 0) [[unlikely]] return fail(ShaderError::BadArgument, "IF without ENDIF", line_);
  if (!z_fix()) return error_;
  // A branch to the end needs an instruction there, and an empty program needs one instruction.
  bool label_at_end = code_.count() == 0;
  for (const int32_t l : labels_) label_at_end |= l == static_cast<int32_t>(code_.count());
  if (label_at_end) {
    MInst nop;
    if (!append(nop)) return error_;
  }
  if (!allocate() || !encode() || !fill_metadata()) return error_;
  return ShaderError::None;
}

}  // namespace

// --- the backend

VivGcShaderBackend::VivGcShaderBackend(allocators::IAllocator& allocator, const VivGc3dCaps& caps) : allocator_(allocator), caps_(caps) {
  ready_ = true;
  for (uint32_t f = 0; f < kFormCount; ++f) ready_ &= isa_find_form(kFormNames[f]).has_value();
}

bool VivGcShaderBackend::supports(gpu::ShaderBackendStage stage) const {
  return ready_ && (stage == gpu::ShaderBackendStage::Vertex || stage == gpu::ShaderBackendStage::Fragment) && caps_.has(MesaFeature::Pipe3d);
}

gpu::ShaderError VivGcShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  out.message = "";
  out.line = 0;
  if (!ready_) [[unlikely]] {
    out.message = "the instruction tables lack a form the backend needs";
    return ShaderError::BadArgument;
  }
  if (!supports(source.stage)) [[unlikely]] {
    out.message = "a stage this core does not have";
    return ShaderError::BadArgument;
  }
  uint16_t forms[kFormCount];
  for (uint32_t f = 0; f < kFormCount; ++f) forms[f] = isa_find_form(kFormNames[f]).value_or(0);
  gcn::TgsiShader storage(allocator_);
  ShaderError error;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]] {
    // The shared parser reports a failed allocation as a parse error with this text; the caller should see what it was.
    if (error == ShaderError::Parse && out.message && StringView(out.message).equals(StringView("out of memory"))) return ShaderError::OutOfMemory;
    return error;
  }
  out.message = "";   // the parser leaves no text on success
  out.line = 0;
  out.metadata = gpu::ShaderMetadata{};
  out.code.clear();
  out.uniforms.clear();
  Compiler compiler(allocator_, caps_, forms, *program, options, out);
  return compiler.run();
}

// --- linking

const char* shader_link_status_name(ShaderLinkStatus status) {
  static constexpr const char* kNames[] = {"ok", "bad stage", "too many varyings", "too many targets"};
  const uint32_t i = static_cast<uint32_t>(status);
  return i < 4 ? kNames[i] : "unknown";
}

ShaderLinkStatus link_shader_interfaces(const gpu::ShaderMetadata& vs, const gpu::ShaderMetadata& ps, uint32_t render_targets, VivGcShaderLink* out) {
  if (vs.stage != gpu::ShaderBackendStage::Vertex || ps.stage != gpu::ShaderBackendStage::Fragment) [[unlikely]] return ShaderLinkStatus::BadStage;
  if (vs.input_count > gpu::ShaderMetadata::kMaxInputs || vs.output_count > gpu::ShaderMetadata::kMaxOutputs ||
      ps.input_count > gpu::ShaderMetadata::kMaxInputs) [[unlikely]]
    return ShaderLinkStatus::BadStage;
  if (render_targets > kMaxRenderTargets) [[unlikely]] return ShaderLinkStatus::TooManyTargets;
  *out = VivGcShaderLink{};
  VivGcVsInterface& v = out->vs;
  v.instructions = vs.target[shader_target::kInstructions];
  v.temps = vs.target[shader_target::kTemps];
  for (uint32_t i = 0; i < vs.input_count; ++i) {
    const gpu::ShaderLink& l = vs.inputs[i];
    if (l.location == gpu::ShaderLink::kNoLocation) continue;
    if (v.input_count >= kMaxVsInputs) [[unlikely]] return ShaderLinkStatus::BadStage;
    v.input_registers[v.input_count++] = static_cast<uint8_t>(l.location);
  }
  const uint32_t position = vs.target[shader_target::kPositionRegister];
  v.position_register = static_cast<uint8_t>(position == kNoTargetRegister ? 0 : position);
  v.point_size_register = static_cast<uint8_t>(vs.target[shader_target::kPointSizeRegister]);
  v.vertex_instance_id = (vs.target[shader_target::kFlags] & (shader_target::kFlagVertexId | shader_target::kFlagInstanceId)) != 0;
  // Varyings in the fragment shader's slot order.
  for (uint32_t i = 0; i < ps.input_count; ++i) {
    const gpu::ShaderLink& in = ps.inputs[i];
    if (in.location == gpu::ShaderLink::kNoLocation) continue;
    if (in.location >= kMaxVaryings) [[unlikely]] return ShaderLinkStatus::TooManyVaryings;
    VivGcVarying& var = out->varyings[in.location];
    var.vs_register = v.position_register;
    for (uint32_t o = 0; o < vs.output_count; ++o) {
      const gpu::ShaderLink& vo = vs.outputs[o];
      if (vo.semantic == in.semantic && vo.semantic_index == in.semantic_index && vo.location != gpu::ShaderLink::kNoLocation) {
        var.vs_register = static_cast<uint8_t>(vo.location);
        break;
      }
    }
    var.components = 4;
    var.color = in.semantic == TgsiSemantic::Color;
    var.interpolation = in.flat ? Interpolation::Flat : Interpolation::Smooth;
    out->varying_count = out->varying_count > in.location + 1u ? out->varying_count : in.location + 1u;
  }
  if (out->varying_count != ps.target[shader_target::kVaryings]) [[unlikely]] return ShaderLinkStatus::TooManyVaryings;
  VivGcPsInterface& p = out->ps;
  p.instructions = ps.target[shader_target::kInstructions];
  p.temps = ps.target[shader_target::kTemps];
  p.render_targets = render_targets;
  for (uint32_t t = 0; t < kMaxRenderTargets; ++t) {
    const uint32_t word = ps.target[t < 4 ? shader_target::kColorRegisters0 : shader_target::kColorRegisters1];
    const uint32_t reg = (word >> (8 * (t % 4))) & 0xFF;
    p.color_registers[t] = static_cast<uint8_t>(reg == kNoTargetRegister ? 0 : reg);
  }
  return ShaderLinkStatus::Ok;
}

}  // namespace hardware::viv_gc
