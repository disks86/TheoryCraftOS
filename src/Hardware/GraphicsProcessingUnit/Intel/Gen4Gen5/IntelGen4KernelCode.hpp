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

// A small emitter over the ExecutionUnitIsa KernelBuilder for the unit's hand-built kernels (fixed-function, clip): every instruction
// NoMask (the fixed-function threads start with four channels enabled), Align1, flag f0.0 for compares, SENDs from a GRF header through
// the Gen4/5 implied move into m0. The first failure is kept and assemble() reports it; later calls do nothing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFixedFunction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4FfKernels.hpp"

namespace hardware::intel_gen4::kcode {

namespace e = intel_eu;

inline e::Region region_of(uint8_t n) { return n == 1 ? e::kScalarRegion : (n == 4 ? e::Region{4, 4, 1} : e::Region{8, 8, 1}); }
// A float destination at byte `at` of register `reg` (n == 0), or a source of n elements from there.
inline e::Operand f(uint16_t reg, uint8_t at, uint8_t n = 0) {
  return n == 0 ? e::grf_dst(reg, at, e::Type::F) : e::grf(reg, at, e::Type::F, region_of(n));
}
inline e::Operand ud(uint16_t reg, uint8_t at, uint8_t n = 0) {
  return n == 0 ? e::grf_dst(reg, at, e::Type::UD) : e::grf(reg, at, e::Type::UD, region_of(n));
}
inline e::Operand d(uint16_t reg, uint8_t at, uint8_t n = 0) {
  return n == 0 ? e::grf_dst(reg, at, e::Type::D) : e::grf(reg, at, e::Type::D, region_of(n));
}
// A whole register as eight doublewords.
inline e::Operand reg(uint16_t r) { return e::grf(r, 0, e::Type::UD, {8, 8, 1}); }
inline e::Operand scalar(uint32_t r, uint32_t dword, e::Type type) {
  return e::grf(static_cast<uint16_t>(r), static_cast<uint8_t>(4 * dword), type, e::kScalarRegion);
}
inline e::Operand mrf(uint16_t m, uint8_t at, e::Type type) {
  e::Operand o = e::grf_dst(m, at, type);
  o.file = e::RegFile::Mrf;
  return o;
}
inline e::Operand fimm(float v) { return e::immediate(e::Type::F, __builtin_bit_cast(uint32_t, v)); }
inline e::Operand udimm(uint32_t v) { return e::immediate(e::Type::UD, v); }
inline e::Operand dimm(int32_t v) { return e::immediate(e::Type::D, static_cast<uint32_t>(v)); }
inline e::Operand dword_dst(const e::PayloadDword& p, e::Type type) { return e::grf_dst(p.reg, static_cast<uint8_t>(4 * p.dword), type); }
inline e::Operand dword_src(const e::PayloadDword& p, e::Type type) { return scalar(p.reg, p.dword, type); }

// Register-indirect operands through a0.0 (one address for the whole region; the address is a GRF byte address, ExecutionUnitIsa.md 6.1):
// the source reads `n` elements from a0.0 + imm, the destination writes from there.
inline e::Operand ind_src(int16_t imm, e::Type type, uint8_t n) {
  e::Operand o = e::grf(0, 0, type, region_of(n));
  o.indirect = true;
  o.subnr = 0;
  o.addr_imm = imm;
  return o;
}
inline e::Operand ind_dst(int16_t imm, e::Type type) {
  e::Operand o = e::grf_dst(0, 0, type);
  o.indirect = true;
  o.subnr = 0;
  o.addr_imm = imm;
  return o;
}
// a0.0 as a word destination.
inline e::Operand a0_dst() {
  e::Operand o = e::grf_dst(e::arf::kAddress, 0, e::Type::UW);
  o.file = e::RegFile::Arf;
  return o;
}

// Condition modifiers (ExecutionUnitIsa.md 6.5).
inline constexpr uint8_t kZ = 1, kNz = 2, kG = 3, kGe = 4, kL = 5, kLe = 6;

class Code {
 public:
  explicit Code(e::KernelBuilder& builder) : b_(builder) {}

  const e::DeviceTraits& device() const { return b_.device(); }
  bool ok() const { return ok_; }

  void emit(const e::Instruction& i) {
    if (ok_) ok_ = b_.emit(i);
  }
  void op(e::Mnemonic m, uint8_t n, const e::Operand& dst, const e::Operand& s0, const e::Operand& s1 = e::null_operand()) {
    emit(make(m, n, dst, s0, s1));
  }
  // Predicated on f0.0 (normal predication, or inverted).
  void op_pred(e::Mnemonic m, uint8_t n, const e::Operand& dst, const e::Operand& s0, const e::Operand& s1 = e::null_operand(),
               bool inverted = false) {
    e::Instruction i = make(m, n, dst, s0, s1);
    i.pred_control = 1;
    i.pred_inv = inverted;
    emit(i);
  }
  // CMP into f0.0 with a null destination.
  void cmp(uint8_t n, uint8_t cond, const e::Operand& a, const e::Operand& b) {
    e::Instruction i = make(e::Mnemonic::Cmp, n, e::null_operand(a.type == e::Type::F ? e::Type::F : e::Type::UD), a, b);
    i.cond_modifier = cond;
    emit(i);
  }
  // CMP writing the result too (all ones where true).
  void cmp_to(uint8_t n, uint8_t cond, const e::Operand& dst, const e::Operand& a, const e::Operand& b) {
    e::Instruction i = make(e::Mnemonic::Cmp, n, dst, a, b);
    i.cond_modifier = cond;
    emit(i);
  }
  // AND with the "not zero" condition into f0.0: f0 = (a & b) != 0.
  void test(uint8_t n, const e::Operand& a, const e::Operand& b) {
    e::Instruction i = make(e::Mnemonic::And, n, e::null_operand(e::Type::UD), a, b);
    i.cond_modifier = kNz;
    emit(i);
  }
  // JMPI to `target` when f0.0's first channel is set (or clear with `inverted`); unconditional with `always`.
  void jump_if(e::Label target, bool inverted = false) { branch(target, true, inverted); }
  void jump(e::Label target) { branch(target, false, false); }
  e::Label label() {
    const e::Label l = b_.create_label();
    if (!l.valid()) ok_ = false;
    return l;
  }
  void bind(e::Label l) {
    if (ok_) ok_ = b_.bind(l);
  }
  void sequence(const Optional<e::InstructionSequence>& s) {
    if (!s.has_value()) [[unlikely]] {
      ok_ = false;
      return;
    }
    for (const e::Instruction& i : s.value().view()) emit(i);
  }
  // A fixed-function URB message (ExecutionUnitIsa.md 11.12.10): header `payload` (a GRF, moved into m0), response `response` (null when
  // the descriptor returns nothing).
  void ff_send(const e::FfMessage& m, const e::Operand& payload, const e::Operand& response) {
    e::SendRequest req;
    req.sfid = m.sfid;
    req.desc = m.descriptor;
    req.payload.src0 = payload;
    req.response = m.descriptor.rlen ? response : e::null_operand(e::Type::UW);
    req.exec_size = 8;
    req.no_mask = true;
    req.eot = m.eot;
    req.base_mrf = 0;
    const Optional<e::Instruction> send = e::build_send(device(), req);
    if (!send.has_value()) [[unlikely]] {
      ok_ = false;
      return;
    }
    emit(send.value());
  }
  void ff_send(const Optional<e::FfMessage>& m, const e::Operand& payload, const e::Operand& response) {
    if (!m.has_value()) [[unlikely]] {
      ok_ = false;
      return;
    }
    ff_send(m.value(), payload, response);
  }

  [[nodiscard]] KernelStatus assemble(e::AssembledKernel& out) const {
    if (!ok_) [[unlikely]]
      return b_.status() == e::BuildStatus::OutOfMemory ? KernelStatus::OutOfMemory : KernelStatus::Assembly;
    e::AssembleOptions options;
    options.single_program_flow = true;
    const e::AssembleStatus s = b_.assemble(options, out);
    if (s == e::AssembleStatus::OutOfMemory) [[unlikely]] return KernelStatus::OutOfMemory;
    if (s != e::AssembleStatus::Ok) [[unlikely]] return KernelStatus::Assembly;
    return KernelStatus::Ok;
  }

 private:
  static e::Instruction make(e::Mnemonic m, uint8_t n, const e::Operand& dst, const e::Operand& s0, const e::Operand& s1) {
    e::Instruction i;
    i.op = m;
    i.exec_size = n;
    i.no_mask = true;
    i.dst = dst;
    i.src[0] = s0;
    i.src[1] = s1;
    return i;
  }
  void branch(e::Label target, bool predicated, bool inverted) {
    e::Instruction i;
    i.op = e::Mnemonic::Jmpi;
    i.exec_size = 1;
    i.no_mask = true;
    i.pred_control = predicated ? 1 : 0;
    i.pred_inv = inverted;
    if (ok_) ok_ = b_.emit_branch(i, target);
  }

  e::KernelBuilder& b_;
  bool ok_ = true;
};

}  // namespace hardware::intel_gen4::kcode
