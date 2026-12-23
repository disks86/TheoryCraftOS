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

// The TGSI to EU code generator (checklist items K2a, K2c, K3b). The steps of section 18 in order: the program is checked and scanned
// (registers mentioned, inputs read, kills, IF nesting), the thread payload is laid out from the enables the scan found (11.12), every TGSI
// register component gets a value of the thread's SIMD width by a linear scan over the program (TGSI has no loops, so control only moves
// forward and an interval from the first to the last mention of a value is safe; a value that finds no register lives in scratch space),
// the prologue interpolates the fragment inputs, every TGSI instruction becomes a few Align1 instructions of the dispatch width, the
// epilogue writes the VUE or the render targets with EOT, instructions wider than an operand may be are split into halves, and the kernel
// builder runs the workarounds, the flow control linker, the scoreboard and compaction. The result is checked with the unit's validator
// before it is handed out.
//
// Registers (S = registers per value: 1, 2 or 4): the payload from r0, the values after it up to the workaround registers, four registers
// for the workaround pass, then 16 x S registers up to the last register (r127; on Xe3 and later the last of the kernel's register count)
// for per-instruction temporaries, fills of spilled values and message payloads. The message of every epilogue SEND is placed at the top,
// so the EOT payload lies in the last 16 registers as section 11.10.1 rule 4 asks.
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuDataPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFragmentPayload.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuKernelImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLegacyMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuPayload.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuRenderTarget.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSampler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuShaderBackendInternal.hpp"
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

constexpr uint16_t kNoReg = 0xFFFF, kNoSlot = 0xFFFF;
constexpr uint16_t kMinRegs = 128;         // the code generator needs r0 to r127
constexpr uint16_t kMaxRegs = 256;         // Xe3 and later: up to 256 registers per thread
constexpr uint16_t kWaCount = 4;           // the workaround pass needs at most four registers (the SIMD16 dword multiply)
constexpr uint16_t kTempValues = 16;       // per-instruction temporaries, in values
constexpr uint32_t kTempBase = 0, kOutBase = TgsiShader::kMaxTemps * 4, kInBase = kOutBase + TgsiShader::kMaxOutputs * 4;
constexpr uint32_t kVregCount = kInBase + TgsiShader::kMaxInputs * 4;
constexpr uint32_t kMaxColorTargets = 8;
constexpr uint32_t kFloatOne = 0x3f800000u, kFloatMinusOne = 0xbf800000u, kFloatHalf = 0x3f000000u;
constexpr uint8_t kConditionRoundIncrement = 7;   // R (6.5), Gen4 and Gen5 only
constexpr uint8_t kStatelessNonCoherent = 253;   // the binding table index of scratch through stateless messages (11.11.6 notes)
constexpr Region kRow{8, 8, 1};

using shader_detail::immediate_bits;
using shader_detail::is_integer_op;

// How an operation reads its sources: as floats (modifiers are float sign operations), as signed or unsigned integers (modifiers are
// integer negate and absolute value), or as bits for the logic operations, whose sources take no modifiers (on Gen8 and later a negate
// there means NOT, 11.4) so a TGSI modifier is applied by an integer MOV first.
enum class Kind : uint8_t { Float, Int, Uint, Bits };

Type kind_type(Kind k) { return k == Kind::Float ? Type::F : (k == Kind::Int ? Type::D : Type::UD); }

constexpr const char* kNames[kGenerationCount] = {
    "Intel EU Gen4 (965)", "Intel EU G45 (GM45, G45)", "Intel EU Gen5 (Ironlake)", "Intel EU Gen6 (Sandy Bridge)",
    "Intel EU Gen7 (Ivy Bridge, Bay Trail)", "Intel EU Gen7.5 (Haswell)", "Intel EU Gen8 (Broadwell, Cherryview)",
    "Intel EU Gen9 (Skylake to Comet Lake)", "Intel EU Gen11 (Ice Lake)", "Intel EU Gen12 (Tiger Lake to Raptor Lake)",
    "Intel EU Gen12.5 (Alchemist, Meteor Lake)", "Intel EU Xe2 (Lunar Lake, Battlemage)", "Intel EU Xe3 (Panther Lake)",
    "Intel EU Xe3P"};

// A GRF operand moved by `bytes` (the register size `grf`): the same region from a later element.
Operand moved(Operand o, uint32_t bytes, uint32_t grf) {
  const uint32_t at = uint32_t(o.subnr) + bytes;
  o.nr = static_cast<uint16_t>(o.nr + at / grf);
  o.subnr = static_cast<uint8_t>(at % grf);
  return o;
}
// The source operand as seen from channel `c` on (6.1: element row c / width, column c % width). Immediates, ARF operands and scalars
// stay as they are.
Operand source_part(const Operand& o, uint32_t c, uint32_t grf) {
  if (o.file != RegFile::Grf || o.indirect) return o;
  const uint32_t w = o.region.width ? o.region.width : 1u;
  const uint32_t elements = (c / w) * o.region.vstride + (c % w) * o.region.hstride;
  return moved(o, elements * type_size(o.type), grf);
}
// The destination operand from channel `c` on (element c x stride).
Operand destination_part(const Operand& o, uint32_t c, uint32_t grf) {
  if (o.file != RegFile::Grf || o.indirect) return o;
  return moved(o, c * (o.hstride ? o.hstride : 1u) * type_size(o.type), grf);
}

struct VReg {
  uint32_t first = ~0u, last = 0;
  uint16_t reg = kNoReg;     // the first of the value's registers
  uint16_t slot = kNoSlot;   // a spilled value: its scratch slot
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

  // --- widths ---
  [[nodiscard]] bool choose_width();
  bool xe2() const { return g_ >= Generation::Xe2; }
  // Messages per SIMD32 operation before Xe2 (two SIMD16 halves); one otherwise.
  uint32_t message_halves() const { return simd_ == 32 && !xe2() ? 2u : 1u; }
  uint8_t message_width() const { return static_cast<uint8_t>(simd_ / message_halves()); }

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
  [[nodiscard]] bool emit(const Optional<InstructionSequence>& seq, const char* what, uint8_t channel_offset = 0) {
    if (!seq.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, what);
    for (Instruction i : seq.value().view()) {
      i.channel_offset = static_cast<uint8_t>(i.channel_offset + channel_offset);
      if (!emit(i)) [[unlikely]]
        return false;
    }
    return true;
  }
  void reset_temps() {
    scratch_next_ = temp_first_;
    scratch_end_ = reg_end_;
  }
  // `count` registers of the temporary area.
  [[nodiscard]] bool temp_regs(uint16_t& reg, uint32_t count) {
    if (count > uint32_t(scratch_end_ - scratch_next_)) [[unlikely]]
      return fail(ShaderError::TooLarge, "the instruction needs more temporary registers than the temporary area holds");
    reg = scratch_next_;
    scratch_next_ = static_cast<uint16_t>(scratch_next_ + count);
    return true;
  }
  // `values` values of the thread's width.
  [[nodiscard]] bool temp(uint16_t& reg, uint32_t values = 1) { return temp_regs(reg, values * span_); }
  uint16_t value_reg(uint16_t base, uint32_t k) const { return static_cast<uint16_t>(base + k * span_); }
  Instruction alu(Mnemonic op, const Operand& d, const Operand& a, const Operand& b = Operand{}) const {
    Instruction i;
    i.op = op;
    i.exec_size = simd_;
    i.dst = d;
    i.src[0] = a;
    i.src[1] = b;
    return i;
  }
  Instruction cmp(uint8_t cond, const Operand& d, const Operand& a, const Operand& b) const {
    Instruction i = alu(Mnemonic::Cmp, d, a, b);
    i.cond_modifier = cond;
    return i;
  }
  static Instruction predicated(Instruction i, uint8_t flag_nr = 0, uint8_t flag_subnr = 0) {
    i.pred_control = static_cast<uint8_t>(e::kPredicateNormal);
    i.flag_nr = flag_nr;
    i.flag_subnr = flag_subnr;
    return i;
  }
  Instruction live_predicated(const Instruction& i) const { return predicated(i, live_nr_, live_sub_); }
  Instruction math(uint8_t function, const Operand& d, const Operand& a, const Operand& b = null_operand(Type::F)) const {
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
  // The word of the live-pixel flag that covers channels 16 x half to 16 x half + 15.
  Operand live_word(uint32_t half) const {
    return arf_reg(static_cast<uint16_t>(arf::kFlag0 + live_nr_), static_cast<uint8_t>(live_sub_ * 2u + half * 2u), Type::UW);
  }
  // A copy of a whole value without the execution mask (every channel, also the ones control flow disabled).
  [[nodiscard]] bool copy_value(uint16_t to, uint16_t from) {
    Instruction mov = alu(Mnemonic::Mov, grf_dst(to, 0, Type::UD), grf(from, 0, Type::UD, kRow));
    mov.no_mask = true;
    return emit(mov);
  }

  // --- message payloads ---
  // Gen6 builds message payloads in the message registers m0 to m15 (11.10.1, 3.2): the sampler and render target payloads from m1 (at
  // most 12 registers: the SIMD16 render target write with header and depth is the longest), the scratch messages in m13 to m15, so that a
  // fill of a spilled value in the middle of building a payload does not overwrite it. Gen7 and later: GRFs.
  // Gen4 and Gen5 also keep m11 and m12 for the math shared function: the operands of a math message are moved there after every fill a
  // sampler payload needs, so the two never overlap in time. Their render target payload may reach m15 (header, AA register, eight
  // colour registers, source and destination depth); its spilled values are all filled into temporaries before the first payload
  // register is written.
  static constexpr uint16_t kMrfPayload = 1, kMrfPayloadEnd = 13, kMrfScratch = 13, kMrfMath = 11, kMrfCount = 16;
  Operand msg_dst(uint16_t r, Type t) const {
    Operand o = grf_dst(r, 0, t);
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
  // The subspan register of 16-channel half `h`: r1 on Gen4 and Gen5 (one register for up to 16 pixels, 11.12.9).
  uint8_t subspan_register(uint32_t h) const { return static_cast<uint8_t>(gen4_ ? 1u : fs_.subspans[h].first); }

  // --- operands ---
  [[nodiscard]] bool fetch(const TgsiSrc& s, uint32_t comp, Kind kind, Operand& out, bool flip_negate = false);
  [[nodiscard]] bool fetch_reg(const TgsiSrc& s, uint32_t comp, Kind kind, Operand& out, bool flip_negate = false) {
    return fetch(s, comp, kind, out, flip_negate) && to_register(out);
  }
  [[nodiscard]] bool to_register(Operand& o);
  [[nodiscard]] bool to_plain(Operand& o);
  [[nodiscard]] bool value_operand(uint32_t id, Type type, Operand& out);
  // The destination of a value: its register, or for a spilled value a temporary holding its current contents (filled first, so that the
  // channels the instruction does not write keep their values), written back by end_dst.
  [[nodiscard]] bool begin_dst(uint32_t id, Type type, Operand& d);
  [[nodiscard]] bool end_dst(uint32_t id, const Operand& d);
  uint32_t dst_id(const gcn::TgsiDst& d, uint32_t comp) const {
    return (d.file == TgsiFile::Temp ? kTempBase : kOutBase) + uint32_t(d.index) * 4u + comp;
  }

  // --- scratch space (spills) ---
  [[nodiscard]] bool emit_scratch(bool write, uint16_t slot, uint16_t reg);
  [[nodiscard]] bool emit_scratch_block_gen8(bool write, uint32_t bytes, uint16_t reg);
  [[nodiscard]] bool emit_scratch_oword(bool write, uint32_t bytes, uint16_t reg);
  [[nodiscard]] bool emit_scratch_lsc(bool write, uint32_t bytes, uint16_t reg);
  [[nodiscard]] bool emit_scratch_gen6(bool write, uint32_t bytes, uint16_t reg);
  [[nodiscard]] bool emit_scratch_gen4(bool write, uint32_t bytes, uint16_t reg);

  // --- Gen4 and Gen5 ---
  [[nodiscard]] bool emit_gen4_math(uint8_t function, uint16_t dst, Operand a, Operand b, bool two);
  [[nodiscard]] bool plain_register(Operand& o);
  [[nodiscard]] bool emit_gen4_deltas();
  [[nodiscard]] bool emit_gen4_interpolation(const SetupLocation& setup, const Operand& d);
  [[nodiscard]] bool emit_gen4_fragment_input(uint32_t input, uint32_t c, const Operand& d);
  [[nodiscard]] bool emit_gen4_fragment_epilogue();
  [[nodiscard]] bool emit_gen4_writes(bool aa);
  SetupLocation gen4_setup(uint32_t setup_input, uint32_t c) const {
    SetupLocation s;
    s.reg = static_cast<uint16_t>(fs4_.setup.first + 2u * setup_input + c / 2u);
    s.byte = static_cast<uint8_t>(16u * (c % 2u));
    return s;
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
  [[nodiscard]] bool write_results(const TgsiInst& in, uint16_t results, Type type);
  [[nodiscard]] bool emit_prologue();
  [[nodiscard]] bool emit_fragment_input(uint32_t input, uint32_t c, const Operand& d);
  [[nodiscard]] bool emit_vertex_epilogue();
  [[nodiscard]] bool emit_vertex_epilogue_lsc(const uint32_t* slot_output, uint32_t point_size);
  [[nodiscard]] bool vue_component(const uint32_t* slot_output, uint32_t point_size, uint32_t slot, uint32_t c, Operand& v);
  [[nodiscard]] bool emit_fragment_epilogue();
  [[nodiscard]] bool emit_render_target_send(const RenderTargetSend& s, uint8_t channel_offset);
  [[nodiscard]] bool split_wide(List<Instruction>& out);
  [[nodiscard]] bool push_split(List<Instruction>& out, const Instruction& inst);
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
  // Widths and register areas.
  uint8_t simd_ = 8;
  uint16_t span_ = 1;              // registers per value
  uint32_t grf_ = 32;              // register bytes
  uint8_t max_width_ = 16;         // the widest instruction whose operands stay within two registers
  uint32_t rows_per_reg_ = 2;      // vec4 rows of the constant block per register
  uint16_t temp_first_ = 112, wa_first_ = 108, value_end_ = 108;
  uint16_t reg_end_ = kMinRegs;    // the thread's register count: 128, or the Xe3 kernel's choice
  uint16_t scratch_next_ = 112, scratch_end_ = kMinRegs;
  uint16_t highest_reg_ = 0;
  uint8_t live_nr_ = 0, live_sub_ = 1;   // the live-pixel flag: f0.1, or f1 for SIMD32
  uint16_t spill_slots_ = 0;
  bool save_live_flag_ = false;    // see emit_scratch
  bool mrf_ = false;               // Gen4 to Gen6: payloads in message registers
  bool gen4_ = false;              // Gen4, G45, Gen5
  // The run-time choice of the render target write with or without the antialias register (Gen4/5, 11.12.9): the JMPI's place in code_
  // and the first instruction of the write that includes the register, both kNone when there is no choice.
  uint32_t jmpi_at_ = st::kNone, jmpi_target_ = st::kNone;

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
  // Gen4 and Gen5: the payload of 11.12.9, its IZ index, the setup inputs it carries (the position first), the registers of the pixel
  // deltas (per 8 channels X then Y) and of 1 / the interpolated 1/W, whether the shader computes depth.
  Gen4FragmentPayload fs4_;
  uint8_t iz_ = 0;
  uint32_t gen4_setup_inputs_ = 0;
  uint16_t delta_reg_ = 0, pixel_w_reg_ = 0;
  bool needs_deltas_ = false;
  bool writes_depth_ = false;
  uint32_t constant_registers_ = 0;
  uint16_t constant_first_ = 0;
  uint16_t value_first_ = 0;
  uint32_t vue_slots_ = 0;
  uint32_t rt_mask_ = 0;
};

// --- widths ----------------------------------------------------------------------------------------------------------------------------

// The dispatch width and the register areas that follow from it. Vertex threads: SIMD8 before Xe2, SIMD16 from Xe2 (SIMD8 is gone with
// the 64-byte registers: the sampler has no SIMD8 form there, 11.11.2). Fragment threads: the configured width, which must be one the
// generation dispatches.
bool Compiler::choose_width() {
  grf_ = grf_bytes(g_);
  mrf_ = g_ <= Generation::Gen6;
  gen4_ = g_ <= Generation::Gen5;
  // The temporaries and message payloads sit at the top of the register file: the EOT payload must lie in its last 16 registers
  // (11.10.1 rule 4), which on Xe3 and later depend on the register count the kernel runs with.
  const uint32_t limit = register_limit(g_, device_.registers_per_thread);
  if (limit < kMinRegs || limit > kMaxRegs) [[unlikely]]
    return fail(ShaderError::Unsupported, "fewer than 128 registers per thread (the code generator uses r0 to r127)");
  reg_end_ = static_cast<uint16_t>(limit);
  if (!fragment_) {
    simd_ = xe2() ? 16 : 8;
  } else {
    const uint8_t s = config_.fragment_simd ? config_.fragment_simd : (xe2() ? 16 : 8);
    if (s != 8 && s != 16 && s != 32) [[unlikely]]
      return fail(ShaderError::Unsupported, "a fragment SIMD width other than 8, 16 or 32");
    if (xe2() && s == 8) [[unlikely]]
      return fail(ShaderError::Unsupported, "SIMD8 fragment kernels do not exist from Xe2 (11.12.6)");
    // Gen4 to Gen6 select the channels of an instruction with compression control only: the first or second half of 16 (5.5). Channels
    // 16 to 31 of a SIMD32 kernel cannot be addressed (and Gen4/5 dispatch SIMD8 and SIMD16 only, 11.12.9).
    if (g_ <= Generation::Gen6 && s == 32) [[unlikely]]
      return fail(ShaderError::Unsupported, "SIMD32 before Gen7 (compression control addresses channels 0 to 15 only, 5.5)");
    simd_ = s;
  }
  span_ = static_cast<uint16_t>(simd_ * 4u / grf_);
  max_width_ = static_cast<uint8_t>(2u * grf_ / 4u);
  rows_per_reg_ = grf_ / 16u;
  temp_first_ = static_cast<uint16_t>(reg_end_ - kTempValues * span_);
  wa_first_ = static_cast<uint16_t>(temp_first_ - kWaCount);
  value_end_ = wa_first_;
  live_nr_ = simd_ == 32 ? 1 : 0;
  live_sub_ = simd_ == 32 ? 0 : 1;
  reset_temps();
  return true;
}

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
  constant_registers_ = (constant_rows_ + rows_per_reg_ - 1u) / rows_per_reg_;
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
  } else if (gen4_) {
    // 11.12.9: the depth registers follow from the IZ index of the pipeline state and the program (kill, computed depth); the setup data
    // start with the VUE position, which the deltas' 1/W comes from.
    for (uint32_t o = 0; o < p_.outputs; ++o)
      writes_depth_ = writes_depth_ || (p_.output_semantic[o] == TgsiSemantic::Position && ((output_written_[o] >> 2) & 1u));
    const Gen4FragmentState& st4 = config_.gen4_fragment;
    if (static_cast<uint8_t>(st4.line_aa) > static_cast<uint8_t>(LineAntialiasing::Always)) [[unlikely]]
      return fail(ShaderError::BadArgument, "a line antialiasing mode other than Off, Sometimes or Always");
    Gen4FragmentRequest r;
    r.depth.kill_or_alpha_test = kills_ || st4.alpha_test;
    r.depth.computed_depth = writes_depth_;
    r.depth.depth_write = st4.depth_write;
    r.depth.depth_test = st4.depth_test;
    r.depth.stencil_write = st4.stencil_write;
    r.depth.stencil_test = st4.stencil_test;
    r.reads_source_depth = reads_depth_;
    r.line_aa = st4.line_aa;
    r.statistics = st4.statistics;
    r.constant_registers = constant_registers_;
    needs_deltas_ = interpolates_ || reads_w_;
    gen4_setup_inputs_ = setup_inputs_ > 0 || needs_deltas_ ? setup_inputs_ + 1u : 0u;
    r.inputs = gen4_setup_inputs_;
    const Optional<Gen4FragmentPayload> fs = gen4_fragment_payload(g_, r);
    if (!fs.has_value()) [[unlikely]]
      return fail(ShaderError::TooLarge, "the fragment payload does not fit");
    fs4_ = fs.value();
    iz_ = iz_index(r.depth);
    if (fs4_.source_depth_to_rt && !writes_depth_ && !fs4_.source_depth.present()) [[unlikely]]
      return fail(ShaderError::Unsupported, "internal: the IZ table sends source depth that the payload does not carry");
    constant_first_ = fs4_.constants.first;
    value_first_ = fs4_.total;
    // The pixel deltas (X and Y per 8 channels) and 1 / the interpolated 1/W live below the workaround registers for the prologue.
    // The deltas start on an even register, as the payload's barycentric pairs do.
    delta_reg_ = static_cast<uint16_t>((value_end_ - 2u * span_) & ~1u);
    pixel_w_reg_ = static_cast<uint16_t>(delta_reg_ - span_);
    value_end_ = pixel_w_reg_;
  } else {
    if (reads_position_xy_ && g_ >= Generation::Gen12_5) [[unlikely]]
      return fail(ShaderError::Unsupported, "POSITION.xy on Gen12.5 and later (the pixel position code is not in the document, see the status file)");
    FragmentPayloadRequest r;
    r.simd = simd_;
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
  if (value_first_ > value_end_) [[unlikely]]
    return fail(ShaderError::TooLarge, "the payload leaves no registers for the program");
  highest_reg_ = static_cast<uint16_t>(value_first_ > 0 ? value_first_ - 1 : 0);
  return true;
}

// Linear scan over values sorted by their first mention: each takes the lowest free unit (span_ registers, aligned to span_) over its
// interval. When none is free, the value whose interval ends last among it and the values holding units goes to scratch space: all of
// its accesses then load it into a temporary first and store it back after a write (the whole interval, since no code exists yet).
bool Compiler::allocate() {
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
  const uint16_t base = static_cast<uint16_t>((value_first_ + span_ - 1u) / span_ * span_);
  const uint32_t units = base < value_end_ ? uint32_t(value_end_ - base) / span_ : 0u;
  int64_t busy_until[kMaxRegs];
  uint16_t owner[kMaxRegs];
  for (uint32_t u = 0; u < kMaxRegs; ++u) {
    busy_until[u] = -1;
    owner[u] = kNoReg;
  }
  for (const uint16_t id : ids) {
    VReg& v = vregs_[id];
    uint32_t u = 0;
    while (u < units && busy_until[u] >= int64_t(v.first)) ++u;
    if (u >= units) {
      // Spill: the value whose interval ends last, this one or one holding a unit.
      uint32_t victim_unit = units;
      uint32_t latest = v.last;
      for (uint32_t k = 0; k < units; ++k) {
        if (owner[k] != kNoReg && vregs_[owner[k]].last > latest) {
          latest = vregs_[owner[k]].last;
          victim_unit = k;
        }
      }
      if (spill_slots_ == kNoSlot - 1) [[unlikely]]
        return fail(ShaderError::TooLarge, "too many spilled values");
      if (victim_unit == units) {
        v.slot = spill_slots_++;
        continue;
      }
      VReg& victim = vregs_[owner[victim_unit]];
      victim.reg = kNoReg;
      victim.slot = spill_slots_++;
      u = victim_unit;
    }
    busy_until[u] = v.last;
    owner[u] = id;
    v.reg = static_cast<uint16_t>(base + u * span_);
  }
  for (uint32_t u = 0; u < units; ++u) {
    if (owner[u] == kNoReg) continue;
    const uint16_t last_reg = static_cast<uint16_t>(base + u * span_ + span_ - 1u);
    highest_reg_ = last_reg > highest_reg_ ? last_reg : highest_reg_;
  }
  return true;
}

// --- scratch space -------------------------------------------------------------------------------------------------------------------

// One value to or from its scratch slot (slot x value bytes from the thread's scratch pointer). The message forms of section 11.11:
// Gen8 the scratch block messages of the data cache (11.11.6, header r0, offset in 32-byte units); Gen9 to Gen12.0 the stateless OWord
// block messages to binding table index 253 with a scratch header (see the status file); Gen12.5 and later transposed LSC loads and stores
// with the scratch surface (11.11.5). The block forms ignore the execution mask, so they are NoMask: a value is always filled before an
// instruction writes it, and the whole register goes back.
bool Compiler::emit_scratch(bool write, uint16_t slot, uint16_t reg) {
  const uint32_t bytes = uint32_t(slot) * span_ * grf_;
  const uint16_t mark = scratch_next_;
  // A SIMD32 kernel that discards on a part with two flag registers and Wa_1407528679: the pass needs a flag for the live-channel mask of
  // a NoMask SEND inside control flow, and f0 and f1 are taken. f1 (the live pixels) is kept in a register meanwhile.
  uint16_t saved = 0;
  const Operand f1 = arf_reg(static_cast<uint16_t>(arf::kFlag0 + 1), 0, Type::UD);
  if (save_live_flag_) {
    Instruction save = alu(Mnemonic::Mov, Operand{}, f1);
    save.exec_size = 1;
    save.no_mask = true;
    if (!temp_regs(saved, 1)) [[unlikely]]
      return false;
    save.dst = grf_dst(saved, 0, Type::UD);
    if (!emit(save)) [[unlikely]]
      return false;
  }
  bool ok;
  if (gen4_) ok = emit_scratch_gen4(write, bytes, reg);
  else if (g_ == Generation::Gen6) ok = emit_scratch_gen6(write, bytes, reg);
  else if (g_ <= Generation::Gen8) ok = emit_scratch_block_gen8(write, bytes, reg);
  else if (g_ < Generation::Gen12_5) ok = emit_scratch_oword(write, bytes, reg);
  else ok = emit_scratch_lsc(write, bytes, reg);
  if (ok && save_live_flag_) {
    Operand f1_dst = f1;
    f1_dst.hstride = 1;
    Instruction restore = alu(Mnemonic::Mov, f1_dst, grf(saved, 0, Type::UD, kScalarRegion));
    restore.exec_size = 1;
    restore.no_mask = true;
    ok = emit(restore);
  }
  scratch_next_ = mark;
  return ok;
}

bool Compiler::emit_scratch_block_gen8(bool write, uint32_t bytes, uint16_t reg) {
  // The payload is the header (a copy of r0, whose DW5 holds the scratch pointer) followed by the data: one block (Gen8 has no split send).
  uint16_t h;
  if (!temp_regs(h, 1u + (write ? span_ : 0u))) [[unlikely]]
    return false;
  if (!emit(data_port_r0_header_code(device_, grf_dst(h, 0, Type::UD)), "the scratch header does not encode")) [[unlikely]]
    return false;
  if (write && !copy_value(static_cast<uint16_t>(h + 1), reg)) [[unlikely]]
    return false;
  DataPortSend s;
  s.message.op = write ? DataPortOp::ScratchWrite : DataPortOp::ScratchRead;
  s.message.header = true;
  s.message.scratch_offset = static_cast<uint16_t>(bytes / 32u);
  s.message.scratch_registers = static_cast<uint8_t>(span_);
  s.payload.src0 = grf(h, 0, Type::UD);
  if (!write) s.response = grf_dst(reg, 0, Type::UD);
  s.exec_size = simd_ > 16 ? 16 : simd_;
  s.no_mask = true;
  return emit(build_data_port_send(device_, s), "the scratch message does not encode");
}

// Gen6 (11.11.10): an OWord block read or write of one or two registers to the stateless surface 255, the header in m13 a copy of r0
// (DW5 the scratch pointer) with DW2 the offset in OWords, the data of a write in m14 (and m15).
bool Compiler::emit_scratch_gen6(bool write, uint32_t bytes, uint16_t reg) {
  const Optional<uint32_t> offset = legacy_scratch_offset(g_, bytes);
  const Optional<LegacyDataPortMessage> m = legacy_scratch_message(g_, write, static_cast<uint8_t>(span_), false);
  if (!offset.has_value() || !m.has_value()) [[unlikely]]
    return fail(ShaderError::TooLarge, "the scratch offset does not fit the Gen6 scratch message");
  if (!emit(legacy_block_header_code(device_, msg_dst(kMrfScratch, Type::UD), immediate(Type::UD, offset.value())),
            "the scratch header does not encode")) [[unlikely]]
    return false;
  if (write) {
    Instruction mov = alu(Mnemonic::Mov, msg_dst(kMrfScratch + 1, Type::UD), grf(reg, 0, Type::UD, kRow));
    mov.no_mask = true;
    if (!emit(mov)) [[unlikely]]
      return false;
  }
  LegacyDataPortSend s;
  s.message = m.value();
  s.payload = msg_src(kMrfScratch);
  if (!write) s.response = grf_dst(reg, 0, Type::UW);
  s.exec_size = simd_;
  s.no_mask = true;
  return emit(build_legacy_data_port_send(device_, s), "the scratch message does not encode");
}

// Gen4 and Gen5 (11.11.10): the same OWord blocks with the offset in bytes, the header in m13 (a copy of r0 with DW2 the offset), the data of
// a write in m14 (and m15), a null source 0 and m13 as the base MRF. A write asks for the commit, whose response register the kernel reads
// at once: that read waits until the data are in scratch space, so a later fill cannot overtake the store.
bool Compiler::emit_scratch_gen4(bool write, uint32_t bytes, uint16_t reg) {
  const Optional<uint32_t> offset = legacy_scratch_offset(g_, bytes);
  const Optional<LegacyDataPortMessage> m = legacy_scratch_message(g_, write, static_cast<uint8_t>(span_), write);
  if (!offset.has_value() || !m.has_value()) [[unlikely]]
    return fail(ShaderError::TooLarge, "the scratch offset does not fit the Gen4/5 scratch message");
  if (!emit(legacy_block_header_code(device_, msg_dst(kMrfScratch, Type::UD), immediate(Type::UD, offset.value())),
            "the scratch header does not encode")) [[unlikely]]
    return false;
  uint16_t commit = 0;
  if (write) {
    Instruction mov = alu(Mnemonic::Mov, msg_dst(kMrfScratch + 1, Type::UD), grf(reg, 0, Type::UD, kRow));
    mov.no_mask = true;
    if (!emit(mov) || !temp_regs(commit, 1)) [[unlikely]]
      return false;
  }
  LegacyDataPortSend s;
  s.message = m.value();
  s.payload = null_operand(Type::UD);
  s.base_mrf = static_cast<uint8_t>(kMrfScratch);
  s.response = write ? grf_dst(commit, 0, Type::UW) : grf_dst(reg, 0, Type::UW);
  s.exec_size = simd_;
  s.no_mask = true;
  if (!emit(build_legacy_data_port_send(device_, s), "the scratch message does not encode")) [[unlikely]]
    return false;
  if (!write) return true;
  Instruction wait = alu(Mnemonic::Mov, null_operand(Type::UD), grf(commit, 0, Type::UD, kScalarRegion));
  wait.exec_size = 1;
  wait.no_mask = true;
  return emit(wait);
}

bool Compiler::emit_scratch_oword(bool write, uint32_t bytes, uint16_t reg) {
  // The header: zero, DW2 the offset in OWords, DW3 bits 3:0 the per-thread scratch size and DW5 the scratch pointer (r0.3, r0.5 masked).
  uint16_t h;
  if (!temp_regs(h, 1)) [[unlikely]]
    return false;
  const Operand header = grf_dst(h, 0, Type::UD);
  const Operand r0 = grf(0, 0, Type::UD);
  if (!emit(zero_register(device_, header), "the scratch header does not encode") ||
      !emit(header_scalar_op(device_, Mnemonic::And, header, 3, header_dword_source(r0, 3), immediate(Type::UD, 0xFu)),
            "the scratch header does not encode") ||
      !emit(header_scalar_op(device_, Mnemonic::And, header, r0::kScratchDword, header_dword_source(r0, r0::kScratchDword),
                             immediate(Type::UD, r0::kScratchPointerMask)),
            "the scratch header does not encode") ||
      !emit(set_header_dword(device_, header, 2, bytes / 16u), "the scratch header does not encode")) [[unlikely]]
    return false;
  DataPortSend s;
  s.message.op = write ? DataPortOp::OwordBlockWrite : DataPortOp::OwordBlockRead;
  s.message.binding_table_index = kStatelessNonCoherent;
  s.message.owords = static_cast<uint8_t>(span_ * grf_ / 16u);
  s.message.header = true;
  s.payload.src0 = grf(h, 0, Type::UD);
  if (write) s.payload.src1 = grf(reg, 0, Type::UD);
  else s.response = grf_dst(reg, 0, Type::UD);
  s.exec_size = simd_ > 16 ? 16 : simd_;
  s.no_mask = true;
  return emit(build_data_port_send(device_, s), "the scratch message does not encode");
}

bool Compiler::emit_scratch_lsc(bool write, uint32_t bytes, uint16_t reg) {
  // a0.2 = the scratch surface state offset (r0.5 masked, shifted on Xe2); before Xe2 the register also supplies the extended length.
  if (!emit(lsc_scratch_surface_code(device_, false), "the scratch surface code does not encode")) [[unlikely]]
    return false;
  if (write && !xe2()) {
    Operand a0_2 = a0_descriptor_destination();
    a0_2.subnr = 8;
    if (!emit(scalar_op(device_, Mnemonic::Or, a0_2, arf_reg(arf::kAddress, 8, Type::UD), immediate(Type::UD, uint32_t(span_) << 6)),
              "the scratch surface code does not encode")) [[unlikely]]
      return false;
  }
  uint16_t a;
  if (!temp_regs(a, 1)) [[unlikely]]
    return false;
  if (!emit(set_header_dword(device_, grf_dst(a, 0, Type::UD), 0, bytes), "the scratch address does not encode")) [[unlikely]]
    return false;
  LscMessage m;
  m.sfid = static_cast<uint8_t>(e::kSfidUgm);
  m.opcode = static_cast<uint8_t>(write ? e::kLscOpStore : e::kLscOpLoad);
  m.addr_size = static_cast<uint8_t>(e::kLscAddrSizeA32);
  m.data_size = static_cast<uint8_t>(e::kLscDataSizeD32);
  m.elements = span_ * grf_ / 4u;
  m.transpose = true;
  m.surface_type = static_cast<uint8_t>(e::kLscAddrSurftypeSs);
  m.channels = 1;
  const Optional<Descriptor> desc = lsc_descriptor(g_, m);
  if (!desc.has_value()) [[unlikely]]
    return fail(ShaderError::Unsupported, "the scratch message does not fit its descriptor");
  SendRequest r;
  r.sfid = m.sfid;
  r.desc = desc.value();
  r.payload.src0 = grf(a, 0, Type::UD);
  if (write) {
    r.payload.src1 = grf(reg, 0, Type::UD);
    r.payload.ex_mlen = static_cast<uint8_t>(span_);
  } else {
    r.response = grf_dst(reg, 0, Type::UD);
  }
  r.exec_size = 1;
  r.no_mask = true;
  const Optional<Instruction> built = build_send(device_, r);
  if (!built.has_value()) [[unlikely]]
    return fail(ShaderError::Unsupported, "the scratch message does not encode");
  Instruction send = built.value();
  send.send.ex_desc = 0;
  send.send.ex_desc_is_reg = true;
  send.send.ex_desc_subnr = 8;
  // Xe2 UGM takes the register as a surface offset (the ExBSO form) and the source 1 length from the instruction (11.10.3).
  send.send.ex_bso = xe2();
  send.send.src1_len = static_cast<uint8_t>(xe2() && write ? span_ : 0u);
  return emit(if_encodable(device_, send), "the scratch message does not encode");
}

// --- operands --------------------------------------------------------------------------------------------------------------------------

bool Compiler::to_register(Operand& o) {
  if (o.file != RegFile::Immediate) return true;
  uint16_t r;
  if (!temp(r)) [[unlikely]]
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
  if (!temp(r)) [[unlikely]]
    return false;
  if (!emit(alu(Mnemonic::Mov, grf_dst(r, 0, Type::D), retyped(o, Type::D)))) [[unlikely]]
    return false;
  o = grf(r, 0, o.type, kRow);
  return true;
}

bool Compiler::value_operand(uint32_t id, Type type, Operand& out) {
  const VReg& v = vregs_[id];
  if (v.reg != kNoReg) {
    out = grf(v.reg, 0, type, kRow);
    return true;
  }
  if (v.slot == kNoSlot) [[unlikely]]
    return fail(ShaderError::Unsupported, "internal: a value without a register");
  uint16_t r;
  if (!temp(r) || !emit_scratch(false, v.slot, r)) [[unlikely]]
    return false;
  out = grf(r, 0, type, kRow);
  return true;
}

bool Compiler::begin_dst(uint32_t id, Type type, Operand& d) {
  const VReg& v = vregs_[id];
  if (v.reg != kNoReg) {
    d = grf_dst(v.reg, 0, type);
    return true;
  }
  if (v.slot == kNoSlot) [[unlikely]]
    return fail(ShaderError::Unsupported, "internal: a value without a register");
  uint16_t r;
  if (!temp(r) || !emit_scratch(false, v.slot, r)) [[unlikely]]
    return false;
  d = grf_dst(r, 0, type);
  return true;
}

bool Compiler::end_dst(uint32_t id, const Operand& d) {
  const VReg& v = vregs_[id];
  if (v.reg != kNoReg) return true;
  return emit_scratch(true, v.slot, d.nr);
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
      out = grf(static_cast<uint16_t>(constant_first_ + s.index / rows_per_reg_),
                static_cast<uint8_t>((s.index % rows_per_reg_) * 16u + c * 4u), type, kScalarRegion);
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

// --- Gen4 and Gen5 ---------------------------------------------------------------------------------------------------------------------

// The operand as a whole value in registers of stride 1 without modifiers (an immediate, a scalar constant or a modified source is copied
// into a temporary): what the implied move of a SEND takes.
bool Compiler::plain_register(Operand& o) {
  if (o.file == RegFile::Grf && !o.indirect && !o.negate && !o.abs && o.region == kRow && o.subnr == 0) return true;
  uint16_t r;
  if (!temp(r) || !emit(alu(Mnemonic::Mov, grf_dst(r, 0, o.type), o))) [[unlikely]]
    return false;
  o = grf(r, 0, o.type, kRow);
  return true;
}

// The math shared function (11.5): one SIMD8 message per 8 channels, the operand moved into m11 by the SEND's implied move, the second
// operand of POW into m12 first; the second half is sent with compression "second half" (channel offset 8). The result goes to `dst`
// (span_ registers). The function has no FDIV: the callers divide by a reciprocal.
bool Compiler::emit_gen4_math(uint8_t function, uint16_t dst, Operand a, Operand b, bool two) {
  if (!plain_register(a) || (two && !plain_register(b))) [[unlikely]]
    return false;
  for (uint32_t h = 0; h < span_; ++h) {
    const uint8_t offset = static_cast<uint8_t>(8u * h);
    if (two) {
      Instruction mov = alu(Mnemonic::Mov, msg_dst(kMrfMath + 1, Type::F), grf(static_cast<uint16_t>(b.nr + h), 0, Type::F, kRow));
      mov.exec_size = 8;
      mov.channel_offset = offset;
      if (!emit(mov)) [[unlikely]]
        return false;
    }
    Gen4MathSend send;
    send.message.function = function;
    send.dst = grf_dst(static_cast<uint16_t>(dst + h), 0, Type::F);
    send.src = grf(static_cast<uint16_t>(a.nr + h), 0, Type::F, kRow);
    send.base_mrf = static_cast<uint8_t>(kMrfMath);
    send.exec_size = 8;
    if (!emit(gen4_math_sends(device_, send), "the math message does not encode", offset)) [[unlikely]]
      return false;
  }
  return true;
}

// The pixel deltas from the plane origin for every 8 channels (11.12.9; the origin in r1.0 and r1.1, see kGen4PlaneStartXByte): the pixel
// positions of 11.12.5 converted to floats minus the origin, X into delta_reg_ + 2q and Y into delta_reg_ + 2q + 1 (the PLN operand order,
// one pair per 8 channels); then 1 / the interpolated 1/W of the position (setup input 0, .w) into pixel_w_reg_ for the perspective inputs.
bool Compiler::emit_gen4_deltas() {
  if (!needs_deltas_) return true;
  for (uint32_t q = 0; q < span_; ++q) {
    reset_temps();
    const uint8_t offset = static_cast<uint8_t>(8u * q);
    uint16_t xy;
    if (!temp_regs(xy, 2)) [[unlikely]]
      return false;
    if (!emit(pixel_position_code(device_, 1, q, grf_dst(xy, 0, Type::UW), grf_dst(static_cast<uint16_t>(xy + 1), 0, Type::UW)),
              "the pixel position code does not encode", offset)) [[unlikely]]
      return false;
    for (uint32_t axis = 0; axis < 2; ++axis) {
      const uint16_t delta = static_cast<uint16_t>(delta_reg_ + 2u * q + axis);
      Instruction cvt = alu(Mnemonic::Mov, grf_dst(delta, 0, Type::F), grf(static_cast<uint16_t>(xy + axis), 0, Type::UW, kRow));
      Operand start = grf(1, axis == 0 ? kGen4PlaneStartXByte : kGen4PlaneStartYByte, Type::F, kScalarRegion);
      start.negate = true;
      Instruction sub = alu(Mnemonic::Add, grf_dst(delta, 0, Type::F), grf(delta, 0, Type::F, kRow), start);
      cvt.exec_size = sub.exec_size = 8;
      cvt.channel_offset = sub.channel_offset = offset;
      if (!emit(cvt) || !emit(sub)) [[unlikely]]
        return false;
    }
  }
  if (!interpolates_) return true;
  reset_temps();
  uint16_t w;
  if (!temp(w) || !emit_gen4_interpolation(gen4_setup(0, 3), grf_dst(w, 0, Type::F))) [[unlikely]]
    return false;
  return emit_gen4_math(static_cast<uint8_t>(e::kElkMathFunctionInv), pixel_w_reg_, grf(w, 0, Type::F, kRow), Operand{}, false);
}

// One setup component interpolated into `d` (a value of the thread's width) per 8 channels: PLN on G45 and Gen5 (11.4); on Gen4, which has
// no PLN, LINE into the null register leaves Cx * dx + C0 in the accumulator and MAC adds Cy * dy (the plane's components 0 and 3, then 1,
// of the setup data). Gen4 has no accumulator write control bit (the Encoding companion: from Gen6): its arithmetic instructions update the
// accumulator implicitly, which the document does not state (section 6.6 names the bit only); taken from the reference compiler (Mesa
// `elk`, which emits the same LINE and MAC pair without it) and recorded as an open gap in the status file.
bool Compiler::emit_gen4_interpolation(const SetupLocation& setup, const Operand& d) {
  for (uint32_t q = 0; q < span_; ++q) {
    const uint8_t offset = static_cast<uint8_t>(8u * q);
    const uint16_t dx = static_cast<uint16_t>(delta_reg_ + 2u * q);
    const Operand dq = destination_part(d, 8u * q, grf_);
    if (g_ != Generation::Gen4) {
      if (!emit(interpolate_code(device_, dq, setup, dx), "the interpolation code does not encode", offset)) [[unlikely]]
        return false;
      continue;
    }
    Instruction line = alu(Mnemonic::Line, null_operand(Type::F), grf(setup.reg, setup.byte, Type::F, kScalarRegion), grf(dx, 0, Type::F, kRow));
    Instruction mac = alu(Mnemonic::Mac, dq, grf(setup.reg, static_cast<uint8_t>(setup.byte + 4u), Type::F, kScalarRegion),
                          grf(static_cast<uint16_t>(dx + 1), 0, Type::F, kRow));
    line.exec_size = mac.exec_size = 8;
    line.channel_offset = mac.channel_offset = offset;
    if (!emit(line) || !emit(mac)) [[unlikely]]
      return false;
  }
  return true;
}

// One component of a Gen4/5 fragment input into `d`.
bool Compiler::emit_gen4_fragment_input(uint32_t i, uint32_t c, const Operand& d) {
  const TgsiSemantic sem = p_.input_semantic[i];
  if (sem == TgsiSemantic::Face) {
    if (c != 0) return emit(alu(Mnemonic::Mov, d, immediate(Type::F, c == 3 ? kFloatOne : 0u)));
    // +1 front facing, -1 back facing: r1.6 bit 31 (kGen4BackFacingBit) into f0.0, then a predicated MOV.
    Instruction test = alu(Mnemonic::And, null_operand(Type::UD),
                           grf(kGen4BackFacingBit.reg, static_cast<uint8_t>(kGen4BackFacingBit.dword * 4u), Type::UD, kScalarRegion),
                           immediate(Type::UD, kGen4BackFacingBit.mask()));
    test.cond_modifier = static_cast<uint8_t>(e::kConditionNz);
    return emit(test) && emit(alu(Mnemonic::Mov, d, immediate(Type::F, kFloatOne))) &&
           emit(predicated(alu(Mnemonic::Mov, d, immediate(Type::F, kFloatMinusOne))));
  }
  if (sem == TgsiSemantic::Position) {
    if (c == 2) {
      // The source depth: two registers, channels 0 to 7 then 8 to 15.
      if (!fs4_.source_depth.present()) [[unlikely]]
        return fail(ShaderError::Unsupported, "internal: POSITION.z without source depth in the payload");
      return emit(alu(Mnemonic::Mov, d, grf(fs4_.source_depth.first, 0, Type::F, kRow)));
    }
    // w: the interpolated 1/W of the position itself (TGSI's POSITION.w is 1 / the clip-space W).
    if (c == 3) return emit_gen4_interpolation(gen4_setup(0, 3), d);
    uint16_t xy;
    if (!temp_regs(xy, 2)) [[unlikely]]
      return false;
    for (uint32_t q = 0; q < span_; ++q) {
      const uint8_t offset = static_cast<uint8_t>(8u * q);
      if (!emit(pixel_position_code(device_, 1, q, grf_dst(xy, 0, Type::UW), grf_dst(static_cast<uint16_t>(xy + 1), 0, Type::UW)),
                "the pixel position code does not encode", offset)) [[unlikely]]
        return false;
      Instruction mov = alu(Mnemonic::Mov, destination_part(d, 8u * q, grf_), grf(static_cast<uint16_t>(xy + c), 0, Type::UW, kRow));
      mov.exec_size = 8;
      mov.channel_offset = offset;
      if (!emit(mov)) [[unlikely]]
        return false;
    }
    return emit(alu(Mnemonic::Add, d, as_source(d), immediate(Type::F, kFloatHalf)));
  }
  const SetupLocation setup = gen4_setup(setup_of_[i] + 1u, c);
  if (p_.input_flat[i]) {
    const Optional<Instruction> flat = flat_input_code(device_, d, setup);
    if (!flat.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, "the flat input code does not encode");
    Instruction mov = flat.value();
    mov.exec_size = simd_;
    return emit(mov);
  }
  // Perspective: the setup kernel divided the attribute by W at the vertices; the product with 1 / (the interpolated 1/W) undoes it.
  return emit_gen4_interpolation(setup, d) && emit(alu(Mnemonic::Mul, d, as_source(d), grf(pixel_w_reg_, 0, Type::F, kRow)));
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
    mad.exec_size = simd_;
    mad.dst = d;
    mad.src[0] = c;
    mad.src[1] = a;
    mad.src[2] = b;
    return emit(mad);
  }
  uint16_t t;
  if (!temp(t)) [[unlikely]]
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
// Before Xe2 the 16-bit factor is read as the low word of each dword (<16;8,2>:UW). From Xe2 that region is a restricted sub-dword
// integer region (Wa_16012383669, section 16): the factors are read as dwords, which every Xe2 part multiplies 32 x 32 (the halves are
// below 2^16, so the product is the same).
bool Compiler::emit_umul_high(const Operand& d, Operand a, Operand b) {
  if (!to_register(a) || !to_register(b)) [[unlikely]]
    return false;
  uint16_t al, ah, bl, bh, ll, lh, hl, hh, t;
  if (!temp(al) || !temp(ah) || !temp(bl) || !temp(bh) || !temp(ll) || !temp(lh) || !temp(hl) || !temp(hh) || !temp(t)) [[unlikely]]
    return false;
  const bool words = !xe2();
  const auto D = [](uint16_t r) { return grf_dst(r, 0, Type::UD); };
  const auto S = [](uint16_t r) { return grf(r, 0, Type::UD, kRow); };
  const auto W = [words](uint16_t r) { return words ? grf(r, 0, Type::UW, Region{16, 8, 2}) : grf(r, 0, Type::UD, kRow); };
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
    if (op == Mnemonic::Sel && gen4_) {
      // No condition modifier on SEL before Gen6 (6.5): the comparison sets f0.0, a predicated SEL picks.
      return emit(cmp(cond, null_operand(kind_type(k)), a, b)) && emit(predicated(alu(Mnemonic::Sel, retyped(d, kind_type(k)), a, b)));
    }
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
    // CMP writes all ones or zero whatever the destination type (11.4); the destination takes the sources' type, since on Xe3P the
    // destination's type selects the execution type that the source type codes are read with (11.2.2).
    const Operand du = retyped(d, Type::UD);
    if (gen4_) {
      // Gen4 and Gen5: the result through the flag, which every reading of CMP's destination on these parts agrees with (the vertex
      // generator's file comment; open gap in the status file): d = 0, then (f0.0) d = 1.0 or all ones.
      return emit(cmp(cond, null_operand(kind_type(k)), a, b)) && emit(alu(Mnemonic::Mov, du, zero_ud)) &&
             emit(predicated(alu(Mnemonic::Mov, du, immediate(Type::UD, float_result ? kFloatOne : ~0u))));
    }
    if (!emit(cmp(cond, retyped(d, kind_type(k)), a, b))) [[unlikely]]
      return false;
    return !float_result || emit(alu(Mnemonic::And, du, as_source(du), immediate(Type::UD, kFloatOne)));
  };
  // TRUNC and ROUND on Gen4 and Gen5 (6.5, 11.4): RNDZ or RNDE with the round-increment condition R flags the channels whose result must
  // still be incremented, and a predicated ADD of 1.0 does it.
  const auto rounding = [&](Mnemonic op) {
    if (!gen4_) return one(op, Kind::Float, s[0]);
    if (!fetch_reg(s[0], c, Kind::Float, a)) [[unlikely]]
      return false;
    Instruction r = alu(op, d, a);
    r.cond_modifier = kConditionRoundIncrement;
    return emit(r) && emit(predicated(alu(Mnemonic::Add, d, as_source(d), immediate(Type::F, kFloatOne))));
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
      if (!temp(t) || !emit(alu(Mnemonic::Add, grf_dst(t, 0, Type::F), b, cc))) [[unlikely]]
        return false;
      return emit_mad(d, a, grf(t, 0, Type::F, kRow), x);
    }
    case TgsiOp::Div:
      if (!fetch_reg(s[0], c, Kind::Float, a) || !fetch_reg(s[1], c, Kind::Float, b)) [[unlikely]]
        return false;
      if (gen4_) {
        // The math shared function has no FDIV (11.5): a * (1 / b).
        uint16_t t;
        if (!temp(t) || !emit_gen4_math(static_cast<uint8_t>(e::kElkMathFunctionInv), t, b, Operand{}, false)) [[unlikely]]
          return false;
        return emit(alu(Mnemonic::Mul, d, a, grf(t, 0, Type::F, kRow)));
      }
      if (g_ >= Generation::Gen12_5) {
        // Gen12.5 and later have no FDIV (6.7): a * (1 / b).
        uint16_t t;
        if (!temp(t) || !emit(math(static_cast<uint8_t>(e::kMathInv), grf_dst(t, 0, Type::F), b))) [[unlikely]]
          return false;
        return emit(alu(Mnemonic::Mul, d, a, grf(t, 0, Type::F, kRow)));
      }
      return emit(math(static_cast<uint8_t>(e::kMathFdiv), d, a, b));
    case TgsiOp::Frc: return one(Mnemonic::Frc, Kind::Float, s[0]);
    case TgsiOp::Flr: return one(Mnemonic::Rndd, Kind::Float, s[0]);
    case TgsiOp::Trunc: return rounding(Mnemonic::Rndz);
    case TgsiOp::Round: return rounding(Mnemonic::Rnde);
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
      if (!temp(t) || !emit(alu(Mnemonic::Mov, grf_dst(t, 0, Type::F), a))) [[unlikely]]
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
      if (!temp(t) || !emit(alu(Mnemonic::Mul, grf_dst(t, 0, Type::UD), a, b))) [[unlikely]]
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
    if (gen4_) return emit_gen4_math(static_cast<uint8_t>(function), t.nr, a, Operand{}, false);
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
      if (gen4_) return emit_gen4_math(static_cast<uint8_t>(e::kElkMathFunctionPow), t.nr, a, b, true);
      if (g_ >= Generation::Gen12_5) {
        // Gen12.5 and later have no POW (6.7): exp2(log2(a) * b), (the MATH functions of 11.5).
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

// The components of `results` (consecutive values) into the destination's written components, with saturation.
bool Compiler::write_results(const TgsiInst& in, uint16_t results, Type type) {
  for (uint32_t c = 0; c < 4; ++c) {
    if (!((in.dst.mask >> c) & 1u)) continue;
    const uint16_t mark = scratch_next_;
    const uint32_t id = dst_id(in.dst, c);
    Operand d;
    if (!begin_dst(id, type, d)) [[unlikely]]
      return false;
    const uint64_t before = code_.count();
    if (!emit(alu(Mnemonic::Mov, d, grf(value_reg(results, c), 0, type, kRow)))) [[unlikely]]
      return false;
    if (in.dst.saturate && !emit_saturate(before, d)) [[unlikely]]
      return false;
    if (!end_dst(id, d)) [[unlikely]]
      return false;
    scratch_next_ = mark;
  }
  return true;
}

// TEX, TXB, TXL (11.11.2): a sampler message without header, the coordinates in consecutive parameters from u (the array index of a 1D
// or 2D array follows its coordinates, in v or r; a cube array's in ai), bias or LOD from .w, the four colour vectors back. The message
// has the thread's width, except SIMD32 before Xe2, where two SIMD16 messages cover the halves (no SIMD32 sampler message there).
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
  const uint32_t halves = message_halves();
  const uint8_t width = message_width();
  // Gen4 and G45 (the Gen4 sampler table, 11.11.2): every message has its header (r0 by the SEND's implied move), and SIMD8 has sample but
  // no sample_b or sample_l, so a SIMD8 kernel sends those as SIMD16 messages whose channels 8 to 15 the dispatch mask leaves off.
  const bool gen4_sampler = g_ <= Generation::G45;
  const uint8_t message = gen4_sampler && width == 8 && type != e::kSamplerMessageSample ? uint8_t(16) : width;
  const SamplerSimd simd = message == 8 ? SamplerSimd::Simd8 : (message == 16 ? SamplerSimd::Simd16 : SamplerSimd::Simd32);
  SamplerPayloadRequest req;
  req.type = type;
  req.simd = simd;
  req.header = gen4_sampler;
  req.cube_array = target == TgsiShader::kTargetCubeArray;
  req.array_2d = target == TgsiShader::kTarget2DArray;
  static constexpr SamplerParam kCoord[4] = {SamplerParam::U, SamplerParam::V, SamplerParam::R, SamplerParam::Ai};
  const auto coordinate_of = [&](SamplerParam p) -> uint32_t {
    for (uint32_t k = 0; k < coords; ++k)
      if (kCoord[k] == p) return k;
    return 4;
  };
  if (g_ <= Generation::Gen6) {
    // Gen4 and G45: u, v, r, then the LOD or bias; Gen5 and Gen6: u, v, r and a fourth slot, then the LOD or bias (11.11.2); `parameters`
    // counts the coordinates. Before Gen7 there are no cube map arrays, whose array index the layouts have no slot for.
    if (coords > 3) [[unlikely]]
      return fail(ShaderError::Unsupported, "cube map arrays before Gen7 (the Gen4 to Gen6 sampler payloads have no slot for the array index)");
    req.parameters = static_cast<uint8_t>(coords);
  } else {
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
  const Optional<uint8_t> rlen = sampler_response_length(g_, simd, false, 0, false);
  SamplerMessage m;
  m.type = type;
  m.simd = simd;
  m.header = gen4_sampler;
  m.binding_table_index = static_cast<uint8_t>(kShaderTextureBindingBase + in.sampler);
  m.sampler_index = in.sampler;
  m.mlen = pl.mlen;
  m.rlen = rlen.value_or(0);
  const Optional<Descriptor> desc = sampler_descriptor(g_, m);
  if (!rlen.has_value() || !desc.has_value()) [[unlikely]]
    return fail(ShaderError::Unsupported, "the sampler message does not fit its descriptor");
  const uint32_t per_component = rlen.value() / 4u;
  // The four results as values; with one message of the thread's width the response lands there directly.
  const bool direct = halves == 1 && per_component == span_;
  uint16_t results, first = kMrfPayload, response = 0;
  if (mrf_ && pl.mlen > kMrfPayloadEnd - kMrfPayload) [[unlikely]]
    return fail(ShaderError::TooLarge, "the sampler payload does not fit the message registers");
  if (!temp(results, 4) || (!mrf_ && !temp_regs(first, pl.mlen))) [[unlikely]]
    return false;
  if (!direct && !temp_regs(response, rlen.value())) [[unlikely]]
    return false;
  const uint16_t params = static_cast<uint16_t>(first + (m.header ? 1u : 0u));
  for (uint32_t h = 0; h < halves; ++h) {
    const uint8_t offset = static_cast<uint8_t>(h * width);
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
      Instruction mov = alu(Mnemonic::Mov, msg_dst(static_cast<uint16_t>(params + k * pl.registers_per_slot), Type::F),
                            source_part(v, offset, grf_));
      mov.exec_size = width;
      mov.channel_offset = offset;
      if (!emit(mov)) [[unlikely]]
        return false;
      scratch_next_ = mark;
    }
    SendRequest r;
    r.sfid = static_cast<uint8_t>(e::kSfidSampler);
    r.desc = desc.value();
    r.payload.src0 = m.header ? grf(0, 0, Type::UD) : msg_src(first);
    r.base_mrf = base_mrf(first);
    r.response = grf_dst(direct ? results : response, 0, Type::UW);
    r.exec_size = message;
    const Optional<Instruction> send = build_send(device_, r);
    if (!send.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, "the sampler SEND does not encode");
    Instruction s = send.value();
    s.channel_offset = offset;
    if (!emit(if_encodable(device_, s), "the sampler SEND does not encode")) [[unlikely]]
      return false;
    if (direct) continue;
    for (uint32_t c = 0; c < 4; ++c) {
      Instruction mov = alu(Mnemonic::Mov, destination_part(grf_dst(value_reg(results, c), 0, Type::F), offset, grf_),
                            grf(static_cast<uint16_t>(response + c * per_component), 0, Type::F, kRow));
      mov.exec_size = width;
      mov.channel_offset = offset;
      if (!emit(mov)) [[unlikely]]
        return false;
    }
  }
  return write_results(in, results, Type::F);
}

// KILL and KILL_IF: the live-pixel flag holds the pixels still alive (set from the dispatch mask by the prologue); the enabled channels
// that are killed clear their bit. The render target write is predicated on it.
bool Compiler::emit_kill(const TgsiInst& in) {
  const Operand null_ud = null_operand(Type::UD);
  if (in.op == TgsiOp::Kill) {
    // MOV.z of a nonzero value: the enabled channels' bits become 0, disabled channels keep theirs.
    Instruction kill = alu(Mnemonic::Mov, null_ud, immediate(Type::UD, 1));
    kill.cond_modifier = static_cast<uint8_t>(e::kConditionZe);
    kill.flag_nr = live_nr_;
    kill.flag_subnr = live_sub_;
    return emit(kill);
  }
  // A channel dies where any component is below zero (NaN is not): the comparisons ORed into a mask, then the mask tested.
  uint16_t m, t;
  if (!temp(m) || !temp(t)) [[unlikely]]
    return false;
  for (uint32_t c = 0; c < 4; ++c) {
    const uint16_t mark = scratch_next_;
    Operand a;
    if (!fetch_reg(in.src[0], c, Kind::Float, a)) [[unlikely]]
      return false;
    const uint16_t into = c == 0 ? m : t;
    if (!emit(cmp(e::kConditionLt, grf_dst(into, 0, Type::F), a, immediate(Type::F, 0)))) [[unlikely]]
      return false;
    // Gen4 and Gen5: only bit 0 of CMP's destination is taken as defined (see compare in emit_component).
    if (gen4_ && !emit(alu(Mnemonic::And, grf_dst(into, 0, Type::UD), grf(into, 0, Type::UD, kRow), immediate(Type::UD, 1)))) [[unlikely]]
      return false;
    if (c != 0 && !emit(alu(Mnemonic::Or, grf_dst(m, 0, Type::UD), grf(m, 0, Type::UD, kRow), grf(t, 0, Type::UD, kRow)))) [[unlikely]]
      return false;
    scratch_next_ = mark;
  }
  // (+live) MOV.z.live null, mask: alive channels stay alive where the mask is zero.
  Instruction test = live_predicated(alu(Mnemonic::Mov, null_ud, grf(m, 0, Type::UD, kRow)));
  test.cond_modifier = static_cast<uint8_t>(e::kConditionZe);
  return emit(test);
}

bool Compiler::emit_instruction(const TgsiInst& in) {
  line_ = in.line;
  reset_temps();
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
      i.exec_size = simd_;
      i.no_mask = gen4_;   // Gen4 and Gen5: IF, ELSE and ENDIF run with mask control disabled (11.6.2)
      return emit(predicated(i));
    }
    case TgsiOp::Else: case TgsiOp::EndIf: {
      Instruction i;
      i.op = in.op == TgsiOp::Else ? Mnemonic::Else : Mnemonic::Endif;
      i.exec_size = simd_;
      i.no_mask = gen4_;
      return emit(i);
    }
    case TgsiOp::Kill: case TgsiOp::KillIf: return emit_kill(in);
    case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: return emit_texture(in);
    case TgsiOp::Rcp: case TgsiOp::Rsq: case TgsiOp::Sqrt: case TgsiOp::Ex2: case TgsiOp::Lg2: case TgsiOp::Sin: case TgsiOp::Cos:
    case TgsiOp::Pow: case TgsiOp::Dp2: case TgsiOp::Dp3: case TgsiOp::Dp4: {
      uint16_t t;
      if (!temp(t) || !emit_scalar(in, grf_dst(t, 0, Type::F))) [[unlikely]]
        return false;
      for (uint32_t c = 0; c < 4; ++c) {
        if (!((in.dst.mask >> c) & 1u)) continue;
        const uint16_t mark = scratch_next_;
        const uint32_t id = dst_id(in.dst, c);
        Operand d;
        if (!begin_dst(id, Type::F, d)) [[unlikely]]
          return false;
        const uint64_t before = code_.count();
        if (!emit(alu(Mnemonic::Mov, d, grf(t, 0, Type::F, kRow)))) [[unlikely]]
          return false;
        if (in.dst.saturate && !emit_saturate(before, d)) [[unlikely]]
          return false;
        if (!end_dst(id, d)) [[unlikely]]
          return false;
        scratch_next_ = mark;
      }
      return true;
    }
    case TgsiOp::Xpd: {
      // x = a.y b.z - a.z b.y, y = a.z b.x - a.x b.z, z = a.x b.y - a.y b.x, w = 1.
      static constexpr uint8_t kL[3] = {1, 2, 0}, kR[3] = {2, 0, 1};
      uint16_t t;
      if (!temp(t, 4)) [[unlikely]]
        return false;
      for (uint32_t c = 0; c < 4; ++c) {
        if (!((in.dst.mask >> c) & 1u)) continue;
        const uint16_t mark = scratch_next_;
        const Operand tc = grf_dst(value_reg(t, c), 0, Type::F);
        if (c == 3) {
          if (!emit(alu(Mnemonic::Mov, tc, immediate(Type::F, kFloatOne)))) [[unlikely]]
            return false;
          continue;
        }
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
      return write_results(in, t, Type::F);
    }
    default:
      break;
  }
  // Component-wise. A destination that is also a source is computed into temporaries first, so that a later component still reads the
  // old value of an earlier one.
  bool alias = false;
  for (uint32_t s = 0; s < in.src_count && s < 3; ++s)
    alias = alias || (in.src[s].file == in.dst.file && in.src[s].index == in.dst.index && in.dst.file == TgsiFile::Temp);
  const Type result_type = is_integer_op(in.op) ? Type::UD : Type::F;
  if (alias) {
    uint16_t results;
    if (!temp(results, 4)) [[unlikely]]
      return false;
    for (uint32_t c = 0; c < 4; ++c) {
      if (!((in.dst.mask >> c) & 1u)) continue;
      const uint16_t mark = scratch_next_;
      if (!emit_component(in, c, grf_dst(value_reg(results, c), 0, result_type))) [[unlikely]]
        return false;
      scratch_next_ = mark;
    }
    return write_results(in, results, result_type);
  }
  for (uint32_t c = 0; c < 4; ++c) {
    if (!((in.dst.mask >> c) & 1u)) continue;
    const uint16_t mark = scratch_next_;
    const uint32_t id = dst_id(in.dst, c);
    Operand d;
    if (!begin_dst(id, result_type, d)) [[unlikely]]
      return false;
    const uint64_t before = code_.count();
    if (!emit_component(in, c, d)) [[unlikely]]
      return false;
    if (in.dst.saturate && !emit_saturate(before, d)) [[unlikely]]
      return false;
    if (!end_dst(id, d)) [[unlikely]]
      return false;
    scratch_next_ = mark;
  }
  return true;
}

// --- prologue and epilogue -------------------------------------------------------------------------------------------------------------

// One component of a fragment input into `d`, per register group of channels as the payload delivers them.
bool Compiler::emit_fragment_input(uint32_t i, uint32_t c, const Operand& d) {
  if (gen4_) return emit_gen4_fragment_input(i, c, d);
  const TgsiSemantic sem = p_.input_semantic[i];
  const uint32_t halves = simd_ > 16 ? 2u : 1u;
  const uint8_t half_width = simd_ > 16 ? 16 : simd_;
  if (sem == TgsiSemantic::Face) {
    if (c != 0) return emit(alu(Mnemonic::Mov, d, immediate(Type::F, c == 3 ? kFloatOne : 0u)));
    // +1 front facing, -1 back facing: the back-facing bit of each half's register (r0 before Gen12) into f0.0, then a predicated MOV.
    for (uint32_t h = 0; h < halves; ++h) {
      const Optional<PayloadField> back = subspan_field(g_, SubspanField::BackFacing, static_cast<uint8_t>(fs_.subspans[h].first));
      if (!back.has_value()) [[unlikely]]
        return fail(ShaderError::Unsupported, "no back-facing field");
      Instruction test = alu(Mnemonic::And, null_operand(Type::UD),
                             grf(back.value().reg, static_cast<uint8_t>(back.value().dword * 4u), Type::UD, kScalarRegion),
                             immediate(Type::UD, back.value().mask()));
      test.cond_modifier = static_cast<uint8_t>(e::kConditionNz);
      test.exec_size = half_width;
      test.channel_offset = static_cast<uint8_t>(16u * h);
      if (!emit(test)) [[unlikely]]
        return false;
    }
    return emit(alu(Mnemonic::Mov, d, immediate(Type::F, kFloatOne))) &&
           emit(predicated(alu(Mnemonic::Mov, d, immediate(Type::F, kFloatMinusOne))));
  }
  if (sem == TgsiSemantic::Position) {
    if (c >= 2) {
      // z: the source depth; w: 1 / the source W (the clip-space W interpolated per pixel). One block per 16-channel half.
      for (uint32_t h = 0; h < halves; ++h) {
        const uint16_t from = c == 2 ? fs_.source_depth[h].first : fs_.source_w[h].first;
        const Operand dh = destination_part(d, 16u * h, grf_);
        Instruction inst = c == 2 ? alu(Mnemonic::Mov, dh, grf(from, 0, Type::F, kRow))
                                  : math(static_cast<uint8_t>(e::kMathInv), dh, grf(from, 0, Type::F, kRow));
        inst.exec_size = half_width;
        inst.channel_offset = static_cast<uint8_t>(16u * h);
        if (!emit(inst)) [[unlikely]]
          return false;
      }
      return true;
    }
    // x, y: the pixel positions of each pair of subspans (8 channels) as words, converted, plus the pixel centre.
    uint16_t xy;
    if (!temp_regs(xy, 2)) [[unlikely]]
      return false;
    for (uint32_t j = 0; j < simd_ / 8u; ++j) {
      const uint8_t offset = static_cast<uint8_t>(8u * j);
      const uint8_t subspans = static_cast<uint8_t>(fs_.subspans[j / 2u].first);
      if (!emit(pixel_position_code(device_, subspans, j % 2u, grf_dst(xy, 0, Type::UW), grf_dst(static_cast<uint16_t>(xy + 1), 0, Type::UW)),
                "the pixel position code does not encode", offset)) [[unlikely]]
        return false;
      Instruction mov = alu(Mnemonic::Mov, destination_part(d, offset, grf_), grf(static_cast<uint16_t>(xy + c), 0, Type::UW, kRow));
      mov.exec_size = 8;
      mov.channel_offset = offset;
      if (!emit(mov)) [[unlikely]]
        return false;
    }
    return emit(alu(Mnemonic::Add, d, as_source(d), immediate(Type::F, kFloatHalf)));
  }
  const Optional<SetupLocation> setup = fragment_setup_location(g_, fs_request_, fs_, setup_of_[i], c);
  if (!setup.has_value()) [[unlikely]]
    return fail(ShaderError::Unsupported, "no setup data location");
  if (p_.input_flat[i]) {
    const Optional<Instruction> flat = flat_input_code(device_, d, setup.value());
    if (!flat.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, "the flat input code does not encode");
    Instruction mov = flat.value();
    mov.exec_size = simd_;   // a scalar source: one instruction of the thread's width (split later if it must be)
    return emit(mov);
  }
  // Interpolation per register of barycentric coordinates: 8 channels before Xe2 (two registers per 8 channels, b1 then b2, 11.12.5),
  // 16 from Xe2 (11.12.6).
  const uint32_t rc = register_channels(g_);
  for (uint32_t ch = 0; ch < simd_; ch += rc) {
    const uint32_t h = ch / 16u, q = (ch % 16u) / rc;
    const uint16_t bary = static_cast<uint16_t>(fs_.barycentric[static_cast<uint8_t>(Barycentric::PerspectivePixel)][h].first + 2u * q);
    if (!emit(interpolate_code(device_, destination_part(d, ch, grf_), setup.value(), bary), "the interpolation code does not encode",
              static_cast<uint8_t>(ch))) [[unlikely]]
      return false;
  }
  return true;
}

bool Compiler::emit_prologue() {
  reset_temps();
  if (!fragment_) return true;
  const uint32_t halves = simd_ > 16 ? 2u : 1u;
  if (kills_) {
    // The live-pixel flag = the dispatched pixel mask of each half (the subspan register's pixel mask word).
    for (uint32_t h = 0; h < halves; ++h) {
      const Optional<PayloadField> mask = subspan_field(g_, SubspanField::PixelMask, subspan_register(h));
      if (!mask.has_value()) [[unlikely]]
        return fail(ShaderError::Unsupported, "no pixel mask field");
      Instruction mov = alu(Mnemonic::Mov, live_word(h),
                            grf(mask.value().reg, static_cast<uint8_t>(mask.value().dword * 4u + mask.value().low / 8u), Type::UW, kScalarRegion));
      mov.dst.hstride = 1;
      mov.exec_size = 1;
      mov.no_mask = true;
      if (!emit(mov)) [[unlikely]]
        return false;
    }
  }
  if (gen4_ && !emit_gen4_deltas()) [[unlikely]]
    return false;
  for (uint32_t i = 0; i < p_.inputs; ++i) {
    if (!input_read_[i]) continue;
    for (uint32_t c = 0; c < 4; ++c) {
      if (!((input_read_[i] >> c) & 1u)) continue;
      reset_temps();
      const uint32_t id = kInBase + i * 4u + c;
      Operand d;
      if (!begin_dst(id, Type::F, d) || !emit_fragment_input(i, c, d) || !end_dst(id, d)) [[unlikely]]
        return false;
    }
  }
  return true;
}

// Component `c` of VUE slot `slot`: the output written there, the point size in the header's W, zero elsewhere.
bool Compiler::vue_component(const uint32_t* slot_output, uint32_t point_size, uint32_t slot, uint32_t c, Operand& v) {
  v = immediate(Type::F, 0);
  if (slot == 0) {
    if (c == 3 && point_size != st::kNone && (output_written_[point_size] & 1u)) return value_operand(kOutBase + point_size * 4u, Type::F, v);
    return true;
  }
  const uint32_t o = slot_output[slot];
  if (o != st::kNone && ((output_written_[o] >> c) & 1u)) return value_operand(kOutBase + o * 4u + c, Type::F, v);
  return true;
}

// The VUE in SIMD8 URB writes (11.11.4): the handles (r1), then four registers per slot; parts of at most three slots, the last with EOT.
// From Xe2 the URB is written with LSC stores (emit_vertex_epilogue_lsc).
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
  if (has_urb_through_lsc(g_)) return emit_vertex_epilogue_lsc(slot_output, point_size);
  const uint32_t parts = urb_simd8_write_part_count(vue_slots_, false, false);
  for (uint32_t part = 0; part < parts; ++part) {
    reset_temps();
    const Optional<UrbWritePart> wp = urb_simd8_write_part(vue_slots_, 0, false, false, part);
    if (!wp.has_value()) [[unlikely]]
      return fail(ShaderError::TooLarge, "the VUE does not fit the URB writes");
    const UrbWritePart& w = wp.value();
    // The message at the top of the register file (11.10.1 rule 4 for the EOT write); fills of spilled outputs below it.
    const uint16_t base = static_cast<uint16_t>(reg_end_ - (1u + 4u * w.count));
    scratch_end_ = base;
    Instruction handles = alu(Mnemonic::Mov, grf_dst(base, 0, Type::UD), grf(vs_.urb_handles.first, 0, Type::UD, kRow));
    handles.no_mask = true;
    if (!emit(handles)) [[unlikely]]
      return false;
    for (uint32_t k = 0; k < w.count; ++k) {
      for (uint32_t c = 0; c < 4; ++c) {
        const uint16_t mark = scratch_next_;
        Operand v;
        if (!vue_component(slot_output, point_size, w.first + k, c, v) ||
            !emit(alu(Mnemonic::Mov, grf_dst(static_cast<uint16_t>(base + 1 + 4 * k + c), 0, Type::F), v))) [[unlikely]]
          return false;
        scratch_next_ = mark;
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
    r.exec_size = simd_;
    r.eot = w.last;
    if (!emit(build_send(device_, r), "the URB write does not encode")) [[unlikely]]
      return false;
  }
  return true;
}

// Xe2 and later (11.11.4): one LSC store of four D32 elements per VUE slot to the URB, the address payload the handles (r1) and the slot's
// offset (16 bytes a slot) in the base-offset field, the data the four component registers; the last store carries EOT.
bool Compiler::emit_vertex_epilogue_lsc(const uint32_t* slot_output, uint32_t point_size) {
  for (uint32_t slot = 0; slot < vue_slots_; ++slot) {
    reset_temps();
    const uint16_t base = static_cast<uint16_t>(reg_end_ - 5u);
    scratch_end_ = base;
    Instruction handles = alu(Mnemonic::Mov, grf_dst(base, 0, Type::UD), grf(vs_.urb_handles.first, 0, Type::UD, kRow));
    handles.no_mask = true;
    if (!emit(handles)) [[unlikely]]
      return false;
    for (uint32_t c = 0; c < 4; ++c) {
      const uint16_t mark = scratch_next_;
      Operand v;
      if (!vue_component(slot_output, point_size, slot, c, v) ||
          !emit(alu(Mnemonic::Mov, grf_dst(static_cast<uint16_t>(base + 1 + c), 0, Type::F), v))) [[unlikely]]
        return false;
      scratch_next_ = mark;
    }
    UrbLscMessage m;
    m.op = UrbLscOp::Store;
    m.components = 4;
    m.channels = simd_;
    m.global_offset_slots = slot;
    const Optional<Descriptor> desc = urb_lsc_descriptor(g_, m);
    const Optional<uint32_t> ex = urb_lsc_ex_bits(g_, m);
    if (!desc.has_value() || !ex.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, "the URB store does not fit its descriptor");
    SendRequest r;
    r.sfid = static_cast<uint8_t>(e::kSfidUrb);
    r.desc = desc.value();
    r.ex_function_bits = ex.value();
    r.payload.src0 = grf(base, 0, Type::UD);
    r.payload.src1 = grf(static_cast<uint16_t>(base + 1), 0, Type::UD);
    r.payload.ex_mlen = 4;
    r.exec_size = simd_;
    r.eot = slot + 1 == vue_slots_;
    if (!emit(build_send(device_, r), "the URB store does not encode")) [[unlikely]]
      return false;
  }
  return true;
}

// One render target write. On Gen11 the render target index sits in extended descriptor bits 15:12 (11.11.3), which the immediate
// extended descriptor of SENDS cannot hold (it stores bits 31:16 and the length, 11.10.3): a write to a target other than 0 takes the
// extended descriptor from a0.2 instead, with the SFID in its bits 3:0 (11.10.3, register extended descriptor). From Gen12 the SEND
// encoding holds those bits.
bool Compiler::emit_render_target_send(const RenderTargetSend& s, uint8_t channel_offset) {
  if (g_ != Generation::Gen11 || s.write.render_target_index == 0) {
    const Optional<Instruction> built = build_render_target_write(device_, s);
    if (!built.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, "the render target write does not encode");
    Instruction send = built.value();
    send.channel_offset = channel_offset;
    return emit(if_encodable(device_, send), "the render target write does not encode");
  }
  RenderTargetSend probe = s;
  probe.write.render_target_index = 0;
  const Optional<Instruction> base = build_render_target_write(device_, probe);
  const Optional<uint32_t> ex = render_target_write_ex_bits(g_, s.write);
  if (!base.has_value() || !ex.has_value()) [[unlikely]]
    return fail(ShaderError::Unsupported, "the render target write does not encode");
  Instruction send = base.value();
  send.channel_offset = channel_offset;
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

// The render target writes (11.11.3): one per colour target (SIMD8 or SIMD16 single source, SIMD32 single source from Xe2, two SIMD16
// messages with slot groups 0 and 1 for SIMD32 before Xe2, rule 3), the last with "last render target" and EOT; a null render target
// write when the shader writes no colour; the computed depth in each; predicated on the live-pixel flag when it kills (Gen11 and later,
// and Gen8 to Gen10 without a header), or the flag in the header's pixel mask.
bool Compiler::emit_fragment_epilogue() {
  if (gen4_) return emit_gen4_fragment_epilogue();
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
  const uint32_t halves = message_halves();
  const uint8_t width = message_width();
  const RtWriteSubtype subtype = width == 8 ? RtWriteSubtype::Simd8 : (width == 16 ? RtWriteSubtype::Simd16 : RtWriteSubtype::Simd32);
  for (uint32_t n = 0; n < sends; ++n) {
    for (uint32_t h = 0; h < halves; ++h) {
      reset_temps();
      const uint32_t t = order[n];
      const bool last = n + 1 == sends && h + 1 == halves;
      const uint8_t offset = static_cast<uint8_t>(h * width);
      RenderTargetWrite w;
      w.subtype = subtype;
      w.binding_table_index = static_cast<uint8_t>(t);
      w.render_target_index = static_cast<uint8_t>(t);
      w.slot_group_high = h == 1;
      // "Last render target" marks the final write of each pixel: both halves of the last target; EOT only the final message.
      w.last_render_target = n + 1 == sends;
      w.source_depth = writes_depth;
      // Before Gen8 the message has no null render target bit: the write goes to binding table entry 0, which the family unit points at a
      // null surface when kRenderTargetMask is 0.
      w.null_render_target = writes == 0 && g_ >= Generation::Gen8;
      w.discards = kills_;
      // Gen6 to Gen10 also need the header for any write when the pipeline has more than one render target (11.11.3 payload table).
      w.header = render_target_write_needs_header(g_, w) || (g_ < Generation::Gen11 && targets > 1);
      const Optional<RtPayload> payload = render_target_payload(g_, w);
      if (!payload.has_value()) [[unlikely]]
        return fail(ShaderError::Unsupported, "no render target payload");
      const RtPayload& pl = payload.value();
      w.mlen = pl.mlen;
      // The message at the top of the register file (11.10.1 rule 4); fills of spilled outputs below it.
      if (pl.mlen > (mrf_ ? uint32_t(kMrfPayloadEnd - kMrfPayload) : kTempValues * span_)) [[unlikely]]
        return fail(ShaderError::TooLarge, "the render target write does not fit the temporary area");
      const uint16_t base = mrf_ ? kMrfPayload : static_cast<uint16_t>(reg_end_ - pl.mlen);
      if (!mrf_) scratch_end_ = base;
      uint16_t at = base;
      const uint32_t o = color_of[t];
      for (uint32_t k = 0; k < pl.count; ++k) {
        const RtPayloadItem item = pl.items[k];
        if (item == RtPayloadItem::Header) {
          if (!emit(render_target_header_code(device_, msg_dst(at, Type::UD), w, live_word(h)), "the render target header code does not encode"))
            [[unlikely]]
            return false;
        } else {
          uint32_t id = st::kNone;
          if (item >= RtPayloadItem::Red && item <= RtPayloadItem::Alpha && o != st::kNone) {
            const uint32_t c = static_cast<uint32_t>(item) - static_cast<uint32_t>(RtPayloadItem::Red);
            if ((output_written_[o] >> c) & 1u) id = kOutBase + o * 4u + c;
          } else if (item == RtPayloadItem::SourceDepth) {
            id = kOutBase + depth * 4u + 2u;
          }
          const uint16_t mark = scratch_next_;
          Operand v = immediate(Type::F, 0);
          if (id != st::kNone && !value_operand(id, Type::F, v)) [[unlikely]]
            return false;
          Instruction mov = alu(Mnemonic::Mov, msg_dst(at, Type::F), source_part(v, offset, grf_));
          mov.exec_size = width;
          mov.channel_offset = offset;
          if (!emit(mov)) [[unlikely]]
            return false;
          scratch_next_ = mark;
        }
        at = static_cast<uint16_t>(at + pl.registers[k]);
      }
      RenderTargetSend s;
      s.write = w;
      s.payload.src0 = msg_src(base);
      s.exec_size = width;
      s.eot = last;
      s.predicated = kills_ && !w.header;
      s.flag_nr = live_nr_;
      s.flag_subnr = live_sub_;
      if (!emit_render_target_send(s, offset)) [[unlikely]]
        return false;
    }
  }
  return true;
}

// The render target writes of Gen4, G45 and Gen5 (11.11.3, 11.12.9). When the antialias register is in the payload only because line
// antialiasing is sometimes on, r1.6 bit 26 says per primitive whether the write carries it: AND.nz sets f0.0 from the bit and a predicated
// JMPI skips the write without it, so the thread runs exactly one of the two complete sequences, each ending with EOT.
bool Compiler::emit_gen4_fragment_epilogue() {
  if (!fs4_.runtime_aa_select) return emit_gen4_writes(fs4_.aa_dest_stencil.present());
  Instruction test = alu(Mnemonic::And, null_operand(Type::UD),
                         grf(kGen4LineAaBit.reg, static_cast<uint8_t>(kGen4LineAaBit.dword * 4u), Type::UD, kScalarRegion),
                         immediate(Type::UD, kGen4LineAaBit.mask()));
  test.cond_modifier = static_cast<uint8_t>(e::kConditionNz);
  test.exec_size = 1;
  test.no_mask = true;
  Instruction jmpi;
  jmpi.op = Mnemonic::Jmpi;
  jmpi.exec_size = 1;
  jmpi.no_mask = true;
  if (!emit(test)) [[unlikely]]
    return false;
  jmpi_at_ = static_cast<uint32_t>(code_.count());
  if (!emit(predicated(jmpi)) || !emit_gen4_writes(false)) [[unlikely]]
    return false;
  jmpi_target_ = static_cast<uint32_t>(code_.count());
  return emit_gen4_writes(true);
}

// One sequence of render target writes: per colour target the payload in m1 upward (header: r0 by the implied move and r1, the pixel mask
// in r0.0's low word when the kernel discards; [the AA alpha / destination stencil register]; the colours, SIMD16 interleaved as R, G, B, A
// of channels 0 to 7, then of channels 8 to 15; [the source depth: computed, or the payload's when the IZ table sends it on]; [the
// destination depth]) and a SEND to the data port write (SEND, not SENDC), the last with "last render target" and EOT. The values are
// read (spilled ones filled into temporaries) before the first message register is written: the payload can reach m15, where fills build
// their scratch headers.
bool Compiler::emit_gen4_writes(bool aa) {
  uint32_t color_of[kMaxColorTargets];
  for (uint32_t& c : color_of) c = st::kNone;
  uint32_t depth = st::kNone;
  const uint32_t targets = options_.color_targets < kMaxColorTargets ? options_.color_targets : kMaxColorTargets;
  for (uint32_t o = 0; o < p_.outputs; ++o) {
    if (p_.output_semantic[o] == TgsiSemantic::Position) {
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
  uint8_t order[kMaxColorTargets];
  uint32_t writes = 0;
  rt_mask_ = 0;
  for (uint32_t t = 0; t < targets; ++t)
    if (color_of[t] != st::kNone) {
      order[writes++] = static_cast<uint8_t>(t);
      rt_mask_ |= 1u << t;
    }
  if (writes == 0) order[0] = 0;
  const uint32_t sends = writes ? writes : 1;
  const uint32_t quarters = simd_ / 8u;
  const bool source_depth = writes_depth_ || fs4_.source_depth_to_rt;
  for (uint32_t n = 0; n < sends; ++n) {
    reset_temps();
    const uint32_t t = order[n];
    const uint32_t o = color_of[t];
    RenderTargetWrite w;
    w.subtype = simd_ == 8 ? RtWriteSubtype::Simd8 : RtWriteSubtype::Simd16;
    w.binding_table_index = static_cast<uint8_t>(t);
    w.last_render_target = n + 1 == sends;
    w.aa_alpha_stencil = aa;
    w.source_depth = source_depth;
    w.destination_depth = fs4_.dest_depth.present();
    w.discards = kills_;
    w.header = true;
    const Optional<RtPayload> payload = render_target_payload(g_, w);
    if (!payload.has_value()) [[unlikely]]
      return fail(ShaderError::Unsupported, "no render target payload");
    w.mlen = payload.value().mlen;
    if (w.mlen > kMrfCount - kMrfPayload) [[unlikely]]
      return fail(ShaderError::TooLarge, "the render target write does not fit the message registers");
    // The values first: colours R, G, B, A, then the depth.
    Operand value[5];
    for (uint32_t c = 0; c < 5; ++c) {
      value[c] = immediate(Type::F, 0);
      uint32_t id = st::kNone;
      if (c < 4 && o != st::kNone && ((output_written_[o] >> c) & 1u)) id = kOutBase + o * 4u + c;
      if (c == 4 && writes_depth_) id = kOutBase + depth * 4u + 2u;
      if (id != st::kNone && !value_operand(id, Type::F, value[c])) [[unlikely]]
        return false;
    }
    if (!emit(render_target_header_code(device_, msg_dst(kMrfPayload, Type::UD), w, live_word(0)), "the render target header code does not encode"))
      [[unlikely]]
      return false;
    uint16_t at = kMrfPayload + 2;
    if (aa) {
      Instruction mov = alu(Mnemonic::Mov, msg_dst(at, Type::UD), grf(fs4_.aa_dest_stencil.first, 0, Type::UD, kRow));
      mov.exec_size = 8;
      mov.no_mask = true;
      if (!emit(mov)) [[unlikely]]
        return false;
      ++at;
    }
    // Per 8 channels q: component c at at + 4q + c.
    for (uint32_t q = 0; q < quarters; ++q)
      for (uint32_t c = 0; c < 4; ++c) {
        Instruction mov = alu(Mnemonic::Mov, msg_dst(static_cast<uint16_t>(at + 4u * q + c), Type::F), source_part(value[c], 8u * q, grf_));
        mov.exec_size = 8;
        mov.channel_offset = static_cast<uint8_t>(8u * q);
        if (!emit(mov)) [[unlikely]]
          return false;
      }
    at = static_cast<uint16_t>(at + 4u * quarters);
    // The depths: one register per 8 channels; the payload's source depth when the shader does not compute it.
    const auto depth_copy = [&](const Operand& from) {
      for (uint32_t q = 0; q < quarters; ++q) {
        Instruction mov = alu(Mnemonic::Mov, msg_dst(static_cast<uint16_t>(at + q), Type::F), source_part(from, 8u * q, grf_));
        mov.exec_size = 8;
        mov.channel_offset = static_cast<uint8_t>(8u * q);
        if (!emit(mov)) [[unlikely]]
          return false;
      }
      at = static_cast<uint16_t>(at + quarters);
      return true;
    };
    if (source_depth && !depth_copy(writes_depth_ ? value[4] : grf(fs4_.source_depth.first, 0, Type::F, kRow))) [[unlikely]]
      return false;
    if (w.destination_depth && !depth_copy(grf(fs4_.dest_depth.first, 0, Type::F, kRow))) [[unlikely]]
      return false;
    if (at != kMrfPayload + w.mlen) [[unlikely]]
      return fail(ShaderError::Unsupported, "internal: the render target payload length disagrees with its parts");
    RenderTargetSend s;
    s.write = w;
    s.payload.src0 = grf(0, 0, Type::UD);
    s.base_mrf = static_cast<uint8_t>(kMrfPayload);
    s.exec_size = simd_;
    s.eot = n + 1 == sends;
    if (!emit_render_target_send(s, 0)) [[unlikely]]
      return false;
  }
  return true;
}

// --- assembly and metadata -------------------------------------------------------------------------------------------------------------

// SIMD32 before Xe2: an operand of a value covers four registers, two more than 6.1 rule 6 allows, so every ALU instruction wider than
// max_width_ becomes two halves with channel offsets 0 and 16 and every operand moved to the half's elements. Control flow and messages are
// built at their own widths and never split.
bool Compiler::push_split(List<Instruction>& out, const Instruction& inst) {
  const bool splittable = !is_send(inst.op) && inst.op != Mnemonic::If && inst.op != Mnemonic::Else && inst.op != Mnemonic::Endif;
  // MATH is at most 8 wide on Gen6 and Gen7 (11.5 rule 3).
  const uint8_t limit = inst.op == Mnemonic::Math && g_ <= Generation::Gen7_5 ? 8 : max_width_;
  if (inst.exec_size <= limit || !splittable) {
    if (!out.push_back(inst)) [[unlikely]]
      return fail(ShaderError::OutOfMemory, "out of memory");
    return true;
  }
  const uint8_t half = static_cast<uint8_t>(inst.exec_size / 2u);
  for (uint32_t h = 0; h < 2; ++h) {
    Instruction part = inst;
    part.exec_size = half;
    part.channel_offset = static_cast<uint8_t>(inst.channel_offset + h * half);
    part.dst = destination_part(inst.dst, h * half, grf_);
    for (uint32_t k = 0; k < 3; ++k) part.src[k] = source_part(inst.src[k], h * half, grf_);
    if (!push_split(out, part)) [[unlikely]]
      return false;
  }
  return true;
}

bool Compiler::split_wide(List<Instruction>& out) {
  // The JMPI of the run-time antialias choice and its target keep their places through the split (neither is split: the JMPI is one
  // channel wide, the target is the first instruction of a render target write).
  uint32_t at = 0;
  for (const Instruction& inst : code_.view()) {
    if (at == jmpi_at_) jmpi_at_ = static_cast<uint32_t>(out.count());
    else if (at == jmpi_target_) jmpi_target_ = static_cast<uint32_t>(out.count());
    ++at;
    if (!push_split(out, inst)) [[unlikely]]
      return false;
  }
  // Gen4 to Gen6 name the channels with compression control (5.5): a 16-wide instruction is compressed (2), an 8-wide one at channel 8
  // the "second half" (1).
  if (g_ <= Generation::Gen6) {
    for (Instruction& inst : out.view()) {
      if (inst.exec_size == 16 && inst.channel_offset == 0) inst.compression = 2;
      else if (inst.exec_size <= 8 && inst.channel_offset == 8) inst.compression = 1;
      else if (inst.channel_offset != 0) [[unlikely]]
        return fail(ShaderError::Unsupported, "internal: an instruction at a channel offset compression control cannot name");
      inst.channel_offset = 0;
    }
  }
  // Xe3P: source 1 of two- and three-source instructions has no region fields, only a bit choosing a full vector <1;1,0> or a scalar
  // (11.2.2). A contiguous row <W;W,1> reads the same elements as <1;1,0>, so it is written that way.
  if (g_ >= Generation::Xe3P) {
    for (Instruction& inst : out.view()) {
      Operand& s1 = inst.src[1];
      if (is_send(inst.op) || s1.file != RegFile::Grf || s1.indirect) continue;
      if (s1.region.hstride == 1 && s1.region.width != 0 && s1.region.vstride == s1.region.width) s1.region = Region{1, 1, 0};
    }
  }
  return true;
}

bool Compiler::finish() {
  List<Instruction> program(allocator_);
  if (!split_wide(program)) [[unlikely]]
    return false;
  KernelBuilder builder(allocator_, device_);
  if (jmpi_at_ == st::kNone) {
    if (!builder.emit(program.view())) [[unlikely]]
      return fail(ShaderError::OutOfMemory, "out of memory");
  } else {
    // The JMPI over the write without the antialias register goes to a label bound before the write with it.
    const ArrayView<const Instruction> all = program.view();
    if (!(jmpi_at_ < jmpi_target_ && jmpi_target_ < all.size())) [[unlikely]]
      return fail(ShaderError::Unsupported, "internal: the antialias branch lost its target");
    const Label label = builder.create_label();
    if (!builder.emit(all.first(jmpi_at_)) || !builder.emit_branch(all[jmpi_at_], label) ||
        !builder.emit(all.subview(jmpi_at_ + 1u, jmpi_target_ - jmpi_at_ - 1u)) || !builder.bind(label) ||
        !builder.emit(all.subview(jmpi_target_, all.size() - jmpi_target_))) [[unlikely]]
      return fail(ShaderError::OutOfMemory, "out of memory");
  }
  AssembleOptions options;
  options.workaround.dispatch_width = simd_;
  options.workaround.scratch_first = wa_first_;
  options.workaround.scratch_count = kWaCount;
  // A flag the program leaves alone for Wa_1407528679's live-channel mask: f1.0 when the program uses f0 only (f0.0 for conditions, f0.1
  // for the live pixels up to SIMD16), f2 from Xe2 (four flag registers), none for a SIMD32 kernel that kills before Xe2 (f0 and f1 used).
  if (g_ <= Generation::Gen6) {
    options.workaround.scratch_flag_available = false;   // one flag register, f0 (both words in use)
  } else if (simd_ < 32 || !kills_) {
    options.workaround.scratch_flag_available = true;
    options.workaround.scratch_flag_nr = 1;
  } else if (flag_register_count(g_) > 2) {
    options.workaround.scratch_flag_available = true;
    options.workaround.scratch_flag_nr = 2;
  } else if (save_live_flag_) {
    // f1 holds the live pixels, but every scratch message saves it to a register and restores it around the SEND (emit_scratch), so the
    // pass may build its live-channel mask there.
    options.workaround.scratch_flag_available = true;
    options.workaround.scratch_flag_nr = 1;
  }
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
    uint32_t loc = fragment_ ? setup_of_[i] : element_of_[i];
    // Gen4/5: setup input 0 is the position, so input k of the program is setup input k + 1 (VUE slot 2 + k + 1 ... see the header).
    if (gen4_ && fragment_ && loc != st::kNone) loc += 1u;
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
  t[st::kDispatchSimd] = simd_;
  uint32_t used = highest_reg_ + 1u;
  used = used < reg_end_ ? reg_end_ : used;   // the temporaries and the EOT payload
  t[st::kRegistersUsed] = used;
  t[st::kConstantStart] = constant_first_;
  t[st::kConstantRegisters] = constant_registers_;
  t[st::kTextureBindingBase] = kShaderTextureBindingBase;
  t[st::kPrefetchPadding] = kInstructionPrefetchBytes;
  t[st::kPayloadRegisters] = value_first_;
  t[st::kSgvElement] = sgv_element_;
  t[st::kVertexIdComponent] = vertex_id_component_;
  t[st::kInstanceIdComponent] = instance_id_component_;
  t[st::kScratchBytes] = uint32_t(spill_slots_) * span_ * grf_;
  t[st::kSpilledValues] = spill_slots_;
  if (!fragment_) {
    t[st::kInputStart] = vs_.attributes.first;
    t[st::kInputRegisters] = vs_.attributes.count;
    t[st::kVertexElements] = elements_;
    t[st::kVueSlots] = vue_slots_;
  } else if (gen4_) {
    // Barycentric modes and source W do not exist before Gen6: the payload is the one of 11.12.9.
    t[st::kInputStart] = fs4_.setup.first;
    t[st::kInputRegisters] = fs4_.setup.count;
    t[st::kSourceDepth] = fs4_.source_depth.present();
    t[st::kSetupInputs] = gen4_setup_inputs_;
    t[st::kRenderTargetMask] = rt_mask_;
    t[st::kKills] = kills_;
    t[st::kComputedDepth] = writes_depth;
    t[st::kIzIndex] = iz_;
    t[st::kAaStencilRegister] = fs4_.aa_dest_stencil.present();
    t[st::kDestinationDepth] = fs4_.dest_depth.present();
    t[st::kSourceDepthToTarget] = fs4_.source_depth_to_rt || writes_depth;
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
  fragment_ = p_.fragment;
  if (!choose_width() || !scan() || !layout() || !allocate()) return error_;
  save_live_flag_ = spill_slots_ > 0 && simd_ == 32 && kills_ && flag_register_count(g_) <= 2 &&
                    workaround_applies(device_, Workaround::Wa1407528679);
  if (!emit_prologue()) return error_;
  for (const TgsiInst& in : p_.instructions)
    if (!emit_instruction(in)) return error_;
  line_ = 0;
  const bool ok = fragment_ ? emit_fragment_epilogue() : emit_vertex_epilogue();
  if (!ok || !finish()) return error_;
  return ShaderError::None;
}

}  // namespace

bool shader_backend_supports(Generation g) { return g >= Generation::Gen4; }

bool shader_backend_supports(Generation g, gpu::ShaderBackendStage stage) {
  return (stage == ShaderBackendStage::Vertex || stage == ShaderBackendStage::Fragment) && g >= Generation::Gen4;
}

const char* IntelEuShaderBackend::name() const { return kNames[static_cast<uint8_t>(device_.generation) % kGenerationCount]; }

bool IntelEuShaderBackend::supports(gpu::ShaderBackendStage stage) const {
  return shader_backend_supports(device_.generation, stage);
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
  // Gen4 to Gen7.5 vertex threads are 4x2 (11.12.8): the vec4 code generator.
  if (!program->fragment && device_.generation < Generation::Gen8)
    return shader_detail::compile_vec4_vertex(allocator_, device_, config_, *program, options, out);
  Compiler compiler(allocator_, device_, config_, *program, options, out);
  return compiler.run();
}

}  // namespace hardware::intel_eu
