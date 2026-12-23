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

// The TGSI to EU code generator (checklist item K2). The steps of section 18 in order: the program is checked and scanned (registers
// mentioned, inputs read, kills, IF nesting), the thread payload is laid out from the enables the scan found (11.12), every TGSI register
// component gets a GRF by a linear scan over the program (TGSI has no loops, so control only moves forward and an interval from the first
// to the last mention of a value is safe), the prologue interpolates the fragment inputs, every TGSI instruction becomes a few SIMD8
// Align1 instructions, the epilogue writes the VUE or the render targets with EOT, and the kernel builder runs the workarounds, the flow
// control linker, the scoreboard and compaction. The result is checked with the unit's validator before it is handed out.
//
// Registers: the payload from r0, the values after it up to r107, r108 to r111 for the workaround pass, r112 to r127 for per-instruction
// temporaries and message payloads (and the EOT message at the end, which section 11.10.1 rule 4 wants in r112 to r127).
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFragmentPayload.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuKernelImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuPayload.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuRenderTarget.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSampler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuUrb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuValidate.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_eu {

namespace {

using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiSemantic;
using gcn::TgsiShader;
using gcn::TgsiSrc;
using gpu::ShaderBackendStage;
using gpu::ShaderError;
namespace st = shader_target;
namespace e = enums;

constexpr uint16_t kNoReg = 0xFFFF;
constexpr uint8_t kSimd = 8;
constexpr uint16_t kWaScratchFirst = 108, kWaScratchCount = 4;
constexpr uint16_t kValueEnd = kWaScratchFirst;
constexpr uint16_t kScratchFirst = 112, kScratchEnd = 128;
constexpr uint32_t kTempBase = 0, kOutBase = TgsiShader::kMaxTemps * 4, kInBase = kOutBase + TgsiShader::kMaxOutputs * 4;
constexpr uint32_t kVregCount = kInBase + TgsiShader::kMaxInputs * 4;
constexpr uint32_t kMaxColorTargets = 8;
constexpr uint32_t kFloatOne = 0x3f800000u, kFloatMinusOne = 0xbf800000u, kFloatHalf = 0x3f000000u;
constexpr Region kRow{8, 8, 1};

// The bits of an immediate component. TgsiParse keeps immediates as `float` (the integers' bits for UINT32/INT32); the kernel is built
// without floating point on some targets, so the four 4-byte values are read as bytes. TgsiImmediate is a trivially copyable array of
// four 4-byte values without padding (asserted), and every target is little-endian; the view stays inside the object.
uint32_t immediate_bits(const gcn::TgsiImmediate& imm, uint32_t comp) {
  static_assert(sizeof(gcn::TgsiImmediate) == 16, "four 32-bit values");
  const ConstByteView bytes(reinterpret_cast<const uint8_t*>(&imm), sizeof(imm));
  const ConstByteView v = bytes.subview((comp & 3u) * 4u, 4);
  return uint32_t(v[0]) | uint32_t(v[1]) << 8 | uint32_t(v[2]) << 16 | uint32_t(v[3]) << 24;
}

// How an operation reads its sources: as floats (modifiers are float sign operations), as signed or unsigned integers (modifiers are
// integer negate and absolute value), or as bits for the logic operations, whose sources take no modifiers (on Gen8 and later a negate
// there means NOT, 11.4) so a TGSI modifier is applied by an integer MOV first.
enum class Kind : uint8_t { Float, Int, Uint, Bits };

Type kind_type(Kind k) { return k == Kind::Float ? Type::F : (k == Kind::Int ? Type::D : Type::UD); }

bool is_integer_op(TgsiOp op) {
  switch (op) {
    case TgsiOp::Useq: case TgsiOp::Usne: case TgsiOp::Uslt: case TgsiOp::Usge: case TgsiOp::Islt: case TgsiOp::Isge:
    case TgsiOp::Uadd: case TgsiOp::Umul: case TgsiOp::UmulHi: case TgsiOp::Umad: case TgsiOp::Ineg: case TgsiOp::Imax:
    case TgsiOp::Imin: case TgsiOp::Umax: case TgsiOp::Umin: case TgsiOp::And: case TgsiOp::Or: case TgsiOp::Xor: case TgsiOp::Not:
    case TgsiOp::Shl: case TgsiOp::Ushr: case TgsiOp::Ishr: case TgsiOp::F2i: case TgsiOp::F2u: case TgsiOp::Ucmp:
    case TgsiOp::Fseq: case TgsiOp::Fsne: case TgsiOp::Fslt: case TgsiOp::Fsge:
      return true;
    default:
      return false;
  }
}

constexpr const char* kNames[kGenerationCount] = {
    "Intel EU (no code generator)", "Intel EU (no code generator)", "Intel EU (no code generator)", "Intel EU (no code generator)",
    "Intel EU (no code generator)", "Intel EU (no code generator)", "Intel EU Gen8 (Broadwell, Cherryview)",
    "Intel EU Gen9 (Skylake to Comet Lake)", "Intel EU Gen11 (Ice Lake)", "Intel EU Gen12 (Tiger Lake to Raptor Lake)",
    "Intel EU Gen12.5 (Alchemist, Meteor Lake)", "Intel EU (no code generator)", "Intel EU (no code generator)",
    "Intel EU (no code generator)"};

struct VReg {
  uint32_t first = ~0u, last = 0;
  uint16_t reg = kNoReg;
};

class Compiler {
 public:
  Compiler(allocators::IAllocator& allocator, const DeviceTraits& device, const ShaderBackendConfig& config, const TgsiShader& program,
           const gpu::ShaderOptions& options, gpu::ShaderBinary& out)
      : allocator_(allocator), device_(device), g_(device.generation), config_(config), p_(program), options_(options), out_(out),
        vregs_(allocator), code_(allocator) {}

  ShaderError run();

 private:
  // --- failure ---
  [[nodiscard]] bool fail(ShaderError e, const char* message, uint32_t line = 0) {
    if (error_ == ShaderError::None) {
      error_ = e;
      out_.message = message;
      out_.line = line ? line : line_;
    }
    return false;
  }

  // --- scan ---
  [[nodiscard]] bool scan();
  [[nodiscard]] bool scan_source(const TgsiSrc& s, uint32_t at, uint32_t positions);
  void mention(uint32_t id, uint32_t at) {
    VReg& v = vregs_[id];
    v.first = at < v.first ? at : v.first;
    v.last = at > v.last ? at : v.last;
  }
  [[nodiscard]] bool layout();
  [[nodiscard]] bool allocate();

  // --- emission helpers ---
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
  [[nodiscard]] bool scratch(uint16_t& reg, uint16_t count = 1) {
    if (count > kScratchEnd - scratch_next_) [[unlikely]]
      return fail(ShaderError::TooLarge, "the instruction needs more temporary registers than r112 to r127");
    reg = scratch_next_;
    scratch_next_ = static_cast<uint16_t>(scratch_next_ + count);
    return true;
  }
  static Instruction alu(Mnemonic op, const Operand& d, const Operand& a, const Operand& b = Operand{}) {
    Instruction i;
    i.op = op;
    i.exec_size = kSimd;
    i.dst = d;
    i.src[0] = a;
    i.src[1] = b;
    return i;
  }
  static Instruction cmp(uint8_t cond, const Operand& d, const Operand& a, const Operand& b, uint8_t flag_subnr = 0) {
    Instruction i = alu(Mnemonic::Cmp, d, a, b);
    i.cond_modifier = cond;
    i.flag_subnr = flag_subnr;
    return i;
  }
  static Instruction predicated(Instruction i, uint8_t flag_subnr = 0) {
    i.pred_control = static_cast<uint8_t>(e::kPredicateNormal);
    i.flag_nr = 0;
    i.flag_subnr = flag_subnr;
    return i;
  }
  static Instruction math(uint8_t function, const Operand& d, const Operand& a, const Operand& b = null_operand(Type::F)) {
    Instruction i = alu(Mnemonic::Math, d, a, b);
    i.math_function = function;
    return i;
  }
  static Operand as_source(const Operand& d) {
    Operand o = d;
    o.region = kRow;
    o.hstride = 1;
    return o;
  }
  static Operand retyped(Operand o, Type t) {
    o.type = t;
    return o;
  }

  // --- operands ---
  [[nodiscard]] bool fetch(const TgsiSrc& s, uint32_t comp, Kind kind, Operand& out, bool flip_negate = false);
  [[nodiscard]] bool fetch_reg(const TgsiSrc& s, uint32_t comp, Kind kind, Operand& out, bool flip_negate = false) {
    return fetch(s, comp, kind, out, flip_negate) && to_register(out);
  }
  [[nodiscard]] bool to_register(Operand& o);
  [[nodiscard]] bool to_plain(Operand& o);
  [[nodiscard]] bool value_operand(uint32_t id, Type type, Operand& out);
  Operand dst_operand(uint32_t id, Type type) const { return grf_dst(vregs_[id].reg, 0, type); }
  uint32_t dst_id(const gcn::TgsiDst& d, uint32_t comp) const {
    return (d.file == TgsiFile::Temp ? kTempBase : kOutBase) + uint32_t(d.index) * 4u + comp;
  }

  // --- instructions ---
  [[nodiscard]] bool emit_mad(const Operand& d, Operand a, Operand b, Operand c);
  [[nodiscard]] bool emit_saturate(uint64_t before, const Operand& d);
  [[nodiscard]] bool emit_instruction(const TgsiInst& in);
  [[nodiscard]] bool emit_component(const TgsiInst& in, uint32_t c, const Operand& d);
  [[nodiscard]] bool emit_scalar(const TgsiInst& in, const Operand& t);
  [[nodiscard]] bool emit_umul_high(const Operand& d, Operand a, Operand b);
  [[nodiscard]] bool emit_texture(const TgsiInst& in);
  [[nodiscard]] bool emit_kill(const TgsiInst& in);
  [[nodiscard]] bool emit_prologue();
  [[nodiscard]] bool emit_vertex_epilogue();
  [[nodiscard]] bool emit_fragment_epilogue();
  [[nodiscard]] bool emit_render_target_send(const RenderTargetSend& s);
  [[nodiscard]] bool finish();

  allocators::IAllocator& allocator_;
  const DeviceTraits& device_;
  const Generation g_;
  const ShaderBackendConfig& config_;
  const TgsiShader& p_;
  const gpu::ShaderOptions& options_;
  gpu::ShaderBinary& out_;
  ShaderError error_ = ShaderError::None;
  uint32_t line_ = 0;

  List<VReg> vregs_;
  List<Instruction> code_;
  uint16_t scratch_next_ = kScratchFirst;
  uint16_t highest_reg_ = 0;

  // Scan results.
  bool fragment_ = false;
  bool kills_ = false;
  uint32_t constant_rows_ = 0;
  uint32_t samplers_used_ = 0;
  uint32_t attributes_used_ = 0;
  uint8_t input_read_[TgsiShader::kMaxInputs] = {};     // components read (after swizzle)
  uint8_t output_written_[TgsiShader::kMaxOutputs] = {};
  // Vertex: the element of each input (kNone for a system value), the SGV element and its components.
  uint32_t element_of_[TgsiShader::kMaxInputs] = {};
  uint32_t elements_ = 0;
  uint32_t sgv_element_ = st::kNone, vertex_id_component_ = st::kNone, instance_id_component_ = st::kNone;
  // Fragment: the setup slot of each input (kNone for POSITION and FACE).
  uint32_t setup_of_[TgsiShader::kMaxInputs] = {};
  uint32_t setup_inputs_ = 0;
  bool reads_position_xy_ = false, reads_depth_ = false, reads_w_ = false, interpolates_ = false;
  // Layouts.
  VertexPayload vs_;
  FragmentPayloadRequest fs_request_;
  FragmentPayload fs_;
  uint32_t constant_registers_ = 0;
  uint16_t constant_first_ = 0;
  uint16_t value_first_ = 0;
  uint32_t vue_slots_ = 0;
  uint32_t rt_mask_ = 0;
};

// --- scan ------------------------------------------------------------------------------------------------------------------------------

// `positions`: the swizzle positions the instruction reads (bit c: swizzle[c]).
bool Compiler::scan_source(const TgsiSrc& s, uint32_t at, uint32_t positions) {
  switch (s.file) {
    case TgsiFile::Temp:
      if (s.index >= TgsiShader::kMaxTemps) [[unlikely]]
        return fail(ShaderError::Parse, "TEMP index out of range");
      for (uint32_t k = 0; k < 4; ++k)
        if ((positions >> k) & 1u) mention(kTempBase + uint32_t(s.index) * 4u + s.swizzle[k], at);
      return true;
    case TgsiFile::In:
      if (s.index >= p_.inputs || s.index >= TgsiShader::kMaxInputs) [[unlikely]]
        return fail(ShaderError::Parse, "IN index not declared");
      for (uint32_t k = 0; k < 4; ++k) {
        if (!((positions >> k) & 1u)) continue;
        const uint8_t c = s.swizzle[k];
        input_read_[s.index] = static_cast<uint8_t>(input_read_[s.index] | (1u << c));
        // Fragment inputs are values computed by the prologue: they stay live until their last read.
        if (fragment_) mention(kInBase + uint32_t(s.index) * 4u + c, at);
      }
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

bool Compiler::scan() {
  fragment_ = p_.fragment;
  if (!vregs_.resize(kVregCount)) [[unlikely]]
    return fail(ShaderError::OutOfMemory, "out of memory");
  // The instructions are numbered from 1; 0 is the prologue, count + 1 the epilogue.
  const uint32_t n = static_cast<uint32_t>(p_.instructions.count());
  uint32_t depth = 0;
  uint8_t has_else[64] = {};
  for (uint32_t i = 0; i < n; ++i) {
    const TgsiInst& in = p_.instructions[i];
    line_ = in.line;
    const uint32_t at = i + 1;
    // Component-wise instructions read only the swizzle positions of the components they write; the others (scalar functions, dot and
    // cross products, texture coordinates, conditions) are taken to read all four.
    bool whole = false;
    switch (in.op) {
      case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Sin: case TgsiOp::Cos:
      case TgsiOp::Pow: case TgsiOp::Dp2: case TgsiOp::Dp3: case TgsiOp::Dp4: case TgsiOp::Xpd: case TgsiOp::Tex: case TgsiOp::Txb:
      case TgsiOp::Txl: case TgsiOp::Kill: case TgsiOp::KillIf: case TgsiOp::If: case TgsiOp::Uif:
        whole = true;
        break;
      default:
        break;
    }
    const uint32_t positions = whole || in.dst.file == TgsiFile::None ? 0xFu : uint32_t(in.dst.mask);
    for (uint32_t s = 0; s < in.src_count && s < 3; ++s)
      if (!scan_source(in.src[s], at, positions)) [[unlikely]]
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
        if (!fragment_) [[unlikely]]
          return fail(ShaderError::Unsupported, "KILL in a vertex shader");
        kills_ = true;
        break;
      case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: {
        const uint8_t target = p_.sampler_target[in.sampler];
        if (in.op == TgsiOp::Txb && !fragment_) [[unlikely]]
          return fail(ShaderError::Unsupported, "TXB in a vertex shader (no derivatives, 11.11.2 rule 3)");
        if (in.op != TgsiOp::Tex && target == TgsiShader::kTargetCubeArray) [[unlikely]]
          return fail(ShaderError::Unsupported, "TXB/TXL on a cube array needs a fifth coordinate");
        samplers_used_ |= 1u << in.sampler;
        break;
      }
      default:
        break;
    }
    if (in.op == TgsiOp::If || in.op == TgsiOp::Uif || in.op == TgsiOp::Else || in.op == TgsiOp::EndIf || in.op == TgsiOp::End ||
        in.op == TgsiOp::Kill || in.op == TgsiOp::KillIf)
      continue;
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
    for (uint32_t c = 0; c < 4; ++c)
      if ((in.dst.mask >> c) & 1u) mention(dst_id(in.dst, c), at);
  }
  line_ = 0;
  if (depth != 0) [[unlikely]]
    return fail(ShaderError::Parse, "IF without ENDIF");
  // Outputs live until the epilogue.
  for (uint32_t o = 0; o < p_.outputs && o < TgsiShader::kMaxOutputs; ++o)
    for (uint32_t c = 0; c < 4; ++c)
      if ((output_written_[o] >> c) & 1u) mention(kOutBase + o * 4u + c, n + 1);
  // Inputs.
  for (uint32_t i = 0; i < p_.inputs && i < TgsiShader::kMaxInputs; ++i) {
    const TgsiSemantic sem = p_.input_semantic[i];
    element_of_[i] = st::kNone;
    setup_of_[i] = st::kNone;
    if (!fragment_) {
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
      continue;
    }
    if (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) [[unlikely]]
      return fail(ShaderError::Unsupported, "VERTEXID and INSTANCEID are vertex inputs");
    if (sem == TgsiSemantic::Position) {
      reads_position_xy_ = reads_position_xy_ || (input_read_[i] & 0x3u) != 0;
      reads_depth_ = reads_depth_ || ((input_read_[i] >> 2) & 1u);
      reads_w_ = reads_w_ || ((input_read_[i] >> 3) & 1u);
    } else if (sem != TgsiSemantic::Face) {
      setup_of_[i] = setup_inputs_++;
      interpolates_ = interpolates_ || (input_read_[i] && !p_.input_flat[i]);
    }
    // Fragment input values are computed by the prologue and live from there.
    for (uint32_t c = 0; c < 4; ++c)
      if ((input_read_[i] >> c) & 1u) mention(kInBase + i * 4u + c, 0);
  }
  if (vertex_id_component_ != st::kNone || instance_id_component_ != st::kNone) sgv_element_ = elements_++;
  // Outputs.
  for (uint32_t o = 0; o < p_.outputs && o < TgsiShader::kMaxOutputs; ++o) {
    const TgsiSemantic sem = p_.output_semantic[o];
    if (fragment_ && sem != TgsiSemantic::Color && sem != TgsiSemantic::Position) [[unlikely]]
      return fail(ShaderError::Unsupported, "a fragment output other than COLOR or POSITION (depth)");
    if (fragment_ && sem == TgsiSemantic::Color && p_.output_semantic_index[o] >= kMaxColorTargets) [[unlikely]]
      return fail(ShaderError::Unsupported, "COLOR index above 7");
  }
  return true;
}

// --- payload and registers -------------------------------------------------------------------------------------------------------------

bool Compiler::layout() {
  constant_registers_ = (constant_rows_ + 1u) / 2u;
  if (!fragment_) {
    const Optional<VertexPayload> vs = vertex_payload(g_, constant_registers_, elements_ * 4u);
    if (!vs.has_value()) [[unlikely]]
      return fail(ShaderError::TooLarge, "the vertex payload does not fit");
    vs_ = vs.value();
    constant_first_ = vs_.constants.first;
    value_first_ = vs_.total;
    // The VUE: header, position, then the other outputs.
    vue_slots_ = 2;
    for (uint32_t o = 0; o < p_.outputs; ++o) {
      const TgsiSemantic sem = p_.output_semantic[o];
      if (sem != TgsiSemantic::Position && sem != TgsiSemantic::PointSize) ++vue_slots_;
    }
  } else {
    if (reads_position_xy_ && g_ >= Generation::Gen12_5) [[unlikely]]
      return fail(ShaderError::Unsupported, "POSITION.xy on Gen12.5 (the pixel position code is not in the document, see the status file)");
    FragmentPayloadRequest r;
    r.simd = kSimd;
    r.barycentric_modes = interpolates_ ? uint8_t(1u << static_cast<uint8_t>(Barycentric::PerspectivePixel)) : uint8_t(0);
    r.source_depth = reads_depth_;
    r.source_w = reads_w_;
    r.constant_registers = constant_registers_;
    r.inputs = setup_inputs_;
    const Optional<FragmentPayload> fs = fragment_payload(g_, r);
    if (!fs.has_value()) [[unlikely]]
      return fail(ShaderError::TooLarge, "the fragment payload does not fit");
    fs_request_ = r;
    fs_ = fs.value();
    constant_first_ = fs_.constants.first;
    value_first_ = fs_.total;
  }
  if (value_first_ > kValueEnd) [[unlikely]]
    return fail(ShaderError::TooLarge, "the payload leaves no registers for the program");
  highest_reg_ = static_cast<uint16_t>(value_first_ > 0 ? value_first_ - 1 : 0);
  return true;
}

bool Compiler::allocate() {
  // Values sorted by their first mention (insertion sort of at most kVregCount entries), then each takes the lowest register free over
  // its interval.
  List<uint16_t> order(allocator_);
  for (uint32_t id = 0; id < kVregCount; ++id) {
    if (vregs_[id].first == ~0u) continue;
    if (!order.push_back(static_cast<uint16_t>(id))) [[unlikely]]
      return fail(ShaderError::OutOfMemory, "out of memory");
  }
  ArrayView<uint16_t> ids = order.view();
  for (uint64_t i = 1; i < ids.size(); ++i) {
    const uint16_t x = ids[i];
    uint64_t j = i;
    while (j > 0 && vregs_[ids[j - 1]].first > vregs_[x].first) {
      ids[j] = ids[j - 1];
      --j;
    }
    ids[j] = x;
  }
  int64_t busy_until[kValueEnd];
  for (int64_t& b : busy_until) b = -1;
  for (const uint16_t id : ids) {
    VReg& v = vregs_[id];
    uint16_t r = value_first_;
    while (r < kValueEnd && busy_until[r] >= int64_t(v.first)) ++r;
    if (r >= kValueEnd) [[unlikely]]
      return fail(ShaderError::TooLarge, "more live values than registers (no spilling)");
    busy_until[r] = v.last;
    v.reg = r;
    highest_reg_ = r > highest_reg_ ? r : highest_reg_;
  }
  return true;
}

// --- operands --------------------------------------------------------------------------------------------------------------------------

bool Compiler::to_register(Operand& o) {
  if (o.file != RegFile::Immediate) return true;
  uint16_t r;
  if (!scratch(r)) [[unlikely]]
    return false;
  if (!emit(alu(Mnemonic::Mov, grf_dst(r, 0, o.type), o))) [[unlikely]]
    return false;
  o = grf(r, 0, o.type, kRow);
  return true;
}

// Applies the source modifiers by an integer MOV: the logic instructions take none.
bool Compiler::to_plain(Operand& o) {
  if (!to_register(o)) [[unlikely]]
    return false;
  if (!o.negate && !o.abs) return true;
  uint16_t r;
  if (!scratch(r)) [[unlikely]]
    return false;
  if (!emit(alu(Mnemonic::Mov, grf_dst(r, 0, Type::D), retyped(o, Type::D)))) [[unlikely]]
    return false;
  o = grf(r, 0, o.type, kRow);
  return true;
}

bool Compiler::value_operand(uint32_t id, Type type, Operand& out) {
  const uint16_t reg = vregs_[id].reg;
  if (reg == kNoReg) [[unlikely]]
    return fail(ShaderError::Unsupported, "internal: a value without a register");
  out = grf(reg, 0, type, kRow);
  return true;
}

bool Compiler::fetch(const TgsiSrc& s, uint32_t comp, Kind kind, Operand& out, bool flip_negate) {
  const uint32_t c = s.swizzle[comp & 3u];
  const Type type = kind_type(kind);
  const bool negate = s.negate != flip_negate;
  const bool abs = s.absolute;
  switch (s.file) {
    case TgsiFile::Imm: {
      uint32_t bits = immediate_bits(p_.immediates[s.index], c);
      if (kind == Kind::Float) {
        if (abs) bits &= 0x7FFFFFFFu;
        if (negate) bits ^= 0x80000000u;
      } else {
        if (abs && (bits >> 31)) bits = 0u - bits;
        if (negate) bits = 0u - bits;
      }
      out = immediate(type, bits);
      return true;
    }
    case TgsiFile::Temp:
      if (!value_operand(kTempBase + uint32_t(s.index) * 4u + c, type, out)) [[unlikely]]
        return false;
      break;
    case TgsiFile::Const:
      out = grf(static_cast<uint16_t>(constant_first_ + s.index / 2u), static_cast<uint8_t>((s.index % 2u) * 16u + c * 4u), type, kScalarRegion);
      break;
    case TgsiFile::In:
      if (fragment_) {
        if (!value_operand(kInBase + uint32_t(s.index) * 4u + c, type, out)) [[unlikely]]
          return false;
      } else {
        const TgsiSemantic sem = p_.input_semantic[s.index];
        uint32_t reg;
        if (sem == TgsiSemantic::VertexId) reg = vs_.attributes.first + sgv_element_ * 4u + vertex_id_component_;
        else if (sem == TgsiSemantic::Instance) reg = vs_.attributes.first + sgv_element_ * 4u + instance_id_component_;
        else reg = vs_.attributes.first + element_of_[s.index] * 4u + c;
        out = grf(static_cast<uint16_t>(reg), 0, type, kRow);
      }
      break;
    default:
      return fail(ShaderError::Parse, "bad source register file");
  }
  out.negate = negate;
  out.abs = abs;
  if (kind == Kind::Bits) return to_plain(out);
  return true;
}

// --- instructions ----------------------------------------------------------------------------------------------------------------------

// d = a * b + c (float). Gen11 and later: one three-source Align1 MAD (d = s0 + s1 * s2, every source a register). Gen8 and Gen9 have
// three-source instructions in Align16 only: a MUL into a temporary and an ADD.
bool Compiler::emit_mad(const Operand& d, Operand a, Operand b, Operand c) {
  if (!to_register(a) || !to_register(b)) [[unlikely]]
    return false;
  if (has_align1_three_source(g_)) {
    if (!to_register(c)) [[unlikely]]
      return false;
    Instruction mad;
    mad.op = Mnemonic::Mad;
    mad.exec_size = kSimd;
    mad.dst = d;
    mad.src[0] = c;
    mad.src[1] = a;
    mad.src[2] = b;
    return emit(mad);
  }
  uint16_t t;
  if (!scratch(t)) [[unlikely]]
    return false;
  if (!emit(alu(Mnemonic::Mul, grf_dst(t, 0, Type::F), a, b))) [[unlikely]]
    return false;
  if (c.file == RegFile::Immediate) return emit(alu(Mnemonic::Add, d, grf(t, 0, Type::F, kRow), c));
  return emit(alu(Mnemonic::Add, d, c, grf(t, 0, Type::F, kRow)));
}

// Saturation of what the instructions since `before` wrote to `d`: on the instruction itself when it is the only one and can saturate
// (a float ALU instruction that is not predicated; MATH cannot, 11.5 rule 4), else a MOV.sat.
bool Compiler::emit_saturate(uint64_t before, const Operand& d) {
  if (code_.count() == before + 1) {
    Instruction& last = code_[before];
    const Mnemonic op = last.op;
    const bool fusable = op == Mnemonic::Mov || op == Mnemonic::Add || op == Mnemonic::Mul || op == Mnemonic::Mad || op == Mnemonic::Sel ||
                         op == Mnemonic::Frc || op == Mnemonic::Rndd || op == Mnemonic::Rndu || op == Mnemonic::Rnde || op == Mnemonic::Rndz;
    if (fusable && last.pred_control == 0 && last.dst.type == Type::F && last.dst.nr == d.nr) {
      last.saturate = true;
      return true;
    }
  }
  Instruction mov = alu(Mnemonic::Mov, retyped(d, Type::F), retyped(as_source(d), Type::F));
  mov.saturate = true;
  return emit(mov);
}

// The high 32 bits of a 32 x 32 unsigned product from 16 x 16 products, which every part multiplies exactly (no MACH and no 32 x 32
// multiply needed, so Cherryview and Broxton need no rewrite): with a = ah:al and b = bh:bl,
// hi = ah*bh + (ah*bl >> 16) + (al*bh >> 16) + ((al*bl >> 16) + (ah*bl & 0xffff) + (al*bh & 0xffff)) >> 16.
bool Compiler::emit_umul_high(const Operand& d, Operand a, Operand b) {
  if (!to_register(a) || !to_register(b)) [[unlikely]]
    return false;
  uint16_t al, ah, bl, bh, ll, lh, hl, hh, t;
  if (!scratch(al) || !scratch(ah) || !scratch(bl) || !scratch(bh) || !scratch(ll) || !scratch(lh) || !scratch(hl) || !scratch(hh) ||
      !scratch(t)) [[unlikely]]
    return false;
  const auto D = [](uint16_t r) { return grf_dst(r, 0, Type::UD); };
  const auto S = [](uint16_t r) { return grf(r, 0, Type::UD, kRow); };
  const auto W = [](uint16_t r) { return grf(r, 0, Type::UW, Region{16, 8, 2}); };   // the low word of each dword
  const Operand mask = immediate(Type::UD, 0xFFFFu), sixteen = immediate(Type::UD, 16);
  const Instruction seq[] = {
      alu(Mnemonic::And, D(al), a, mask),       alu(Mnemonic::Shr, D(ah), a, sixteen),   alu(Mnemonic::And, D(bl), b, mask),
      alu(Mnemonic::Shr, D(bh), b, sixteen),    alu(Mnemonic::Mul, D(ll), S(al), W(bl)), alu(Mnemonic::Mul, D(lh), S(al), W(bh)),
      alu(Mnemonic::Mul, D(hl), S(ah), W(bl)),  alu(Mnemonic::Mul, D(hh), S(ah), W(bh)), alu(Mnemonic::Shr, D(ll), S(ll), sixteen),
      alu(Mnemonic::And, D(t), S(lh), mask),    alu(Mnemonic::Add, D(ll), S(ll), S(t)),  alu(Mnemonic::And, D(t), S(hl), mask),
      alu(Mnemonic::Add, D(ll), S(ll), S(t)),   alu(Mnemonic::Shr, D(ll), S(ll), sixteen), alu(Mnemonic::Shr, D(lh), S(lh), sixteen),
      alu(Mnemonic::Shr, D(hl), S(hl), sixteen), alu(Mnemonic::Add, D(hh), S(hh), S(lh)), alu(Mnemonic::Add, D(hh), S(hh), S(hl)),
      alu(Mnemonic::Add, d, S(hh), S(ll)),
  };
  for (const Instruction& i : seq)
    if (!emit(i)) [[unlikely]]
      return false;
  return true;
}

// One component of a component-wise operation into `d`.
bool Compiler::emit_component(const TgsiInst& in, uint32_t c, const Operand& d) {
  const TgsiSrc* s = in.src;
  Operand a, b, x;
  const Operand null_f = null_operand(Type::F), null_ud = null_operand(Type::UD);
  const Operand zero_f = immediate(Type::F, 0), zero_ud = immediate(Type::UD, 0);
  const auto two = [&](Mnemonic op, Kind k, uint8_t cond = 0) {
    if (!fetch_reg(s[0], c, k, a) || !fetch(s[1], c, k, b)) [[unlikely]]
      return false;
    Instruction i = alu(op, retyped(d, kind_type(k)), a, b);
    i.cond_modifier = cond;
    return emit(i);
  };
  const auto one = [&](Mnemonic op, Kind k, TgsiSrc src) {
    if (!fetch(src, c, k, a)) [[unlikely]]
      return false;
    if (op != Mnemonic::Mov && !to_register(a)) [[unlikely]]
      return false;
    return emit(alu(op, d, a));
  };
  const auto compare = [&](Kind k, uint8_t cond, bool float_result) {
    if (!fetch_reg(s[0], c, k, a) || !fetch(s[1], c, k, b)) [[unlikely]]
      return false;
    const Operand du = retyped(d, Type::UD);
    if (!emit(cmp(cond, du, a, b))) [[unlikely]]
      return false;
    return !float_result || emit(alu(Mnemonic::And, du, as_source(du), immediate(Type::UD, kFloatOne)));
  };
  switch (in.op) {
    case TgsiOp::Mov: return one(Mnemonic::Mov, Kind::Float, s[0]);
    case TgsiOp::Abs: {
      TgsiSrc t = s[0];
      t.absolute = true;
      t.negate = false;
      return one(Mnemonic::Mov, Kind::Float, t);
    }
    case TgsiOp::Neg: {
      TgsiSrc t = s[0];
      t.negate = !t.negate;
      return one(Mnemonic::Mov, Kind::Float, t);
    }
    case TgsiOp::Add: return two(Mnemonic::Add, Kind::Float);
    case TgsiOp::Sub:
      if (!fetch_reg(s[0], c, Kind::Float, a) || !fetch(s[1], c, Kind::Float, b, true)) [[unlikely]]
        return false;
      return emit(alu(Mnemonic::Add, d, a, b));
    case TgsiOp::Mul: return two(Mnemonic::Mul, Kind::Float);
    case TgsiOp::Max: return two(Mnemonic::Sel, Kind::Float, e::kConditionGe);
    case TgsiOp::Min: return two(Mnemonic::Sel, Kind::Float, e::kConditionLt);
    case TgsiOp::Mad:
      if (!fetch(s[0], c, Kind::Float, a) || !fetch(s[1], c, Kind::Float, b) || !fetch(s[2], c, Kind::Float, x)) [[unlikely]]
        return false;
      return emit_mad(d, a, b, x);
    case TgsiOp::Lrp: {
      // a * b + (1 - a) * c = a * (b - c) + c.
      Operand cc;
      if (!fetch(s[0], c, Kind::Float, a) || !fetch_reg(s[1], c, Kind::Float, b) || !fetch(s[2], c, Kind::Float, x) ||
          !fetch(s[2], c, Kind::Float, cc, true)) [[unlikely]]
        return false;
      uint16_t t;
      if (!scratch(t) || !emit(alu(Mnemonic::Add, grf_dst(t, 0, Type::F), b, cc))) [[unlikely]]
        return false;
      return emit_mad(d, a, grf(t, 0, Type::F, kRow), x);
    }
    case TgsiOp::Div:
      if (!fetch_reg(s[0], c, Kind::Float, a) || !fetch_reg(s[1], c, Kind::Float, b)) [[unlikely]]
        return false;
      if (g_ >= Generation::Gen12_5) {
        // Gen12.5 has no FDIV (6.6): a * (1 / b).
        uint16_t t;
        if (!scratch(t) || !emit(math(static_cast<uint8_t>(e::kMathInv), grf_dst(t, 0, Type::F), b))) [[unlikely]]
          return false;
        return emit(alu(Mnemonic::Mul, d, a, grf(t, 0, Type::F, kRow)));
      }
      return emit(math(static_cast<uint8_t>(e::kMathFdiv), d, a, b));
    case TgsiOp::Frc: return one(Mnemonic::Frc, Kind::Float, s[0]);
    case TgsiOp::Flr: return one(Mnemonic::Rndd, Kind::Float, s[0]);
    case TgsiOp::Trunc: return one(Mnemonic::Rndz, Kind::Float, s[0]);
    case TgsiOp::Round: return one(Mnemonic::Rnde, Kind::Float, s[0]);
    case TgsiOp::Ceil:
      if (opcode_of(g_, Mnemonic::Rndu).has_value()) return one(Mnemonic::Rndu, Kind::Float, s[0]);
      {
        // -floor(-x)
        TgsiSrc t = s[0];
        t.negate = !t.negate;
        if (!one(Mnemonic::Rndd, Kind::Float, t)) [[unlikely]]
          return false;
        Operand back = as_source(d);
        back.negate = true;
        return emit(alu(Mnemonic::Mov, d, back));
      }
    case TgsiOp::Ssg: {
      // (x != 0) ? copysign(1.0, x) : 0: the sign bit kept, 1.0's bits ORed in where x is not zero.
      if (!fetch(s[0], c, Kind::Float, a)) [[unlikely]]
        return false;
      uint16_t t;
      if (!scratch(t) || !emit(alu(Mnemonic::Mov, grf_dst(t, 0, Type::F), a))) [[unlikely]]
        return false;
      const Operand du = retyped(d, Type::UD);
      return emit(cmp(e::kConditionNz, null_f, grf(t, 0, Type::F, kRow), zero_f)) &&
             emit(alu(Mnemonic::And, du, grf(t, 0, Type::UD, kRow), immediate(Type::UD, 0x80000000u))) &&
             emit(predicated(alu(Mnemonic::Or, du, as_source(du), immediate(Type::UD, kFloatOne))));
    }
    case TgsiOp::Cmp:
      // src0 < 0 ? src1 : src2.
      if (!fetch_reg(s[0], c, Kind::Float, a) || !fetch_reg(s[1], c, Kind::Float, b) || !fetch(s[2], c, Kind::Float, x)) [[unlikely]]
        return false;
      return emit(cmp(e::kConditionLt, null_f, a, zero_f)) && emit(predicated(alu(Mnemonic::Sel, d, b, x)));
    case TgsiOp::Ucmp:
      if (!fetch_reg(s[0], c, Kind::Uint, a) || !fetch_reg(s[1], c, Kind::Uint, b) || !fetch(s[2], c, Kind::Uint, x)) [[unlikely]]
        return false;
      return emit(cmp(e::kConditionNz, null_ud, a, zero_ud)) && emit(predicated(alu(Mnemonic::Sel, retyped(d, Type::UD), b, x)));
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
    case TgsiOp::Umul: return two(Mnemonic::Mul, Kind::Uint);
    case TgsiOp::UmulHi:
      if (!fetch(s[0], c, Kind::Uint, a) || !fetch(s[1], c, Kind::Uint, b)) [[unlikely]]
        return false;
      return emit_umul_high(retyped(d, Type::UD), a, b);
    case TgsiOp::Umad: {
      if (!fetch_reg(s[0], c, Kind::Uint, a) || !fetch(s[1], c, Kind::Uint, b) || !fetch(s[2], c, Kind::Uint, x)) [[unlikely]]
        return false;
      uint16_t t;
      if (!scratch(t) || !emit(alu(Mnemonic::Mul, grf_dst(t, 0, Type::UD), a, b))) [[unlikely]]
        return false;
      return emit(alu(Mnemonic::Add, retyped(d, Type::UD), grf(t, 0, Type::UD, kRow), x));
    }
    case TgsiOp::Ineg: {
      TgsiSrc t = s[0];
      t.negate = !t.negate;
      if (!fetch(t, c, Kind::Int, a)) [[unlikely]]
        return false;
      return emit(alu(Mnemonic::Mov, retyped(d, Type::D), a));
    }
    case TgsiOp::Imax: return two(Mnemonic::Sel, Kind::Int, e::kConditionGe);
    case TgsiOp::Imin: return two(Mnemonic::Sel, Kind::Int, e::kConditionLt);
    case TgsiOp::Umax: return two(Mnemonic::Sel, Kind::Uint, e::kConditionGe);
    case TgsiOp::Umin: return two(Mnemonic::Sel, Kind::Uint, e::kConditionLt);
    case TgsiOp::And: return two(Mnemonic::And, Kind::Bits);
    case TgsiOp::Or: return two(Mnemonic::Or, Kind::Bits);
    case TgsiOp::Xor: return two(Mnemonic::Xor, Kind::Bits);
    case TgsiOp::Not:
      if (!fetch(s[0], c, Kind::Bits, a)) [[unlikely]]
        return false;
      return emit(alu(Mnemonic::Not, retyped(d, Type::UD), a));
    case TgsiOp::Shl: return two(Mnemonic::Shl, Kind::Bits);
    case TgsiOp::Ushr: return two(Mnemonic::Shr, Kind::Bits);
    case TgsiOp::Ishr:
      if (!fetch(s[0], c, Kind::Bits, a) || !fetch(s[1], c, Kind::Bits, b)) [[unlikely]]
        return false;
      return emit(alu(Mnemonic::Asr, retyped(d, Type::D), retyped(a, Type::D), b));
    case TgsiOp::F2i:
      if (!fetch(s[0], c, Kind::Float, a)) [[unlikely]]
        return false;
      return emit(alu(Mnemonic::Mov, retyped(d, Type::D), a));
    case TgsiOp::F2u:
      if (!fetch(s[0], c, Kind::Float, a)) [[unlikely]]
        return false;
      return emit(alu(Mnemonic::Mov, retyped(d, Type::UD), a));
    case TgsiOp::I2f:
      if (!fetch(s[0], c, Kind::Int, a)) [[unlikely]]
        return false;
      return emit(alu(Mnemonic::Mov, retyped(d, Type::F), a));
    case TgsiOp::U2f:
      if (!fetch(s[0], c, Kind::Uint, a)) [[unlikely]]
        return false;
      return emit(alu(Mnemonic::Mov, retyped(d, Type::F), a));
    default:
      return fail(ShaderError::Unsupported, "internal: not a component-wise operation");
  }
}

// The operations whose one result is replicated to every written component, into `t`.
bool Compiler::emit_scalar(const TgsiInst& in, const Operand& t) {
  Operand a, b;
  const auto unary = [&](uint32_t function, bool force_abs) {
    TgsiSrc src = in.src[0];
    if (force_abs) {
      src.absolute = true;
      src.negate = false;
    }
    if (!fetch_reg(src, 0, Kind::Float, a)) [[unlikely]]
      return false;
    return emit(math(static_cast<uint8_t>(function), t, a));
  };
  switch (in.op) {
    case TgsiOp::Rcp: return unary(e::kMathInv, false);
    case TgsiOp::Rsq: return unary(e::kMathRsq, true);    // TGSI: 1 / sqrt(|x|)
    case TgsiOp::Sqrt: return unary(e::kMathSqrt, false);
    case TgsiOp::Ex2: return unary(e::kMathExp, false);
    case TgsiOp::Lg2: return unary(e::kMathLog, false);
    case TgsiOp::Sin: return unary(e::kMathSin, false);
    case TgsiOp::Cos: return unary(e::kMathCos, false);
    case TgsiOp::Pow:
      if (!fetch_reg(in.src[0], 0, Kind::Float, a) || !fetch_reg(in.src[1], 0, Kind::Float, b)) [[unlikely]]
        return false;
      if (g_ >= Generation::Gen12_5) {
        // Gen12.5 has no POW (6.6): exp2(log2(a) * b), (the MATH functions of 6.6).
        const Operand ts = grf(t.nr, 0, Type::F, kRow);
        return emit(math(static_cast<uint8_t>(e::kMathLog), t, a)) && emit(alu(Mnemonic::Mul, t, ts, b)) &&
               emit(math(static_cast<uint8_t>(e::kMathExp), t, ts));
      }
      return emit(math(static_cast<uint8_t>(e::kMathPow), t, a, b));
    case TgsiOp::Dp2: case TgsiOp::Dp3: case TgsiOp::Dp4: {
      const uint32_t n = in.op == TgsiOp::Dp2 ? 2u : (in.op == TgsiOp::Dp3 ? 3u : 4u);
      if (!fetch_reg(in.src[0], 0, Kind::Float, a) || !fetch(in.src[1], 0, Kind::Float, b)) [[unlikely]]
        return false;
      if (!emit(alu(Mnemonic::Mul, t, a, b))) [[unlikely]]
        return false;
      for (uint32_t k = 1; k < n; ++k) {
        const uint16_t mark = scratch_next_;
        if (!fetch(in.src[0], k, Kind::Float, a) || !fetch(in.src[1], k, Kind::Float, b) || !emit_mad(t, a, b, as_source(t))) [[unlikely]]
          return false;
        scratch_next_ = mark;
      }
      return true;
    }
    default:
      return fail(ShaderError::Unsupported, "internal: not a scalar operation");
  }
}

// TEX, TXB, TXL (11.11.2): a SIMD8 sampler message without header, the coordinates in consecutive parameters from u (the array index of
// a 1D or 2D array follows its coordinates, in v or r; a cube array's in ai), bias or LOD from .w, the four colour vectors back.
bool Compiler::emit_texture(const TgsiInst& in) {
  const uint8_t target = p_.sampler_target[in.sampler];
  uint32_t coords = 2;
  switch (target) {
    case TgsiShader::kTarget1D: coords = 1; break;
    case TgsiShader::kTarget1DArray: case TgsiShader::kTarget2D: coords = 2; break;
    case TgsiShader::kTarget2DArray: case TgsiShader::kTarget3D: case TgsiShader::kTargetCube: coords = 3; break;
    case TgsiShader::kTargetCubeArray: coords = 4; break;
    default: return fail(ShaderError::Unsupported, "unknown texture target");
  }
  // Vertex shaders have no derivatives: TEX is sample_l with LOD 0 there (rule 3).
  const bool lod = in.op == TgsiOp::Txl || !fragment_;
  const uint8_t type = static_cast<uint8_t>(in.op == TgsiOp::Txb ? e::kSamplerMessageSampleBias : (lod ? e::kSamplerMessageSampleLod : e::kSamplerMessageSample));
  SamplerPayloadRequest req;
  req.type = type;
  req.simd = SamplerSimd::Simd8;
  req.cube_array = target == TgsiShader::kTargetCubeArray;
  req.array_2d = target == TgsiShader::kTarget2DArray;
  static constexpr SamplerParam kCoord[4] = {SamplerParam::U, SamplerParam::V, SamplerParam::R, SamplerParam::Ai};
  const auto coordinate_of = [&](SamplerParam p) -> uint32_t {
    for (uint32_t k = 0; k < coords; ++k)
      if (kCoord[k] == p) return k;
    return 4;
  };
  {
    // Every parameter up to the last one needed; the trailing optional ones are dropped (rule 1). From Gen7 on `parameters` counts the
    // slots of the message's row, not the coordinates.
    const Optional<SamplerPayload> full = sampler_payload(g_, req);
    if (!full.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, "no sampler payload layout");
    uint32_t needed = 0;
    for (uint32_t k = 0; k < full.value().count; ++k) {
      const SamplerParam p = full.value().slots[k].param;
      if (coordinate_of(p) < 4 || p == SamplerParam::Bias || p == SamplerParam::Lod) needed = k + 1;
    }
    req.parameters = static_cast<uint8_t>(needed);
  }
  const Optional<SamplerPayload> payload = sampler_payload(g_, req);
  if (!payload.has_value()) [[unlikely]]
    return fail(ShaderError::Unsupported, "no sampler payload layout");
  const SamplerPayload& pl = payload.value();
  uint16_t first, response;
  if (!scratch(first, pl.count) || !scratch(response, 4)) [[unlikely]]
    return false;
  for (uint32_t k = 0; k < pl.count; ++k) {
    const uint16_t mark = scratch_next_;
    const SamplerSlot slot = pl.slots[k];
    Operand v = immediate(Type::F, 0);
    const uint32_t coord = coordinate_of(slot.param);
    if (!slot.padding && coord < 4) {
      if (!fetch(in.src[0], coord, Kind::Float, v)) [[unlikely]]
        return false;
    } else if (!slot.padding && (slot.param == SamplerParam::Bias || slot.param == SamplerParam::Lod) && in.op != TgsiOp::Tex) {
      if (!fetch(in.src[0], 3, Kind::Float, v)) [[unlikely]]
        return false;
    }
    if (!emit(alu(Mnemonic::Mov, grf_dst(static_cast<uint16_t>(first + k), 0, Type::F), v))) [[unlikely]]
      return false;
    scratch_next_ = mark;
  }
  const Optional<uint8_t> rlen = sampler_response_length(g_, SamplerSimd::Simd8, false, 0, false);
  SamplerMessage m;
  m.type = type;
  m.simd = SamplerSimd::Simd8;
  m.binding_table_index = static_cast<uint8_t>(kShaderTextureBindingBase + in.sampler);
  m.sampler_index = in.sampler;
  m.mlen = pl.mlen;
  m.rlen = rlen.value_or(0);
  const Optional<Descriptor> desc = sampler_descriptor(g_, m);
  if (!rlen.has_value() || !desc.has_value()) [[unlikely]]
    return fail(ShaderError::Unsupported, "the sampler message does not fit its descriptor");
  SendRequest r;
  r.sfid = static_cast<uint8_t>(e::kSfidSampler);
  r.desc = desc.value();
  r.payload.src0 = grf(first, 0, Type::UD);
  r.response = grf_dst(response, 0, Type::UW);
  r.exec_size = kSimd;
  if (!emit(build_send(device_, r), "the sampler SEND does not encode")) [[unlikely]]
    return false;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!((in.dst.mask >> c) & 1u)) continue;
    const Operand d = dst_operand(dst_id(in.dst, c), Type::F);
    const uint64_t before = code_.count();
    if (!emit(alu(Mnemonic::Mov, d, grf(static_cast<uint16_t>(response + c), 0, Type::F, kRow)))) [[unlikely]]
      return false;
    if (in.dst.saturate && !emit_saturate(before, d)) [[unlikely]]
      return false;
  }
  return true;
}

// KILL and KILL_IF: f0.1 holds the pixels still alive (set from the dispatch mask by the prologue); the enabled channels that are killed
// clear their bit. The render target write is predicated on it.
bool Compiler::emit_kill(const TgsiInst& in) {
  const Operand null_ud = null_operand(Type::UD);
  if (in.op == TgsiOp::Kill) {
    // MOV.z f0.1 of a nonzero value: the enabled channels' bits become 0, disabled channels keep theirs.
    Instruction kill = alu(Mnemonic::Mov, null_ud, immediate(Type::UD, 1));
    kill.cond_modifier = static_cast<uint8_t>(e::kConditionZe);
    kill.flag_subnr = 1;
    return emit(kill);
  }
  // A channel dies where any component is below zero (NaN is not): the comparisons ORed into a mask, then the mask tested.
  uint16_t m, t;
  if (!scratch(m) || !scratch(t)) [[unlikely]]
    return false;
  for (uint32_t c = 0; c < 4; ++c) {
    const uint16_t mark = scratch_next_;
    Operand a;
    if (!fetch_reg(in.src[0], c, Kind::Float, a)) [[unlikely]]
      return false;
    const uint16_t into = c == 0 ? m : t;
    if (!emit(cmp(e::kConditionLt, grf_dst(into, 0, Type::UD), a, immediate(Type::F, 0)))) [[unlikely]]
      return false;
    if (c != 0 && !emit(alu(Mnemonic::Or, grf_dst(m, 0, Type::UD), grf(m, 0, Type::UD, kRow), grf(t, 0, Type::UD, kRow)))) [[unlikely]]
      return false;
    scratch_next_ = mark;
  }
  // (+f0.1) MOV.z.f0.1 null, mask: alive channels stay alive where the mask is zero.
  Instruction test = predicated(alu(Mnemonic::Mov, null_ud, grf(m, 0, Type::UD, kRow)), 1);
  test.cond_modifier = static_cast<uint8_t>(e::kConditionZe);
  return emit(test);
}

bool Compiler::emit_instruction(const TgsiInst& in) {
  line_ = in.line;
  scratch_next_ = kScratchFirst;
  const Operand null_f = null_operand(Type::F);
  switch (in.op) {
    case TgsiOp::End: return true;
    case TgsiOp::If: case TgsiOp::Uif: {
      const bool integer = in.op == TgsiOp::Uif;
      Operand a;
      if (!fetch_reg(in.src[0], 0, integer ? Kind::Uint : Kind::Float, a)) [[unlikely]]
        return false;
      if (!emit(cmp(e::kConditionNz, integer ? null_operand(Type::UD) : null_f, a, immediate(integer ? Type::UD : Type::F, 0)))) [[unlikely]]
        return false;
      Instruction i;
      i.op = Mnemonic::If;
      i.exec_size = kSimd;
      return emit(predicated(i));
    }
    case TgsiOp::Else: case TgsiOp::EndIf: {
      Instruction i;
      i.op = in.op == TgsiOp::Else ? Mnemonic::Else : Mnemonic::Endif;
      i.exec_size = kSimd;
      return emit(i);
    }
    case TgsiOp::Kill: case TgsiOp::KillIf: return emit_kill(in);
    case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: return emit_texture(in);
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Sin: case TgsiOp::Cos:
    case TgsiOp::Pow: case TgsiOp::Dp2: case TgsiOp::Dp3: case TgsiOp::Dp4: {
      uint16_t t;
      if (!scratch(t) || !emit_scalar(in, grf_dst(t, 0, Type::F))) [[unlikely]]
        return false;
      for (uint32_t c = 0; c < 4; ++c) {
        if (!((in.dst.mask >> c) & 1u)) continue;
        const Operand d = dst_operand(dst_id(in.dst, c), Type::F);
        const uint64_t before = code_.count();
        if (!emit(alu(Mnemonic::Mov, d, grf(t, 0, Type::F, kRow)))) [[unlikely]]
          return false;
        if (in.dst.saturate && !emit_saturate(before, d)) [[unlikely]]
          return false;
      }
      return true;
    }
    case TgsiOp::Xpd: {
      // x = a.y b.z - a.z b.y, y = a.z b.x - a.x b.z, z = a.x b.y - a.y b.x, w = 1.
      static constexpr uint8_t kL[3] = {1, 2, 0}, kR[3] = {2, 0, 1};
      uint16_t t;
      if (!scratch(t, 3)) [[unlikely]]
        return false;
      for (uint32_t c = 0; c < 3; ++c) {
        if (!((in.dst.mask >> c) & 1u)) continue;
        const uint16_t mark = scratch_next_;
        const Operand tc = grf_dst(static_cast<uint16_t>(t + c), 0, Type::F);
        Operand a, b;
        if (!fetch_reg(in.src[0], kR[c], Kind::Float, a) || !fetch(in.src[1], kL[c], Kind::Float, b) || !emit(alu(Mnemonic::Mul, tc, a, b)))
          [[unlikely]]
          return false;
        Operand minus = as_source(tc);
        minus.negate = true;
        if (!fetch(in.src[0], kL[c], Kind::Float, a) || !fetch(in.src[1], kR[c], Kind::Float, b) || !emit_mad(tc, a, b, minus)) [[unlikely]]
          return false;
        scratch_next_ = mark;
      }
      for (uint32_t c = 0; c < 4; ++c) {
        if (!((in.dst.mask >> c) & 1u)) continue;
        const Operand d = dst_operand(dst_id(in.dst, c), Type::F);
        const Operand v = c == 3 ? immediate(Type::F, kFloatOne) : grf(static_cast<uint16_t>(t + c), 0, Type::F, kRow);
        const uint64_t before = code_.count();
        if (!emit(alu(Mnemonic::Mov, d, v))) [[unlikely]]
          return false;
        if (in.dst.saturate && !emit_saturate(before, d)) [[unlikely]]
          return false;
      }
      return true;
    }
    default:
      break;
  }
  // Component-wise. A destination that is also a source is computed into temporaries first, so that a later component still reads the
  // old value of an earlier one.
  bool alias = false;
  for (uint32_t s = 0; s < in.src_count && s < 3; ++s)
    alias = alias || (in.src[s].file == in.dst.file && in.src[s].index == in.dst.index && in.dst.file == TgsiFile::Temp);
  uint16_t results = 0;
  if (alias && !scratch(results, 4)) [[unlikely]]
    return false;
  const Type result_type = is_integer_op(in.op) ? Type::UD : Type::F;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!((in.dst.mask >> c) & 1u)) continue;
    const uint16_t mark = scratch_next_;
    const Operand d = alias ? grf_dst(static_cast<uint16_t>(results + c), 0, result_type) : dst_operand(dst_id(in.dst, c), result_type);
    const uint64_t before = code_.count();
    if (!emit_component(in, c, d)) [[unlikely]]
      return false;
    if (in.dst.saturate && !alias && !emit_saturate(before, d)) [[unlikely]]
      return false;
    scratch_next_ = mark;
  }
  if (!alias) return true;
  for (uint32_t c = 0; c < 4; ++c) {
    if (!((in.dst.mask >> c) & 1u)) continue;
    Instruction mov = alu(Mnemonic::Mov, dst_operand(dst_id(in.dst, c), result_type), grf(static_cast<uint16_t>(results + c), 0, result_type, kRow));
    mov.saturate = in.dst.saturate;
    if (!emit(mov)) [[unlikely]]
      return false;
  }
  return true;
}

// --- prologue and epilogue -------------------------------------------------------------------------------------------------------------

bool Compiler::emit_prologue() {
  scratch_next_ = kScratchFirst;
  if (!fragment_) return true;
  if (kills_) {
    // f0.1 = the dispatched pixel mask (r1 DW7 bits 15:0).
    const Optional<PayloadField> mask = subspan_field(g_, SubspanField::PixelMask, 1);
    if (!mask.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, "no pixel mask field");
    Instruction mov = alu(Mnemonic::Mov, arf_reg(arf::kFlag0, 2, Type::UW),
                          grf(mask.value().reg, static_cast<uint8_t>(mask.value().dword * 4u + mask.value().low / 8u), Type::UW, kScalarRegion));
    mov.dst.hstride = 1;
    mov.exec_size = 1;
    mov.no_mask = true;
    if (!emit(mov)) [[unlikely]]
      return false;
  }
  for (uint32_t i = 0; i < p_.inputs; ++i) {
    if (!input_read_[i]) continue;
    const TgsiSemantic sem = p_.input_semantic[i];
    for (uint32_t c = 0; c < 4; ++c) {
      if (!((input_read_[i] >> c) & 1u)) continue;
      scratch_next_ = kScratchFirst;
      const Operand d = dst_operand(kInBase + i * 4u + c, Type::F);
      if (sem == TgsiSemantic::Face) {
        if (c != 0) {
          if (!emit(alu(Mnemonic::Mov, d, immediate(Type::F, c == 3 ? kFloatOne : 0u)))) [[unlikely]]
            return false;
          continue;
        }
        // +1 front facing, -1 back facing.
        const Optional<PayloadField> back = subspan_field(g_, SubspanField::BackFacing, 1);
        if (!back.has_value()) [[unlikely]]
          return fail(ShaderError::Unsupported, "no back-facing field");
        Instruction test = alu(Mnemonic::And, null_operand(Type::UD), grf(back.value().reg, static_cast<uint8_t>(back.value().dword * 4u), Type::UD, kScalarRegion),
                               immediate(Type::UD, back.value().mask()));
        test.cond_modifier = static_cast<uint8_t>(e::kConditionNz);
        if (!emit(test) || !emit(alu(Mnemonic::Mov, d, immediate(Type::F, kFloatOne))) ||
            !emit(predicated(alu(Mnemonic::Mov, d, immediate(Type::F, kFloatMinusOne))))) [[unlikely]]
          return false;
        continue;
      }
      if (sem == TgsiSemantic::Position) {
        if (c == 2) {
          if (!emit(alu(Mnemonic::Mov, d, grf(fs_.source_depth[0].first, 0, Type::F, kRow)))) [[unlikely]]
            return false;
        } else if (c == 3) {
          // 1 / W of the source W register (the clip-space W interpolated per pixel).
          if (!emit(math(static_cast<uint8_t>(e::kMathInv), d, grf(fs_.source_w[0].first, 0, Type::F, kRow)))) [[unlikely]]
            return false;
        } else {
          uint16_t xy;
          if (!scratch(xy, 2)) [[unlikely]]
            return false;
          if (!emit(pixel_position_code(device_, 1, 0, grf_dst(xy, 0, Type::UW), grf_dst(static_cast<uint16_t>(xy + 1), 0, Type::UW)),
                    "the pixel position code does not encode")) [[unlikely]]
            return false;
          if (!emit(alu(Mnemonic::Mov, d, grf(static_cast<uint16_t>(xy + c), 0, Type::UW, kRow))) ||
              !emit(alu(Mnemonic::Add, d, as_source(d), immediate(Type::F, kFloatHalf)))) [[unlikely]]
            return false;
        }
        continue;
      }
      const Optional<SetupLocation> setup = fragment_setup_location(g_, fs_request_, fs_, setup_of_[i], c);
      if (!setup.has_value()) [[unlikely]]
        return fail(ShaderError::Unsupported, "no setup data location");
      if (p_.input_flat[i]) {
        if (!emit(flat_input_code(device_, d, setup.value()), "the flat input code does not encode")) [[unlikely]]
          return false;
      } else {
        const uint16_t bary = fs_.barycentric[static_cast<uint8_t>(Barycentric::PerspectivePixel)][0].first;
        if (!emit(interpolate_code(device_, d, setup.value(), bary), "the interpolation code does not encode")) [[unlikely]]
          return false;
      }
    }
  }
  return true;
}

// The VUE in SIMD8 URB writes (11.11.4): r112 the handles (r1), then four registers per slot; parts of at most three slots, the last
// with EOT.
bool Compiler::emit_vertex_epilogue() {
  // Slot -> output (kNone: zeros); the header's W from PSIZE.
  uint32_t slot_output[TgsiShader::kMaxOutputs + 2];
  for (uint32_t& s : slot_output) s = st::kNone;
  uint32_t point_size = st::kNone;
  uint32_t next = 2;
  for (uint32_t o = 0; o < p_.outputs; ++o) {
    const TgsiSemantic sem = p_.output_semantic[o];
    if (sem == TgsiSemantic::Position) slot_output[vue_position_slot(g_)] = o;
    else if (sem == TgsiSemantic::PointSize) point_size = o;
    else slot_output[next++] = o;
  }
  const uint32_t parts = urb_simd8_write_part_count(vue_slots_, false, false);
  for (uint32_t part = 0; part < parts; ++part) {
    scratch_next_ = kScratchFirst;
    const Optional<UrbWritePart> wp = urb_simd8_write_part(vue_slots_, 0, false, false, part);
    if (!wp.has_value()) [[unlikely]]
      return fail(ShaderError::TooLarge, "the VUE does not fit the URB writes");
    const UrbWritePart& w = wp.value();
    uint16_t base;
    if (!scratch(base, static_cast<uint16_t>(1u + 4u * w.count))) [[unlikely]]
      return false;
    Instruction handles = alu(Mnemonic::Mov, grf_dst(base, 0, Type::UD), grf(vs_.urb_handles.first, 0, Type::UD, kRow));
    handles.no_mask = true;
    if (!emit(handles)) [[unlikely]]
      return false;
    for (uint32_t k = 0; k < w.count; ++k) {
      const uint32_t slot = w.first + k;
      for (uint32_t c = 0; c < 4; ++c) {
        Operand v = immediate(Type::F, 0);
        if (slot == 0) {
          if (c == 3 && point_size != st::kNone && (output_written_[point_size] & 1u) && !value_operand(kOutBase + point_size * 4u, Type::F, v))
            [[unlikely]]
            return false;
        } else {
          const uint32_t o = slot_output[slot];
          if (o != st::kNone && ((output_written_[o] >> c) & 1u) && !value_operand(kOutBase + o * 4u + c, Type::F, v)) [[unlikely]]
            return false;
        }
        if (!emit(alu(Mnemonic::Mov, grf_dst(static_cast<uint16_t>(base + 1 + 4 * k + c), 0, Type::F), v))) [[unlikely]]
          return false;
      }
    }
    UrbSimd8Message m;
    m.op = UrbSimd8Op::Write;
    m.global_offset = w.global_offset;
    m.slots = w.count;
    const Optional<Descriptor> desc = urb_simd8_descriptor(g_, m);
    if (!desc.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, "the URB write does not fit its descriptor");
    SendRequest r;
    r.sfid = static_cast<uint8_t>(e::kSfidUrb);
    r.desc = desc.value();
    r.payload.src0 = grf(base, 0, Type::UD);
    r.exec_size = kSimd;
    r.eot = w.last;
    if (!emit(build_send(device_, r), "the URB write does not encode")) [[unlikely]]
      return false;
  }
  return true;
}

// One render target write. On Gen11 the render target index sits in extended descriptor bits 15:12 (11.11.3), which the immediate
// extended descriptor of SENDS cannot hold (it stores bits 31:16 and the length, 11.10.3): a write to a target other than 0 takes the
// extended descriptor from a0.2 instead, with the SFID in its bits 3:0 (11.10.3, register extended descriptor). From Gen12 the SEND
// encoding holds those bits.
bool Compiler::emit_render_target_send(const RenderTargetSend& s) {
  if (g_ != Generation::Gen11 || s.write.render_target_index == 0)
    return emit(build_render_target_write(device_, s), "the render target write does not encode");
  RenderTargetSend probe = s;
  probe.write.render_target_index = 0;
  const Optional<Instruction> base = build_render_target_write(device_, probe);
  const Optional<uint32_t> ex = render_target_write_ex_bits(g_, s.write);
  if (!base.has_value() || !ex.has_value()) [[unlikely]]
    return fail(ShaderError::Unsupported, "the render target write does not encode");
  Instruction send = base.value();
  const bool conditional = send.op == Mnemonic::Sendc || send.op == Mnemonic::Sendsc;
  send.op = conditional ? Mnemonic::Sendsc : Mnemonic::Sends;
  // The canonical split-send operands (no second block; no source types or regions).
  send.src[1] = null_operand(Type::UD);
  for (uint32_t i = 0; i < 2; ++i) {
    send.src[i].type = Type::UD;
    send.src[i].region = Region{};
    send.src[i].hstride = 1;
  }
  send.dst.region = Region{};
  send.send.ex_desc = 0;
  send.send.ex_desc_is_reg = true;
  send.send.ex_desc_subnr = 8;
  Operand a0 = grf_dst(0, 8, Type::UD);
  a0.file = RegFile::Arf;
  a0.nr = arf::kAddress;
  Instruction load = alu(Mnemonic::Mov, a0, immediate(Type::UD, ex.value() | send.send.sfid));
  load.exec_size = 1;
  load.no_mask = true;
  if (!emit(load)) [[unlikely]]
    return false;
  return emit(if_encodable(device_, send), "the render target write does not encode");
}

// The render target writes (11.11.3): one per colour target, SIMD8 single source, the last with "last render target" and EOT; a null
// render target write when the shader writes no colour; the computed depth in each; predicated on the live-pixel flag when it kills
// (Gen11 and later, and Gen8 to Gen10 without a header), or the flag in the header's pixel mask.
bool Compiler::emit_fragment_epilogue() {
  // Target -> output.
  uint32_t color_of[kMaxColorTargets];
  for (uint32_t& c : color_of) c = st::kNone;
  uint32_t depth = st::kNone;
  const uint32_t targets = options_.color_targets < kMaxColorTargets ? options_.color_targets : kMaxColorTargets;
  for (uint32_t o = 0; o < p_.outputs; ++o) {
    const TgsiSemantic sem = p_.output_semantic[o];
    if (sem == TgsiSemantic::Position) {
      depth = o;
      continue;
    }
    const uint32_t index = p_.output_semantic_index[o];
    if (p_.color0_writes_all_cbufs && index == 0) {
      for (uint32_t t = 0; t < targets; ++t) color_of[t] = o;
    } else if (index < targets) {
      color_of[index] = o;
    }
  }
  const bool writes_depth = depth != st::kNone && ((output_written_[depth] >> 2) & 1u);
  // The targets the shader has a colour for, in order; none: one null render target write ends the thread.
  uint8_t order[kMaxColorTargets];
  uint32_t writes = 0;
  for (uint32_t t = 0; t < targets; ++t)
    if (color_of[t] != st::kNone) {
      order[writes++] = static_cast<uint8_t>(t);
      rt_mask_ |= 1u << t;
    }
  if (writes == 0) order[0] = 0;
  const uint32_t sends = writes ? writes : 1;
  for (uint32_t n = 0; n < sends; ++n) {
    scratch_next_ = kScratchFirst;
    const uint32_t t = order[n];
    const bool last = n + 1 == sends;
    RenderTargetWrite w;
    w.subtype = RtWriteSubtype::Simd8;
    w.binding_table_index = static_cast<uint8_t>(t);
    w.render_target_index = static_cast<uint8_t>(t);
    w.last_render_target = last;
    w.source_depth = writes_depth;
    w.null_render_target = writes == 0;
    w.discards = kills_;
    // Gen6 to Gen10 also need the header for any write when the pipeline has more than one render target (11.11.3 payload table).
    w.header = render_target_write_needs_header(g_, w) || (g_ < Generation::Gen11 && targets > 1);
    const Optional<RtPayload> payload = render_target_payload(g_, w);
    if (!payload.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, "no render target payload");
    const RtPayload& pl = payload.value();
    w.mlen = pl.mlen;
    uint16_t base;
    if (!scratch(base, pl.mlen)) [[unlikely]]
      return false;
    uint16_t at = base;
    const uint32_t o = color_of[t];
    for (uint32_t k = 0; k < pl.count; ++k) {
      const RtPayloadItem item = pl.items[k];
      if (item == RtPayloadItem::Header) {
        if (!emit(render_target_header_code(device_, grf_dst(at, 0, Type::UD), w, arf_reg(arf::kFlag0, 2, Type::UW)),
                  "the render target header code does not encode")) [[unlikely]]
          return false;
      } else {
        uint32_t id = st::kNone;
        if (item >= RtPayloadItem::Red && item <= RtPayloadItem::Alpha && o != st::kNone) {
          const uint32_t c = static_cast<uint32_t>(item) - static_cast<uint32_t>(RtPayloadItem::Red);
          if ((output_written_[o] >> c) & 1u) id = kOutBase + o * 4u + c;
        } else if (item == RtPayloadItem::SourceDepth) {
          id = kOutBase + depth * 4u + 2u;
        }
        Operand v = immediate(Type::F, 0);
        if (id != st::kNone && !value_operand(id, Type::F, v)) [[unlikely]]
          return false;
        if (!emit(alu(Mnemonic::Mov, grf_dst(at, 0, Type::F), v))) [[unlikely]]
          return false;
      }
      at = static_cast<uint16_t>(at + pl.registers[k]);
    }
    RenderTargetSend s;
    s.write = w;
    s.payload.src0 = grf(base, 0, Type::UD);
    s.exec_size = kSimd;
    s.eot = last;
    s.predicated = kills_ && !w.header;
    s.flag_subnr = 1;
    if (!emit_render_target_send(s)) [[unlikely]]
      return false;
  }
  return true;
}

// --- assembly and metadata -------------------------------------------------------------------------------------------------------------

bool Compiler::finish() {
  KernelBuilder builder(allocator_, device_);
  if (!builder.emit(code_.view())) [[unlikely]]
    return fail(ShaderError::OutOfMemory, "out of memory");
  AssembleOptions options;
  options.workaround.dispatch_width = kSimd;
  options.workaround.scratch_first = kWaScratchFirst;
  options.workaround.scratch_count = kWaScratchCount;
  options.workaround.scratch_flag_available = true;   // f1.0: the program uses f0.0 and f0.1 only
  options.compaction.compact = config_.compaction;
  AssembledKernel kernel(allocator_);
  const AssembleStatus status = builder.assemble(options, kernel);
  if (status == AssembleStatus::OutOfMemory) [[unlikely]]
    return fail(ShaderError::OutOfMemory, "out of memory");
  if (status != AssembleStatus::Ok) [[unlikely]]
    return fail(ShaderError::Unsupported, assemble_status_name(status), 0);
  // The code is checked against the rules of sections 6 and 11 before it leaves: a violation is a code generator error.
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
  m.stage = fragment_ ? ShaderBackendStage::Fragment : ShaderBackendStage::Vertex;
  m.code_bytes = kernel.bytes();
  m.code_alignment = 64;   // section 10: kernels start on 64-byte boundaries
  m.input_count = p_.inputs;
  for (uint32_t i = 0; i < p_.inputs && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    gpu::ShaderLink& l = m.inputs[i];
    l.semantic = p_.input_semantic[i];
    l.semantic_index = p_.input_semantic_index[i];
    l.flat = p_.input_flat[i];
    const uint32_t loc = fragment_ ? setup_of_[i] : element_of_[i];
    l.location = loc == st::kNone ? gpu::ShaderLink::kNoLocation : static_cast<uint16_t>(loc);
  }
  m.output_count = p_.outputs;
  uint32_t slot = 2;
  for (uint32_t o = 0; o < p_.outputs && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
    gpu::ShaderLink& l = m.outputs[o];
    l.semantic = p_.output_semantic[o];
    l.semantic_index = p_.output_semantic_index[o];
    if (fragment_) {
      if (l.semantic == TgsiSemantic::Color && l.semantic_index < kMaxColorTargets && ((rt_mask_ >> l.semantic_index) & 1u))
        l.location = l.semantic_index;
    } else if (l.semantic != TgsiSemantic::Position && l.semantic != TgsiSemantic::PointSize) {
      l.location = static_cast<uint16_t>(slot++);
    }
  }
  m.attributes_used = attributes_used_;
  m.samplers_used = samplers_used_;
  m.color_outputs = rt_mask_;
  m.constant_rows = constant_rows_;
  m.uniform_count = 0;
  m.discards = kills_;
  bool writes_depth = false;
  for (uint32_t o = 0; o < p_.outputs; ++o)
    writes_depth = writes_depth || (fragment_ && p_.output_semantic[o] == TgsiSemantic::Position && ((output_written_[o] >> 2) & 1u));
  m.writes_depth = writes_depth;
  uint32_t* t = m.target;
  for (uint32_t k = 0; k < gpu::ShaderMetadata::kTargetWords; ++k) t[k] = 0;
  t[st::kGeneration] = static_cast<uint32_t>(g_);
  t[st::kDispatchSimd] = kSimd;
  uint32_t used = highest_reg_ + 1u;
  used = used < kScratchEnd ? kScratchEnd : used;   // the temporaries and the EOT payload
  t[st::kRegistersUsed] = used;
  t[st::kConstantStart] = constant_first_;
  t[st::kConstantRegisters] = constant_registers_;
  t[st::kTextureBindingBase] = kShaderTextureBindingBase;
  t[st::kPrefetchPadding] = kInstructionPrefetchBytes;
  t[st::kPayloadRegisters] = value_first_;
  t[st::kSgvElement] = sgv_element_;
  t[st::kVertexIdComponent] = vertex_id_component_;
  t[st::kInstanceIdComponent] = instance_id_component_;
  if (!fragment_) {
    t[st::kInputStart] = vs_.attributes.first;
    t[st::kInputRegisters] = vs_.attributes.count;
    t[st::kVertexElements] = elements_;
    t[st::kVueSlots] = vue_slots_;
  } else {
    t[st::kInputStart] = fs_.setup.first;
    t[st::kInputRegisters] = fs_.setup.count;
    t[st::kBarycentricModes] = fs_request_.barycentric_modes;
    t[st::kSourceDepth] = fs_request_.source_depth;
    t[st::kSourceW] = fs_request_.source_w;
    t[st::kSetupInputs] = setup_inputs_;
    t[st::kRenderTargetMask] = rt_mask_;
    t[st::kKills] = kills_;
    t[st::kComputedDepth] = writes_depth;
  }
  return true;
}

ShaderError Compiler::run() {
  if (!scan() || !layout() || !allocate() || !emit_prologue()) return error_;
  for (const TgsiInst& in : p_.instructions)
    if (!emit_instruction(in)) return error_;
  line_ = 0;
  const bool ok = fragment_ ? emit_fragment_epilogue() : emit_vertex_epilogue();
  if (!ok || !finish()) return error_;
  return ShaderError::None;
}

}  // namespace

bool shader_backend_supports(Generation g) { return g >= Generation::Gen8 && g <= Generation::Gen12_5; }

const char* IntelEuShaderBackend::name() const { return kNames[static_cast<uint8_t>(device_.generation) % kGenerationCount]; }

bool IntelEuShaderBackend::supports(gpu::ShaderBackendStage stage) const {
  return shader_backend_supports(device_.generation) && (stage == ShaderBackendStage::Vertex || stage == ShaderBackendStage::Fragment);
}

gpu::ShaderError IntelEuShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  out.message = "";
  out.line = 0;
  if (!supports(source.stage)) [[unlikely]] {
    out.message = shader_backend_supports(device_.generation) ? "only vertex and fragment shaders" : "no code generator for this generation";
    return ShaderError::BadArgument;
  }
  if (!options.standalone) [[unlikely]] {
    out.message = "an EU kernel always ends with its URB or render target write (no partial programs)";
    return ShaderError::Unsupported;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (!program) [[unlikely]]
    return error;
  Compiler compiler(allocator_, device_, config_, *program, options, out);
  return compiler.run();
}

}  // namespace hardware::intel_eu
