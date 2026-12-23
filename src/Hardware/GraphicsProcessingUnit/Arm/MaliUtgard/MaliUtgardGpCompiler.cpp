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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGpCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGpIsa.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_utgard {

using namespace gp_isa;
using gcn::TgsiFile;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gpu::ShaderError;

namespace {

constexpr uint16_t kNoNode = 0xFFFF;
constexpr uint8_t kNoReg = 0xFF;
constexpr uint8_t kNoVarying = 0xFF;
constexpr uint16_t kNoRow = 0xFFFF;
constexpr uint32_t kMaxNodes = 16384;
// Instructions the scheduler may look at: the program limit, and room for the reservations of a transcendental sequence (N+1, N+3) and the two
// instructions without register stores at the end.
constexpr uint32_t kSlots = kGpMaxInstructions + 8;
// Instructions without any placement after which the schedule is taken as stuck (every operation waits for a register).
constexpr uint32_t kStallLimit = 24;
constexpr uint32_t kScalarRegisters = kGpCompilerRegisters * 4;

// Literal constants (binary32). The polynomial is sin(2 pi t) = t (a1 + t^2 (a3 + ... t^2 a17)) on t in [-0.5, 0.5] (the Taylor series of sin
// at 2 pi t; the first term left out, (pi)^19 / 19!, is below 3e-8).
constexpr uint32_t kZeroBits = 0x00000000, kOneBits = 0x3F800000, kHalfBits = 0x3F000000, kQuarterBits = 0x3E800000, kInvTwoPiBits = 0x3E22F983;
constexpr uint32_t kSinCoefficients[] = {0x3DD57619,  /* a17 */ 0xBF37D6DD, 0x40747A1A, 0xC17183A8, 0x42283C1A, 0xC2996966, 0x42A335E3, 0xC2255DE7,
                                         0x40C90FDB /* a1 = 2 pi */};

constexpr bool integer_op(TgsiOp op) { return static_cast<uint32_t>(op) >= static_cast<uint32_t>(TgsiOp::Fseq); }

// The bits of an immediate component. TgsiParse keeps immediates as `float` (the integers' bits for UINT32/INT32); the AArch64 kernel is built
// without floating-point registers, so the four 4-byte values are read as bytes within the object. TgsiImmediate is a trivially copyable array of
// four 4-byte values with no padding, and every target is little-endian.
uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t component) {
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((component & 3u) * 4, 4);
  return static_cast<uint32_t>(v[0]) | static_cast<uint32_t>(v[1]) << 8 | static_cast<uint32_t>(v[2]) << 16 | static_cast<uint32_t>(v[3]) << 24;
}

// The units of one instruction, in the numbering of the pipeline sources and store_src.
enum Unit : uint8_t { kAcc0, kAcc1, kMul0, kMul1, kPass, kComplex, kUnitCount };
constexpr uint8_t kOneBack[kUnitCount] = {src::kP1Acc0, src::kP1Acc1, src::kP1Mul0, src::kP1Mul1, src::kP1Pass, src::kP1Complex};
constexpr uint8_t kTwoBack[kUnitCount] = {src::kP2Acc0, src::kP2Acc1, src::kP2Mul0, src::kP2Mul1, src::kP2Pass, 0xFF};
// Where a move may go, in order of preference.
constexpr uint8_t kMoveUnits[] = {kAcc0, kAcc1, kMul0, kMul1, kPass};
constexpr uint8_t kStoreSource[kUnitCount] = {store_src::kAcc0, store_src::kAcc1, store_src::kMul0, store_src::kMul1, store_src::kPass, store_src::kComplex};

enum class Op : uint8_t {
  Mov,                              // any of acc (add with -ident), mul (x ident) and pass
  Add, Floor, Sign, Ge, Lt, Min, Max,   // accumulator
  Mul, Select,                      // multipliers (Select takes both: condition, true value, false value)
  PreExp2, Clamp,                   // pass unit (Clamp: to the memory load's x and y, the literal row holding 0 and 1)
  Exp2, Log2, Rsqrt, Rcp,           // the transcendental sequence (complex unit, both multipliers twice, then a move)
};
constexpr bool transcendental(Op op) { return op >= Op::Exp2; }
constexpr bool plain_sources(Op op) { return op == Op::Select || op == Op::PreExp2 || op == Op::Clamp || transcendental(op); }

struct Value {
  enum Kind : uint8_t { kNone, kNode, kAttr, kUniform, kZero };   // kZero: the accumulator's src1 ident (0.0), only built in that position
  uint8_t kind = kNone;
  uint8_t comp = 0;
  bool neg = false;
  uint16_t index = 0;   // node, attribute or uniform row
};
Value negate(Value v) {
  v.neg = !v.neg;
  return v;
}

struct Node {
  Op op = Op::Mov;
  uint8_t count = 0;
  Value src[3];
  uint8_t out_varying = kNoVarying, out_comp = 0;   // the varying component this result is stored to
  bool live = false;
  // Schedule.
  int32_t time = -1;          // the instruction whose unit gives the result (for a transcendental: the move at N + 3)
  uint8_t unit = kAcc0;
  uint8_t reg = kNoReg;       // the scalar register (register x 4 + component) that holds the result, or kNoReg
  uint16_t pending = 0;       // reads by operations not yet scheduled
  uint16_t height = 0;
};

struct Lane {
  uint8_t kind = 0;   // 0 free, 1 register, 2 varying
  uint8_t index = 0;
};

// One instruction being filled in.
struct Slot {
  GpInstruction ins = GpInstruction::empty();
  uint8_t used = 0;               // bit per Unit
  uint8_t acc_op = 0xFF, mul_op = 0xFF, pass_op = 0xFF;
  uint8_t l0_kind = 0, l0_index = 0;   // register load 0: 0 free, 1 register, 2 attribute
  uint8_t l1 = kNoReg;            // register load 1
  uint16_t mem = kNoRow;          // memory load row
  Lane lane[2];
  uint8_t lane_used = 0;          // bit per component
  bool register_store = false;
};

// The loads of an instruction and the one before it, tried out before they are written.
struct Loads {
  uint8_t l0_kind = 0, l0_index = 0, l1 = kNoReg;
  uint16_t mem = kNoRow;
  uint8_t p_kind = 0, p_index = 0;
  bool has_prev = false;
};

class GpCompiler {
 public:
  GpCompiler(allocators::IAllocator& allocator, const gcn::TgsiShader& shader, const gpu::ShaderOptions& options, gpu::ShaderBinary& out)
      : allocator_(allocator), shader_(shader), options_(options), out_(out), nodes_(allocator), literals_(allocator), temps_(allocator),
        slots_(allocator), ready_(allocator) {}

  ShaderError run();

 private:
  ShaderError refuse(ShaderError e, const char* message, uint32_t line) {
    out_.message = message;
    out_.line = line;
    return e;
  }

  // ---------------------------------------------------------------------------------------------------------------- graph building
  Value literal(uint32_t bits);
  Value make(Op op, Value a, Value b = Value{}, Value c = Value{});
  Value mov(Value v) { return make(Op::Mov, v); }
  Value add(Value a, Value b) { return make(Op::Add, a, b); }
  Value mul(Value a, Value b) { return make(Op::Mul, a, b); }
  Value abs(Value v) {
    v.neg = false;
    return make(Op::Max, v, negate(v));
  }
  Value zero_ident() {
    Value z;
    z.kind = Value::kZero;
    return z;
  }
  Value floor(Value v) { return make(Op::Floor, v); }
  Value select(Value cond, Value t, Value f) { return make(Op::Select, cond, t, f); }
  Value equal(Value a, Value b) { return make(Op::Min, make(Op::Ge, a, b), make(Op::Ge, b, a)); }
  Value exp2(Value v) { return make(Op::Exp2, make(Op::PreExp2, v)); }
  Value sin_turns(Value t);   // sin(2 pi t)
  Value dot(const Value* a, const Value* b, uint32_t n);
  Value source(const gcn::TgsiSrc& s, uint32_t component);
  [[nodiscard]] bool check_source(const gcn::TgsiSrc& s, uint32_t line, ShaderError* error);
  Value* destination(TgsiFile file, uint32_t index, uint32_t component);
  ShaderError instruction(const gcn::TgsiInst& in);
  ShaderError outputs();
  void request_output(Value v, uint32_t varying, uint32_t comp);

  // ---------------------------------------------------------------------------------------------------------------- scheduling
  ShaderError schedule();
  bool try_place(uint16_t id, uint32_t t, bool* register_shortage);
  bool place_simple(uint16_t id, uint32_t t, uint8_t unit, bool* register_shortage);
  bool place_transcendental(uint16_t id, uint32_t t, bool* register_shortage);
  bool unit_free(const Slot& s, uint8_t unit, Op op) const;
  bool read(const Value& v, uint32_t t, uint32_t option, Loads& loads, uint32_t* code) const;
  bool resolve(const Value* values, uint32_t count, uint32_t t, Loads& loads, uint32_t* codes) const;
  Loads loads_at(uint32_t t) const;
  void commit_loads(uint32_t t, const Loads& loads);
  bool choose_register(uint16_t id, uint32_t store_time, const Slot& s, uint8_t* out) const;
  bool stores_fit(const Node& n, const Slot& s, bool needs_register, uint32_t store_time, uint16_t id, uint8_t* reg) const;
  void commit_stores(uint16_t id, uint32_t store_time, uint8_t unit, uint8_t reg);
  void consume(const Node& n, uint32_t read_time);
  void use_slot(uint32_t t) {
    last_slot_ = t > last_slot_ ? t : last_slot_;
  }

  ShaderError finish();

  allocators::IAllocator& allocator_;
  const gcn::TgsiShader& shader_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  List<Node> nodes_;
  List<uint32_t> literals_;
  List<Value> temps_;                  // TEMP and OUT components (outputs after the temporaries)
  List<Slot> slots_;
  List<uint16_t> ready_;
  bool oom_ = false, too_many_ = false, ok_ = true;
  uint32_t literal_base_ = 0;          // the row of the first literal (after the viewport rows)
  uint32_t viewport_row_ = 0;
  // IF / ELSE / ENDIF: the skip condition of each level (1.0 when a write must keep the old value) and that of the level outside it.
  static constexpr uint32_t kMaxIfDepth = 32;
  Value if_inner_[kMaxIfDepth];
  Value if_skip_[kMaxIfDepth];
  bool if_else_[kMaxIfDepth] = {};
  uint32_t if_depth_ = 0;
  uint32_t attributes_used_ = 0;
  uint32_t constant_rows_ = 0;
  uint32_t varyings_ = 0;
  bool point_size_ = false;
  uint16_t location_[gcn::TgsiShader::kMaxOutputs] = {};
  // Registers: the value each scalar register holds (kNoNode: free) and the last instruction that reads it.
  uint16_t holder_[kScalarRegisters];
  int32_t busy_until_[kScalarRegisters];
  uint32_t registers_used_ = 0;
  uint32_t last_slot_ = 0;
  int32_t last_register_store_ = -1;
};

// ------------------------------------------------------------------------------------------------------------------ graph building

Value GpCompiler::literal(uint32_t bits) {
  uint32_t index = 0;
  for (const uint32_t l : literals_) {
    if (l == bits) break;
    ++index;
  }
  if (index == literals_.count() && !literals_.push_back(bits)) [[unlikely]] oom_ = true;
  Value v;
  v.kind = Value::kUniform;
  v.index = static_cast<uint16_t>(literal_base_ + index / 4);
  v.comp = static_cast<uint8_t>(index % 4);
  return v;
}

Value GpCompiler::make(Op op, Value a, Value b, Value c) {
  Node n;
  n.op = op;
  n.count = c.kind != Value::kNone ? 3 : b.kind != Value::kNone ? 2 : 1;
  n.src[0] = a, n.src[1] = b, n.src[2] = c;
  // The ident zero exists only as an accumulator's src1.
  const bool accumulator = op >= Op::Add && op <= Op::Max;
  for (uint32_t i = 0; i < n.count; ++i)
    if (n.src[i].kind == Value::kZero && !(accumulator && i == 1)) n.src[i] = literal(kZeroBits);
  // Units without a negate: a negated source is negated by a move first. The transcendental sequence reads its operand twice, from an operation.
  for (uint32_t i = 0; i < n.count; ++i) {
    if (plain_sources(op) && n.src[i].neg) n.src[i] = mov(n.src[i]);
    if (transcendental(op) && n.src[i].kind != Value::kNode) n.src[i] = mov(n.src[i]);
  }
  // One uniform row per operation (the clamp reads the 0/1 literal row through the memory load), at most two attributes (load 0 of this
  // instruction and of the one before): the rest go through a move.
  uint16_t row = op == Op::Clamp ? static_cast<uint16_t>(literal_base_) : kNoRow;
  uint16_t attrs[2] = {kNoRow, kNoRow};
  for (uint32_t i = 0; i < n.count; ++i) {
    Value& s = n.src[i];
    if (s.kind == Value::kUniform) {
      if (row == kNoRow) row = s.index;
      if (s.index != row) s = mov(s);
    } else if (s.kind == Value::kAttr) {
      if (attrs[0] == kNoRow || attrs[0] == s.index) attrs[0] = s.index;
      else if (attrs[1] == kNoRow || attrs[1] == s.index) attrs[1] = s.index;
      else s = mov(s);
    }
  }
  if (nodes_.count() >= kMaxNodes) [[unlikely]] {
    too_many_ = true;
    return literal(kZeroBits);
  }
  if (!nodes_.push_back(n)) [[unlikely]] {
    oom_ = true;
    return literal(kZeroBits);
  }
  Value v;
  v.kind = Value::kNode;
  v.index = static_cast<uint16_t>(nodes_.count() - 1);
  return v;
}

Value GpCompiler::sin_turns(Value t) {
  // Into [-0.5, 0.5): t - floor(t + 0.5).
  const Value r = add(t, negate(floor(add(t, literal(kHalfBits)))));
  const Value u = mul(r, r);
  Value p = literal(kSinCoefficients[0]);
  for (uint32_t k = 1; k < sizeof(kSinCoefficients) / sizeof(kSinCoefficients[0]); ++k) p = add(mul(p, u), literal(kSinCoefficients[k]));
  return mul(p, r);
}

Value GpCompiler::dot(const Value* a, const Value* b, uint32_t n) {
  Value products[4];
  for (uint32_t i = 0; i < n; ++i) products[i] = mul(a[i], b[i]);
  if (n == 2) return add(products[0], products[1]);
  if (n == 3) return add(add(products[0], products[1]), products[2]);
  return add(add(products[0], products[1]), add(products[2], products[3]));
}

bool GpCompiler::check_source(const gcn::TgsiSrc& s, uint32_t line, ShaderError* error) {
  bool ok = true;
  const char* message = "";
  switch (s.file) {
    case TgsiFile::Temp: ok = s.index < shader_.temps; message = "a TEMP outside the declared range"; break;
    case TgsiFile::In:
      ok = s.index < shader_.inputs;
      message = "an IN outside the declared range";
      if (ok && (shader_.input_semantic[s.index] == TgsiSemantic::Instance || shader_.input_semantic[s.index] == TgsiSemantic::VertexId)) {
        *error = refuse(ShaderError::Unsupported, "INSTANCEID and VERTEXID inputs (the GP has no source for them)", line);
        return false;
      }
      break;
    case TgsiFile::Out: ok = s.index < shader_.outputs; message = "an OUT outside the declared range"; break;
    case TgsiFile::Const: ok = s.index < shader_.consts; message = "a CONST outside the declared range"; break;
    case TgsiFile::Imm: ok = shader_.immediates.get(s.index) != nullptr; message = "an undeclared IMM"; break;
    case TgsiFile::None: ok = false; message = "a missing source"; break;
  }
  if (!ok) [[unlikely]] {
    *error = refuse(ShaderError::Unsupported, message, line);
    return false;
  }
  return true;
}

Value GpCompiler::source(const gcn::TgsiSrc& s, uint32_t component) {
  const uint32_t c = s.swizzle[component & 3] & 3u;
  Value v;
  switch (s.file) {
    case TgsiFile::Temp: v = temps_[s.index * 4u + c]; break;
    case TgsiFile::Out: v = temps_[(shader_.temps + s.index) * 4u + c]; break;
    case TgsiFile::In:
      v.kind = Value::kAttr, v.index = s.index, v.comp = static_cast<uint8_t>(c);
      attributes_used_ |= 1u << s.index;
      break;
    case TgsiFile::Const:
      v.kind = Value::kUniform, v.index = s.index, v.comp = static_cast<uint8_t>(c);
      constant_rows_ = s.index + 1u > constant_rows_ ? s.index + 1u : constant_rows_;
      break;
    case TgsiFile::Imm: v = literal(immediate_bits(*shader_.immediates.get(s.index), c)); break;
    case TgsiFile::None: v = literal(kZeroBits); break;
  }
  if (v.kind == Value::kNone) v = literal(kZeroBits);   // never written: 0
  if (s.absolute) v = abs(v);
  if (s.negate) v = negate(v);
  return v;
}

Value* GpCompiler::destination(TgsiFile file, uint32_t index, uint32_t component) {
  if (file == TgsiFile::Temp && index < shader_.temps) return &temps_[index * 4u + component];
  if (file == TgsiFile::Out && index < shader_.outputs) return &temps_[(shader_.temps + index) * 4u + component];
  return nullptr;
}

ShaderError GpCompiler::instruction(const gcn::TgsiInst& in) {
  ShaderError error = ShaderError::None;
  if (integer_op(in.op)) [[unlikely]] return refuse(ShaderError::Unsupported, "integer and mask operations (the GP has float arithmetic only)", in.line);
  switch (in.op) {
    case TgsiOp::Tex:
    case TgsiOp::Txb:
    case TgsiOp::Txl: return refuse(ShaderError::Unsupported, "texture loads in a vertex program (the GP has no texture unit)", in.line);
    case TgsiOp::Kill:
    case TgsiOp::KillIf: return refuse(ShaderError::Unsupported, "KILL in a vertex program", in.line);
    case TgsiOp::End: return ShaderError::None;
    default: break;
  }
  for (uint32_t i = 0; i < in.src_count && i < 3; ++i)
    if (!check_source(in.src[i], in.line, &error)) [[unlikely]] return error;

  if (in.op == TgsiOp::If) {
    if (if_depth_ >= kMaxIfDepth) [[unlikely]] return refuse(ShaderError::TooLarge, "IF nested more than 32 deep", in.line);
    const Value inner = equal(source(in.src[0], 0), zero_ident());   // skip when x == 0
    if_inner_[if_depth_] = inner;
    if_else_[if_depth_] = false;
    if_skip_[if_depth_] = if_depth_ == 0 ? inner : make(Op::Max, if_skip_[if_depth_ - 1], inner);
    ++if_depth_;
    return ShaderError::None;
  }
  if (in.op == TgsiOp::Else) {
    if (if_depth_ == 0) [[unlikely]] return refuse(ShaderError::Parse, "ELSE without IF", in.line);
    const uint32_t d = if_depth_ - 1;
    if (if_else_[d]) [[unlikely]] return refuse(ShaderError::Parse, "two ELSE in one IF", in.line);
    if_else_[d] = true;
    const Value inner = equal(if_inner_[d], zero_ident());
    if_inner_[d] = inner;
    if_skip_[d] = d == 0 ? inner : make(Op::Max, if_skip_[d - 1], inner);
    return ShaderError::None;
  }
  if (in.op == TgsiOp::EndIf) {
    if (if_depth_ == 0) [[unlikely]] return refuse(ShaderError::Parse, "ENDIF without IF", in.line);
    --if_depth_;
    return ShaderError::None;
  }
  if (!destination(in.dst.file, in.dst.index, 0)) [[unlikely]] return refuse(ShaderError::Unsupported, "a destination that is not TEMP or OUT", in.line);

  const uint8_t mask = in.dst.mask & 0xF;
  Value result[4];
  auto s = [&](uint32_t i, uint32_t c) { return source(in.src[i], c); };
  auto each = [&](auto f) {
    for (uint32_t c = 0; c < 4; ++c)
      if (mask & (1u << c)) result[c] = f(c);
  };
  auto all = [&](Value v) {
    for (Value& r : result) r = v;
  };
  switch (in.op) {
    case TgsiOp::Mov: each([&](uint32_t c) { return s(0, c); }); break;
    case TgsiOp::Abs: each([&](uint32_t c) { return abs(s(0, c)); }); break;
    case TgsiOp::Neg: each([&](uint32_t c) { return negate(s(0, c)); }); break;
    case TgsiOp::Add: each([&](uint32_t c) { return add(s(0, c), s(1, c)); }); break;
    case TgsiOp::Sub: each([&](uint32_t c) { return add(s(0, c), negate(s(1, c))); }); break;
    case TgsiOp::Mul: each([&](uint32_t c) { return mul(s(0, c), s(1, c)); }); break;
    case TgsiOp::Mad: each([&](uint32_t c) { return add(mul(s(0, c), s(1, c)), s(2, c)); }); break;
    case TgsiOp::Max: each([&](uint32_t c) { return make(Op::Max, s(0, c), s(1, c)); }); break;
    case TgsiOp::Min: each([&](uint32_t c) { return make(Op::Min, s(0, c), s(1, c)); }); break;
    case TgsiOp::Slt: each([&](uint32_t c) { return make(Op::Lt, s(0, c), s(1, c)); }); break;
    case TgsiOp::Sge: each([&](uint32_t c) { return make(Op::Ge, s(0, c), s(1, c)); }); break;
    case TgsiOp::Sgt: each([&](uint32_t c) { return make(Op::Lt, s(1, c), s(0, c)); }); break;
    case TgsiOp::Sle: each([&](uint32_t c) { return make(Op::Ge, s(1, c), s(0, c)); }); break;
    case TgsiOp::Seq: each([&](uint32_t c) { return equal(s(0, c), s(1, c)); }); break;
    case TgsiOp::Sne:
      each([&](uint32_t c) { return make(Op::Max, make(Op::Lt, s(0, c), s(1, c)), make(Op::Lt, s(1, c), s(0, c))); });
      break;
    case TgsiOp::Flr: each([&](uint32_t c) { return floor(s(0, c)); }); break;
    case TgsiOp::Ceil: each([&](uint32_t c) { return negate(floor(negate(s(0, c)))); }); break;
    case TgsiOp::Frc: each([&](uint32_t c) { const Value v = s(0, c); return add(v, negate(floor(v))); }); break;
    case TgsiOp::Trunc: each([&](uint32_t c) { const Value v = s(0, c); return mul(make(Op::Sign, v), floor(abs(v))); }); break;
    case TgsiOp::Round: each([&](uint32_t c) { return floor(add(s(0, c), literal(kHalfBits))); }); break;   // halves up, as the PP compiler
    case TgsiOp::Ssg: each([&](uint32_t c) { return make(Op::Sign, s(0, c)); }); break;
    case TgsiOp::Cmp: each([&](uint32_t c) { return select(make(Op::Lt, s(0, c), zero_ident()), s(1, c), s(2, c)); }); break;
    case TgsiOp::Lrp:
      each([&](uint32_t c) {
        const Value t = s(0, c), a = s(1, c), b = s(2, c);
        return add(mul(t, add(a, negate(b))), b);   // t a + (1 - t) b
      });
      break;
    case TgsiOp::Div: each([&](uint32_t c) { return mul(s(0, c), make(Op::Rcp, s(1, c))); }); break;
    case TgsiOp::Rcp: all(make(Op::Rcp, s(0, 0))); break;
    case TgsiOp::Rsq: all(make(Op::Rsqrt, s(0, 0))); break;
    case TgsiOp::Sqrt: all(make(Op::Rcp, make(Op::Rsqrt, s(0, 0)))); break;   // rsqrt(0) is infinity and rcp(infinity) 0, so sqrt(0) is 0
    case TgsiOp::Ex2: all(exp2(s(0, 0))); break;
    case TgsiOp::Lg2: all(make(Op::Log2, s(0, 0))); break;
    case TgsiOp::Pow: all(exp2(mul(s(1, 0), make(Op::Log2, s(0, 0))))); break;
    case TgsiOp::Sin: all(sin_turns(mul(s(0, 0), literal(kInvTwoPiBits)))); break;
    case TgsiOp::Cos: all(sin_turns(add(mul(s(0, 0), literal(kInvTwoPiBits)), literal(kQuarterBits)))); break;
    case TgsiOp::Dp2:
    case TgsiOp::Dp3:
    case TgsiOp::Dp4: {
      const uint32_t n = in.op == TgsiOp::Dp2 ? 2 : in.op == TgsiOp::Dp3 ? 3 : 4;
      Value a[4], b[4];
      for (uint32_t c = 0; c < n; ++c) a[c] = s(0, c), b[c] = s(1, c);
      all(dot(a, b, n));
      break;
    }
    case TgsiOp::Xpd: {
      const Value ax = s(0, 0), ay = s(0, 1), az = s(0, 2), bx = s(1, 0), by = s(1, 1), bz = s(1, 2);
      if (mask & 1u) result[0] = add(mul(ay, bz), negate(mul(az, by)));
      if (mask & 2u) result[1] = add(mul(az, bx), negate(mul(ax, bz)));
      if (mask & 4u) result[2] = add(mul(ax, by), negate(mul(ay, bx)));
      result[3] = literal(kOneBits);
      break;
    }
    default: return refuse(ShaderError::Unsupported, "an operation the GP compiler does not know", in.line);
  }
  for (uint32_t c = 0; c < 4; ++c) {
    if (!(mask & (1u << c))) continue;
    Value v = result[c];
    if (in.dst.saturate) v = make(Op::Clamp, v);
    Value* d = destination(in.dst.file, in.dst.index, c);
    if (if_depth_ > 0) {
      Value old = d->kind == Value::kNone ? literal(kZeroBits) : *d;
      v = select(if_skip_[if_depth_ - 1], old, v);
    }
    *d = v;
  }
  return ShaderError::None;
}

void GpCompiler::request_output(Value v, uint32_t varying, uint32_t comp) {
  // The store takes the result of an operation in that instruction: a move for anything else, or for an operation stored elsewhere already.
  if (v.kind != Value::kNode || v.neg || nodes_[v.index].out_varying != kNoVarying) v = mov(v);
  if (oom_ || too_many_ || v.kind != Value::kNode) [[unlikely]] return;
  Node& n = nodes_[v.index];
  n.out_varying = static_cast<uint8_t>(varying);
  n.out_comp = static_cast<uint8_t>(comp);
  n.live = true;
}

ShaderError GpCompiler::outputs() {
  bool position = false;
  for (uint32_t o = 0; o < shader_.outputs; ++o) {
    const TgsiSemantic s = shader_.output_semantic[o];
    if (s == TgsiSemantic::Position) {
      if (position) [[unlikely]] return refuse(ShaderError::Unsupported, "two POSITION outputs", 0);
      position = true;
    } else if (s == TgsiSemantic::Generic || s == TgsiSemantic::Color || s == TgsiSemantic::Fog) {
      location_[o] = static_cast<uint16_t>(1 + varyings_++);
    } else if (s == TgsiSemantic::PointSize) {
      if (point_size_) [[unlikely]] return refuse(ShaderError::Unsupported, "two PSIZE outputs", 0);
      point_size_ = true;
    } else {
      return refuse(ShaderError::Unsupported, "an output semantic other than POSITION, GENERIC, COLOR, FOG and PSIZE", 0);
    }
  }
  if (!position) [[unlikely]] return refuse(ShaderError::Unsupported, "no POSITION output", 0);
  if (varyings_ > kMaxVaryings) [[unlikely]] return refuse(ShaderError::TooLarge, "more than 12 varyings", 0);
  auto out_value = [&](uint32_t o, uint32_t c) {
    const Value v = temps_[(shader_.temps + o) * 4u + c];
    return v.kind == Value::kNone ? literal(kZeroBits) : v;
  };
  for (uint32_t o = 0; o < shader_.outputs; ++o) {
    const TgsiSemantic s = shader_.output_semantic[o];
    if (s == TgsiSemantic::Position) {
      // 11.2: (x/w x scale + translate, y/w ..., z/w ..., 1/w); scale and translate are the viewport rows.
      const Value w = make(Op::Rcp, out_value(o, 3));
      for (uint32_t c = 0; c < 3; ++c) {
        Value scale, translate;
        scale.kind = translate.kind = Value::kUniform;
        scale.index = static_cast<uint16_t>(viewport_row_), translate.index = static_cast<uint16_t>(viewport_row_ + 1);
        scale.comp = translate.comp = static_cast<uint8_t>(c);
        request_output(add(mul(mul(out_value(o, c), w), scale), translate), 0, c);
      }
      request_output(w, 0, 3);
      location_[o] = 0;
    } else if (s == TgsiSemantic::PointSize) {
      location_[o] = static_cast<uint16_t>(1 + varyings_);
      request_output(out_value(o, 0), 1 + varyings_, 0);
    } else {
      for (uint32_t c = 0; c < 4; ++c) request_output(out_value(o, c), location_[o], c);
    }
  }
  return ShaderError::None;
}

// ------------------------------------------------------------------------------------------------------------------ scheduling

bool GpCompiler::unit_free(const Slot& s, uint8_t unit, Op op) const {
  if (s.used & (1u << unit)) return false;
  switch (unit) {
    case kAcc0:
    case kAcc1: {
      static constexpr uint8_t kAcc[] = {acc_op::kAdd, acc_op::kAdd, acc_op::kFloor, acc_op::kSign, acc_op::kGe, acc_op::kLt, acc_op::kMin, acc_op::kMax};
      const uint8_t wanted = kAcc[static_cast<uint32_t>(op)];
      return s.acc_op == 0xFF || s.acc_op == wanted;
    }
    case kMul0:
    case kMul1: return s.mul_op == 0xFF || (s.mul_op == mul_op::kMul && (op == Op::Mul || op == Op::Mov));
    case kPass: return true;
    default: return false;
  }
}

Loads GpCompiler::loads_at(uint32_t t) const {
  Loads l;
  const Slot& s = slots_[t];
  l.l0_kind = s.l0_kind, l.l0_index = s.l0_index, l.l1 = s.l1, l.mem = s.mem;
  if (t > 0) {
    l.has_prev = true;
    l.p_kind = slots_[t - 1].l0_kind, l.p_index = slots_[t - 1].l0_index;
  }
  return l;
}

void GpCompiler::commit_loads(uint32_t t, const Loads& l) {
  Slot& s = slots_[t];
  if (l.l0_kind != s.l0_kind) {
    s.l0_kind = l.l0_kind, s.l0_index = l.l0_index;
    (void)s.ins.set(Field::Register0Addr, l.l0_index);
    (void)s.ins.set(Field::Register0Attribute, l.l0_kind == 2 ? 1u : 0u);
  }
  if (l.l1 != s.l1) {
    s.l1 = l.l1;
    (void)s.ins.set(Field::Register1Addr, l.l1);
  }
  if (l.mem != s.mem) {
    s.mem = l.mem;
    (void)s.ins.set(Field::LoadAddr, l.mem);
    (void)s.ins.set(Field::LoadOffset, load_off::kNone);
  }
  if (l.has_prev) {
    Slot& p = slots_[t - 1];
    if (l.p_kind != p.l0_kind) {
      p.l0_kind = l.p_kind, p.l0_index = l.p_index;
      (void)p.ins.set(Field::Register0Addr, l.p_index);
      (void)p.ins.set(Field::Register0Attribute, l.p_kind == 2 ? 1u : 0u);
    }
  }
}

// Option 0: the ident or a pipeline source; 1: the memory load; 2: register load 0; 3: register load 1; 4: the previous instruction's load 0.
bool GpCompiler::read(const Value& v, uint32_t t, uint32_t option, Loads& l, uint32_t* code) const {
  switch (v.kind) {
    case Value::kZero:
      if (option != 0) return false;
      *code = src::kIdent;
      return true;
    case Value::kUniform:
      if (option != 1 || (l.mem != kNoRow && l.mem != v.index)) return false;
      l.mem = v.index;
      *code = src::kLoadX + v.comp;
      return true;
    case Value::kAttr:
      if (option == 2 && (l.l0_kind == 0 || (l.l0_kind == 2 && l.l0_index == v.index))) {
        l.l0_kind = 2, l.l0_index = static_cast<uint8_t>(v.index);
        *code = src::kAttribX + v.comp;
        return true;
      }
      if (option == 4 && l.has_prev && (l.p_kind == 0 || (l.p_kind == 2 && l.p_index == v.index))) {
        l.p_kind = 2, l.p_index = static_cast<uint8_t>(v.index);
        *code = src::kP1AttribX + v.comp;
        return true;
      }
      return false;
    case Value::kNode: {
      const Node& n = nodes_[v.index];
      if (n.time < 0) return false;
      const uint32_t p = static_cast<uint32_t>(n.time);
      if (option == 0) {
        if (t == p + 1) {
          *code = kOneBack[n.unit];
          return n.unit != kComplex;
        }
        if (t == p + 2 && kTwoBack[n.unit] != 0xFF) {
          *code = kTwoBack[n.unit];
          return true;
        }
        return false;
      }
      if (n.reg == kNoReg) return false;
      const uint8_t r = n.reg / 4, c = n.reg % 4;
      if (option == 2 && t >= p + 3 && (l.l0_kind == 0 || (l.l0_kind == 1 && l.l0_index == r))) {
        l.l0_kind = 1, l.l0_index = r;
        *code = src::kAttribX + c;   // register load 0 (a register or an attribute) is read through codes 0-3
        return true;
      }
      if (option == 3 && t >= p + 3 && (l.l1 == kNoReg || l.l1 == r)) {
        l.l1 = r;
        *code = src::kRegisterX + c;
        return true;
      }
      if (option == 4 && l.has_prev && t >= p + 4 && (l.p_kind == 0 || (l.p_kind == 1 && l.p_index == r))) {
        l.p_kind = 1, l.p_index = r;
        *code = src::kP1AttribX + c;
        return true;
      }
      return false;
    }
    default: return false;
  }
}

// Every source readable at `t` together; `loads` is updated only on success.
bool GpCompiler::resolve(const Value* values, uint32_t count, uint32_t t, Loads& loads, uint32_t* codes) const {
  if (count == 0) return true;
  for (uint32_t option = 0; option < 5; ++option) {
    Loads trial = loads;
    if (!read(values[0], t, option, trial, &codes[0])) continue;
    if (resolve(values + 1, count - 1, t, trial, codes + 1)) {
      loads = trial;
      return true;
    }
  }
  return false;
}

// A free scalar register for the result of `id` stored at `store_time`: free and no longer read after that, or holding a value whose last reads
// are by `id` itself (read at or before the store, which lands three instructions later). Lanes: x/y through store0, z/w through store1.
bool GpCompiler::choose_register(uint16_t id, uint32_t store_time, const Slot& s, uint8_t* out) const {
  const Node& n = nodes_[id];
  const uint8_t varying_lane = n.out_varying != kNoVarying ? n.out_comp / 2 : 0xFF;
  auto free_for = [&](uint32_t scalar) {
    const uint16_t h = holder_[scalar];
    if (h == kNoNode) return busy_until_[scalar] <= static_cast<int32_t>(store_time);
    uint32_t reads = 0;
    for (uint32_t i = 0; i < n.count; ++i) reads += n.src[i].kind == Value::kNode && n.src[i].index == h;
    return reads != 0 && reads == nodes_[h].pending && busy_until_[scalar] <= static_cast<int32_t>(store_time);
  };
  // A lane already storing to a register first (packs the stores), then any register.
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (uint32_t lane = 0; lane < 2; ++lane) {
      if (lane == varying_lane) continue;
      const Lane& ln = s.lane[lane];
      if (pass == 0 && ln.kind != 1) continue;
      if (ln.kind == 2) continue;
      for (uint32_t r = 0; r < kGpCompilerRegisters; ++r) {
        if (ln.kind == 1 && ln.index != r) continue;
        for (uint32_t c = lane * 2; c < lane * 2 + 2; ++c) {
          if (s.lane_used & (1u << c)) continue;
          if (!free_for(r * 4 + c)) continue;
          *out = static_cast<uint8_t>(r * 4 + c);
          return true;
        }
      }
    }
  }
  return false;
}

bool GpCompiler::stores_fit(const Node& n, const Slot& s, bool needs_register, uint32_t store_time, uint16_t id, uint8_t* reg) const {
  *reg = kNoReg;
  if (n.out_varying != kNoVarying) {
    const Lane& ln = s.lane[n.out_comp / 2];
    if ((s.lane_used & (1u << n.out_comp)) || ln.kind == 1 || (ln.kind == 2 && ln.index != n.out_varying)) return false;
  }
  if (!needs_register) return true;
  return choose_register(id, store_time, s, reg);
}

void GpCompiler::commit_stores(uint16_t id, uint32_t store_time, uint8_t unit, uint8_t reg) {
  Slot& s = slots_[store_time];
  Node& n = nodes_[id];
  static constexpr Field kSrc[4] = {Field::Store0SrcX, Field::Store0SrcY, Field::Store1SrcZ, Field::Store1SrcW};
  if (n.out_varying != kNoVarying) {
    const uint32_t lane = n.out_comp / 2;
    s.lane[lane].kind = 2, s.lane[lane].index = n.out_varying;
    s.lane_used |= static_cast<uint8_t>(1u << n.out_comp);
    (void)s.ins.set(kSrc[n.out_comp], kStoreSource[unit]);
    (void)s.ins.set(lane == 0 ? Field::Store0Addr : Field::Store1Addr, n.out_varying);
    (void)s.ins.set(lane == 0 ? Field::Store0Varying : Field::Store1Varying, 1);
  }
  if (reg != kNoReg) {
    const uint32_t r = reg / 4, c = reg % 4, lane = c / 2;
    // A value of this operation's sources that dies here gives its register up.
    const uint16_t old = holder_[reg];
    if (old != kNoNode) nodes_[old].reg = kNoReg;
    holder_[reg] = id;
    n.reg = reg;
    s.lane[lane].kind = 1, s.lane[lane].index = static_cast<uint8_t>(r);
    s.lane_used |= static_cast<uint8_t>(1u << c);
    s.register_store = true;
    (void)s.ins.set(kSrc[c], kStoreSource[unit]);
    (void)s.ins.set(lane == 0 ? Field::Store0Addr : Field::Store1Addr, r);
    (void)s.ins.set(lane == 0 ? Field::Store0Varying : Field::Store1Varying, 0);
    registers_used_ = r + 1 > registers_used_ ? r + 1 : registers_used_;
    last_register_store_ = static_cast<int32_t>(store_time) > last_register_store_ ? static_cast<int32_t>(store_time) : last_register_store_;
  }
  n.time = static_cast<int32_t>(store_time);
  n.unit = unit;
  use_slot(store_time);
}

// The sources of `n` were read at `read_time` (and before): their registers stay busy until then, and a value read for the last time frees its own.
void GpCompiler::consume(const Node& n, uint32_t read_time) {
  for (uint32_t i = 0; i < n.count; ++i) {
    if (n.src[i].kind != Value::kNode) continue;
    Node& s = nodes_[n.src[i].index];
    if (s.reg != kNoReg && busy_until_[s.reg] < static_cast<int32_t>(read_time)) busy_until_[s.reg] = static_cast<int32_t>(read_time);
    if (s.pending > 0) --s.pending;
    if (s.pending == 0 && s.reg != kNoReg) {
      if (holder_[s.reg] == n.src[i].index) holder_[s.reg] = kNoNode;
      s.reg = kNoReg;
    }
  }
}

bool GpCompiler::place_simple(uint16_t id, uint32_t t, uint8_t unit, bool* register_shortage) {
  const Node n = nodes_[id];
  Slot& s = slots_[t];
  if (!unit_free(s, unit, n.op)) return false;
  if (n.op == Op::Select && (s.used & ((1u << kMul0) | (1u << kMul1)))) return false;
  if (n.op == Op::Mov && unit == kPass && n.src[0].neg) return false;
  if (unit == kPass && s.pass_op != 0xFF) return false;
  Loads loads = loads_at(t);
  if (n.op == Op::Clamp) {
    if (loads.mem != kNoRow && loads.mem != literal_base_) return false;
    loads.mem = static_cast<uint16_t>(literal_base_);
  }
  uint32_t codes[3] = {src::kUnused, src::kUnused, src::kUnused};
  if (!resolve(n.src, n.count, t, loads, codes)) return false;
  uint8_t reg = kNoReg;
  if (!stores_fit(n, s, n.pending > 0, t, id, &reg)) {
    *register_shortage |= n.pending > 0;
    return false;
  }
  commit_loads(t, loads);
  // The unit's fields.
  GpInstruction& ins = s.ins;
  bool ok = true;
  if (unit == kAcc0 || unit == kAcc1) {
    const bool a1 = unit == kAcc1;
    static constexpr uint8_t kAcc[] = {acc_op::kAdd, acc_op::kAdd, acc_op::kFloor, acc_op::kSign, acc_op::kGe, acc_op::kLt, acc_op::kMin, acc_op::kMax};
    s.acc_op = kAcc[static_cast<uint32_t>(n.op)];
    ok &= ins.set(Field::AccOp, s.acc_op);
    ok &= ins.set(a1 ? Field::Acc1Src0 : Field::Acc0Src0, codes[0]);
    ok &= ins.set(a1 ? Field::Acc1Src0Neg : Field::Acc0Src0Neg, n.src[0].neg ? 1u : 0u);
    if (n.op == Op::Mov) {
      // A move is x + (-0) (11.3: add with src1 = ident and its negate set), which keeps -0.
      ok &= ins.set(a1 ? Field::Acc1Src1 : Field::Acc0Src1, src::kIdent);
      ok &= ins.set(a1 ? Field::Acc1Src1Neg : Field::Acc0Src1Neg, 1);
    } else if (n.count > 1) {
      ok &= ins.set(a1 ? Field::Acc1Src1 : Field::Acc0Src1, codes[1]);
      ok &= ins.set(a1 ? Field::Acc1Src1Neg : Field::Acc0Src1Neg, n.src[1].neg ? 1u : 0u);
    }
  } else if (n.op == Op::Select) {
    s.mul_op = mul_op::kSelect;
    ok &= ins.set(Field::MulOp, mul_op::kSelect);
    ok &= ins.set(Field::Mul0Src0, codes[2]);   // false
    ok &= ins.set(Field::Mul0Src1, codes[0]);   // condition
    ok &= ins.set(Field::Mul1Src0, codes[1]);   // true
    s.used |= 1u << kMul1;
  } else if (unit == kMul0 || unit == kMul1) {
    const bool m1 = unit == kMul1;
    s.mul_op = mul_op::kMul;
    ok &= ins.set(Field::MulOp, mul_op::kMul);
    ok &= ins.set(m1 ? Field::Mul1Src0 : Field::Mul0Src0, codes[0]);
    const bool neg = n.src[0].neg != (n.op == Op::Mul && n.src[1].neg);
    ok &= ins.set(m1 ? Field::Mul1Src1 : Field::Mul0Src1, n.op == Op::Mov ? static_cast<uint32_t>(src::kIdent) : codes[1]);
    ok &= ins.set(m1 ? Field::Mul1Neg : Field::Mul0Neg, neg ? 1u : 0u);
  } else {
    s.pass_op = n.op == Op::PreExp2 ? pass_op::kPreexp2 : n.op == Op::Clamp ? pass_op::kClamp : pass_op::kPass;
    ok &= ins.set(Field::PassOp, s.pass_op);
    ok &= ins.set(Field::PassSrc, codes[0]);
  }
  ok_ &= ok;
  s.used |= static_cast<uint8_t>(1u << unit);
  consume(n, t);
  commit_stores(id, t, unit, reg);
  return true;
}

// 11.3's sequence: N: complex op on x, complex2 on both multipliers with x as both sources; N+1: complex1 (mul0: previous complex result and
// complex2 result; mul1: x and the previous mul1 result); N+3: a move (postlog2 for log2) of the complex1 result through the two-back mul0 source,
// which also does the stores. x is read at N and N+1.
bool GpCompiler::place_transcendental(uint16_t id, uint32_t t, bool* register_shortage) {
  const Node n = nodes_[id];
  if (t + 3 >= kSlots) return false;
  Slot& a = slots_[t];
  Slot& b = slots_[t + 1];
  Slot& d = slots_[t + 3];
  constexpr uint8_t kMuls = (1u << kMul0) | (1u << kMul1);
  if ((a.used & (kMuls | (1u << kComplex))) || a.mul_op != 0xFF || (b.used & kMuls) || b.mul_op != 0xFF) return false;
  // The move's unit at N+3.
  uint8_t unit = 0xFF;
  const bool log2 = n.op == Op::Log2;
  if (log2) {
    if (!(d.used & (1u << kPass))) unit = kPass;
  } else {
    for (const uint8_t u : kMoveUnits)
      if (unit == 0xFF && unit_free(d, u, Op::Mov)) unit = u;
  }
  if (unit == 0xFF) return false;
  Loads la = loads_at(t);
  uint32_t code_a = 0;
  if (!resolve(n.src, 1, t, la, &code_a)) return false;
  // At N+1: the loads of N as they would be after this one, for the previous-load-0 source.
  Loads lb = loads_at(t + 1);
  lb.p_kind = la.l0_kind, lb.p_index = la.l0_index;
  uint32_t code_b = 0;
  if (!resolve(n.src, 1, t + 1, lb, &code_b)) return false;
  // The previous-load-0 change at N+1 is a change of N's load 0, which must agree with what N itself needs.
  if (lb.p_kind != la.l0_kind || lb.p_index != la.l0_index) {
    if (la.l0_kind != 0) return false;
    la.l0_kind = lb.p_kind, la.l0_index = lb.p_index;
  }
  uint8_t reg = kNoReg;
  if (!stores_fit(n, d, n.pending > 0, t + 3, id, &reg)) {
    *register_shortage |= n.pending > 0;
    return false;
  }
  commit_loads(t, la);
  lb.has_prev = false;   // N's loads were written with `la`
  commit_loads(t + 1, lb);
  static constexpr uint8_t kComplexOp[] = {complex_op::kExp2, complex_op::kLog2, complex_op::kRsqrt, complex_op::kRcp};
  bool ok = true;
  a.mul_op = mul_op::kComplex2;
  a.used |= kMuls | (1u << kComplex);
  ok &= a.ins.set(Field::ComplexOp, kComplexOp[static_cast<uint32_t>(n.op) - static_cast<uint32_t>(Op::Exp2)]);
  ok &= a.ins.set(Field::ComplexSrc, code_a);
  ok &= a.ins.set(Field::MulOp, mul_op::kComplex2);
  ok &= a.ins.set(Field::Mul0Src0, code_a);
  ok &= a.ins.set(Field::Mul0Src1, code_a);
  ok &= a.ins.set(Field::Mul1Src0, code_a);
  ok &= a.ins.set(Field::Mul1Src1, code_a);
  use_slot(t);
  b.mul_op = mul_op::kComplex1;
  b.used |= kMuls;
  ok &= b.ins.set(Field::MulOp, mul_op::kComplex1);
  ok &= b.ins.set(Field::Mul0Src0, src::kP1Complex);
  ok &= b.ins.set(Field::Mul0Src1, src::kP1Mul0);
  ok &= b.ins.set(Field::Mul1Src0, code_b);
  ok &= b.ins.set(Field::Mul1Src1, src::kP1Mul1);
  use_slot(t + 1);
  d.used |= static_cast<uint8_t>(1u << unit);
  if (unit == kPass) {
    d.pass_op = log2 ? pass_op::kPostlog2 : pass_op::kPass;
    ok &= d.ins.set(Field::PassOp, d.pass_op);
    ok &= d.ins.set(Field::PassSrc, src::kP2Mul0);
  } else if (unit == kAcc0 || unit == kAcc1) {
    const bool a1 = unit == kAcc1;
    d.acc_op = acc_op::kAdd;
    ok &= d.ins.set(Field::AccOp, acc_op::kAdd);
    ok &= d.ins.set(a1 ? Field::Acc1Src0 : Field::Acc0Src0, src::kP2Mul0);
    ok &= d.ins.set(a1 ? Field::Acc1Src1 : Field::Acc0Src1, src::kIdent);
    ok &= d.ins.set(a1 ? Field::Acc1Src1Neg : Field::Acc0Src1Neg, 1);
  } else {
    const bool m1 = unit == kMul1;
    d.mul_op = mul_op::kMul;
    ok &= d.ins.set(Field::MulOp, mul_op::kMul);
    ok &= d.ins.set(m1 ? Field::Mul1Src0 : Field::Mul0Src0, src::kP2Mul0);
    ok &= d.ins.set(m1 ? Field::Mul1Src1 : Field::Mul0Src1, src::kIdent);
  }
  ok_ &= ok;
  consume(n, t + 1);
  commit_stores(id, t + 3, unit, reg);
  return true;
}

bool GpCompiler::try_place(uint16_t id, uint32_t t, bool* register_shortage) {
  const Op op = nodes_[id].op;
  if (transcendental(op)) return place_transcendental(id, t, register_shortage);
  switch (op) {
    case Op::Mov:
      for (const uint8_t u : kMoveUnits)
        if (place_simple(id, t, u, register_shortage)) return true;
      return false;
    case Op::Mul: return place_simple(id, t, kMul0, register_shortage) || place_simple(id, t, kMul1, register_shortage);
    case Op::Select: return place_simple(id, t, kMul0, register_shortage);
    case Op::PreExp2:
    case Op::Clamp: return place_simple(id, t, kPass, register_shortage);
    default: return place_simple(id, t, kAcc0, register_shortage) || place_simple(id, t, kAcc1, register_shortage);
  }
}

ShaderError GpCompiler::schedule() {
  const uint32_t count = static_cast<uint32_t>(nodes_.count());
  // What is live: the stored results and everything they read (sources always come before their readers).
  for (uint32_t i = count; i-- > 0;) {
    const Node& n = nodes_[i];
    if (!n.live) continue;
    for (uint32_t k = 0; k < n.count; ++k)
      if (n.src[k].kind == Value::kNode) nodes_[n.src[k].index].live = true;
  }
  uint32_t remaining = 0;
  for (uint32_t i = 0; i < count; ++i) {
    Node& n = nodes_[i];
    if (!n.live) continue;
    ++remaining;
    for (uint32_t k = 0; k < n.count; ++k)
      if (n.src[k].kind == Value::kNode) ++nodes_[n.src[k].index].pending;
  }
  // Priority: the longest chain of latencies to a store (a transcendental takes four instructions, anything else one).
  for (uint32_t i = count; i-- > 0;) {
    Node& n = nodes_[i];
    if (!n.live) continue;
    const uint16_t own = transcendental(n.op) ? 4 : 1;
    if (n.height < own) n.height = own;
    for (uint32_t k = 0; k < n.count; ++k) {
      if (n.src[k].kind != Value::kNode) continue;
      Node& s = nodes_[n.src[k].index];
      const uint16_t h = static_cast<uint16_t>(n.height + (transcendental(s.op) ? 4 : 1));
      s.height = h > s.height ? h : s.height;
    }
  }
  if (!slots_.resize(kSlots) || !ready_.reserve(count)) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  for (uint32_t r = 0; r < kScalarRegisters; ++r) holder_[r] = kNoNode, busy_until_[r] = -1;

  uint32_t last_progress = 0;
  for (uint32_t t = 0; remaining > 0; ++t) {
    if (t + 3 >= kSlots) [[unlikely]] return refuse(ShaderError::TooLarge, "more than 512 GP instructions", 0);
    ready_.clear();
    for (uint32_t i = 0; i < count; ++i) {
      const Node& n = nodes_[i];
      if (!n.live || n.time >= 0) continue;
      bool ok = true;
      for (uint32_t k = 0; k < n.count && ok; ++k) {
        if (n.src[k].kind != Value::kNode) continue;
        const int32_t produced = nodes_[n.src[k].index].time;
        ok = produced >= 0 && produced < static_cast<int32_t>(t);
      }
      if (ok && !ready_.push_back(static_cast<uint16_t>(i))) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", 0);
    }
    // Longest chain first, then program order (a stable insertion sort; the ready lists are short).
    ArrayView<uint16_t> r = ready_.view();
    for (uint32_t i = 1; i < r.size(); ++i) {
      const uint16_t v = r[i];
      uint32_t j = i;
      while (j > 0 && nodes_[r[j - 1]].height < nodes_[v].height) {
        r[j] = r[j - 1];
        --j;
      }
      r[j] = v;
    }
    bool register_shortage = false;
    for (const uint16_t id : r) {
      if (try_place(id, t, &register_shortage)) {
        --remaining;
        last_progress = t;
      }
    }
    if (t - last_progress > kStallLimit) [[unlikely]] {
      if (register_shortage) return refuse(ShaderError::TooLarge, "more than 64 scalar values live at once (the GP has 16 vec4 registers)", 0);
      return refuse(ShaderError::Unsupported, "internal: the GP schedule made no progress", 0);
    }
  }
  return ShaderError::None;
}

ShaderError GpCompiler::run() {
  out_.metadata = gpu::ShaderMetadata{};
  out_.message = "";
  out_.line = 0;
  if (shader_.fragment) [[unlikely]] return refuse(ShaderError::BadArgument, "not a vertex program", 0);
  if (shader_.temps > gcn::TgsiShader::kMaxTemps || shader_.inputs > gcn::TgsiShader::kMaxInputs || shader_.outputs > gcn::TgsiShader::kMaxOutputs ||
      shader_.consts > gcn::TgsiShader::kMaxConsts) [[unlikely]]
    return refuse(ShaderError::BadArgument, "a declaration count beyond the parsed form's limits", 0);
  viewport_row_ = shader_.consts;
  literal_base_ = shader_.consts + 2;
  // Literal 0 and 1 first: the row the clamp reads its bounds from (x low, y high).
  if (!literals_.push_back(kZeroBits) || !literals_.push_back(kOneBits) || !temps_.resize((shader_.temps + shader_.outputs) * 4u)) [[unlikely]]
    return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  for (const gcn::TgsiInst& in : shader_.instructions) {
    const ShaderError e = instruction(in);
    if (e != ShaderError::None) [[unlikely]] return e;
    if (in.op == TgsiOp::End) break;
    if (oom_ || too_many_) [[unlikely]] break;
  }
  if (!oom_ && !too_many_ && if_depth_ != 0) [[unlikely]] return refuse(ShaderError::Parse, "IF without ENDIF", 0);
  if (!oom_ && !too_many_) {
    const ShaderError e = outputs();
    if (e != ShaderError::None) [[unlikely]] return e;
  }
  if (oom_) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  if (too_many_) [[unlikely]] return refuse(ShaderError::TooLarge, "too many scalar operations", 0);
  const uint32_t literal_rows = static_cast<uint32_t>((literals_.count() + 3) / 4);
  if (shader_.consts + 2 + literal_rows > kMaxGpUniformVec4) [[unlikely]]
    return refuse(ShaderError::TooLarge, "more than 304 uniform vec4 with the viewport and the literals", 0);
  const ShaderError scheduled = schedule();
  if (scheduled != ShaderError::None) [[unlikely]] return scheduled;
  return finish();
}

ShaderError GpCompiler::finish() {
  if (!ok_) [[unlikely]] return refuse(ShaderError::Unsupported, "internal: an instruction field did not fit", 0);
  // No register store in the last two instructions (11.3).
  uint32_t instructions = last_slot_ + 1;
  if (last_register_store_ >= 0 && static_cast<uint32_t>(last_register_store_) + 3 > instructions) instructions = static_cast<uint32_t>(last_register_store_) + 3;
  if (instructions > kGpMaxInstructions) [[unlikely]] return refuse(ShaderError::TooLarge, "more than 512 GP instructions", 0);
  if (options_.max_code_bytes != 0 && uint64_t{instructions} * 16 > options_.max_code_bytes) [[unlikely]]
    return refuse(ShaderError::TooLarge, "the program is longer than max_code_bytes", 0);
  List<uint32_t> words(allocator_);
  if (!words.resize(uint64_t{instructions} * kGpInstructionWords)) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  uint32_t prefetch = 0;
  for (uint32_t i = 0; i < instructions; ++i) {
    uint32_t w[kGpInstructionWords];
    slots_[i].ins.encode(w);
    for (uint32_t k = 0; k < kGpInstructionWords; ++k) words[uint64_t{i} * kGpInstructionWords + k] = w[k];
    if (slots_[i].l0_kind == 2) prefetch = i;
  }
  // Every program the compiler writes passes the GP program rules; anything else is a compiler bug, not something to hand the hardware.
  GpProgramIssue issue;
  if (!check_gp_program(words.view(), &issue)) [[unlikely]] return refuse(ShaderError::Unsupported, gp_program_error_name(issue.error), 0);
  out_.code.clear();
  out_.uniforms.clear();
  if (!gpu::shader_append_words(out_.code, ArrayView<const uint32_t>(words.view()))) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  const uint32_t literal_rows = static_cast<uint32_t>((literals_.count() + 3) / 4);
  for (uint32_t i = 0; i < literal_rows * 4; ++i) {
    gpu::ShaderUniform u;
    u.kind = gpu::ShaderUniform::Kind::Literal;
    u.index = static_cast<uint16_t>(i / 4);
    u.component = static_cast<uint8_t>(i % 4);
    u.bits = i < literals_.count() ? literals_[i] : 0;
    if (!out_.uniforms.push_back(u)) [[unlikely]] return refuse(ShaderError::OutOfMemory, "out of memory", 0);
  }

  gpu::ShaderMetadata& m = out_.metadata;
  m.stage = gpu::ShaderBackendStage::Vertex;
  m.code_bytes = instructions * 16;
  m.code_alignment = 16;   // SHADER_ADDRESS (9.5)
  m.input_count = shader_.inputs;
  for (uint32_t i = 0; i < shader_.inputs; ++i) {
    gpu::ShaderLink& l = m.inputs[i];
    l.semantic = shader_.input_semantic[i];
    l.semantic_index = shader_.input_semantic_index[i];
    l.location = (attributes_used_ >> i & 1u) ? static_cast<uint16_t>(i) : gpu::ShaderLink::kNoLocation;
  }
  m.output_count = shader_.outputs;
  for (uint32_t o = 0; o < shader_.outputs; ++o) {
    m.outputs[o].semantic = shader_.output_semantic[o];
    m.outputs[o].semantic_index = shader_.output_semantic_index[o];
    m.outputs[o].location = location_[o];
  }
  m.attributes_used = attributes_used_;
  m.constant_rows = constant_rows_;
  m.uniform_count = static_cast<uint32_t>(out_.uniforms.count());
  m.vector_registers = registers_used_;
  uint32_t attributes = 0;
  for (uint32_t a = 0; a < 16; ++a)
    if (attributes_used_ >> a & 1u) attributes = a + 1;
  m.target[gp_target::kInstructionCount] = instructions;
  m.target[gp_target::kPrefetch] = prefetch;
  m.target[gp_target::kAttributeCount] = attributes;
  m.target[gp_target::kVaryingCount] = varyings_;
  m.target[gp_target::kPointSize] = point_size_ ? 1 : 0;
  m.target[gp_target::kApplicationVec4] = shader_.consts;
  m.target[gp_target::kViewportVec4] = viewport_row_;
  m.target[gp_target::kConstantVec4] = literal_rows;
  m.target[gp_target::kUniformVec4] = shader_.consts + 2 + literal_rows;
  m.target[gp_target::kRegistersUsed] = registers_used_;
  return ShaderError::None;
}

}  // namespace

ShaderError compile_gp_tgsi(allocators::IAllocator& allocator, const gcn::TgsiShader& program, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  GpCompiler compiler(allocator, program, options, out);
  return compiler.run();
}

}  // namespace hardware::mali_utgard
