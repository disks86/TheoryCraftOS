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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Program.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Commands.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr uint32_t kSourceCount[21] = {0, 2, 1, 2, 3, 3, 2, 2, 1, 1, 1, 1, 1, 3, 2, 2, 1, 1, 1, 2, 2};

uint32_t type_of(Reg r) { return static_cast<uint32_t>(r.type); }

// The 4-bit field of one source channel: negate in the top bit, the channel select below it.
uint32_t nibble(const Src& s, uint32_t i) {
  if (!s.used) return 0;
  return (s.negate[i] ? 8u : 0u) | (static_cast<uint32_t>(s.swizzle[i]) & 7u);
}

bool in_file(Reg r) { return static_cast<uint32_t>(r.type) <= 6 && r.nr < kRegisterCount[static_cast<uint32_t>(r.type)]; }

bool allowed_t_mask(uint8_t m) { return m == kMaskX || m == kMaskXy || m == kMaskXyz || m == kMaskW || m == kMaskAll; }

}  // namespace

Src src(Reg reg) {
  Src s;
  s.reg = reg;
  s.used = true;
  return s;
}

Src src(Reg reg, Channel x, Channel y, Channel z, Channel w) {
  Src s = src(reg);
  s.swizzle[0] = x;
  s.swizzle[1] = y;
  s.swizzle[2] = z;
  s.swizzle[3] = w;
  return s;
}

Src negated(Src s) {
  for (bool& n : s.negate) n = !n;
  return s;
}

uint32_t alu_source_count(AluOp op) {
  const uint32_t i = static_cast<uint32_t>(op);
  return i < 21 ? kSourceCount[i] : 0;
}

bool FragmentProgramBuilder::fail(const char* message) {
  if (error_ == nullptr) error_ = message;
  return false;
}

bool FragmentProgramBuilder::declare_input(uint8_t t, uint8_t mask) {
  if (error_) [[unlikely]] return false;
  if (t >= kRegisterCount[1]) [[unlikely]] return fail("T register number above 10");
  if (!allowed_t_mask(mask)) [[unlikely]] return fail("T declaration mask must be X, XY, XYZ, W or XYZW");
  if (declared_t_ & (1u << t)) [[unlikely]] return fail("T register declared twice");
  if (declarations_ >= kMaxDeclarations) [[unlikely]] return fail("more than 27 declarations");
  const uint32_t at = 3 * declarations_++;
  decl_[at] = mesa::kD0Dcl | (type_of({RegType::T, t}) << 19) | (uint32_t{t} << 14) | (uint32_t{mask} << 10);
  decl_[at + 1] = decl_[at + 2] = 0;
  declared_t_ = static_cast<uint16_t>(declared_t_ | (1u << t));
  return true;
}

bool FragmentProgramBuilder::declare_sampler(uint8_t s, SamplerType type) {
  if (error_) [[unlikely]] return false;
  if (s >= kRegisterCount[3]) [[unlikely]] return fail("S register number above 15");
  if (static_cast<uint8_t>(type) > 2) [[unlikely]] return fail("sampler type must be 2D, cube or volume");
  if (declared_s_ & (1u << s)) [[unlikely]] return fail("S register declared twice");
  if (declarations_ >= kMaxDeclarations) [[unlikely]] return fail("more than 27 declarations");
  const uint32_t at = 3 * declarations_++;
  decl_[at] = mesa::kD0Dcl | (uint32_t{static_cast<uint8_t>(type)} << 22) | (type_of({RegType::S, s}) << 19) | (uint32_t{s} << 14);
  decl_[at + 1] = decl_[at + 2] = 0;
  declared_s_ = static_cast<uint16_t>(declared_s_ | (1u << s));
  return true;
}

bool FragmentProgramBuilder::check_dest(Reg r, bool) {
  if (!in_file(r)) [[unlikely]] return fail("destination register number outside its file");
  if (r.type != RegType::R && r.type != RegType::U && r.type != RegType::OC && r.type != RegType::OD) [[unlikely]]
    return fail("destination must be R, U, OC or OD");
  return true;
}

bool FragmentProgramBuilder::read_ok(Reg r) {
  switch (r.type) {
    case RegType::T: used_t_ = static_cast<uint16_t>(used_t_ | (1u << r.nr)); return true;
    case RegType::Const: used_const_ |= 1u << r.nr; return true;
    case RegType::U:
      if (u_phase_[r.nr] == 0) [[unlikely]] return fail("U temporary read before it was written");
      if (u_phase_[r.nr] != phase_) [[unlikely]] return fail("U temporary read across a phase boundary");
      return true;
    case RegType::S: return fail("a sampler is not an arithmetic source");
    default: return true;
  }
}

bool FragmentProgramBuilder::check_source(const Src& s) {
  if (!s.used) return true;
  if (!in_file(s.reg)) [[unlikely]] return fail("source register number outside its file");
  for (Channel c : s.swizzle)
    if (static_cast<uint8_t>(c) > 5) [[unlikely]] return fail("channel select above 5");
  return read_ok(s.reg);
}

void FragmentProgramBuilder::note_write(Reg r) {
  if (r.type == RegType::R) r_phase_[r.nr] = static_cast<uint8_t>(phase_);
  if (r.type == RegType::U) u_phase_[r.nr] = static_cast<uint8_t>(phase_);
  if (r.type == RegType::OD) writes_depth_ = true;
}

bool FragmentProgramBuilder::push(uint32_t a, uint32_t b, uint32_t c) {
  const uint32_t at = 3 * (alu_ + tex_);   // below the array's end: alu_ and tex_ are checked against their limits first
  code_[at] = a;
  code_[at + 1] = b;
  code_[at + 2] = c;
  return true;
}

bool FragmentProgramBuilder::alu(AluOp op, Reg dst, uint8_t mask, bool saturate, const Src& s0, const Src& s1, const Src& s2) {
  if (error_) [[unlikely]] return false;
  if (static_cast<uint8_t>(op) > static_cast<uint8_t>(AluOp::Slt)) [[unlikely]] return fail("arithmetic opcode above 0x14");
  if (op == AluOp::Mod) [[unlikely]] return fail("MOD: its sign handling is not documented (use FRC)");
  if (alu_ >= kMaxAluInstructions) [[unlikely]] return fail("more than 64 arithmetic instructions");
  const uint32_t n = alu_source_count(op);
  const Src* sources[3] = {&s0, &s1, &s2};
  for (uint32_t i = 0; i < 3; ++i)
    if (sources[i]->used != (i < n)) [[unlikely]] return fail("wrong number of sources for the opcode");
  if (op == AluOp::Nop) {
    if (mask != 0 || saturate) [[unlikely]] return fail("NOP has no destination");
    push(0, 0, 0);
    ++alu_;
    return true;
  }
  if (mask == 0 || mask > kMaskAll) [[unlikely]] return fail("empty or invalid write mask");
  if (!check_dest(dst, false)) [[unlikely]] return false;
  int32_t constant = -1;
  for (uint32_t i = 0; i < n; ++i) {
    if (!check_source(*sources[i])) [[unlikely]] return false;
    if (sources[i]->reg.type == RegType::Const) {
      if (constant >= 0 && constant != sources[i]->reg.nr) [[unlikely]] return fail("more than one distinct CONST register in one instruction");
      constant = sources[i]->reg.nr;
    }
  }
  const uint32_t a0 = (uint32_t{static_cast<uint8_t>(op)} << 24) | (saturate ? mesa::kA0DestSaturate : 0u) | (type_of(dst) << 19) |
                      (uint32_t{dst.nr} << 14) | (uint32_t{mask} << 10) | (s0.used ? (type_of(s0.reg) << 7) | (uint32_t{s0.reg.nr} << 2) : 0u);
  const uint32_t a1 = (nibble(s0, 0) << 28) | (nibble(s0, 1) << 24) | (nibble(s0, 2) << 20) | (nibble(s0, 3) << 16) |
                      (s1.used ? (type_of(s1.reg) << 13) | (uint32_t{s1.reg.nr} << 8) : 0u) | (nibble(s1, 0) << 4) | nibble(s1, 1);
  const uint32_t a2 = (nibble(s1, 2) << 28) | (nibble(s1, 3) << 24) | (s2.used ? (type_of(s2.reg) << 21) | (uint32_t{s2.reg.nr} << 16) : 0u) |
                      (nibble(s2, 0) << 12) | (nibble(s2, 1) << 8) | (nibble(s2, 2) << 4) | nibble(s2, 3);
  push(a0, a1, a2);
  ++alu_;
  note_write(dst);
  return true;
}

bool FragmentProgramBuilder::tex(TexOp op, Reg dst, uint8_t sampler, Reg coord) {
  if (error_) [[unlikely]] return false;
  if (op < TexOp::Texld || op > TexOp::Texkill) [[unlikely]] return fail("texture opcode outside 0x15 to 0x18");
  if (tex_ >= kMaxTexInstructions) [[unlikely]] return fail("more than 32 texture instructions");
  const bool kill = op == TexOp::Texkill;
  if (!kill) {
    if (!check_dest(dst, true)) [[unlikely]] return false;
    if (sampler >= kRegisterCount[3]) [[unlikely]] return fail("sampler number above 15");
  }
  if (!in_file(coord)) [[unlikely]] return fail("coordinate register number outside its file");
  if (coord.type == RegType::Const) [[unlikely]] return fail("a CONST texture coordinate must first be copied to an R temporary");
  if (coord.type != RegType::R && coord.type != RegType::T && coord.type != RegType::U) [[unlikely]]
    return fail("texture coordinate must be R, T or U");
  // Phase accounting (11.10): an OC or OD destination and an R coordinate written in the current phase each start a new phase.
  const bool to_output = !kill && (dst.type == RegType::OC || dst.type == RegType::OD);
  const bool indirect = coord.type == RegType::R && r_phase_[coord.nr] == phase_;
  const uint32_t next = phase_ + (to_output ? 1u : 0u) + (indirect ? 1u : 0u);
  if (next > kMaxPhases) [[unlikely]] return fail("more than 4 phases of texture indirection");
  if (coord.type == RegType::U && u_phase_[coord.nr] != next) [[unlikely]]
    return fail(u_phase_[coord.nr] == 0 ? "U temporary read before it was written" : "U temporary read across a phase boundary");
  if (coord.type == RegType::T) used_t_ = static_cast<uint16_t>(used_t_ | (1u << coord.nr));
  if (!kill) used_s_ = static_cast<uint16_t>(used_s_ | (1u << sampler));
  phase_ = next;
  const uint32_t t0 = (uint32_t{static_cast<uint8_t>(op)} << 24) | (kill ? 0u : (type_of(dst) << 19) | (uint32_t{dst.nr} << 14) | sampler);
  const uint32_t t1 = (type_of(coord) << 24) | (uint32_t{coord.nr} << 17);
  push(t0, t1, mesa::kT2Mbz);
  ++tex_;
  if (!kill) note_write(dst);
  return true;
}

bool FragmentProgramBuilder::set_constant(uint8_t index, float x, float y, float z, float w) {
  const uint32_t bits[4] = {__builtin_bit_cast(uint32_t, x), __builtin_bit_cast(uint32_t, y), __builtin_bit_cast(uint32_t, z),
                            __builtin_bit_cast(uint32_t, w)};
  return set_constant_bits(index, bits);
}

bool FragmentProgramBuilder::set_constant_bits(uint8_t index, const uint32_t bits[4]) {
  if (error_) [[unlikely]] return false;
  if (index >= kConstantRegisters) [[unlikely]] return fail("constant register above 31");
  for (uint32_t c = 0; c < 4; ++c) constants_[index][c] = bits[c];
  set_const_ |= 1u << index;
  return true;
}

bool FragmentProgramBuilder::output_swizzle(Channel x, Channel y, Channel z, Channel w) {
  const Reg oc{RegType::OC, 0};
  return alu(AluOp::Mov, oc, kMaskAll, false, src(oc, x, y, z, w));
}

Status FragmentProgramBuilder::finish(FragmentProgram* out, const char** message) const {
  const char* problem = error_;
  if (!problem && alu_ + tex_ == 0) problem = "a program with no instructions is rejected by the hardware";
  if (!problem && (used_t_ & ~declared_t_) != 0) problem = "a T register is read but not declared";
  if (!problem && (used_s_ & ~declared_s_) != 0) problem = "a sampler is used but not declared";
  if (!problem && (used_const_ & ~set_const_) != 0) problem = "a CONST register is read but never set";
  if (problem) [[unlikely]] {
    if (message) *message = problem;
    return Status::BadArgument;
  }
  FragmentProgram& p = *out;
  p = FragmentProgram{};
  uint32_t n = 0;
  for (uint32_t i = 0; i < 3 * declarations_; ++i) p.words[n++] = decl_[i];
  for (uint32_t i = 0; i < 3 * (alu_ + tex_); ++i) p.words[n++] = code_[i];
  p.instructions = declarations_ + alu_ + tex_;
  p.alu = alu_;
  p.tex = tex_;
  p.declarations = declarations_;
  p.phases = phase_;
  p.constant_mask = set_const_;
  for (uint32_t i = 0; i < kConstantRegisters; ++i)
    for (uint32_t c = 0; c < 4; ++c) p.constants[i][c] = constants_[i][c];
  p.writes_depth = writes_depth_;
  if (message) *message = nullptr;
  return Status::Ok;
}

Status emit_fragment_constants(intel_mem::IntelMemCommandWriter& w, const FragmentProgram& p) {
  if (p.constant_mask == 0) return Status::Ok;
  const uint32_t count = static_cast<uint32_t>(__builtin_popcount(p.constant_mask));
  if (!w.room(2 + 4 * count)) [[unlikely]] return Status::NoSpace;
  if (!w.emit(mesa::k3dstatePixelShaderConstants | (4 * count)) || !w.emit(p.constant_mask)) [[unlikely]] return Status::NoSpace;
  for (uint32_t i = 0; i < kConstantRegisters; ++i) {
    if ((p.constant_mask & (1u << i)) == 0) continue;
    if (!w.emit(ArrayView<const uint32_t>(p.constants[i]))) [[unlikely]] return Status::NoSpace;
  }
  return Status::Ok;
}

Status emit_fragment_program(intel_mem::IntelMemCommandWriter& w, const FragmentProgram& p) {
  if (p.instructions == 0 || p.instructions > kMaxProgramInstructions || p.alu + p.tex == 0) [[unlikely]] return Status::BadArgument;
  const uint32_t words = 3 * p.instructions;
  if (!w.room(1 + words)) [[unlikely]] return Status::NoSpace;
  if (!w.emit(mesa::k3dstatePixelShaderProgram | (words - 1))) [[unlikely]] return Status::NoSpace;
  return w.emit(ArrayView<const uint32_t>(p.words, words)) ? Status::Ok : Status::NoSpace;
}

}  // namespace hardware::intel_gen3
