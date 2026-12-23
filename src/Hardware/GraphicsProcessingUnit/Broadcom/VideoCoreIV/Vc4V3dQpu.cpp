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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dQpu.hpp"

namespace hardware::vc4_v3d::qpu {

namespace {

constexpr bool fits(uint64_t value, Field field) { return (value >> field.bits) == 0; }

// Every pattern of the MUL pack field with PM = 1 that the tables define.
constexpr bool mul_pack_known(uint32_t pack) { return pack == pack_mul::kNop || (pack >= pack_mul::k8888 && pack <= pack_mul::k8d); }
constexpr bool branch_cond_known(uint32_t value) { return value <= branch_cond::kAnyCc || value == branch_cond::kAlways; }
constexpr bool load_mode_known(uint32_t mode) { return mode == load_imm::kU32 || mode == load_imm::kI2 || mode == load_imm::kU2; }

}  // namespace

Optional<uint64_t> encode(const Alu& alu) {
  if (alu.sig == sig::kLoadImm || alu.sig == sig::kBranch || !fits(alu.sig, kSig)) [[unlikely]] return {};
  if (!fits(alu.add.op, kOpAdd) || !kAddKnown[alu.add.op % 32] || !fits(alu.mul.op, kOpMul)) [[unlikely]] return {};
  if (!fits(alu.add.waddr, kWaddrAdd) || !fits(alu.mul.waddr, kWaddrMul) || !fits(alu.add.cond, kCondAdd) || !fits(alu.mul.cond, kCondMul))
      [[unlikely]]
    return {};
  if (!fits(alu.add.a, kAddA) || !fits(alu.add.b, kAddB) || !fits(alu.mul.a, kMulA) || !fits(alu.mul.b, kMulB)) [[unlikely]] return {};
  if (!fits(alu.raddr_a, kRaddrA) || !fits(alu.raddr_b, kRaddrB) || !fits(alu.pack, kPack) || !fits(alu.unpack, kUnpack)) [[unlikely]] return {};
  if (alu.pm && !mul_pack_known(alu.pack)) [[unlikely]] return {};
  uint64_t word = kSig.place(alu.sig) | kUnpack.place(alu.unpack) | kPm.place(alu.pm) | kPack.place(alu.pack);
  word |= kCondAdd.place(alu.add.cond) | kCondMul.place(alu.mul.cond) | kSf.place(alu.sf) | kWs.place(alu.ws);
  word |= kWaddrAdd.place(alu.add.waddr) | kWaddrMul.place(alu.mul.waddr) | kOpMul.place(alu.mul.op) | kOpAdd.place(alu.add.op);
  word |= kRaddrA.place(alu.raddr_a) | kRaddrB.place(alu.raddr_b);
  word |= kAddA.place(alu.add.a) | kAddB.place(alu.add.b) | kMulA.place(alu.mul.a) | kMulB.place(alu.mul.b);
  return word;
}

Optional<uint64_t> encode(const LoadImmediate& load) {
  if (!load_mode_known(load.mode) || !fits(load.pack, kPack) || (load.pm && !mul_pack_known(load.pack))) [[unlikely]] return {};
  if (!fits(load.waddr_add, kWaddrAdd) || !fits(load.waddr_mul, kWaddrMul) || !fits(load.cond_add, kCondAdd) || !fits(load.cond_mul, kCondMul))
      [[unlikely]]
    return {};
  uint64_t word = kSig.place(sig::kLoadImm) | kLoadImmMode.place(load.mode) | kPm.place(load.pm) | kPack.place(load.pack);
  word |= kCondAdd.place(load.cond_add) | kCondMul.place(load.cond_mul) | kWs.place(load.ws);
  word |= kWaddrAdd.place(load.waddr_add) | kWaddrMul.place(load.waddr_mul) | kLoadImm.place(load.value);
  return word;
}

Optional<uint64_t> encode(const Branch& branch) {
  if (!branch_cond_known(branch.cond) || !fits(branch.raddr_a, kBranchRaddrA)) [[unlikely]] return {};
  if (!fits(branch.waddr_add, kWaddrAdd) || !fits(branch.waddr_mul, kWaddrMul)) [[unlikely]] return {};
  uint64_t word = kSig.place(sig::kBranch) | kBranchCond.place(branch.cond) | kBranchRel.place(branch.relative) | kBranchReg.place(branch.reg);
  word |= kBranchRaddrA.place(branch.raddr_a) | kWaddrAdd.place(branch.waddr_add) | kWaddrMul.place(branch.waddr_mul);
  word |= kBranchTarget.place(branch.target);
  return word;
}

Optional<uint64_t> encode(const Instruction& instruction) {
  switch (instruction.form) {
    case Form::Alu:
      if (instruction.alu.sig == sig::kSmallImm) [[unlikely]] return {};
      return encode(instruction.alu);
    case Form::SmallImmediate:
      if (instruction.alu.sig != sig::kSmallImm) [[unlikely]] return {};
      return encode(instruction.alu);
    case Form::LoadImmediate: return encode(instruction.load);
    case Form::Branch: return encode(instruction.branch);
  }
  return {};
}

Instruction decode(uint64_t word) {
  Instruction out;
  const uint32_t signal = kSig.take(word);
  if (signal == sig::kBranch) {
    out.form = Form::Branch;
    out.branch.cond = kBranchCond.take(word);
    out.branch.relative = kBranchRel.take(word) != 0;
    out.branch.reg = kBranchReg.take(word) != 0;
    out.branch.raddr_a = kBranchRaddrA.take(word);
    out.branch.waddr_add = kWaddrAdd.take(word);
    out.branch.waddr_mul = kWaddrMul.take(word);
    out.branch.target = kBranchTarget.take(word);
    return out;
  }
  if (signal == sig::kLoadImm) {
    out.form = Form::LoadImmediate;
    out.load.value = kLoadImm.take(word);
    out.load.mode = kLoadImmMode.take(word);
    out.load.pm = kPm.take(word) != 0;
    out.load.pack = kPack.take(word);
    out.load.cond_add = kCondAdd.take(word);
    out.load.cond_mul = kCondMul.take(word);
    out.load.ws = kWs.take(word) != 0;
    out.load.waddr_add = kWaddrAdd.take(word);
    out.load.waddr_mul = kWaddrMul.take(word);
    return out;
  }
  out.form = signal == sig::kSmallImm ? Form::SmallImmediate : Form::Alu;
  Alu& alu = out.alu;
  alu.sig = signal;
  alu.unpack = kUnpack.take(word);
  alu.pm = kPm.take(word) != 0;
  alu.pack = kPack.take(word);
  alu.add.cond = kCondAdd.take(word);
  alu.mul.cond = kCondMul.take(word);
  alu.sf = kSf.take(word) != 0;
  alu.ws = kWs.take(word) != 0;
  alu.add.waddr = kWaddrAdd.take(word);
  alu.mul.waddr = kWaddrMul.take(word);
  alu.mul.op = kOpMul.take(word);
  alu.add.op = kOpAdd.take(word);
  alu.raddr_a = kRaddrA.take(word);
  alu.raddr_b = kRaddrB.take(word);
  alu.add.a = kAddA.take(word);
  alu.add.b = kAddB.take(word);
  alu.mul.a = kMulA.take(word);
  alu.mul.b = kMulB.take(word);
  return out;
}

Optional<uint32_t> small_immediate_value(uint32_t encoding) {
  if (encoding >= kSmallImmediateRotateR5) [[unlikely]] return {};
  return kSmallImmediateValues[encoding];
}

Optional<uint32_t> small_immediate_encoding(uint32_t value) {
  for (uint32_t encoding = 0; encoding < kSmallImmediateRotateR5; ++encoding)
    if (kSmallImmediateValues[encoding] == value) return encoding;
  return {};
}

Alu add_only(uint32_t op, uint32_t waddr, uint32_t a, uint32_t b, uint32_t raddr_a, uint32_t raddr_b) {
  Alu alu;
  alu.add.op = op;
  alu.add.waddr = waddr;
  alu.add.cond = cond::kAlways;
  alu.add.a = a;
  alu.add.b = b;
  alu.raddr_a = raddr_a;
  alu.raddr_b = raddr_b;
  return alu;
}

Alu mul_only(uint32_t op, uint32_t waddr, uint32_t a, uint32_t b, uint32_t raddr_a, uint32_t raddr_b) {
  Alu alu;
  alu.mul.op = op;
  alu.mul.waddr = waddr;
  alu.mul.cond = cond::kAlways;
  alu.mul.a = a;
  alu.mul.b = b;
  alu.raddr_a = raddr_a;
  alu.raddr_b = raddr_b;
  return alu;
}

Alu signal_nop(uint32_t signal) {
  Alu alu;
  alu.sig = signal;
  return alu;
}

}  // namespace hardware::vc4_v3d::qpu
