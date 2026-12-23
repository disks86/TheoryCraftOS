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

// The vertex code generator of Gen4 to Gen7.5 (checklist items K2b and K2d; docs/Hardware/Intel/ExecutionUnitIsa.md 11.12.8): a vertex thread
// runs in 4x2 mode, two vertices per thread, with Align16 instructions (6.2). Every TGSI register is one GRF holding the vec4 of vertex 0 in
// DW0 to DW3 and of vertex 1 in DW4 to DW7, so a TGSI instruction is an Align16 instruction of 8 channels whose source swizzles are TGSI's
// and whose destination write mask is the TGSI mask; channels 0 to 3 belong to vertex 0 and 4 to 7 to vertex 1.
//
// Gen4, G45 and Gen5 differ (sections 1.2, 3.2, 6.5, 11.4, 11.5, 11.6.2, 11.10.1, 11.11.2, 11.11.4, 11.12.8):
//   - payloads are built in the message registers and the SEND names the first of them as its base MRF; a header that is a copy of r0
//     comes through the SEND's implied move (source 0 = r0), any other payload has a null source 0;
//   - extended math is the math shared function (SFID 1): the operand goes to m11 by the implied move, the second operand of POW to m12;
//     the function has no FDIV, so DIV is a multiplication by the reciprocal;
//   - at least one register of constants is pushed (an empty push hangs the GPU): the payload of vertex_payload says where;
//   - SEL takes no condition modifier: MAX and MIN are a CMP and a predicated SEL; RNDE and RNDZ (ROUND, TRUNC) need the "round increment"
//     condition modifier R and a predicated ADD of 1.0 (11.4); IF, ELSE and ENDIF run with mask control disabled and thread control
//     "switch", and the linker writes the jump and pop counts of the mask stacks (11.6.2);
//   - Gen4 and G45 have no SIMD8 sample_l: a vertex fetch is a SIMD16 sample_lod message (always with a header) of which channels 0 to 7
//     are used, every parameter and result two registers apart (11.11.2, the Gen4 sampler table); Gen5 sends SIMD8 sample_l as Gen6 does;
//   - the VUE (11.12.8): slot 0 the Gen4/5 header (the point width as unsigned fixed point in W bits 18:8; on Gen4, whose clipper mishandles
//     a negative 1/W, bit 6 set and the NDC position zeroed when W is negative), slot 1 the NDC position (x/w, y/w, z/w, 1/w), slot 2 the
//     clip-space position, then the other outputs; the data of a block write need not be an even count (rule 2 is Gen6 and later);
//   - scratch writes ask for the write commit, which the kernel waits for before going on (11.11.10, section 16).
//   - comparisons whose result is kept in a register are resolved to all ones or zero from bit 0 of the CMP result (AND 1, then negate).
//     The document gives CMP's result as all ones or zero on every generation; the reference compiler (Mesa `elk`) treats only bit 0 as
//     defined on Gen4 and Gen5, and the resolve is right under either reading (open gap in the status file).
//
//   - Payload (11.12.8): r0 (which also carries the URB handles), the pushed constants from r1 (two vec4 rows per register; a constant is
//     read with vertical stride 0 so that both vertices see it), then one register per vertex element.
//   - Operations Align16 does not suit run in Align1 on whole registers after the sources are moved into temporaries with their swizzles
//     applied: MATH (Gen6 allows only Align1 GRF operands of stride 1 without modifiers, 11.5 rule 3; at most 8 wide on Gen6 and Gen7) and
//     the dword multiply, which these parts carry out in 32 x 16 halves (section 16) through the workaround pass, which takes Align1 only.
//     An Align1 instruction of 8 channels over a register works on each of its eight doublewords, which is what a component-wise
//     operation needs once the swizzles are applied.
//   - Texture fetches: a SIMD8 sampler message (sample_l at LOD 0, or the TXL LOD) whose parameter registers hold, in channels 0 to 3,
//     vertex 0's coordinate and in channels 4 to 7 vertex 1's (an Align16 move with a replicated swizzle); the four response registers
//     then carry R, G, B, A of vertex 0 in DW0 to DW3 and of vertex 1 in DW4 to DW7, which Align16 moves with write masks x, y, z, w put
//     back together. (The SIMD4x2 sampler payload is not in the document; the SIMD8 form is, 11.11.2.)
//   - The VUE (11.12.8, 11.11.4): header = a copy of r0 (Gen7: DW5 bits 15:8 set), then one register per slot in interleaved order (slot 0
//     the Gen6 VUE header with the point size in W, slot 1 the position, then the other outputs), block URB writes of an even number of
//     data registers at global offsets of one 256-bit row per two slots, the last with "complete" and EOT; Gen6 builds it in the message
//     registers, Gen7 in r113 to r127 (11.10.1 rule 4).
//   - Values that find no register live in scratch space, one register per value: the scratch block messages on Gen7 (11.11.6) and an
//     OWord block read or write of the stateless surface 255 on Gen6 (11.11.10).
//   - Control flow: TGSI IF on .x of the condition: a CMP into f0.0 of all four components of each vertex (the replicated swizzle), then a
//     predicated IF of 8 channels; the linker writes Gen6 jump counts or Gen7 JIP/UIP.
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuDataPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuKernelImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLegacyMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuPayload.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSampler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackendInternal.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuUrb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuValidate.hpp"

namespace hardware::intel_eu::shader_detail {

namespace {

using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gcn::TgsiShader;
using gcn::TgsiSrc;
using gpu::ShaderError;
namespace st = shader_target;
namespace e = enums;

constexpr uint16_t kNoReg = 0xFFFF, kNoSlot = 0xFFFF;
constexpr uint16_t kRegs = 128;            // r0 to r127 on Gen6 to Gen7.5
constexpr uint16_t kTempCount = 20;        // per-instruction temporaries and the epilogue's message (r108 to r127)
constexpr uint16_t kTempFirst = kRegs - kTempCount;
constexpr uint16_t kWaCount = 4;           // registers for the workaround pass (the dword multiply)
constexpr uint16_t kWaFirst = kTempFirst - kWaCount;
constexpr uint32_t kOutBase = TgsiShader::kMaxTemps;
constexpr uint32_t kValueCount = kOutBase + TgsiShader::kMaxOutputs;
constexpr uint32_t kFloatOne = 0x3f800000u;
constexpr uint8_t kIdentity = 0xE4;        // swizzle .xyzw
constexpr uint8_t kAll = 0xF;
constexpr Region kRow{8, 8, 1};
constexpr Region kVec4{4, 4, 1};           // Align16: the next vector 4 elements on (vertex 1)
constexpr Region kVec4Replicated{0, 4, 1}; // Align16: one vector for both vertices (constants)
// Gen6 message registers (3.2): payloads from m1 (the sampler's five, the URB write's header and up to ten data registers), scratch
// messages in m13 to m15, so that filling a spilled value while a payload is being built does not overwrite it.
// Gen4 and Gen5 also keep m11 and m12 for the math shared function and build at most eight URB data registers per message (m2 to m9 after
// the header in m1), so that global offsets stay whole 256-bit rows.
constexpr uint16_t kMrfPayload = 1, kMrfScratch = 13, kMrfMath = 11;
constexpr uint32_t kMrfUrbData = 10, kMrfUrbDataGen4 = 8;
constexpr uint8_t kConditionRoundIncrement = 7;   // R (6.5), Gen4 and Gen5 only
constexpr uint32_t kPointWidthScale = 0x45000000u;   // 2048.0f: the point width in 1/2048 pixels (11.12.8)
constexpr uint32_t kPointWidthMask = 0x7FFu << 8;
constexpr uint32_t kNegativeWFlag = 1u << 6;
constexpr uint32_t kGrfUrbData = 14;       // the most data registers of one block write (11.11.4 rule 1)

enum class Kind : uint8_t { Float, Int, Uint, Bits };
Type kind_type(Kind k) { return k == Kind::Float ? Type::F : (k == Kind::Int ? Type::D : Type::UD); }

// Swizzle helpers: component k of the result reads component `sw[k]` (2 bits each, x in bits 1:0).
uint8_t swizzle_of(const TgsiSrc& s) {
  return static_cast<uint8_t>((s.swizzle[0] & 3u) | ((s.swizzle[1] & 3u) << 2) | ((s.swizzle[2] & 3u) << 4) | ((s.swizzle[3] & 3u) << 6));
}
uint8_t swizzle_component(uint8_t sw, uint32_t k) { return static_cast<uint8_t>((sw >> (2 * (k & 3u))) & 3u); }
uint8_t replicate(uint32_t c) { return static_cast<uint8_t>((c & 3u) * 0x55u); }
// Component k reads `inner` at component `outer[k]`: the swizzle `outer` applied to a source already read through `inner`.
uint8_t compose(uint8_t inner, uint8_t outer) {
  uint8_t r = 0;
  for (uint32_t k = 0; k < 4; ++k) r = static_cast<uint8_t>(r | (swizzle_component(inner, swizzle_component(outer, k)) << (2 * k)));
  return r;
}

struct Value {
  uint32_t first = ~0u, last = 0;
  uint16_t reg = kNoReg;
  uint16_t slot = kNoSlot;
};

class Vec4Compiler {
 public:
  Vec4Compiler(allocators::IAllocator& allocator, const DeviceTraits& device, const ShaderBackendConfig& config, const TgsiShader& program,
               const gpu::ShaderOptions& options, gpu::ShaderBinary& out)
      : allocator_(allocator), device_(device), g_(device.generation), config_(config), p_(program), options_(options), out_(out),
        values_(allocator), code_(allocator) {}

  ShaderError run();

 private:
  [[nodiscard]] bool fail(ShaderError e, const char* message, uint32_t line = 0) {
    if (error_ == ShaderError::None) {
      error_ = e;
      out_.message = message;
      out_.line = line ? line : line_;
    }
    return false;
  }
  [[nodiscard]] bool emit(const Instruction& inst) {
    if (!code_.push_back(inst)) [[unlikely]]
      return fail(ShaderError::OutOfMemory, "out of memory");
    return true;
  }
  [[nodiscard]] bool emit(const Optional<Instruction>& inst, const char* what) {
    if (!inst.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, what);
    return emit(inst.value());
  }
  [[nodiscard]] bool emit(const Optional<InstructionSequence>& seq, const char* what) {
    if (!seq.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, what);
    for (const Instruction& i : seq.value().view())
      if (!emit(i)) [[unlikely]]
        return false;
    return true;
  }

  // --- operands and instructions ---
  static Operand vsrc(uint16_t reg, uint8_t subnr, Type t, uint8_t swizzle = kIdentity, Region region = kVec4) {
    Operand o = grf(reg, subnr, t, region);
    o.swizzle = swizzle;
    return o;
  }
  static Operand vdst(uint16_t reg, Type t, uint8_t mask = kAll) {
    Operand o = grf_dst(reg, 0, t);
    o.writemask = mask;
    return o;
  }
  static Operand retyped(Operand o, Type t) {
    o.type = t;
    return o;
  }
  // An Align16 instruction of the thread's 8 channels.
  static Instruction a16(Mnemonic op, const Operand& d, const Operand& a, const Operand& b = Operand{}) {
    Instruction i;
    i.op = op;
    i.exec_size = 8;
    i.align16 = true;
    i.dst = d;
    i.src[0] = a;
    i.src[1] = b;
    return i;
  }
  // An Align1 instruction over the eight doublewords of a register.
  static Instruction a1(Mnemonic op, const Operand& d, const Operand& a, const Operand& b = Operand{}) {
    Instruction i;
    i.op = op;
    i.exec_size = 8;
    i.dst = d;
    i.src[0] = a;
    i.src[1] = b;
    return i;
  }
  static Instruction with_cond(Instruction i, uint8_t cond) {
    i.cond_modifier = cond;
    return i;
  }
  static Instruction predicated(Instruction i) {
    i.pred_control = static_cast<uint8_t>(e::kPredicateNormal);
    i.flag_nr = 0;
    i.flag_subnr = 0;
    return i;
  }
  Operand msg_dst(uint16_t r, Type t, uint8_t mask = kAll) const {
    Operand o = vdst(r, t, mask);
    if (mrf_) o.file = RegFile::Mrf;
    return o;
  }
  // Source 0 of a SEND whose payload starts at register `r` (11.10.1): the GRF (Gen7 and later), the MRF itself (Gen6), or on Gen4 and
  // Gen5 a null source (no implied move; base_mrf() names the MRF).
  Operand msg_src(uint16_t r) const {
    if (gen4_) return null_operand(Type::UD);
    Operand o = grf(r, 0, Type::UD);
    if (mrf_) o.file = RegFile::Mrf;
    return o;
  }
  uint8_t base_mrf(uint16_t r) const { return gen4_ ? static_cast<uint8_t>(r) : uint8_t(0); }
  // IF, ELSE and ENDIF on Gen4 and Gen5 run with mask control disabled (11.6.2; the linker adds thread control "switch").
  Instruction flow(Instruction i) const {
    i.no_mask = gen4_;
    return i;
  }

  void reset_temps() {
    temp_next_ = kTempFirst;
    temp_end_ = kRegs;
  }
  [[nodiscard]] bool temp(uint16_t& reg, uint32_t count = 1) {
    if (count > uint32_t(temp_end_ - temp_next_)) [[unlikely]]
      return fail(ShaderError::TooLarge, "the instruction needs more temporary registers than the temporary area holds");
    reg = temp_next_;
    temp_next_ = static_cast<uint16_t>(temp_next_ + count);
    return true;
  }

  // --- steps ---
  [[nodiscard]] bool scan();
  [[nodiscard]] bool scan_source(const TgsiSrc& s, uint32_t at);
  void mention(uint32_t id, uint32_t at) {
    Value& v = values_[id];
    v.first = at < v.first ? at : v.first;
    v.last = at > v.last ? at : v.last;
  }
  [[nodiscard]] bool layout();
  [[nodiscard]] bool allocate();
  [[nodiscard]] bool emit_scratch(bool write, uint16_t slot, uint16_t reg);
  [[nodiscard]] bool value_register(uint32_t id, uint16_t& reg);
  [[nodiscard]] bool begin_dst(uint32_t id, uint16_t& reg);
  [[nodiscard]] bool end_dst(uint32_t id, uint16_t reg);
  [[nodiscard]] bool fetch(const TgsiSrc& s, Kind kind, Operand& out, bool flip_negate = false, uint8_t outer = kIdentity);
  [[nodiscard]] bool fetch_reg(const TgsiSrc& s, Kind kind, Operand& out, bool flip_negate = false, uint8_t outer = kIdentity);
  [[nodiscard]] bool to_register(Operand& o);
  [[nodiscard]] bool plain_copy(const Operand& o, uint16_t& reg);
  [[nodiscard]] bool emit_instruction(const TgsiInst& in);
  [[nodiscard]] bool emit_result(const TgsiInst& in, Instruction last, bool fusable);
  [[nodiscard]] bool emit_texture(const TgsiInst& in);
  [[nodiscard]] bool emit_math(const TgsiInst& in);
  [[nodiscard]] bool emit_umul_high(uint16_t d, uint16_t a, uint16_t b);
  [[nodiscard]] bool emit_gen4_math(uint8_t function, uint16_t dst, uint16_t a, uint16_t b, bool two);
  [[nodiscard]] bool emit_rounding(const TgsiInst& in, Mnemonic op);
  [[nodiscard]] bool emit_vue_header_gen4(uint32_t point_size, uint32_t position, uint16_t header, uint16_t ndc);
  [[nodiscard]] bool emit_epilogue();
  [[nodiscard]] bool finish();

  uint32_t dst_id(const gcn::TgsiDst& d) const { return (d.file == TgsiFile::Temp ? 0u : kOutBase) + uint32_t(d.index); }

  allocators::IAllocator& allocator_;
  const DeviceTraits& device_;
  const Generation g_;
  const ShaderBackendConfig& config_;
  const TgsiShader& p_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  ShaderError error_ = ShaderError::None;
  uint32_t line_ = 0;

  List<Value> values_;
  List<Instruction> code_;
  bool mrf_ = false;    // Gen4 to Gen6: payloads in the message registers
  bool gen4_ = false;   // Gen4, G45, Gen5
  uint16_t temp_next_ = kTempFirst, temp_end_ = kRegs;
  uint16_t highest_reg_ = 0;
  uint16_t spill_slots_ = 0;

  uint32_t constant_rows_ = 0;
  uint32_t samplers_used_ = 0;
  uint32_t attributes_used_ = 0;
  uint8_t input_read_[TgsiShader::kMaxInputs] = {};
  uint8_t output_written_[TgsiShader::kMaxOutputs] = {};
  uint32_t element_of_[TgsiShader::kMaxInputs] = {};
  uint32_t elements_ = 0;
  uint32_t sgv_element_ = st::kNone, vertex_id_component_ = st::kNone, instance_id_component_ = st::kNone;
  VertexPayload vs_;
  uint32_t constant_registers_ = 0;
  uint32_t vue_slots_ = 0;
};

// --- scan ------------------------------------------------------------------------------------------------------------------------------

bool Vec4Compiler::scan_source(const TgsiSrc& s, uint32_t at) {
  switch (s.file) {
    case TgsiFile::Temp:
      if (s.index >= TgsiShader::kMaxTemps) [[unlikely]]
        return fail(ShaderError::Parse, "TEMP index out of range");
      mention(uint32_t(s.index), at);
      return true;
    case TgsiFile::In:
      if (s.index >= p_.inputs || s.index >= TgsiShader::kMaxInputs) [[unlikely]]
        return fail(ShaderError::Parse, "IN index not declared");
      for (uint32_t k = 0; k < 4; ++k) input_read_[s.index] = static_cast<uint8_t>(input_read_[s.index] | (1u << (s.swizzle[k] & 3u)));
      return true;
    case TgsiFile::Const: {
      if (s.index >= TgsiShader::kMaxConsts) [[unlikely]]
        return fail(ShaderError::Parse, "CONST index out of range");
      const uint32_t rows = uint32_t(s.index) + 1u;
      constant_rows_ = rows > constant_rows_ ? rows : constant_rows_;
      return true;
    }
    case TgsiFile::Imm:
      if (s.index >= p_.immediates.count()) [[unlikely]]
        return fail(ShaderError::Parse, "IMM index not declared");
      return true;
    default:
      return fail(ShaderError::Parse, "bad source register file");
  }
}

bool Vec4Compiler::scan() {
  if (!values_.resize(kValueCount)) [[unlikely]]
    return fail(ShaderError::OutOfMemory, "out of memory");
  const uint32_t n = static_cast<uint32_t>(p_.instructions.count());
  uint32_t depth = 0;
  uint8_t has_else[64] = {};
  for (uint32_t i = 0; i < n; ++i) {
    const TgsiInst& in = p_.instructions[i];
    line_ = in.line;
    const uint32_t at = i + 1;
    for (uint32_t s = 0; s < in.src_count && s < 3; ++s)
      if (!scan_source(in.src[s], at)) [[unlikely]]
        return false;
    switch (in.op) {
      case TgsiOp::If: case TgsiOp::Uif:
        if (depth >= sizeof(has_else)) [[unlikely]]
          return fail(ShaderError::TooLarge, "IF nested too deeply");
        has_else[depth++] = 0;
        break;
      case TgsiOp::Else:
        if (depth == 0 || has_else[depth - 1]) [[unlikely]]
          return fail(ShaderError::Parse, "ELSE without IF");
        has_else[depth - 1] = 1;
        break;
      case TgsiOp::EndIf:
        if (depth == 0) [[unlikely]]
          return fail(ShaderError::Parse, "ENDIF without IF");
        --depth;
        break;
      case TgsiOp::Kill: case TgsiOp::KillIf:
        return fail(ShaderError::Unsupported, "KILL in a vertex shader");
      case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl:
        if (in.op == TgsiOp::Txb) [[unlikely]]
          return fail(ShaderError::Unsupported, "TXB in a vertex shader (no derivatives, 11.11.2 rule 3)");
        if (in.op == TgsiOp::Txl && p_.sampler_target[in.sampler] == TgsiShader::kTargetCubeArray) [[unlikely]]
          return fail(ShaderError::Unsupported, "TXB/TXL on a cube array needs a fifth coordinate");
        samplers_used_ |= 1u << in.sampler;
        break;
      default:
        break;
    }
    if (in.op == TgsiOp::If || in.op == TgsiOp::Uif || in.op == TgsiOp::Else || in.op == TgsiOp::EndIf || in.op == TgsiOp::End) continue;
    if (in.dst.file == TgsiFile::Temp) {
      if (in.dst.index >= TgsiShader::kMaxTemps) [[unlikely]]
        return fail(ShaderError::Parse, "TEMP index out of range");
    } else if (in.dst.file == TgsiFile::Out) {
      if (in.dst.index >= p_.outputs || in.dst.index >= TgsiShader::kMaxOutputs) [[unlikely]]
        return fail(ShaderError::Parse, "OUT index not declared");
      output_written_[in.dst.index] = static_cast<uint8_t>(output_written_[in.dst.index] | in.dst.mask);
    } else [[unlikely]] {
      return fail(ShaderError::Parse, "bad destination register file");
    }
    if (in.dst.saturate && is_integer_op(in.op)) [[unlikely]]
      return fail(ShaderError::Unsupported, "saturate on an integer operation");
    mention(dst_id(in.dst), at);
  }
  line_ = 0;
  if (depth != 0) [[unlikely]]
    return fail(ShaderError::Parse, "IF without ENDIF");
  for (uint32_t o = 0; o < p_.outputs && o < TgsiShader::kMaxOutputs; ++o)
    if (output_written_[o]) mention(kOutBase + o, n + 1);
  for (uint32_t i = 0; i < p_.inputs && i < TgsiShader::kMaxInputs; ++i) {
    const TgsiSemantic sem = p_.input_semantic[i];
    element_of_[i] = st::kNone;
    if (sem == TgsiSemantic::Face) [[unlikely]]
      return fail(ShaderError::Unsupported, "FACE is a fragment input");
    if (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) {
      if (input_read_[i]) {
        if (sem == TgsiSemantic::VertexId) vertex_id_component_ = 0;
        else instance_id_component_ = 1;
      }
      continue;
    }
    element_of_[i] = elements_++;
    if (input_read_[i]) attributes_used_ |= 1u << i;
  }
  if (vertex_id_component_ != st::kNone || instance_id_component_ != st::kNone) sgv_element_ = elements_++;
  return true;
}

// --- payload and registers -------------------------------------------------------------------------------------------------------------

bool Vec4Compiler::layout() {
  constant_registers_ = (constant_rows_ + 1u) / 2u;
  const Optional<VertexPayload> vs = vertex_payload(g_, constant_registers_, elements_);
  if (!vs.has_value()) [[unlikely]]
    return fail(ShaderError::TooLarge, "the vertex payload does not fit");
  vs_ = vs.value();
  // Gen4 and Gen5 push one register of zeros when the program reads no constants (11.12.8 rule 2): the stage state's read length.
  constant_registers_ = vs_.constants.count;
  if (vs_.total > kWaFirst) [[unlikely]]
    return fail(ShaderError::TooLarge, "the payload leaves no registers for the program");
  // The header, [the NDC position (Gen4, Gen5)], the position, then the other outputs.
  vue_slots_ = vue_position_slot(g_) + 1u;
  for (uint32_t o = 0; o < p_.outputs; ++o) {
    const TgsiSemantic sem = p_.output_semantic[o];
    if (sem != TgsiSemantic::Position && sem != TgsiSemantic::PointSize) ++vue_slots_;
  }
  highest_reg_ = static_cast<uint16_t>(vs_.total > 0 ? vs_.total - 1 : 0);
  return true;
}

// Linear scan over the TGSI registers sorted by first mention (TGSI has no loops, so an interval from the first to the last mention is
// safe); a register that finds none goes to scratch space, the value whose interval ends last first.
bool Vec4Compiler::allocate() {
  List<uint16_t> order(allocator_);
  for (uint32_t id = 0; id < kValueCount; ++id) {
    if (values_[id].first == ~0u) continue;
    if (!order.push_back(static_cast<uint16_t>(id))) [[unlikely]]
      return fail(ShaderError::OutOfMemory, "out of memory");
  }
  ArrayView<uint16_t> ids = order.view();
  for (uint64_t i = 1; i < ids.size(); ++i) {
    const uint16_t x = ids[i];
    uint64_t j = i;
    while (j > 0 && values_[ids[j - 1]].first > values_[x].first) {
      ids[j] = ids[j - 1];
      --j;
    }
    ids[j] = x;
  }
  const uint16_t base = vs_.total;
  const uint32_t units = kWaFirst - base;
  int64_t busy_until[kRegs];
  uint16_t owner[kRegs];
  for (uint32_t u = 0; u < kRegs; ++u) {
    busy_until[u] = -1;
    owner[u] = kNoReg;
  }
  for (const uint16_t id : ids) {
    Value& v = values_[id];
    uint32_t u = 0;
    while (u < units && busy_until[u] >= int64_t(v.first)) ++u;
    if (u >= units) {
      uint32_t victim = units;
      uint32_t latest = v.last;
      for (uint32_t k = 0; k < units; ++k) {
        if (owner[k] != kNoReg && values_[owner[k]].last > latest) {
          latest = values_[owner[k]].last;
          victim = k;
        }
      }
      if (spill_slots_ == kNoSlot - 1) [[unlikely]]
        return fail(ShaderError::TooLarge, "too many spilled values");
      if (victim == units) {
        v.slot = spill_slots_++;
        continue;
      }
      Value& old = values_[owner[victim]];
      old.reg = kNoReg;
      old.slot = spill_slots_++;
      u = victim;
    }
    busy_until[u] = v.last;
    owner[u] = id;
    v.reg = static_cast<uint16_t>(base + u);
    highest_reg_ = v.reg > highest_reg_ ? v.reg : highest_reg_;
  }
  return true;
}

// One value (a whole register) to or from its scratch slot (32 bytes a slot from the thread's scratch pointer). Gen7: the scratch block
// messages of the data cache (11.11.6: header r0, offset in 32-byte units, one register). Gen6 (11.11.10): an OWord block of two OWords to
// the stateless surface 255 through the render cache, header m13 = a copy of r0 with DW2 = the offset in OWords, the data in m14. The block
// forms ignore the execution mask: they are sent NoMask and always move the whole register (a partial write is filled first).
bool Vec4Compiler::emit_scratch(bool write, uint16_t slot, uint16_t reg) {
  const uint32_t bytes = uint32_t(slot) * 32u;
  if (mrf_) {
    // Gen4 and Gen5 ask for the write commit (11.11.10): the kernel reads the commit register at once, which waits until the data are in
    // scratch space, so that a later fill cannot overtake the spill.
    const bool commit = write && gen4_;
    const Optional<uint32_t> offset = legacy_scratch_offset(g_, bytes);
    const Optional<LegacyDataPortMessage> m = legacy_scratch_message(g_, write, 1, commit);
    if (!offset.has_value() || !m.has_value()) [[unlikely]]
      return fail(ShaderError::TooLarge, "the scratch offset does not fit the Gen6 scratch message");
    if (!emit(legacy_block_header_code(device_, msg_dst(kMrfScratch, Type::UD), immediate(Type::UD, offset.value())),
              "the scratch header does not encode")) [[unlikely]]
      return false;
    if (write) {
      Instruction mov = a1(Mnemonic::Mov, msg_dst(kMrfScratch + 1, Type::UD), grf(reg, 0, Type::UD, kRow));
      mov.no_mask = true;
      if (!emit(mov)) [[unlikely]]
        return false;
    }
    LegacyDataPortSend s;
    s.message = m.value();
    s.payload = msg_src(kMrfScratch);
    s.base_mrf = base_mrf(kMrfScratch);
    const uint16_t mark = temp_next_;
    uint16_t commit_reg = 0;
    if (commit && !temp(commit_reg)) [[unlikely]]
      return false;
    if (!write) s.response = grf_dst(reg, 0, Type::UW);
    else if (commit) s.response = grf_dst(commit_reg, 0, Type::UW);
    s.exec_size = 8;
    s.no_mask = true;
    if (!emit(build_legacy_data_port_send(device_, s), "the scratch message does not encode")) [[unlikely]]
      return false;
    if (commit) {
      Instruction wait = a1(Mnemonic::Mov, null_operand(Type::UD), grf(commit_reg, 0, Type::UD, Region{0, 1, 0}));
      wait.exec_size = 1;
      wait.no_mask = true;
      if (!emit(wait)) [[unlikely]]
        return false;
    }
    temp_next_ = mark;
    return true;
  }
  const uint16_t mark = temp_next_;
  uint16_t h;
  if (!temp(h, write ? 2u : 1u)) [[unlikely]]
    return false;
  if (!emit(data_port_r0_header_code(device_, grf_dst(h, 0, Type::UD)), "the scratch header does not encode")) [[unlikely]]
    return false;
  if (write) {
    Instruction mov = a1(Mnemonic::Mov, grf_dst(static_cast<uint16_t>(h + 1), 0, Type::UD), grf(reg, 0, Type::UD, kRow));
    mov.no_mask = true;
    if (!emit(mov)) [[unlikely]]
      return false;
  }
  DataPortSend s;
  s.message.op = write ? DataPortOp::ScratchWrite : DataPortOp::ScratchRead;
  s.message.header = true;
  s.message.scratch_offset = static_cast<uint16_t>(bytes / 32u);
  s.message.scratch_registers = 1;
  s.payload.src0 = grf(h, 0, Type::UD);
  if (!write) s.response = grf_dst(reg, 0, Type::UD);
  s.exec_size = 8;
  s.no_mask = true;
  const bool ok = emit(build_data_port_send(device_, s), "the scratch message does not encode");
  temp_next_ = mark;
  return ok;
}

bool Vec4Compiler::value_register(uint32_t id, uint16_t& reg) {
  const Value& v = values_[id];
  if (v.reg != kNoReg) {
    reg = v.reg;
    return true;
  }
  if (v.slot == kNoSlot) [[unlikely]]
    return fail(ShaderError::Unsupported, "internal: a value without a register");
  return temp(reg) && emit_scratch(false, v.slot, reg);
}

// The destination register: a spilled value is filled first (the components the instruction does not write keep their values) and stored
// back by end_dst.
bool Vec4Compiler::begin_dst(uint32_t id, uint16_t& reg) { return value_register(id, reg); }

bool Vec4Compiler::end_dst(uint32_t id, uint16_t reg) {
  const Value& v = values_[id];
  if (v.reg != kNoReg) return true;
  return emit_scratch(true, v.slot, reg);
}

// --- operands --------------------------------------------------------------------------------------------------------------------------

// A source as an Align16 operand: the TGSI swizzle (then `outer`, for the cross product), the modifiers for `kind`. Immediates whose read
// components agree become one immediate (replicated, 11.3); others are built in a temporary with one masked MOV per component.
bool Vec4Compiler::fetch(const TgsiSrc& s, Kind kind, Operand& out, bool flip_negate, uint8_t outer) {
  const Type type = kind_type(kind);
  const bool negate = s.negate != flip_negate;
  const uint8_t sw = compose(swizzle_of(s), outer);
  switch (s.file) {
    case TgsiFile::Imm: {
      uint32_t bits[4];
      for (uint32_t k = 0; k < 4; ++k) {
        uint32_t b = immediate_bits(p_.immediates[s.index], swizzle_component(sw, k));
        if (kind == Kind::Float) {
          if (s.absolute) b &= 0x7FFFFFFFu;
          if (negate) b ^= 0x80000000u;
        } else {
          if (s.absolute && (b >> 31)) b = 0u - b;
          if (negate) b = 0u - b;
        }
        bits[k] = b;
      }
      if (bits[0] == bits[1] && bits[0] == bits[2] && bits[0] == bits[3]) {
        out = immediate(type, bits[0]);
        return true;
      }
      uint16_t r;
      if (!temp(r)) [[unlikely]]
        return false;
      for (uint32_t k = 0; k < 4; ++k) {
        uint8_t mask = 0;
        for (uint32_t j = k; j < 4; ++j) mask = static_cast<uint8_t>(mask | (bits[j] == bits[k] ? 1u << j : 0u));
        bool done = false;
        for (uint32_t j = 0; j < k; ++j) done = done || bits[j] == bits[k];
        if (done) continue;
        if (!emit(a16(Mnemonic::Mov, vdst(r, type, mask), immediate(type, bits[k])))) [[unlikely]]
          return false;
      }
      out = vsrc(r, 0, type);
      return true;
    }
    case TgsiFile::Temp: {
      uint16_t r;
      if (!value_register(uint32_t(s.index), r)) [[unlikely]]
        return false;
      out = vsrc(r, 0, type, sw);
      break;
    }
    case TgsiFile::Const:
      out = vsrc(static_cast<uint16_t>(vs_.constants.first + s.index / 2u), static_cast<uint8_t>((s.index % 2u) * 16u), type, sw, kVec4Replicated);
      break;
    case TgsiFile::In: {
      const TgsiSemantic sem = p_.input_semantic[s.index];
      if (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) {
        const uint32_t c = sem == TgsiSemantic::VertexId ? vertex_id_component_ : instance_id_component_;
        out = vsrc(static_cast<uint16_t>(vs_.attributes.first + sgv_element_), 0, type, replicate(c));
      } else {
        out = vsrc(static_cast<uint16_t>(vs_.attributes.first + element_of_[s.index]), 0, type, sw);
      }
      break;
    }
    default:
      return fail(ShaderError::Parse, "bad source register file");
  }
  out.negate = negate;
  out.abs = s.absolute;
  if (kind == Kind::Bits && (out.negate || out.abs)) {
    // The logic instructions take no modifiers: an integer MOV applies them first.
    uint16_t r;
    if (!temp(r) || !emit(a16(Mnemonic::Mov, vdst(r, Type::D), retyped(out, Type::D)))) [[unlikely]]
      return false;
    out = vsrc(r, 0, type);
  }
  return true;
}

bool Vec4Compiler::fetch_reg(const TgsiSrc& s, Kind kind, Operand& out, bool flip_negate, uint8_t outer) {
  return fetch(s, kind, out, flip_negate, outer) && to_register(out);
}

bool Vec4Compiler::to_register(Operand& o) {
  if (o.file != RegFile::Immediate) return true;
  uint16_t r;
  if (!temp(r) || !emit(a16(Mnemonic::Mov, vdst(r, o.type), o))) [[unlikely]]
    return false;
  o = vsrc(r, 0, o.type);
  return true;
}

// The source with its swizzle and modifiers applied, into a temporary register (for Align1 work on whole registers).
bool Vec4Compiler::plain_copy(const Operand& o, uint16_t& reg) {
  if (!temp(reg)) [[unlikely]]
    return false;
  return emit(a16(Mnemonic::Mov, vdst(reg, o.type), o));
}

// --- instructions ----------------------------------------------------------------------------------------------------------------------

// The final instruction of an operation, writing the TGSI destination under its write mask. A single instruction may write the destination
// directly even when it is also a source (it reads every source before writing); `fusable` says it can carry the saturation.
bool Vec4Compiler::emit_result(const TgsiInst& in, Instruction last, bool fusable) {
  const uint32_t id = dst_id(in.dst);
  uint16_t d;
  if (!begin_dst(id, d)) [[unlikely]]
    return false;
  last.dst = vdst(d, last.dst.type, in.dst.mask);
  const bool sat = in.dst.saturate && last.dst.type == Type::F;
  if (sat && fusable && last.pred_control == 0) last.saturate = true;
  if (!emit(last)) [[unlikely]]
    return false;
  if (sat && !last.saturate) {
    Instruction mov = a16(Mnemonic::Mov, vdst(d, Type::F, in.dst.mask), vsrc(d, 0, Type::F));
    mov.saturate = true;
    if (!emit(mov)) [[unlikely]]
      return false;
  }
  return end_dst(id, d);
}

// The high 32 bits of a 32 x 32 unsigned product from 16 x 16 products, on whole registers in Align1 (as the scalar generator does it):
// hi = ah*bh + (ah*bl >> 16) + (al*bh >> 16) + ((al*bl >> 16) + (ah*bl & 0xffff) + (al*bh & 0xffff)) >> 16.
bool Vec4Compiler::emit_umul_high(uint16_t d, uint16_t a, uint16_t b) {
  uint16_t al, ah, bl, bh, ll, lh, hl, hh, t;
  if (!temp(al) || !temp(ah) || !temp(bl) || !temp(bh) || !temp(ll) || !temp(lh) || !temp(hl) || !temp(hh) || !temp(t)) [[unlikely]]
    return false;
  const auto D = [](uint16_t r) { return grf_dst(r, 0, Type::UD); };
  const auto S = [](uint16_t r) { return grf(r, 0, Type::UD, kRow); };
  const auto W = [](uint16_t r) { return grf(r, 0, Type::UW, Region{16, 8, 2}); };
  const Operand mask = immediate(Type::UD, 0xFFFFu), sixteen = immediate(Type::UD, 16);
  const Instruction seq[] = {
      a1(Mnemonic::And, D(al), S(a), mask),     a1(Mnemonic::Shr, D(ah), S(a), sixteen), a1(Mnemonic::And, D(bl), S(b), mask),
      a1(Mnemonic::Shr, D(bh), S(b), sixteen),  a1(Mnemonic::Mul, D(ll), S(al), W(bl)), a1(Mnemonic::Mul, D(lh), S(al), W(bh)),
      a1(Mnemonic::Mul, D(hl), S(ah), W(bl)),   a1(Mnemonic::Mul, D(hh), S(ah), W(bh)), a1(Mnemonic::Shr, D(ll), S(ll), sixteen),
      a1(Mnemonic::And, D(t), S(lh), mask),     a1(Mnemonic::Add, D(ll), S(ll), S(t)),  a1(Mnemonic::And, D(t), S(hl), mask),
      a1(Mnemonic::Add, D(ll), S(ll), S(t)),    a1(Mnemonic::Shr, D(ll), S(ll), sixteen), a1(Mnemonic::Shr, D(lh), S(lh), sixteen),
      a1(Mnemonic::Shr, D(hl), S(hl), sixteen), a1(Mnemonic::Add, D(hh), S(hh), S(lh)), a1(Mnemonic::Add, D(hh), S(hh), S(hl)),
      a1(Mnemonic::Add, D(d), S(hh), S(ll)),
  };
  for (const Instruction& i : seq)
    if (!emit(i)) [[unlikely]]
      return false;
  return true;
}

// The MATH functions (11.5): the operand replicated from .x into a temporary, MATH in Align1 over the register (Gen6 allows nothing else;
// 8 channels is the most MATH takes on Gen6 and Gen7), the result moved under the write mask. RSQ takes |x| (TGSI); DIV is component-wise.
bool Vec4Compiler::emit_math(const TgsiInst& in) {
  uint8_t function = 0;
  bool force_abs = false, two = false, component_wise = false;
  switch (in.op) {
    case TgsiOp::Rcp: function = e::kMathInv; break;
    case TgsiOp::Rsq: function = e::kMathRsq; force_abs = true; break;
    case TgsiOp::Sqrt: function = e::kMathSqrt; break;
    case TgsiOp::Ex2: function = e::kMathExp; break;
    case TgsiOp::Lg2: function = e::kMathLog; break;
    case TgsiOp::Sin: function = e::kMathSin; break;
    case TgsiOp::Cos: function = e::kMathCos; break;
    case TgsiOp::Pow: function = e::kMathPow; two = true; break;
    case TgsiOp::Div: function = e::kMathFdiv; two = true; component_wise = true; break;
    default: return fail(ShaderError::Unsupported, "internal: not a MATH operation");
  }
  const uint8_t outer = component_wise ? kIdentity : replicate(0);
  TgsiSrc s0 = in.src[0];
  if (force_abs) {
    s0.absolute = true;
    s0.negate = false;
  }
  Operand a, b;
  uint16_t ta, tb = 0, r;
  if (!fetch(s0, Kind::Float, a, false, outer) || !plain_copy(a, ta)) [[unlikely]]
    return false;
  if (two && (!fetch(in.src[1], Kind::Float, b, false, outer) || !plain_copy(b, tb))) [[unlikely]]
    return false;
  if (!temp(r)) [[unlikely]]
    return false;
  if (gen4_) {
    // The math shared function has no FDIV: DIV is a * (1 / b).
    if (in.op == TgsiOp::Div) {
      if (!emit_gen4_math(static_cast<uint8_t>(e::kElkMathFunctionInv), r, tb, 0, false)) [[unlikely]]
        return false;
      return emit_result(in, a16(Mnemonic::Mul, vdst(0, Type::F), vsrc(ta, 0, Type::F), vsrc(r, 0, Type::F)), true);
    }
    if (!emit_gen4_math(function, r, ta, tb, two)) [[unlikely]]
      return false;
    return emit_result(in, a16(Mnemonic::Mov, vdst(0, Type::F), vsrc(r, 0, Type::F)), true);
  }
  Instruction m = a1(Mnemonic::Math, grf_dst(r, 0, Type::F), grf(ta, 0, Type::F, kRow),
                     two ? grf(tb, 0, Type::F, kRow) : null_operand(Type::F));
  m.math_function = function;
  if (!emit(m)) [[unlikely]]
    return false;
  return emit_result(in, a16(Mnemonic::Mov, vdst(0, Type::F), vsrc(r, 0, Type::F)), true);
}

// The math shared function on Gen4 and Gen5 (11.5): operand `a` (a whole register) goes to m11 through the SEND's implied move, the
// second operand of a two-operand function is moved into m12 first; the result is one register.
bool Vec4Compiler::emit_gen4_math(uint8_t function, uint16_t dst, uint16_t a, uint16_t b, bool two) {
  if (two) {
    Instruction mov = a1(Mnemonic::Mov, msg_dst(static_cast<uint16_t>(kMrfMath + 1), Type::UD), grf(b, 0, Type::UD, kRow));
    if (!emit(mov)) [[unlikely]]
      return false;
  }
  Gen4MathSend send;
  send.message.function = function;
  send.dst = grf_dst(dst, 0, Type::F);
  send.src = grf(a, 0, Type::F, kRow);
  send.base_mrf = static_cast<uint8_t>(kMrfMath);
  send.exec_size = 8;
  return emit(gen4_math_sends(device_, send), "the math message does not encode");
}

// TRUNC and ROUND on Gen4 and Gen5 (6.5, 11.4): RNDZ or RNDE with the round-increment condition R sets the flag of each channel whose
// result must still be incremented, and a predicated ADD of 1.0 does it.
bool Vec4Compiler::emit_rounding(const TgsiInst& in, Mnemonic op) {
  Operand a;
  uint16_t t;
  if (!fetch_reg(in.src[0], Kind::Float, a) || !temp(t)) [[unlikely]]
    return false;
  if (!emit(with_cond(a16(op, vdst(t, Type::F), a), kConditionRoundIncrement)) ||
      !emit(predicated(a16(Mnemonic::Add, vdst(t, Type::F), vsrc(t, 0, Type::F), immediate(Type::F, kFloatOne))))) [[unlikely]]
    return false;
  return emit_result(in, a16(Mnemonic::Mov, vdst(0, Type::F), vsrc(t, 0, Type::F)), true);
}

// TEX and TXL (11.11.2): a SIMD8 sample_l message of the thread's 8 channels (Gen4 and G45: the SIMD16 form described at the top of the
// file), each parameter register holding vertex 0's value in channels 0 to 3 and vertex 1's in 4 to 7 (an Align16 move with the component
// replicated), the LOD 0 for TEX (no derivatives in a vertex shader, rule 3) or .w for TXL. Gen5 and Gen6 lay the parameters out as u, v,
// r, a fourth slot, then the LOD (Gen5/6 layout), Gen7 as LOD, u, v, r.
bool Vec4Compiler::emit_texture(const TgsiInst& in) {
  const uint8_t target = p_.sampler_target[in.sampler];
  uint32_t coords = 2;
  switch (target) {
    case TgsiShader::kTarget1D: coords = 1; break;
    case TgsiShader::kTarget1DArray: case TgsiShader::kTarget2D: coords = 2; break;
    case TgsiShader::kTarget2DArray: case TgsiShader::kTarget3D: case TgsiShader::kTargetCube: coords = 3; break;
    case TgsiShader::kTargetCubeArray: coords = 4; break;
    default: return fail(ShaderError::Unsupported, "unknown texture target");
  }
  const uint8_t type = static_cast<uint8_t>(e::kSamplerMessageSampleLod);
  // Gen4 and G45 have no SIMD8 sample_l (the Gen4 sampler table): a SIMD16 message with its header, channels 8 to 15 disabled.
  const bool simd16 = g_ <= Generation::G45;
  const SamplerSimd simd = simd16 ? SamplerSimd::Simd16 : SamplerSimd::Simd8;
  SamplerPayloadRequest req;
  req.type = type;
  req.simd = simd;
  req.header = simd16;
  req.cube_array = target == TgsiShader::kTargetCubeArray;
  req.array_2d = target == TgsiShader::kTarget2DArray;
  static constexpr SamplerParam kCoord[4] = {SamplerParam::U, SamplerParam::V, SamplerParam::R, SamplerParam::Ai};
  const auto coordinate_of = [&](SamplerParam p) -> uint32_t {
    for (uint32_t k = 0; k < coords; ++k)
      if (kCoord[k] == p) return k;
    return 4;
  };
  if (g_ <= Generation::Gen6) {
    if (coords > 3) [[unlikely]]
      return fail(ShaderError::Unsupported, "cube map arrays before Gen7 (the Gen4 to Gen6 sampler payloads have no slot for the array index)");
    req.parameters = static_cast<uint8_t>(coords);
  } else {
    const Optional<SamplerPayload> full = sampler_payload(g_, req);
    if (!full.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, "no sampler payload layout");
    uint32_t needed = 0;
    for (uint32_t k = 0; k < full.value().count; ++k) {
      const SamplerParam p = full.value().slots[k].param;
      if (coordinate_of(p) < 4 || p == SamplerParam::Lod) needed = k + 1;
    }
    req.parameters = static_cast<uint8_t>(needed);
  }
  const Optional<SamplerPayload> payload = sampler_payload(g_, req);
  const Optional<uint8_t> rlen = sampler_response_length(g_, simd, false, 0, false);
  const uint32_t per_component = simd16 ? 2u : 1u;   // response registers per returned component
  if (!payload.has_value() || !rlen.has_value() || rlen.value() != 4u * per_component) [[unlikely]]
    return fail(ShaderError::Unsupported, "no sampler payload layout");
  const SamplerPayload& pl = payload.value();
  SamplerMessage m;
  m.type = type;
  m.simd = simd;
  m.header = simd16;
  m.binding_table_index = static_cast<uint8_t>(kShaderTextureBindingBase + in.sampler);
  m.sampler_index = in.sampler;
  m.mlen = pl.mlen;
  m.rlen = rlen.value();
  const Optional<Descriptor> desc = sampler_descriptor(g_, m);
  if (!desc.has_value()) [[unlikely]]
    return fail(ShaderError::Unsupported, "the sampler message does not fit its descriptor");
  uint16_t first = kMrfPayload, response;
  if ((!mrf_ && !temp(first, pl.mlen)) || !temp(response, rlen.value())) [[unlikely]]
    return false;
  // The header (Gen4, G45) is r0 by the SEND's implied move into m1; the parameters follow it.
  const uint16_t params = static_cast<uint16_t>(first + (m.header ? 1u : 0u));
  for (uint32_t k = 0; k < pl.count; ++k) {
    const uint16_t mark = temp_next_;
    const SamplerSlot slot = pl.slots[k];
    Operand v = immediate(Type::F, 0);
    const uint32_t coord = coordinate_of(slot.param);
    if (!slot.padding && coord < 4) {
      if (!fetch(in.src[0], Kind::Float, v, false, replicate(coord))) [[unlikely]]
        return false;
    } else if (!slot.padding && slot.param == SamplerParam::Lod && in.op == TgsiOp::Txl) {
      if (!fetch(in.src[0], Kind::Float, v, false, replicate(3))) [[unlikely]]
        return false;
    }
    const uint16_t reg = static_cast<uint16_t>(params + k * pl.registers_per_slot);
    if (!emit(a16(Mnemonic::Mov, msg_dst(reg, Type::F), v))) [[unlikely]]
      return false;
    temp_next_ = mark;
  }
  SendRequest r;
  r.sfid = static_cast<uint8_t>(e::kSfidSampler);
  r.desc = desc.value();
  r.payload.src0 = m.header ? grf(0, 0, Type::UD) : msg_src(first);
  r.base_mrf = base_mrf(first);
  r.response = grf_dst(response, 0, Type::UW);
  r.exec_size = simd16 ? 16 : 8;
  const Optional<Instruction> send = build_send(device_, r);
  if (!send.has_value()) [[unlikely]]
    return fail(ShaderError::Unsupported, "the sampler SEND does not encode");
  Instruction sample = send.value();
  if (simd16) sample.compression = 2;   // a 16-channel instruction before Gen7 is compressed (5.5)
  if (!emit(if_encodable(device_, sample), "the sampler SEND does not encode")) [[unlikely]]
    return false;
  // Component c of each vertex from response register c (R, G, B, A; register 2c for SIMD16, whose channels 0 to 7 come first), at that
  // vertex's doubleword c.
  const uint32_t id = dst_id(in.dst);
  uint16_t d;
  if (!begin_dst(id, d)) [[unlikely]]
    return false;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!((in.dst.mask >> c) & 1u)) continue;
    Instruction mov = a16(Mnemonic::Mov, vdst(d, Type::F, static_cast<uint8_t>(1u << c)), vsrc(static_cast<uint16_t>(response + c * per_component), 0, Type::F));
    mov.saturate = in.dst.saturate;
    if (!emit(mov)) [[unlikely]]
      return false;
  }
  return end_dst(id, d);
}

bool Vec4Compiler::emit_instruction(const TgsiInst& in) {
  line_ = in.line;
  reset_temps();
  Operand a, b, x;
  const Operand null_f = null_operand(Type::F), null_ud = null_operand(Type::UD);
  const Operand zero_f = immediate(Type::F, 0), zero_ud = immediate(Type::UD, 0);
  const TgsiSrc* s = in.src;
  // dst <- op(a, b) in one instruction.
  const auto two = [&](Mnemonic op, Kind k, uint8_t cond = 0) {
    if (!fetch_reg(s[0], k, a) || !fetch(s[1], k, b)) [[unlikely]]
      return false;
    if (op == Mnemonic::Sel && gen4_) {
      // No condition modifier on SEL before Gen6 (6.5): the comparison sets f0, a predicated SEL picks.
      if (!emit(with_cond(a16(Mnemonic::Cmp, null_operand(kind_type(k)), a, b), cond))) [[unlikely]]
        return false;
      return emit_result(in, predicated(a16(Mnemonic::Sel, vdst(0, kind_type(k)), a, b)), false);
    }
    return emit_result(in, with_cond(a16(op, vdst(0, kind_type(k)), a, b), cond), op != Mnemonic::And && op != Mnemonic::Or);
  };
  const auto one = [&](Mnemonic op, Kind k, const TgsiSrc& src, Type result) {
    if (!fetch(src, k, a)) [[unlikely]]
      return false;
    if (op != Mnemonic::Mov && !to_register(a)) [[unlikely]]
      return false;
    return emit_result(in, a16(op, vdst(0, result), a), true);
  };
  // Comparisons: CMP writes all ones or zero (11.4); SEQ and the like then keep 1.0's bits. The CMP goes into a temporary: a second
  // instruction reads it.
  const auto compare = [&](Kind k, uint8_t cond, bool float_result) {
    if (!fetch_reg(s[0], k, a) || !fetch(s[1], k, b)) [[unlikely]]
      return false;
    if (gen4_) {
      // Gen4 and Gen5: the result through the flag (see the file comment): t = 0, then (f0) t = 1.0 or all ones.
      uint16_t t;
      if (!temp(t) || !emit(with_cond(a16(Mnemonic::Cmp, null_operand(kind_type(k)), a, b), cond)) ||
          !emit(a16(Mnemonic::Mov, vdst(t, Type::UD), immediate(Type::UD, 0))) ||
          !emit(predicated(a16(Mnemonic::Mov, vdst(t, Type::UD), immediate(Type::UD, float_result ? kFloatOne : ~0u))))) [[unlikely]]
        return false;
      return emit_result(in, a16(Mnemonic::Mov, vdst(0, Type::UD), vsrc(t, 0, Type::UD)), false);
    }
    if (!float_result) return emit_result(in, with_cond(a16(Mnemonic::Cmp, vdst(0, kind_type(k)), a, b), cond), false);
    uint16_t t;
    if (!temp(t) || !emit(with_cond(a16(Mnemonic::Cmp, vdst(t, kind_type(k)), a, b), cond))) [[unlikely]]
      return false;
    return emit_result(in, a16(Mnemonic::And, vdst(0, Type::UD), vsrc(t, 0, Type::UD), immediate(Type::UD, kFloatOne)), false);
  };
  // An operation on whole registers in Align1 (the dword multiply): the sources with their swizzles in temporaries, the result moved
  // under the write mask.
  const auto align1_two = [&](Mnemonic op, Kind k, uint16_t& result) {
    uint16_t ta, tb;
    if (!fetch(s[0], k, a) || !plain_copy(a, ta) || !fetch(s[1], k, b) || !plain_copy(b, tb) || !temp(result)) [[unlikely]]
      return false;
    const Type t = kind_type(k);
    return emit(a1(op, grf_dst(result, 0, t), grf(ta, 0, t, kRow), grf(tb, 0, t, kRow)));
  };
  switch (in.op) {
    case TgsiOp::End: return true;
    case TgsiOp::If: case TgsiOp::Uif: {
      const bool integer = in.op == TgsiOp::Uif;
      // The .x of each vertex in all four of its channels, so that each channel's flag bit is its vertex's condition.
      if (!fetch_reg(s[0], integer ? Kind::Uint : Kind::Float, a, false, replicate(0))) [[unlikely]]
        return false;
      if (!emit(with_cond(a16(Mnemonic::Cmp, integer ? null_ud : null_f, a, integer ? zero_ud : zero_f), static_cast<uint8_t>(e::kConditionNz))))
        [[unlikely]]
        return false;
      Instruction i;
      i.op = Mnemonic::If;
      i.exec_size = 8;
      return emit(flow(predicated(i)));
    }
    case TgsiOp::Else: case TgsiOp::EndIf: {
      Instruction i;
      i.op = in.op == TgsiOp::Else ? Mnemonic::Else : Mnemonic::Endif;
      i.exec_size = 8;
      return emit(flow(i));
    }
    case TgsiOp::Tex: case TgsiOp::Txl: return emit_texture(in);
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Sin: case TgsiOp::Cos:
    case TgsiOp::Pow: case TgsiOp::Div:
      return emit_math(in);
    case TgsiOp::Mov: return one(Mnemonic::Mov, Kind::Float, s[0], Type::F);
    case TgsiOp::Abs: {
      TgsiSrc t = s[0];
      t.absolute = true;
      t.negate = false;
      return one(Mnemonic::Mov, Kind::Float, t, Type::F);
    }
    case TgsiOp::Neg: {
      TgsiSrc t = s[0];
      t.negate = !t.negate;
      return one(Mnemonic::Mov, Kind::Float, t, Type::F);
    }
    case TgsiOp::Add: return two(Mnemonic::Add, Kind::Float);
    case TgsiOp::Sub:
      if (!fetch_reg(s[0], Kind::Float, a) || !fetch(s[1], Kind::Float, b, true)) [[unlikely]]
        return false;
      return emit_result(in, a16(Mnemonic::Add, vdst(0, Type::F), a, b), true);
    case TgsiOp::Mul: return two(Mnemonic::Mul, Kind::Float);
    case TgsiOp::Max: return two(Mnemonic::Sel, Kind::Float, e::kConditionGe);
    case TgsiOp::Min: return two(Mnemonic::Sel, Kind::Float, e::kConditionLt);
    case TgsiOp::Mad: case TgsiOp::Lrp: {
      // MAD: t = a * b, d = t + c. LRP: a * b + (1 - a) * c = a * (b - c) + c.
      uint16_t t;
      if (!temp(t) || !fetch_reg(s[0], Kind::Float, a) || !fetch(s[1], Kind::Float, b)) [[unlikely]]
        return false;
      if (in.op == TgsiOp::Lrp) {
        Operand bb = b, cc;
        if (!to_register(bb) || !fetch(s[2], Kind::Float, cc, true) || !emit(a16(Mnemonic::Add, vdst(t, Type::F), bb, cc))) [[unlikely]]
          return false;
        b = vsrc(t, 0, Type::F);
      }
      if (!emit(a16(Mnemonic::Mul, vdst(t, Type::F), a, b)) || !fetch(s[2], Kind::Float, x)) [[unlikely]]
        return false;
      return emit_result(in, a16(Mnemonic::Add, vdst(0, Type::F), vsrc(t, 0, Type::F), x), true);
    }
    case TgsiOp::Frc: return one(Mnemonic::Frc, Kind::Float, s[0], Type::F);
    case TgsiOp::Flr: return one(Mnemonic::Rndd, Kind::Float, s[0], Type::F);
    case TgsiOp::Trunc:
      if (gen4_) return emit_rounding(in, Mnemonic::Rndz);
      return one(Mnemonic::Rndz, Kind::Float, s[0], Type::F);
    case TgsiOp::Round:
      if (gen4_) return emit_rounding(in, Mnemonic::Rnde);
      return one(Mnemonic::Rnde, Kind::Float, s[0], Type::F);
    case TgsiOp::Ceil: {
      if (opcode_of(g_, Mnemonic::Rndu).has_value()) return one(Mnemonic::Rndu, Kind::Float, s[0], Type::F);
      // -floor(-x)
      TgsiSrc t = s[0];
      t.negate = !t.negate;
      uint16_t r;
      if (!fetch_reg(t, Kind::Float, a) || !temp(r) || !emit(a16(Mnemonic::Rndd, vdst(r, Type::F), a))) [[unlikely]]
        return false;
      Operand back = vsrc(r, 0, Type::F);
      back.negate = true;
      return emit_result(in, a16(Mnemonic::Mov, vdst(0, Type::F), back), true);
    }
    case TgsiOp::Ssg: {
      // (x != 0) ? copysign(1.0, x) : 0: the sign bit kept, 1.0's bits ORed in where x is not zero.
      uint16_t t, r;
      if (!fetch(s[0], Kind::Float, a) || !plain_copy(a, t) || !temp(r)) [[unlikely]]
        return false;
      if (!emit(with_cond(a16(Mnemonic::Cmp, null_f, vsrc(t, 0, Type::F), zero_f), static_cast<uint8_t>(e::kConditionNz))) ||
          !emit(a16(Mnemonic::And, vdst(r, Type::UD), vsrc(t, 0, Type::UD), immediate(Type::UD, 0x80000000u))) ||
          !emit(predicated(a16(Mnemonic::Or, vdst(r, Type::UD), vsrc(r, 0, Type::UD), immediate(Type::UD, kFloatOne))))) [[unlikely]]
        return false;
      return emit_result(in, a16(Mnemonic::Mov, vdst(0, Type::F), vsrc(r, 0, Type::F)), true);
    }
    case TgsiOp::Cmp:
      // src0 < 0 ? src1 : src2.
      if (!fetch_reg(s[0], Kind::Float, a) || !fetch_reg(s[1], Kind::Float, b) || !fetch(s[2], Kind::Float, x)) [[unlikely]]
        return false;
      if (!emit(with_cond(a16(Mnemonic::Cmp, null_f, a, zero_f), static_cast<uint8_t>(e::kConditionLt)))) [[unlikely]]
        return false;
      return emit_result(in, predicated(a16(Mnemonic::Sel, vdst(0, Type::F), b, x)), false);
    case TgsiOp::Ucmp:
      if (!fetch_reg(s[0], Kind::Uint, a) || !fetch_reg(s[1], Kind::Uint, b) || !fetch(s[2], Kind::Uint, x)) [[unlikely]]
        return false;
      if (!emit(with_cond(a16(Mnemonic::Cmp, null_ud, a, zero_ud), static_cast<uint8_t>(e::kConditionNz)))) [[unlikely]]
        return false;
      return emit_result(in, predicated(a16(Mnemonic::Sel, vdst(0, Type::UD), b, x)), false);
    case TgsiOp::Seq: return compare(Kind::Float, e::kConditionEq, true);
    case TgsiOp::Sne: return compare(Kind::Float, e::kConditionNe, true);
    case TgsiOp::Sge: return compare(Kind::Float, e::kConditionGe, true);
    case TgsiOp::Slt: return compare(Kind::Float, e::kConditionLt, true);
    case TgsiOp::Sgt: return compare(Kind::Float, e::kConditionGt, true);
    case TgsiOp::Sle: return compare(Kind::Float, e::kConditionLe, true);
    case TgsiOp::Fseq: return compare(Kind::Float, e::kConditionEq, false);
    case TgsiOp::Fsne: return compare(Kind::Float, e::kConditionNe, false);
    case TgsiOp::Fslt: return compare(Kind::Float, e::kConditionLt, false);
    case TgsiOp::Fsge: return compare(Kind::Float, e::kConditionGe, false);
    case TgsiOp::Useq: return compare(Kind::Uint, e::kConditionEq, false);
    case TgsiOp::Usne: return compare(Kind::Uint, e::kConditionNe, false);
    case TgsiOp::Uslt: return compare(Kind::Uint, e::kConditionLt, false);
    case TgsiOp::Usge: return compare(Kind::Uint, e::kConditionGe, false);
    case TgsiOp::Islt: return compare(Kind::Int, e::kConditionLt, false);
    case TgsiOp::Isge: return compare(Kind::Int, e::kConditionGe, false);
    case TgsiOp::Uadd: return two(Mnemonic::Add, Kind::Uint);
    case TgsiOp::Umul: {
      uint16_t r;
      if (!align1_two(Mnemonic::Mul, Kind::Uint, r)) [[unlikely]]
        return false;
      return emit_result(in, a16(Mnemonic::Mov, vdst(0, Type::UD), vsrc(r, 0, Type::UD)), false);
    }
    case TgsiOp::UmulHi: {
      uint16_t ta, tb, r;
      if (!fetch(s[0], Kind::Uint, a) || !plain_copy(a, ta) || !fetch(s[1], Kind::Uint, b) || !plain_copy(b, tb) || !temp(r) ||
          !emit_umul_high(r, ta, tb)) [[unlikely]]
        return false;
      return emit_result(in, a16(Mnemonic::Mov, vdst(0, Type::UD), vsrc(r, 0, Type::UD)), false);
    }
    case TgsiOp::Umad: {
      uint16_t r;
      if (!align1_two(Mnemonic::Mul, Kind::Uint, r) || !fetch(s[2], Kind::Uint, x)) [[unlikely]]
        return false;
      return emit_result(in, a16(Mnemonic::Add, vdst(0, Type::UD), vsrc(r, 0, Type::UD), x), false);
    }
    case TgsiOp::Ineg: {
      TgsiSrc t = s[0];
      t.negate = !t.negate;
      return one(Mnemonic::Mov, Kind::Int, t, Type::D);
    }
    case TgsiOp::Imax: return two(Mnemonic::Sel, Kind::Int, e::kConditionGe);
    case TgsiOp::Imin: return two(Mnemonic::Sel, Kind::Int, e::kConditionLt);
    case TgsiOp::Umax: return two(Mnemonic::Sel, Kind::Uint, e::kConditionGe);
    case TgsiOp::Umin: return two(Mnemonic::Sel, Kind::Uint, e::kConditionLt);
    case TgsiOp::And: return two(Mnemonic::And, Kind::Bits);
    case TgsiOp::Or: return two(Mnemonic::Or, Kind::Bits);
    case TgsiOp::Xor: return two(Mnemonic::Xor, Kind::Bits);
    case TgsiOp::Not: return one(Mnemonic::Not, Kind::Bits, s[0], Type::UD);
    case TgsiOp::Shl: return two(Mnemonic::Shl, Kind::Bits);
    case TgsiOp::Ushr: return two(Mnemonic::Shr, Kind::Bits);
    case TgsiOp::Ishr:
      if (!fetch_reg(s[0], Kind::Bits, a) || !fetch(s[1], Kind::Bits, b)) [[unlikely]]
        return false;
      return emit_result(in, a16(Mnemonic::Asr, vdst(0, Type::D), retyped(a, Type::D), b), false);
    case TgsiOp::F2i: return one(Mnemonic::Mov, Kind::Float, s[0], Type::D);
    case TgsiOp::F2u: return one(Mnemonic::Mov, Kind::Float, s[0], Type::UD);
    case TgsiOp::I2f: return one(Mnemonic::Mov, Kind::Int, s[0], Type::F);
    case TgsiOp::U2f: return one(Mnemonic::Mov, Kind::Uint, s[0], Type::F);
    case TgsiOp::Dp2: case TgsiOp::Dp3: case TgsiOp::Dp4: {
      // The dot product instructions of Align16 (11.4): the sum in every channel of each vertex's vector.
      const Mnemonic op = in.op == TgsiOp::Dp2 ? Mnemonic::Dp2 : (in.op == TgsiOp::Dp3 ? Mnemonic::Dp3 : Mnemonic::Dp4);
      if (!fetch_reg(s[0], Kind::Float, a) || !fetch_reg(s[1], Kind::Float, b)) [[unlikely]]
        return false;
      return emit_result(in, a16(op, vdst(0, Type::F), a, b), true);
    }
    case TgsiOp::Xpd: {
      // x = a.y b.z - a.z b.y, y = a.z b.x - a.x b.z, z = a.x b.y - a.y b.x, w = 1: two products through swizzles, a subtraction.
      constexpr uint8_t kYzx = 1 | (2 << 2) | (0 << 4) | (3 << 6), kZxy = 2 | (0 << 2) | (1 << 4) | (3 << 6);
      uint16_t t1, t2;
      if (!temp(t1) || !temp(t2)) [[unlikely]]
        return false;
      if (!fetch_reg(s[0], Kind::Float, a, false, kYzx) || !fetch(s[1], Kind::Float, b, false, kZxy) ||
          !emit(a16(Mnemonic::Mul, vdst(t1, Type::F), a, b))) [[unlikely]]
        return false;
      if (!fetch_reg(s[0], Kind::Float, a, false, kZxy) || !fetch(s[1], Kind::Float, b, false, kYzx) ||
          !emit(a16(Mnemonic::Mul, vdst(t2, Type::F), a, b))) [[unlikely]]
        return false;
      Operand minus = vsrc(t2, 0, Type::F);
      minus.negate = true;
      if (!emit(a16(Mnemonic::Add, vdst(t1, Type::F, 0x7), vsrc(t1, 0, Type::F), minus)) ||
          !emit(a16(Mnemonic::Mov, vdst(t1, Type::F, 0x8), immediate(Type::F, kFloatOne)))) [[unlikely]]
        return false;
      return emit_result(in, a16(Mnemonic::Mov, vdst(0, Type::F), vsrc(t1, 0, Type::F)), true);
    }
    default:
      return fail(ShaderError::Unsupported, "an operation the vec4 code generator does not have");
  }
}

// --- epilogue --------------------------------------------------------------------------------------------------------------------------

// The Gen4/5 VUE header and NDC position (11.12.8), into `header` and `ndc` (kept for the URB messages). The clip-space position is first
// built as its slot holds it (unwritten components zero), W replicated into a register for the reciprocal from the math shared function;
// NDC = (x/w, y/w, z/w, 1/w). The header is zero but for W: the point width as fixed point (size x 2^11 converted to unsigned, masked to
// bits 18:8) when PSIZE is written, and on Gen4 bit 6 with the NDC position zeroed where the clip-space W is negative. TGSI has no clip
// distances, so the user clip flags stay 0.
bool Vec4Compiler::emit_vue_header_gen4(uint32_t point_size, uint32_t position, uint16_t header, uint16_t ndc) {
  const uint16_t mark = temp_next_;
  uint16_t pos, w, rcp;
  if (!temp(pos) || !temp(w) || !temp(rcp)) [[unlikely]]
    return false;
  const uint8_t pmask = position != st::kNone ? output_written_[position] : uint8_t(0);
  if (pmask != kAll && !emit(a16(Mnemonic::Mov, vdst(pos, Type::F, static_cast<uint8_t>(kAll & ~pmask)), immediate(Type::F, 0)))) [[unlikely]]
    return false;
  if (pmask != 0) {
    uint16_t r;
    if (!value_register(kOutBase + position, r) || !emit(a16(Mnemonic::Mov, vdst(pos, Type::F, pmask), vsrc(r, 0, Type::F)))) [[unlikely]]
      return false;
  }
  if (!emit(a16(Mnemonic::Mov, vdst(w, Type::F), vsrc(pos, 0, Type::F, replicate(3)))) ||
      !emit_gen4_math(static_cast<uint8_t>(e::kElkMathFunctionInv), rcp, w, 0, false) ||
      !emit(a16(Mnemonic::Mul, vdst(ndc, Type::F, 0x7), vsrc(pos, 0, Type::F), vsrc(rcp, 0, Type::F))) ||
      !emit(a16(Mnemonic::Mov, vdst(ndc, Type::F, 0x8), vsrc(rcp, 0, Type::F))) ||
      !emit(a16(Mnemonic::Mov, vdst(header, Type::UD), immediate(Type::UD, 0)))) [[unlikely]]
    return false;
  if (point_size != st::kNone && (output_written_[point_size] & 1u)) {
    uint16_t r;
    if (!value_register(kOutBase + point_size, r) ||
        !emit(a16(Mnemonic::Mul, vdst(w, Type::F, 0x8), vsrc(r, 0, Type::F, replicate(0)), immediate(Type::F, kPointWidthScale))) ||
        !emit(a16(Mnemonic::Mov, vdst(w, Type::UD, 0x8), vsrc(w, 0, Type::F))) ||
        !emit(a16(Mnemonic::And, vdst(header, Type::UD, 0x8), vsrc(w, 0, Type::UD), immediate(Type::UD, kPointWidthMask)))) [[unlikely]]
      return false;
  }
  if (g_ == Generation::Gen4) {
    if (!emit(with_cond(a16(Mnemonic::Cmp, null_operand(Type::F), vsrc(pos, 0, Type::F, replicate(3)), immediate(Type::F, 0)),
                        static_cast<uint8_t>(e::kConditionLt))) ||
        !emit(predicated(a16(Mnemonic::Or, vdst(header, Type::UD, 0x8), vsrc(header, 0, Type::UD), immediate(Type::UD, kNegativeWFlag)))) ||
        !emit(predicated(a16(Mnemonic::Mov, vdst(ndc, Type::F), immediate(Type::F, 0))))) [[unlikely]]
      return false;
  }
  temp_next_ = mark;
  return true;
}

// The VUE in block URB writes (11.11.4): header (a copy of r0; Gen7 with DW5 bits 15:8 set), then the slots in interleaved order, the last
// with complete and EOT. Gen6 and Gen7: an even number of data registers per message (rule 2, the last padded), global offset = first data
// register / 2. Gen6 builds the message in m1 upward (at most ten data registers, so that m13 to m15 stay free for the fills of spilled
// outputs); Gen7 at the top of the register file (11.10.1 rule 4), the fills below it. Gen4 and Gen5: the header comes from r0 through the
// SEND's implied move into m1, at most eight data registers follow (so that every message starts at a whole row and m11, m12 stay free for
// the math function), the count need not be even; the header and NDC slots are computed first into registers kept for the messages.
bool Vec4Compiler::emit_epilogue() {
  uint32_t slot_output[TgsiShader::kMaxOutputs + 3];
  for (uint32_t& s : slot_output) s = st::kNone;
  uint32_t point_size = st::kNone, position = st::kNone;
  uint32_t next = vue_position_slot(g_) + 1u;
  for (uint32_t o = 0; o < p_.outputs; ++o) {
    const TgsiSemantic sem = p_.output_semantic[o];
    if (sem == TgsiSemantic::Position) {
      slot_output[vue_position_slot(g_)] = o;
      position = o;
    } else if (sem == TgsiSemantic::PointSize) {
      point_size = o;
    } else {
      slot_output[next++] = o;
    }
  }
  reset_temps();
  uint16_t header = 0, ndc = 0;
  if (gen4_ && (!temp(header) || !temp(ndc) || !emit_vue_header_gen4(point_size, position, header, ndc))) [[unlikely]]
    return false;
  const uint16_t kept = temp_next_;
  const uint32_t data = gen4_ ? vue_slots_ : vue_slots_ + (vue_slots_ & 1u);
  const uint32_t per_message = gen4_ ? kMrfUrbDataGen4 : (mrf_ ? kMrfUrbData : kGrfUrbData);
  for (uint32_t first = 0; first < data; first += per_message) {
    temp_next_ = kept;
    temp_end_ = kRegs;
    const uint32_t count = data - first < per_message ? data - first : per_message;
    const bool last = first + count == data;
    const uint16_t base = mrf_ ? kMrfPayload : static_cast<uint16_t>(kRegs - (1u + count));
    if (!mrf_) temp_end_ = base;
    if (!gen4_) {
      Instruction copy = a1(Mnemonic::Mov, msg_dst(base, Type::UD), grf(0, 0, Type::UD, kRow));
      copy.no_mask = true;
      if (!emit(copy)) [[unlikely]]
        return false;
    }
    if (g_ >= Generation::Gen7 && !emit(urb_all_channels_code(device_, grf_dst(base, 0, Type::UD)), "the URB header code does not encode"))
      [[unlikely]]
      return false;
    for (uint32_t k = 0; k < count; ++k) {
      const uint16_t mark = temp_next_;
      const uint32_t slot = first + k;
      const uint16_t reg = static_cast<uint16_t>(base + 1 + k);
      if (gen4_ && slot < 2) {
        // The Gen4/5 header and NDC position, computed above.
        if (!emit(a16(Mnemonic::Mov, msg_dst(reg, Type::UD), vsrc(slot == 0 ? header : ndc, 0, Type::UD)))) [[unlikely]]
          return false;
        continue;
      }
      // Unwritten components (and the padding register, and the header's X, Y, Z) are zero.
      uint32_t o = st::kNone;
      uint8_t mask = 0;
      uint8_t sw = kIdentity;
      if (slot == 0) {
        if (point_size != st::kNone && (output_written_[point_size] & 1u)) {
          o = point_size;
          mask = 0x8;
          sw = replicate(0);
        }
      } else if (slot < vue_slots_ && slot_output[slot] != st::kNone) {
        o = slot_output[slot];
        mask = output_written_[o];
      }
      if (mask != kAll && !emit(a16(Mnemonic::Mov, msg_dst(reg, Type::F, static_cast<uint8_t>(kAll & ~mask)), immediate(Type::F, 0)))) [[unlikely]]
        return false;
      if (mask != 0) {
        uint16_t r;
        if (!value_register(kOutBase + o, r) || !emit(a16(Mnemonic::Mov, msg_dst(reg, Type::F, mask), vsrc(r, 0, Type::F, sw)))) [[unlikely]]
          return false;
      }
      temp_next_ = mark;
    }
    UrbBlockMessage m;
    m.opcode = static_cast<uint8_t>(e::kElkUrbOpcodeWriteHword);
    m.global_offset = static_cast<uint16_t>(first / 2u);
    m.swizzle = UrbSwizzle::Interleave;
    m.complete = last;
    m.mlen = static_cast<uint8_t>(1u + count);
    const Optional<Descriptor> desc = urb_block_descriptor(g_, m);
    if (!desc.has_value()) [[unlikely]]
      return fail(ShaderError::TooLarge, "the URB write does not fit its descriptor");
    SendRequest r;
    r.sfid = static_cast<uint8_t>(e::kSfidUrb);
    r.desc = desc.value();
    r.payload.src0 = gen4_ ? grf(0, 0, Type::UD) : msg_src(base);
    r.base_mrf = base_mrf(base);
    r.exec_size = 8;
    r.eot = last;
    if (!emit(build_send(device_, r), "the URB write does not encode")) [[unlikely]]
      return false;
  }
  return true;
}

// --- assembly and metadata -------------------------------------------------------------------------------------------------------------

bool Vec4Compiler::finish() {
  KernelBuilder builder(allocator_, device_);
  if (!builder.emit(code_.view())) [[unlikely]]
    return fail(ShaderError::OutOfMemory, "out of memory");
  AssembleOptions options;
  options.workaround.dispatch_width = 8;
  options.workaround.scratch_first = kWaFirst;
  options.workaround.scratch_count = kWaCount;
  // f0.0 is the only flag the program uses: f1 is free for the workaround pass where there is one (Gen7).
  options.workaround.scratch_flag_available = flag_register_count(g_) > 1;
  options.workaround.scratch_flag_nr = 1;
  options.workaround.scratch_flag_subnr = 0;
  options.compaction.compact = config_.compaction;
  AssembledKernel kernel(allocator_);
  const AssembleStatus status = builder.assemble(options, kernel);
  if (status == AssembleStatus::OutOfMemory) [[unlikely]]
    return fail(ShaderError::OutOfMemory, "out of memory");
  if (status == AssembleStatus::Workaround) [[unlikely]]
    return fail(ShaderError::Unsupported, workaround_status_name(kernel.workaround_status), 0);
  if (status == AssembleStatus::Compaction) [[unlikely]]
    return fail(ShaderError::Unsupported, compact_program_status_name(kernel.compaction_status), 0);
  if (status != AssembleStatus::Ok) [[unlikely]]
    return fail(ShaderError::Unsupported, assemble_status_name(status), 0);
  const ProgramValidation v = validate_program(device_, kernel.program.view());
  if (!v.ok()) [[unlikely]]
    return fail(ShaderError::Unsupported, violation_name(v.result.violation), 0);
  if (options_.max_code_bytes && kernel.bytes() > options_.max_code_bytes) [[unlikely]]
    return fail(ShaderError::TooLarge, "the kernel is larger than max_code_bytes", 0);
  out_.code.clear();
  if (!gpu::shader_append_words(out_.code, kernel.qwords.view())) [[unlikely]]
    return fail(ShaderError::OutOfMemory, "out of memory", 0);

  gpu::ShaderMetadata& m = out_.metadata;
  m = gpu::ShaderMetadata{};
  m.stage = gpu::ShaderBackendStage::Vertex;
  m.code_bytes = kernel.bytes();
  m.code_alignment = 64;   // section 10
  m.input_count = p_.inputs;
  for (uint32_t i = 0; i < p_.inputs && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    gpu::ShaderLink& l = m.inputs[i];
    l.semantic = p_.input_semantic[i];
    l.semantic_index = p_.input_semantic_index[i];
    l.flat = p_.input_flat[i];
    l.location = element_of_[i] == st::kNone ? gpu::ShaderLink::kNoLocation : static_cast<uint16_t>(element_of_[i]);
  }
  m.output_count = p_.outputs;
  uint32_t slot = vue_position_slot(g_) + 1u;
  for (uint32_t o = 0; o < p_.outputs && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
    gpu::ShaderLink& l = m.outputs[o];
    l.semantic = p_.output_semantic[o];
    l.semantic_index = p_.output_semantic_index[o];
    if (l.semantic != TgsiSemantic::Position && l.semantic != TgsiSemantic::PointSize) l.location = static_cast<uint16_t>(slot++);
  }
  m.attributes_used = attributes_used_;
  m.samplers_used = samplers_used_;
  m.constant_rows = constant_rows_;
  m.uniform_count = 0;
  uint32_t* t = m.target;
  for (uint32_t k = 0; k < gpu::ShaderMetadata::kTargetWords; ++k) t[k] = 0;
  t[st::kGeneration] = static_cast<uint32_t>(g_);
  t[st::kDispatchSimd] = 4;   // SIMD4x2
  t[st::kRegistersUsed] = kRegs;   // the temporaries and the EOT payload sit at the top
  t[st::kConstantStart] = vs_.constants.first;
  t[st::kConstantRegisters] = constant_registers_;
  t[st::kInputStart] = vs_.attributes.first;
  t[st::kInputRegisters] = vs_.attributes.count;
  t[st::kTextureBindingBase] = kShaderTextureBindingBase;
  t[st::kPrefetchPadding] = kInstructionPrefetchBytes;
  t[st::kVertexElements] = elements_;
  t[st::kSgvElement] = sgv_element_;
  t[st::kVertexIdComponent] = vertex_id_component_;
  t[st::kInstanceIdComponent] = instance_id_component_;
  t[st::kVueSlots] = vue_slots_;
  t[st::kPayloadRegisters] = vs_.total;
  t[st::kScratchBytes] = uint32_t(spill_slots_) * 32u;
  t[st::kSpilledValues] = spill_slots_;
  return true;
}

ShaderError Vec4Compiler::run() {
  mrf_ = g_ <= Generation::Gen6;
  gen4_ = g_ <= Generation::Gen5;
  if (g_ > Generation::Gen7_5) [[unlikely]] {
    (void)fail(ShaderError::Unsupported, "internal: the vec4 code generator is for Gen4 to Gen7.5");
    return error_;
  }
  if (!scan() || !layout() || !allocate()) return error_;
  for (const TgsiInst& in : p_.instructions)
    if (!emit_instruction(in)) return error_;
  line_ = 0;
  if (!emit_epilogue() || !finish()) return error_;
  return ShaderError::None;
}

}  // namespace

gpu::ShaderError compile_vec4_vertex(allocators::IAllocator& allocator, const DeviceTraits& device, const ShaderBackendConfig& config,
                                     const gcn::TgsiShader& program, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  Vec4Compiler compiler(allocator, device, config, program, options, out);
  return compiler.run();
}

}  // namespace hardware::intel_eu::shader_detail
