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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMme.hpp"

namespace hardware::nv_fermi {
namespace {

constexpr int32_t kImmMin = -0x20000;
constexpr int32_t kImmMax = 0x1ffff;
// The ALU operations of 11.7 as a bitmap (0-3 and 8-12).
constexpr uint32_t kValidAlu = 0x1f0fu;
constexpr uint32_t kMethodIndexMask = 0xfffu;   // the method address register holds a 12-bit method index

bool alu_valid(uint32_t alu) { return alu < 32 && ((kValidAlu >> alu) & 1u) != 0; }

bool uses_imm(NvFermiMmeOp op) { return op == NvFermiMmeOp::AddImm || op == NvFermiMmeOp::State || op == NvFermiMmeOp::Branch; }

// The simulator's machine state.
struct Machine {
  ArrayView<const uint32_t> params;
  ArrayView<const uint32_t> shadow;
  ArrayView<NvFermiMethodWrite> out;
  NvFermiMmeVariant variant;
  NvFermiMmeResult* result;
  uint32_t method = 0;       // method index (byte address >> 2)
  uint32_t increment = 0;    // in methods

  [[nodiscard]] bool load(uint32_t* value) {
    if (result->params_used >= params.size()) [[unlikely]] {
      result->trap = NvFermiMmeTrap::TooFewParams;
      return false;
    }
    *value = params[result->params_used++];
    return true;
  }
  [[nodiscard]] bool emit(uint32_t value) {
    if (result->emitted >= out.size()) [[unlikely]] {
      result->trap = NvFermiMmeTrap::OutputFull;
      return false;
    }
    out[result->emitted++] = NvFermiMethodWrite{method << 2, value};
    method = (method + increment) & kMethodIndexMask;
    return true;
  }
  void set_maddr(uint32_t r) {
    method = r & kMethodIndexMask;
    increment = (r >> 12) & (variant == NvFermiMmeVariant::Envytools ? 0x3fu : 0xfu);
  }
  void store(uint8_t reg, uint32_t value) {
    if (reg != 0) result->regs[reg & 7] = value;
  }
  uint32_t reg(uint8_t r) const { return result->regs[r & 7]; }
};

uint32_t field_mask(uint32_t size) { return size >= 32 ? 0xffffffffu : (1u << size) - 1u; }

// The result of a non-branch operation (11.7).
uint32_t compute(Machine& m, const NvFermiMmeInst& in) {
  const uint32_t a = m.reg(in.src_a);
  const uint32_t b = m.reg(in.src_b);
  const uint32_t mask = field_mask(in.size);
  switch (in.op) {
    case NvFermiMmeOp::AluReg: {
      // The carry flag holds bit 32 of the 33-bit result: the carry out of an add, the borrow of a subtract.
      const uint64_t carry_in = m.result->carry ? 1u : 0u;
      uint64_t wide = 0;
      switch (in.alu) {
        case NvFermiMmeAlu::Add: wide = uint64_t{a} + b; break;
        case NvFermiMmeAlu::Addc: wide = uint64_t{a} + b + carry_in; break;
        case NvFermiMmeAlu::Sub: wide = uint64_t{a} - b; break;
        case NvFermiMmeAlu::Subb: wide = uint64_t{a} - b - carry_in; break;
        case NvFermiMmeAlu::Xor: return a ^ b;
        case NvFermiMmeAlu::Or: return a | b;
        case NvFermiMmeAlu::And: return a & b;
        case NvFermiMmeAlu::AndNot: return a & ~b;
        case NvFermiMmeAlu::Nand: return ~(a & b);
      }
      m.result->carry = ((wide >> 32) & 1u) != 0;
      return static_cast<uint32_t>(wide);
    }
    case NvFermiMmeOp::AddImm: return a + static_cast<uint32_t>(in.imm);
    case NvFermiMmeOp::Merge: return (a & ~(mask << in.dst_bit)) | (((b >> in.src_bit) & mask) << in.dst_bit);
    case NvFermiMmeOp::BfeLslImm: return a > 31 ? 0u : ((b >> a) & mask) << in.dst_bit;
    case NvFermiMmeOp::BfeLslReg: return a > 31 ? 0u : ((b >> in.src_bit) & mask) << a;
    case NvFermiMmeOp::State: {
      const uint32_t index = (a + static_cast<uint32_t>(in.imm)) & (kNvfMmeShadowWords - 1u);
      uint32_t value = 0;
      return m.shadow.try_get(index, &value) ? value : 0u;
    }
    case NvFermiMmeOp::Branch: break;
  }
  return 0;
}

// The assignment of 11.7. False on a trap.
[[nodiscard]] bool assign(Machine& m, const NvFermiMmeInst& in, uint32_t r) {
  uint32_t p = 0;
  switch (in.assign) {
    case NvFermiMmeAssign::Load:
      if (!m.load(&p)) [[unlikely]] return false;
      m.store(in.dst, p);
      return true;
    case NvFermiMmeAssign::Move: m.store(in.dst, r); return true;
    case NvFermiMmeAssign::MoveSetMaddr:
      m.store(in.dst, r);
      m.set_maddr(r);
      return true;
    case NvFermiMmeAssign::LoadEmit:
      if (!m.load(&p)) [[unlikely]] return false;
      m.store(in.dst, p);
      return m.emit(r);
    case NvFermiMmeAssign::MoveEmit:
      m.store(in.dst, r);
      return m.emit(r);
    case NvFermiMmeAssign::LoadSetMaddr:
      m.set_maddr(r);
      if (m.variant == NvFermiMmeVariant::Mesa) {
        m.store(in.dst, r);
        return true;
      }
      if (!m.load(&p)) [[unlikely]] return false;
      m.store(in.dst, p);
      return true;
    case NvFermiMmeAssign::MoveSetMaddrLoadEmit:
      m.store(in.dst, r);
      m.set_maddr(r);
      if (!m.load(&p)) [[unlikely]] return false;
      return m.emit(p);
    case NvFermiMmeAssign::MoveSetMaddrLoadEmitHigh:
      m.store(in.dst, r);
      m.set_maddr(r);
      return m.emit((r >> 12) & 0x3fu);
  }
  return true;
}

}  // namespace

NvFermiStatus nvf_mme_encode(const NvFermiMmeInst& in, uint32_t* word) {
  if ((in.dst | in.src_a | in.src_b) > 7) [[unlikely]] return NvFermiStatus::BadArgument;
  uint32_t w = static_cast<uint32_t>(in.op) & 0xfu;
  w |= in.end ? 0x80u : 0u;
  w |= uint32_t{in.src_a} << 11;
  if (in.op == NvFermiMmeOp::Branch) {
    w |= in.branch_not_zero ? 0x10u : 0u;
    w |= in.branch_no_delay ? 0x20u : 0u;
  } else {
    w |= (static_cast<uint32_t>(in.assign) & 7u) << 4;
    w |= uint32_t{in.dst} << 8;
  }
  if (uses_imm(in.op)) {
    if (in.imm < kImmMin || in.imm > kImmMax) [[unlikely]] return NvFermiStatus::BadArgument;
    w |= (static_cast<uint32_t>(in.imm) & 0x3ffffu) << 14;
  } else {
    w |= uint32_t{in.src_b} << 14;
    if (in.op == NvFermiMmeOp::AluReg) {
      if (!alu_valid(static_cast<uint32_t>(in.alu))) [[unlikely]] return NvFermiStatus::BadArgument;
      w |= static_cast<uint32_t>(in.alu) << 17;
    } else {
      if ((in.src_bit | in.size | in.dst_bit) > 31) [[unlikely]] return NvFermiStatus::BadArgument;
      w |= uint32_t{in.src_bit} << 17 | uint32_t{in.size} << 22 | uint32_t{in.dst_bit} << 27;
    }
  }
  *word = w;
  return NvFermiStatus::Ok;
}

bool nvf_mme_decode(uint32_t w, NvFermiMmeInst* out) {
  const uint32_t op = w & 0xfu;
  if (op == 6 || op > 7) [[unlikely]] return false;
  NvFermiMmeInst in;
  in.op = static_cast<NvFermiMmeOp>(op);
  in.end = (w & 0x80u) != 0;
  in.src_a = static_cast<uint8_t>((w >> 11) & 7u);
  if (in.op == NvFermiMmeOp::Branch) {
    in.branch_not_zero = (w & 0x10u) != 0;
    in.branch_no_delay = (w & 0x20u) != 0;
  } else {
    in.assign = static_cast<NvFermiMmeAssign>((w >> 4) & 7u);
    in.dst = static_cast<uint8_t>((w >> 8) & 7u);
  }
  if (uses_imm(in.op)) {
    in.imm = static_cast<int32_t>(w) >> 14;   // bits 31:14, sign-extended
  } else {
    in.src_b = static_cast<uint8_t>((w >> 14) & 7u);
    if (in.op == NvFermiMmeOp::AluReg) {
      const uint32_t alu = (w >> 17) & 0x1fu;
      if (!alu_valid(alu)) [[unlikely]] return false;
      in.alu = static_cast<NvFermiMmeAlu>(alu);
    } else {
      in.src_bit = static_cast<uint8_t>((w >> 17) & 0x1fu);
      in.size = static_cast<uint8_t>((w >> 22) & 0x1fu);
      in.dst_bit = static_cast<uint8_t>((w >> 27) & 0x1fu);
    }
  }
  *out = in;
  return true;
}

NvFermiStatus nvf_mme_upload_methods(uint32_t start_word, uint32_t macro, ArrayView<const uint32_t> code, ArrayView<NvFermiMethodWrite> out,
                                     uint32_t* count) {
  if (code.empty() || macro >= kNvfMmeMacros || start_word >= kNvfMmeCodeWords) [[unlikely]] return NvFermiStatus::BadArgument;
  if (code.size() > kNvfMmeCodeWords - start_word) [[unlikely]] return NvFermiStatus::BadArgument;
  if (out.size() < code.size() + 3) [[unlikely]] return NvFermiStatus::NoSpace;
  uint32_t n = 0;
  out[n++] = NvFermiMethodWrite{kNvfMthdMmeCodePointer, start_word};
  for (uint32_t word : code) out[n++] = NvFermiMethodWrite{kNvfMthdMmeCode, word};
  out[n++] = NvFermiMethodWrite{kNvfMthdMmeStartPointer, macro};
  out[n++] = NvFermiMethodWrite{kNvfMthdMmeStart, start_word};
  *count = n;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_mme_call_methods(uint32_t macro, ArrayView<const uint32_t> params, ArrayView<NvFermiMethodWrite> out, uint32_t* count) {
  if (params.empty() || macro >= kNvfMmeMacros) [[unlikely]] return NvFermiStatus::BadArgument;
  if (out.size() < params.size()) [[unlikely]] return NvFermiStatus::NoSpace;
  uint32_t n = 0;
  for (uint32_t value : params) {
    out[n] = NvFermiMethodWrite{n == 0 ? nvf_mthd_mme_call(macro) : nvf_mthd_mme_data(macro), value};
    ++n;
  }
  *count = n;
  return NvFermiStatus::Ok;
}

NvFermiMmeResult nvf_mme_run(ArrayView<const uint32_t> code, uint32_t start, ArrayView<const uint32_t> params, ArrayView<const uint32_t> shadow,
                             ArrayView<NvFermiMethodWrite> out, NvFermiMmeVariant variant, uint32_t max_instructions) {
  NvFermiMmeResult result;
  Machine m{params, shadow, out, variant, &result};
  result.pc = start;
  uint32_t first = 0;
  if (!m.load(&first)) [[unlikely]] return result;   // a call always carries its first parameter
  result.regs[1] = first;

  uint32_t pc = start;
  bool in_slot = false;          // the instruction about to run is a delay slot
  bool end_after_slot = false;
  bool jump_after_slot = false;
  uint32_t jump_target = 0;
  for (;;) {
    result.pc = pc;
    if (result.instructions >= max_instructions) [[unlikely]] {
      result.trap = NvFermiMmeTrap::Watchdog;
      return result;
    }
    uint32_t word = 0;
    if (pc >= kNvfMmeCodeWords || !code.try_get(pc, &word)) [[unlikely]] {
      result.trap = NvFermiMmeTrap::PcOutOfRange;
      return result;
    }
    NvFermiMmeInst in;
    if (!nvf_mme_decode(word, &in)) [[unlikely]] {
      result.trap = NvFermiMmeTrap::IllegalOpcode;
      return result;
    }
    ++result.instructions;
    const bool slot = in_slot;
    in_slot = false;
    bool end_trigger = false;
    uint32_t next = pc + 1;
    if (in.op == NvFermiMmeOp::Branch) {
      if (slot) [[unlikely]] {
        result.trap = NvFermiMmeTrap::DoubleBranch;
        return result;
      }
      const uint32_t a = m.reg(in.src_a);
      const bool taken = in.branch_not_zero ? a != 0 : a == 0;
      const uint32_t target = pc + static_cast<uint32_t>(in.imm);
      if (taken && in.branch_no_delay) {
        pc = target;   // annulled delay slot; a taken branch never ends the macro
        continue;
      }
      in_slot = true;
      if (taken) {
        jump_after_slot = true;
        jump_target = target;
      } else {
        end_trigger = in.end;
      }
    } else {
      const uint32_t r = compute(m, in);
      if (!assign(m, in, r)) [[unlikely]] return result;
      end_trigger = in.end;
    }
    if (slot) {
      if (end_after_slot) break;
      if (jump_after_slot) {
        next = jump_target;
        jump_after_slot = false;
      }
    }
    if (end_trigger) {
      end_after_slot = true;
      in_slot = true;
    }
    pc = next;
  }
  if (result.params_used < params.size()) [[unlikely]] result.trap = NvFermiMmeTrap::TooManyParams;
  return result;
}

}  // namespace hardware::nv_fermi
