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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMacros.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPushGroup.hpp"

namespace hardware::nv_turing {

using nv_memfifo::NvMemFifoPushWriter;

namespace {

namespace t = mthd::threed;
namespace c = mthd::compute;
using Op = NvTuringMmeOp;
using Src = NvTuringMmeOutSource;
using Pred = NvTuringMmePred;

constexpr uint8_t Z = kMmeRegZero, IMM = kMmeRegImm, IMMP = kMmeRegImmPair, IMM32 = kMmeRegImm32, L0 = kMmeRegLoad0, L1 = kMmeRegLoad1;

constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr bool fits(uint64_t value, uint32_t bits) { return (value >> bits) == 0; }

bool is_3d(uint16_t cls) {
  for (const uint16_t known : t::kClasses) {
    if (known == cls) return true;
  }
  return false;
}
bool is_blackwell_3d(uint16_t cls) { return cls == 0xcd97 || cls == 0xce97; }

// A method source value: bits 11:0 the method >> 2, bits 15:12 the increment after each emit (11.9 "Outputs").
constexpr uint16_t method_code(uint32_t method, uint32_t increment) { return static_cast<uint16_t>((increment << 12) | (method >> 2)); }

constexpr NvTuringMmeAlu alu(Op op, uint8_t dst, uint8_t src0, uint8_t src1, uint16_t imm = 0) { return NvTuringMmeAlu{op, dst, src0, src1, imm}; }
// An ALU slot that changes nothing but carries an immediate (ADD ZERO, ZERO, ZERO; ADD only touches the carry).
constexpr NvTuringMmeAlu idle(uint16_t imm = 0) { return alu(Op::Add, Z, Z, Z, imm); }
constexpr NvTuringMmeAlu mov(uint8_t dst, uint8_t src, uint16_t imm = 0) { return alu(Op::Add, dst, src, Z, imm); }

NvTuringMmeInst inst(NvTuringMmeAlu a0, NvTuringMmeAlu a1 = idle(), NvTuringMmeOut o0 = {}, NvTuringMmeOut o1 = {},
                     Pred mode = Pred::UUUU, uint8_t pred = Z) {
  NvTuringMmeInst in;
  in.pred_mode = mode;
  in.pred = pred;
  in.alu[0] = a0;
  in.alu[1] = a1;
  in.out[0] = o0;
  in.out[1] = o1;
  return in;
}

// A branch immediate: bits 12:0 the signed offset, bit 15 the compare result that takes the branch.
constexpr uint16_t branch_imm(int32_t offset, bool when) {
  return static_cast<uint16_t>((static_cast<uint32_t>(offset) & 0x1fffu) | (when ? 0x8000u : 0u));
}
// BEQ ZERO, ZERO taken with offset -4096: the macro ends after this instruction (11.9).
constexpr NvTuringMmeAlu end_macro() { return alu(Op::Beq, Z, Z, Z, branch_imm(-4096, true)); }

// Appends encoded instructions to the library's word array; remembers a failure (no room) until ok() is read.
class Assembler {
 public:
  explicit Assembler(ArrayView<uint32_t> words) : words_(words) {}
  uint32_t here() const { return count_; }
  void put(const NvTuringMmeInst& in) {
    if (uint64_t{count_ + 1} * kMmeWordsPerInst > words_.size()) [[unlikely]] {
      ok_ = false;
      return;
    }
    uint32_t encoded[kMmeWordsPerInst];
    nv_turing_mme_encode(in, encoded);
    for (uint32_t w = 0; w < kMmeWordsPerInst; ++w) words_[uint64_t{count_} * kMmeWordsPerInst + w] = encoded[w];
    ++count_;
  }
  // Rewrites the immediate of one ALU of an earlier instruction (forward branch and loop lengths).
  void patch(uint32_t index, uint32_t slot, uint16_t imm) {
    if (index >= count_ || slot > 1) [[unlikely]] {
      ok_ = false;
      return;
    }
    uint32_t encoded[kMmeWordsPerInst];
    for (uint32_t w = 0; w < kMmeWordsPerInst; ++w) encoded[w] = words_[uint64_t{index} * kMmeWordsPerInst + w];
    NvTuringMmeInst in = nv_turing_mme_decode(encoded);
    in.alu[slot].imm = imm;
    nv_turing_mme_encode(in, encoded);
    for (uint32_t w = 0; w < kMmeWordsPerInst; ++w) words_[uint64_t{index} * kMmeWordsPerInst + w] = encoded[w];
  }
  [[nodiscard]] bool ok() const { return ok_; }

 private:
  ArrayView<uint32_t> words_;
  uint32_t count_ = 0;
  bool ok_ = true;
};

// The EXTENDED operation x = 0x1000, y = 1: wait until the MME_DMA_READ_FIFOED data has arrived (11.9). ALU1 carries the 1 as
// IMMPAIR; `a1` is what else ALU1 does (it must not need its own immediate).
NvTuringMmeInst fifo_barrier(NvTuringMmeAlu a1) {
  a1.imm = 1;
  return inst(alu(Op::Extended, Z, IMM, IMMP, 0x1000), a1);
}

// ---- SetPrivReg (11.10). Parameters: value, mask, register. ----
void assemble_set_priv_reg(Assembler& a) {
  const uint32_t scratch0 = mthd::at(t::kSetMmeShadowScratch, t::kSetMmeShadowScratchStride, 0);
  a.put(inst(mov(0, L0), mov(1, L1)));                                                     // R0 value, R1 mask
  a.put(inst(mov(2, L0), alu(Op::Add, 3, IMM, Z, 1)));                                     // R2 register, R3 = 1 (completion)
  a.put(inst(idle(method_code(t::kWaitForIdle, 0)), idle(), {Src::Imm0, Src::Alu0}));        // WAIT_FOR_IDLE = 0
  // SCRATCH(0) = 0 (ALU0 adds zeros and carries the method), SCRATCH(1) = value, then SCRATCH(2) = mask.
  a.put(inst(idle(method_code(scratch0, 1)), mov(Z, 0), {Src::Imm0, Src::Alu0}, {Src::None, Src::Alu1}));
  a.put(inst(mov(Z, 1), idle(), {Src::None, Src::Alu0}));
  a.put(inst(idle(method_code(t::kSetFalcon04, 0)), mov(Z, 2), {Src::Imm0, Src::Alu1}));                   // SET_FALCON04 = register
  const uint32_t poll = a.here();
  a.put(inst(alu(Op::State, 4, IMM, Z, static_cast<uint16_t>(kNvTuringScratchState))));                   // R4 = scratch0
  a.put(inst(alu(Op::Beq, Z, 4, 3, branch_imm(-4096, true))));                                            // == 1: done
  // NO_OPERATION = 0, then back to the poll.
  const int32_t back = static_cast<int32_t>(poll) - static_cast<int32_t>(a.here());
  a.put(inst(idle(method_code(t::kNoOperation, 0)), alu(Op::Beq, Z, Z, Z, branch_imm(back, true)), {Src::Imm0, Src::Alu0}));
}

// ---- DrawIndirect / DrawIndexedIndirect (11.7). Parameters: SET_DRAW_CONTROL_A, records n (>= 1), pad words between records, the
// index of the first record among all draws, whether a count word comes first; then (FIFO) the count word and the records. ----
//
// Registers: R0 control, R1 n, R2 pad, R3 base, R4 has_count, R5 limit (records of this call to draw), R6-R8 and R16-R17 scratch,
// R9 count, R10 instances, R11 first, R12 first instance, R13 vertex offset, R14 draw condition, R15 record index.
void assemble_draw_indirect(Assembler& a, bool indexed) {
  a.put(inst(mov(0, L0), mov(1, L1)));
  a.put(inst(mov(2, L0), mov(3, L1)));
  a.put(inst(mov(4, L0), mov(15, Z)));                         // R15 = 0
  a.put(fifo_barrier(mov(5, 1)));                              // R5 = n
  // With a count word: limit = min(n, count > base ? count - base : 0).
  const uint32_t skip = a.here();
  a.put(inst(alu(Op::Beq, Z, 4, Z, 0)));                       // patched: has_count == 0 -> after the block
  a.put(inst(mov(6, L0), alu(Op::Sleu, 7, 6, 3)));             // R6 count, R7 = count <= base
  a.put(inst(alu(Op::Sub, 6, 6, 3)));                          // R6 = count - base
  a.put(inst(mov(6, Z), idle(), {}, {}, Pred::TUUU, 7));       // count <= base: none
  a.put(inst(alu(Op::Sltu, 8, 6, 5)));
  a.put(inst(mov(5, 6), idle(), {}, {}, Pred::TUUU, 8));       // fewer than n left
  a.patch(skip, 0, branch_imm(static_cast<int32_t>(a.here() - skip), true));

  const uint32_t loop = a.here();
  a.put(inst(alu(Op::Loop, Z, 1, Z, 0)));                      // patched: body length
  a.put(inst(mov(9, L0), mov(10, L1)));                        // count, instances
  if (indexed) {
    a.put(inst(mov(11, L0), mov(13, L1)));                     // first index, vertex offset
    a.put(inst(mov(12, L0)));                                  // first instance
  } else {
    a.put(inst(mov(11, L0), mov(12, L1)));                     // first vertex, first instance
  }
  // R14 = index < limit && count != 0 && instances != 0 (all ones or zero).
  a.put(inst(alu(Op::Sltu, 14, 15, 5), alu(Op::Seq, 16, 9, Z)));
  a.put(inst(alu(Op::Seq, 17, 10, Z), alu(Op::Or, 16, 16, 17)));
  a.put(inst(alu(Op::Xor, 16, 16, IMM, 0xffff), alu(Op::And, 14, 14, 16)));
  // The draw, under R14: SET_GLOBAL_BASE_VERTEX_INDEX, _INSTANCE_INDEX; SET_DRAW_CONTROL_A, _B; the begin/end pair.
  a.put(inst(mov(Z, indexed ? 13 : Z, method_code(t::kSetGlobalBaseVertexIndex, 1)), mov(Z, 12), {Src::Imm0, Src::Alu0},
             {Src::None, Src::Alu1}, Pred::TTTT, 14));
  a.put(inst(mov(Z, 0, method_code(t::kSetDrawControlA, 1)), mov(Z, 10), {Src::Imm0, Src::Alu0}, {Src::None, Src::Alu1}, Pred::TTTT, 14));
  if (indexed) {
    // DRAW_INDEX_BUFFER_BEGIN_END_A/B follow SET_DRAW_CONTROL_B: the run of four NVK writes.
    a.put(inst(mov(Z, 11), mov(Z, 9), {Src::None, Src::Alu0}, {Src::None, Src::Alu1}, Pred::TTTT, 14));
  } else {
    a.put(inst(mov(Z, 11, method_code(t::kDrawVertexArrayBeginEndA, 1)), mov(Z, 9), {Src::Imm0, Src::Alu0}, {Src::None, Src::Alu1},
               Pred::TTTT, 14));
  }
  // Skip the pad words after every record but the last.
  a.put(inst(alu(Op::Add, 16, 15, IMM, 1), alu(Op::Seq, 16, 16, 1)));      // R16 = this is the last record
  a.put(inst(alu(Op::Seq, 17, 2, Z), alu(Op::Or, 16, 16, 17)));            // ... or there is no pad
  const uint32_t pad = a.here();
  a.put(inst(alu(Op::Beq, Z, 16, Z, 0)));                                  // patched: R16 != 0 -> the increment
  a.put(inst(alu(Op::Loop, Z, 2, Z, 2)));                                  // pad times:
  a.put(inst(mov(Z, L0)));                                                 //   drop one word
  a.patch(pad, 0, branch_imm(static_cast<int32_t>(a.here() - pad), false));
  a.put(inst(alu(Op::Add, 15, 15, IMM, 1)));                               // the end of the loop body
  a.patch(loop, 0, static_cast<uint16_t>(a.here() - loop));
  a.put(inst(end_macro()));
}

// ---- DispatchIndirect (11.6 step 6). Parameters: the address of the QMD's grid width word (high, low); then (FIFO) x, y, z. ----
void assemble_dispatch_indirect(Assembler& a) {
  namespace r = t::set_report_semaphore_d;
  // One-word release after all preceding writes: payload to the address, nothing else (as an availability report, 10.11).
  const uint32_t release = r::kOperation.place(r::operation::kRelease) | r::kRelease.place(r::release::kAfterAllPreceedingWritesComplete) |
                           r::kPipelineLocation.place(r::pipeline_location::kAll) | r::kStructureSize.place(r::structure_size::kOneWord);
  a.put(inst(mov(0, L0), mov(1, L1)));                                     // R0 high, R1 low
  a.put(fifo_barrier(idle()));
  a.put(inst(mov(2, L0), mov(3, L1)));                                     // x, y
  NvTuringMmeAlu with_imm0 = mov(4, L0);                                   // z; R5 = the semaphore word as IMM32
  with_imm0.imm = static_cast<uint16_t>(release >> 16);
  a.put(inst(with_imm0, alu(Op::Add, 5, IMM32, Z, static_cast<uint16_t>(release & 0xffff))));
  a.put(inst(alu(Op::Sll, 3, 3, IMM, 16), alu(Op::Srl, 3, 3, IMM, 16)));   // height and depth are 16-bit fields
  a.put(inst(alu(Op::Sll, 4, 4, IMM, 16), alu(Op::Srl, 4, 4, IMM, 16)));
  for (uint8_t value = 2; value <= 4; ++value) {
    a.put(inst(mov(Z, 0, method_code(t::kSetReportSemaphoreA, 1)), mov(Z, 1), {Src::Imm0, Src::Alu0}, {Src::None, Src::Alu1}));
    a.put(inst(mov(Z, value), mov(Z, 5), {Src::None, Src::Alu0}, {Src::None, Src::Alu1}));
    if (value != 4) a.put(inst(alu(Op::Add, 1, 1, IMM, 4), alu(Op::Addc, 0, 0, Z)));   // next word, 64-bit add
  }
  a.put(inst(end_macro()));
}

}  // namespace

bool NvTuringMacroLibrary::build(uint16_t threed_class) {
  used_ = 0;
  class_ = 0;
  if (!is_3d(threed_class)) [[unlikely]] return false;
  Assembler a(ArrayView<uint32_t>(words_, kCapacityWords));
  start_[static_cast<uint32_t>(NvTuringMacro::SetPrivReg)] = a.here() * kMmeWordsPerInst;
  assemble_set_priv_reg(a);
  start_[static_cast<uint32_t>(NvTuringMacro::DrawIndirect)] = a.here() * kMmeWordsPerInst;
  assemble_draw_indirect(a, false);
  start_[static_cast<uint32_t>(NvTuringMacro::DrawIndexedIndirect)] = a.here() * kMmeWordsPerInst;
  assemble_draw_indirect(a, true);
  start_[static_cast<uint32_t>(NvTuringMacro::DispatchIndirect)] = a.here() * kMmeWordsPerInst;
  assemble_dispatch_indirect(a);
  if (!a.ok()) [[unlikely]] return false;
  const uint32_t used = a.here() * kMmeWordsPerInst;
  uint32_t bad = 0;
  if (nv_turing_mme_check(ArrayView<const uint32_t>(words_, used), &bad) != NvTuringMmeError::None) [[unlikely]] return false;
  used_ = used;
  class_ = threed_class;
  return true;
}

bool nv_turing_upload_macros(NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringMacroLibrary& library) {
  if (!is_3d(threed_class) || !library.built() || library.threed_class() != threed_class) [[unlikely]] return false;
  const uint32_t s = kNvTuring3dSubchannel;
  NvTuringPushGroup group(push);
  bool ok = true;
  for (uint32_t m = 0; m < kNvTuringMacroCount; ++m) {
    ok = ok && push.method(s, t::kLoadMmeStartAddressRamPointer, m);
    ok = ok && push.method(s, t::kLoadMmeStartAddressRam, library.start_word(static_cast<NvTuringMacro>(m)));
  }
  ok = ok && push.method(s, t::kLoadMmeInstructionRamPointer, 0);
  ok = ok && push.non_increasing(s, kNvTuringLoadMmeInstructionRam, library.words());
  if (mthd::defined_in(t::kClasses, t::kSetMmeDataFifoConfigClasses, threed_class)) {
    ok = ok && push.method(s, t::kSetMmeDataFifoConfig, t::set_mme_data_fifo_config::kFifoSize.place(t::set_mme_data_fifo_config::fifo_size::kSize4kb));
  }
  return group.finish(ok);
}

bool nv_turing_call_macro(NvMemFifoPushWriter& push, uint16_t threed_class, NvTuringMacro macro, ArrayView<const uint32_t> params) {
  const uint32_t index = static_cast<uint32_t>(macro);
  if (!is_3d(threed_class) || index >= kNvTuringMacroCount || params.empty() || params.size() > 64) [[unlikely]] return false;
  NvTuringPushGroup group(push);
  const bool ok = push.increase_once(kNvTuring3dSubchannel, mthd::at(t::kCallMmeMacro, t::kCallMmeMacroStride, index), params);
  return group.finish(ok);
}

bool nv_turing_set_priv_reg(NvMemFifoPushWriter& push, uint16_t threed_class, uint32_t reg, uint32_t value, uint32_t mask) {
  if ((reg & 3) != 0 || !fits(reg, 24)) [[unlikely]] return false;   // a BAR0 register (16 MiB, 4.1)
  const uint32_t params[3] = {value, mask, reg};
  return nv_turing_call_macro(push, threed_class, NvTuringMacro::SetPrivReg, ArrayView<const uint32_t>(params));
}

bool nv_turing_draw_indirect(NvMemFifoPushWriter& push, uint16_t threed_class, const NvTuringIndirectDraw& draw) {
  if (!is_3d(threed_class) || is_blackwell_3d(threed_class)) [[unlikely]] return false;
  if (draw.topology > t::set_draw_control_a::topology::kPatch) [[unlikely]] return false;
  const uint32_t record_words = draw.indexed ? 5 : 4;
  if ((draw.stride & 3) != 0 || draw.stride < record_words * 4) [[unlikely]] return false;
  if ((draw.buffer & 3) != 0 || !fits(draw.buffer, 40)) [[unlikely]] return false;
  if ((draw.count_address & 3) != 0 || !fits(draw.count_address, 40)) [[unlikely]] return false;
  if (draw.max_draws == 0) return true;
  // The last record's end must stay below 2^40 too.
  const uint64_t span = uint64_t{draw.max_draws - 1} * draw.stride + record_words * 4u;
  if (span > (uint64_t{1} << 40) - draw.buffer) [[unlikely]] return false;

  namespace a = t::set_draw_control_a;
  const uint32_t control = a::kTopology.place(draw.topology) | a::kPrimitiveId.place(a::primitive_id::kFirst) |
                           a::kInstanceId.place(a::instance_id::kFirst) | a::kSplitMode.place(a::split_mode::kNormalBeginNormalEnd) |
                           a::kInstanceIterateEnable.place(a::instance_iterate_enable::kTrue);
  const bool has_count = draw.count_address != 0;
  const uint32_t stride_words = draw.stride / 4;
  const uint32_t pad = stride_words - record_words;
  // Records per call: (n - 1) strides and one record, plus the count word, within the FIFO.
  const uint32_t budget = kNvTuringMacroFifoWords - (has_count ? 1u : 0u) - record_words;
  const uint32_t per_call = 1 + budget / stride_words;
  const NvTuringMacro macro = draw.indexed ? NvTuringMacro::DrawIndexedIndirect : NvTuringMacro::DrawIndirect;
  const uint32_t s = kNvTuring3dSubchannel;

  NvTuringPushGroup group(push);
  bool ok = true;
  for (uint32_t base = 0; ok && base < draw.max_draws; base += per_call) {
    const uint32_t left = draw.max_draws - base;
    const uint32_t n = left < per_call ? left : per_call;
    if (has_count) {
      ok = ok && nv_turing_push_run(push, s, t::kSetMmeMemAddressA, {hi32(draw.count_address), lo32(draw.count_address)});
      ok = ok && push.method(s, kNvTuringMmeDmaReadFifoed, 1);
    }
    const uint64_t address = draw.buffer + uint64_t{base} * draw.stride;
    ok = ok && nv_turing_push_run(push, s, t::kSetMmeMemAddressA, {hi32(address), lo32(address)});
    ok = ok && push.method(s, kNvTuringMmeDmaReadFifoed, (n - 1) * stride_words + record_words);
    const uint32_t params[5] = {control, n, pad, base, has_count ? 1u : 0u};
    ok = ok && nv_turing_call_macro(push, threed_class, macro, ArrayView<const uint32_t>(params));
  }
  return group.finish(ok);
}

bool nv_turing_dispatch_indirect(NvMemFifoPushWriter& push, uint16_t threed_class, uint16_t compute_class, uint64_t qmd_address,
                                 uint64_t indirect) {
  if (!is_3d(threed_class) || is_blackwell_3d(threed_class)) [[unlikely]] return false;
  const Optional<NvTuringQmdVersion> version = nv_turing_qmd_version(compute_class);
  if (!version.has_value()) [[unlikely]] return false;
  if ((qmd_address & 0xff) != 0 || !fits(qmd_address, 40) || (indirect & 3) != 0 || !fits(indirect, 40)) [[unlikely]] return false;
  const NvTuringQmdGridOffsets grid = nv_turing_qmd_grid_offsets(version.value());
  // The macro writes three consecutive words starting at the width.
  if (grid.height != grid.width + 4 || grid.depth != grid.width + 8 || (grid.width & 3) != 0) [[unlikely]] return false;
  const uint64_t target = qmd_address + grid.width;
  namespace o = t::set_render_enable_override;
  const uint32_t s = kNvTuring3dSubchannel;
  NvTuringPushGroup group(push);
  bool ok = push.method(s, t::kSetRenderEnableOverride, o::kMode.place(o::mode::kAlwaysRender));
  ok = ok && nv_turing_push_run(push, s, t::kSetMmeMemAddressA, {hi32(indirect), lo32(indirect)});
  ok = ok && push.method(s, kNvTuringMmeDmaReadFifoed, 3);
  const uint32_t params[2] = {hi32(target), lo32(target)};
  ok = ok && nv_turing_call_macro(push, threed_class, NvTuringMacro::DispatchIndirect, ArrayView<const uint32_t>(params));
  ok = ok && push.method(s, t::kSetRenderEnableOverride, o::kMode.place(o::mode::kUseRenderEnable));
  ok = ok && push.method(s, t::kWaitForIdle, 0);
  ok = ok && push.method(kNvTuringComputeSubchannel, c::kInvalidateSkedCaches, 0);
  ok = ok && nv_turing_compute_launch(push, compute_class, qmd_address);
  return group.finish(ok);
}

}  // namespace hardware::nv_turing
