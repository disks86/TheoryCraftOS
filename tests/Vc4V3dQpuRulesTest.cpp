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

// The register-access checker of section 11.8 (Vc4V3dQpuChecker) and the unit's built-in shaders (Vc4V3dShaders): programs assembled in the test
// that keep and break each rule (the rule is reported at the instruction that breaks it, and the same program with the hazard moved one
// instruction further passes); every truncated prefix and every single-bit flip of valid programs (no crash, no read outside); then every built-in
// shader variant through both the security validator of 11.9 and the checker, with the uniforms, samples, varyings and key instructions the
// header promises, and memory running out at every allocation while a program is built.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dQpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dQpuChecker.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dShaderValidator.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dShaders.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;
using namespace hardware::vc4_v3d::qpu;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t w(const Alu& alu) {
  const Optional<uint64_t> word = encode(alu);
  if (!word.has_value()) {
    printf("test program: unencodable ALU instruction\n");
    abort();
  }
  return word.value();
}
uint64_t w(const LoadImmediate& load) { return encode(load).value_or(0ull); }
uint64_t w(const Branch& branch) { return encode(branch).value_or(0ull); }

uint64_t nop() { return kNop; }
uint64_t sig_nop(uint32_t s) { return w(signal_nop(s)); }
uint64_t mov(uint32_t waddr, uint32_t source, uint32_t ra = raddr::kNop, uint32_t rb = raddr::kNop, bool ws = false) {
  Alu alu = add_only(add::kOr, waddr, source, source, ra, rb);
  alu.ws = ws;
  return w(alu);
}
uint64_t fmul(uint32_t waddr, uint32_t a, uint32_t b, uint32_t ra = raddr::kNop, uint32_t rb = raddr::kNop) {
  return w(mul_only(mul::kFmul, waddr, a, b, ra, rb));
}

std::vector<uint64_t> with_end(std::vector<uint64_t> body, bool fragment = false) {
  body.push_back(sig_nop(sig::kProgEnd));
  body.push_back(nop());
  body.push_back(fragment ? sig_nop(sig::kScoreboardUnlock) : nop());
  return body;
}

QpuRuleResult check(const std::vector<uint64_t>& program) {
  return check_qpu_rules(ArrayView<const uint64_t>(program.data(), program.size()));
}
bool passes(const std::vector<uint64_t>& program) { return check(program).error == QpuRuleError::None; }
bool fails_at(const std::vector<uint64_t>& program, QpuRuleError error, uint32_t ip) {
  const QpuRuleResult result = check(program);
  if (result.error != error || result.ip != ip) {
    printf("  expected %s at %u, got %s at %u\n", qpu_rule_error_name(error), ip, qpu_rule_error_name(result.error), result.ip);
    return false;
  }
  return true;
}

void test_end_and_registers() {
  CHECK(passes(with_end({nop()})));
  CHECK(check(with_end({nop()})).instructions == 4);
  CHECK(fails_at({nop(), sig_nop(sig::kProgEnd), nop()}, QpuRuleError::NoProgramEnd, 1));
  CHECK(fails_at({nop(), nop()}, QpuRuleError::NoProgramEnd, 2));
  CHECK(check({}).error == QpuRuleError::NoProgramEnd);
  // Instructions after the end are not looked at.
  std::vector<uint64_t> tail = with_end({nop()});
  tail.push_back(sig_nop(sig::kSwBreakpoint));
  tail.push_back(mov(5, mux::kA, 5));
  CHECK(passes(tail));

  // Regfile A written, then read by the next instruction; and the same for regfile B; accumulators may be read at once.
  CHECK(fails_at(with_end({mov(3, mux::kR0), mov(waddr::kAcc0, mux::kA, 3)}), QpuRuleError::RegisterReadAfterWrite, 1));
  CHECK(passes(with_end({mov(3, mux::kR0), nop(), mov(waddr::kAcc0, mux::kA, 3)})));
  CHECK(fails_at(with_end({mov(7, mux::kR0, raddr::kNop, raddr::kNop, true), mov(waddr::kAcc0, mux::kB, raddr::kNop, 7)}),
                 QpuRuleError::RegisterReadAfterWrite, 1));
  // Writing A7 and reading B7 is not a hazard (different files).
  CHECK(passes(with_end({mov(7, mux::kR0), mov(waddr::kAcc0, mux::kB, raddr::kNop, 7)})));
  CHECK(passes(with_end({mov(waddr::kAcc1, mux::kR0), mov(waddr::kAcc0, mux::kR1)})));
  // The MUL unit writes regfile B unless WS swaps it.
  CHECK(fails_at(with_end({fmul(9, mux::kR0, mux::kR0), mov(waddr::kAcc0, mux::kB, raddr::kNop, 9)}), QpuRuleError::RegisterReadAfterWrite, 1));
  // Load immediate writes through the ADD port to regfile A.
  LoadImmediate load;
  load.waddr_add = 2;
  load.value = 5;
  CHECK(fails_at(with_end({w(load), mov(waddr::kAcc0, mux::kA, 2)}), QpuRuleError::RegisterReadAfterWrite, 1));
  // A condition NEVER means no write.
  Alu never = add_only(add::kOr, 3, mux::kR0, mux::kR0);
  never.add.cond = cond::kNever;
  CHECK(passes(with_end({w(never), mov(waddr::kAcc0, mux::kA, 3)})));

  // Across a branch: the third delay slot writes A4, the target reads it.
  Branch branch;
  branch.target = relative_branch_target(0, 6);
  std::vector<uint64_t> program = {w(branch), nop(), nop(), mov(4, mux::kR0), nop(), nop(), mov(waddr::kAcc0, mux::kA, 4)};
  program = with_end(program);
  CHECK(fails_at(program, QpuRuleError::RegisterReadAfterWrite, 6));
  program[3] = mov(waddr::kAcc0, mux::kR1);
  CHECK(passes(program));
}

void test_sfu_and_rotation() {
  // r4 is read three instructions after the SFU write, not earlier.
  CHECK(passes(with_end({mov(waddr::kSfuRecip, mux::kR0), nop(), nop(), mov(waddr::kAcc0, mux::kR4)})));
  CHECK(fails_at(with_end({mov(waddr::kSfuRecip, mux::kR0), nop(), mov(waddr::kAcc0, mux::kR4)}), QpuRuleError::R4AfterSfu, 2));
  CHECK(fails_at(with_end({mov(waddr::kSfuRecip, mux::kR0), mov(waddr::kAcc0, mux::kR4)}), QpuRuleError::R4AfterSfu, 1));
  // Nothing writes r4 in the shadow: another SFU write, a TMU load.
  CHECK(fails_at(with_end({mov(waddr::kSfuExp, mux::kR0), nop(), mov(waddr::kSfuLog, mux::kR0)}), QpuRuleError::R4AfterSfu, 2));
  CHECK(passes(with_end({mov(waddr::kSfuExp, mux::kR0), nop(), nop(), mov(waddr::kSfuLog, mux::kR0)})));

  // MUL rotation: operands in r0..r3; by r5 not after an r5 write; the rotated accumulator not just written.
  Alu rotate = mul_only(mul::kV8min, waddr::kAcc2, mux::kR0, mux::kR1);
  rotate.sig = sig::kSmallImm;
  rotate.raddr_b = kSmallImmediateRotateFirst + 2;
  CHECK(passes(with_end({nop(), w(rotate)})));
  Alu bad = rotate;
  bad.mul.b = mux::kA;
  bad.raddr_a = 1;
  CHECK(fails_at(with_end({nop(), w(bad)}), QpuRuleError::RotateOperands, 1));
  CHECK(fails_at(with_end({mov(waddr::kAcc1, mux::kR2), w(rotate)}), QpuRuleError::RotateAfterAccumulatorWrite, 1));
  Alu by_r5 = rotate;
  by_r5.raddr_b = kSmallImmediateRotateR5;
  CHECK(fails_at(with_end({mov(waddr::kAcc5, mux::kR2), w(by_r5)}), QpuRuleError::RotateAfterR5Write, 1));
  CHECK(fails_at(with_end({mov(waddr::kAcc3, mux::kA, raddr::kVary), w(by_r5)}), QpuRuleError::RotateAfterR5Write, 1));
  CHECK(passes(with_end({mov(waddr::kAcc5, mux::kR2), nop(), w(by_r5)})));
  // A small immediate that is not a rotation has no such rule.
  Alu plain = rotate;
  plain.raddr_b = 3;
  plain.mul.b = mux::kB;
  CHECK(passes(with_end({mov(waddr::kAcc0, mux::kR2), w(plain)})));
}

void test_peripherals_and_latencies() {
  // ms_flags after tlb_z.
  std::vector<uint64_t> fs = {nop(), nop(), mov(waddr::kTlbZ, mux::kR0), nop(), mov(waddr::kAcc0, mux::kA, raddr::kMsRevFlags)};
  CHECK(fails_at(with_end(fs, true), QpuRuleError::MsFlagsAfterTlbZ, 4));
  fs.insert(fs.begin() + 4, nop());
  CHECK(passes(with_end(fs, true)));
  // rev_flag (the B side of 42) has no such rule.
  CHECK(passes(with_end({nop(), nop(), mov(waddr::kTlbZ, mux::kR0), mov(waddr::kAcc0, mux::kB, raddr::kNop, raddr::kMsRevFlags)}, true)));

  // Two peripherals: SFU and TMU, VPM read and write, two varyings, a TMU load with a TLB write. A uniform read is not one.
  Alu two = add_only(add::kOr, waddr::kSfuRecip, mux::kR0, mux::kR0);
  two.mul.op = mul::kV8min;
  two.mul.waddr = waddr::kTmu0S;
  two.mul.cond = cond::kAlways;
  CHECK(fails_at(with_end({w(two)}), QpuRuleError::TwoPeripherals, 0));
  CHECK(fails_at(with_end({mov(waddr::kVpm, mux::kA, raddr::kVpm)}), QpuRuleError::TwoPeripherals, 0));
  CHECK(fails_at(with_end({mov(waddr::kAcc0, mux::kA, raddr::kVary, raddr::kVary)}), QpuRuleError::TwoPeripherals, 0));
  Alu load_and_tlb = add_only(add::kOr, waddr::kTlbColorAll, mux::kR0, mux::kR0);
  load_and_tlb.sig = sig::kLoadTmu0;
  CHECK(fails_at(with_end({nop(), nop(), mov(waddr::kTmu0S, mux::kR0), w(load_and_tlb)}, true), QpuRuleError::TwoPeripherals, 3));
  CHECK(passes(with_end({nop(), nop(), mov(waddr::kTlbColorAll, mux::kA, raddr::kUnif)}, true)));

  // Uniforms after a uniforms_addr write.
  std::vector<uint64_t> reset = {mov(waddr::kUniformsAddress, mux::kR0), nop(), mov(waddr::kAcc0, mux::kA, raddr::kUnif)};
  CHECK(fails_at(with_end(reset), QpuRuleError::UniformAfterAddressWrite, 2));
  reset.insert(reset.begin() + 2, nop());
  CHECK(passes(with_end(reset)));

  // TMU_NOSWAP three instructions before the first coordinate write.
  std::vector<uint64_t> swap = {mov(waddr::kTmuNoswap, mux::kR0), nop(), mov(waddr::kTmu0S, mux::kR0), nop(), sig_nop(sig::kLoadTmu0)};
  CHECK(fails_at(with_end(swap), QpuRuleError::TmuAfterNoswap, 2));
  swap.insert(swap.begin() + 2, nop());
  CHECK(passes(with_end(swap)));

  // No TLB access in the first two instructions.
  CHECK(fails_at(with_end({nop(), mov(waddr::kTlbColorAll, mux::kR0)}, true), QpuRuleError::TlbAtStart, 1));
  CHECK(fails_at(with_end({sig_nop(sig::kColorLoad)}, true), QpuRuleError::TlbAtStart, 0));
  CHECK(passes(with_end({nop(), nop(), mov(waddr::kTlbColorAll, mux::kR0)}, true)));
}

void test_program_end() {
  // VPM, varyings, uniforms in PROG_END's instruction or its delay slots.
  std::vector<uint64_t> end = {nop(), sig_nop(sig::kProgEnd), mov(waddr::kAcc0, mux::kA, raddr::kUnif), nop()};
  CHECK(fails_at(end, QpuRuleError::EndPeripheral, 2));
  end[2] = mov(waddr::kVpm, mux::kR0);
  CHECK(fails_at(end, QpuRuleError::EndPeripheral, 2));
  end[2] = mov(waddr::kAcc0, mux::kA, raddr::kVary);
  CHECK(fails_at(end, QpuRuleError::EndPeripheral, 2));
  end[2] = mov(waddr::kAcc0, mux::kA, 14);
  CHECK(fails_at(end, QpuRuleError::EndRegister14, 2));
  end[2] = mov(14, mux::kR0, raddr::kNop, raddr::kNop, true);
  CHECK(fails_at(end, QpuRuleError::EndRegister14, 2));
  end[2] = mov(13, mux::kR0);
  CHECK(passes(end));
  // PROG_END itself writes no regfile register.
  Alu end_write = add_only(add::kOr, 5, mux::kR0, mux::kR0);
  end_write.sig = sig::kProgEnd;
  CHECK(fails_at({w(end_write), nop(), nop()}, QpuRuleError::EndPhysicalWrite, 0));
  Alu end_acc = end_write;
  end_acc.add.waddr = waddr::kAcc0;
  CHECK(passes({w(end_acc), nop(), nop()}));
  // The last instruction does not write tlb_z.
  CHECK(fails_at({nop(), nop(), sig_nop(sig::kProgEnd), nop(), mov(waddr::kTlbZ, mux::kR0)}, QpuRuleError::LastWritesTlbZ, 4));
  CHECK(passes({nop(), nop(), sig_nop(sig::kProgEnd), mov(waddr::kTlbZ, mux::kR0), nop()}));
}

void test_threading() {
  const uint64_t sw = sig_nop(sig::kThreadSwitch), last = sig_nop(sig::kLastThreadSwitch);
  CHECK(check(with_end({nop(), last}, true)).threaded);
  CHECK(!check(with_end({nop()}, true)).threaded);
  CHECK(passes(with_end({nop(), sw, nop(), nop(), last}, true)));
  CHECK(fails_at(with_end({nop(), sw, nop(), last}, true), QpuRuleError::SwitchTooClose, 3));
  CHECK(fails_at(with_end({nop(), last, nop(), nop(), sw}, true), QpuRuleError::SwitchAfterLast, 4));
  CHECK(fails_at(with_end({nop(), sw}, true), QpuRuleError::LastSwitchNotLast, 1));
  // Locked from the first TLB access (or WAIT_FOR_SCOREBOARD) to SCOREBOARD_UNLOCK.
  CHECK(fails_at(with_end({nop(), nop(), mov(waddr::kTlbZ, mux::kR0), last}, true), QpuRuleError::SwitchWhileLocked, 3));
  CHECK(fails_at(with_end({sig_nop(sig::kWaitForScoreboard), nop(), last}, true), QpuRuleError::SwitchWhileLocked, 2));
  CHECK(passes(with_end({sig_nop(sig::kWaitForScoreboard), sig_nop(sig::kScoreboardUnlock), last}, true)));
  // Registers 16..31 in a threaded program.
  CHECK(fails_at(with_end({mov(waddr::kAcc0, mux::kA, 16), last}, true), QpuRuleError::ThreadedHighRegister, 0));
  CHECK(fails_at(with_end({last, mov(20, mux::kR0, raddr::kNop, raddr::kNop, true)}, true), QpuRuleError::ThreadedHighRegister, 1));
  CHECK(passes(with_end({mov(waddr::kAcc0, mux::kA, 16)}, true)));   // single-threaded: all 32 are there
  // Accumulators and flags are lost three instructions after the switch until written again.
  CHECK(passes(with_end({mov(waddr::kAcc0, mux::kR1), last, mov(waddr::kAcc2, mux::kR0), nop(), mov(waddr::kAcc0, mux::kR2)}, true)) == false);
  CHECK(fails_at(with_end({mov(waddr::kAcc0, mux::kR1), last, nop(), nop(), mov(waddr::kAcc1, mux::kR0)}, true), QpuRuleError::LostAccumulator, 4));
  CHECK(passes(with_end({mov(waddr::kAcc0, mux::kR1), last, nop(), mov(waddr::kAcc1, mux::kR0)}, true)));
  CHECK(passes(with_end({last, nop(), nop(), mov(waddr::kAcc0, mux::kR4), mov(waddr::kAcc1, mux::kR0)}, true)));
  Alu conditional = add_only(add::kOr, waddr::kAcc0, mux::kR4, mux::kR4);
  conditional.add.cond = cond::kZs;
  CHECK(fails_at(with_end({last, nop(), nop(), w(conditional)}, true), QpuRuleError::LostFlags, 3));
  Alu set_flags = add_only(add::kOr, waddr::kNop, mux::kR4, mux::kR4);
  set_flags.sf = true;
  CHECK(passes(with_end({last, nop(), nop(), w(set_flags), w(conditional)}, true)));

  // Texture results: requested, then a switch, then collected; in a threaded program never without the switch.
  const uint64_t s_write = mov(waddr::kTmu0S, mux::kR4), load0 = sig_nop(sig::kLoadTmu0);
  CHECK(passes(with_end({s_write, last, nop(), nop(), load0}, true)));
  CHECK(fails_at(with_end({nop(), last, nop(), nop(), s_write, load0}, true), QpuRuleError::TextureNotSwitched, 5));
  // A request in the switch's delay slot is still before the switch.
  CHECK(passes(with_end({last, nop(), s_write, load0}, true)));
}

void test_tmu_fifo() {
  const uint64_t s0 = mov(waddr::kTmu0S, mux::kR4), t0 = mov(waddr::kTmu0T, mux::kR4), s1 = mov(waddr::kTmu1S, mux::kR4);
  const uint64_t load0 = sig_nop(sig::kLoadTmu0), load1 = sig_nop(sig::kLoadTmu1);
  CHECK(fails_at(with_end({load0}), QpuRuleError::TmuLoadWithoutRequest, 0));
  CHECK(fails_at(with_end({s0, load1}), QpuRuleError::TmuLoadWithoutRequest, 1));
  CHECK(passes(with_end({s0, s1, load1, load0})));
  // Four requests fit a single-threaded program, a fifth does not; eight coordinate words fit, a ninth does not.
  CHECK(passes(with_end({s0, s0, s0, s0, load0, load0, load0, load0})));
  CHECK(fails_at(with_end({s0, s0, s1, s0, s1}), QpuRuleError::TmuFifoFull, 4));
  CHECK(passes(with_end({t0, s0, t0, s0, t0, s0, t0, s0, load0, load0, load0, load0})));
  CHECK(fails_at(with_end({t0, s0, t0, s0, t0, s0, t0, s0, t0}), QpuRuleError::TmuFifoFull, 8));
  // A collected request frees its slots.
  CHECK(passes(with_end({s0, s0, s0, s0, load0, s0, load0, load0, load0, load0})));
  // A threaded program has half.
  const uint64_t last = sig_nop(sig::kLastThreadSwitch);
  CHECK(fails_at(with_end({s0, s0, s0, last}, true), QpuRuleError::TmuFifoFull, 2));
  CHECK(passes(with_end({s0, s0, last, nop(), nop(), load0, load0}, true)));
}

void test_fuzz(const std::vector<uint64_t>& program) {
  // Every prefix: either NoProgramEnd or a result inside the prefix.
  for (size_t n = 0; n <= program.size(); ++n) {
    std::vector<uint64_t> prefix(program.begin(), program.begin() + static_cast<long>(n));
    const QpuRuleResult result = check(prefix);
    CHECK(result.error == QpuRuleError::NoProgramEnd || result.ip < n);
  }
  for (size_t i = 0; i < program.size(); ++i) {
    for (uint32_t bit = 0; bit < 64; ++bit) {
      std::vector<uint64_t> flipped = program;
      flipped[i] ^= uint64_t{1} << bit;
      const QpuRuleResult result = check(flipped);
      CHECK(result.error == QpuRuleError::None || result.ip <= flipped.size());
    }
  }
}

std::vector<uint64_t> built(BuiltinShader shader, const BuiltinShaderOptions& options) {
  DmaArena arena;
  List<uint64_t> words(arena);
  if (!build_builtin_shader(shader, options, words)) return {};
  return std::vector<uint64_t>(words.view().data(), words.view().data() + words.view().size());
}

std::vector<uint8_t> bytes_of(const std::vector<uint64_t>& words) {
  std::vector<uint8_t> out;
  for (uint64_t word : words)
    for (uint32_t i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>(word >> (8 * i)));
  return out;
}

struct Variant {
  const char* name;
  BuiltinShader shader;
  BuiltinShaderOptions options;
};

// The varying-colour shader: four varyings, each read once (vary * W + C), packed by the MUL unit (PM = 1) into ra0 in B8G8R8A8 byte order; without
// blending ra0 goes to tlb_color_all; with blending the alpha is replicated into rb1 by the 8888 pack, COLOR_LOAD reads the destination, the
// two V8MULD products are added by V8ADDS into tlb_color_all, and nothing else touches the TLB.
void test_varying_color() {
  BuiltinShaderOptions plain;
  const std::vector<uint64_t> program = built(BuiltinShader::VaryingColor, plain);
  CHECK(builtin_shader_varyings(BuiltinShader::VaryingColor, plain) == kColorVaryings);
  CHECK(builtin_shader_uniforms(BuiltinShader::VaryingColor, plain) == 0);
  std::vector<uint32_t> packs;
  uint32_t varying_reads = 0, color_writes = 0, color_loads = 0;
  for (uint64_t word : program) {
    const Instruction i = decode(word);
    if (i.form != Form::Alu && i.form != Form::SmallImmediate) continue;
    varying_reads += i.alu.raddr_b == raddr::kVary;
    if (i.alu.pm && i.alu.mul.op == mul::kFmul) {
      CHECK(i.alu.sig == sig::kSmallImm && i.alu.raddr_b == 32 && i.alu.ws && i.alu.mul.waddr == 0 && i.alu.mul.a == mux::kR1);
      packs.push_back(i.alu.pack);
    }
    color_writes += i.alu.add.waddr == waddr::kTlbColorAll;
    color_loads += i.alu.sig == sig::kColorLoad;
  }
  CHECK(varying_reads == 4 && color_writes == 1 && color_loads == 0);
  CHECK((packs == std::vector<uint32_t>{pack_mul::k8c, pack_mul::k8b, pack_mul::k8a, pack_mul::k8d}));
  const Instruction write = decode(program[program.size() - 4]);
  CHECK(write.alu.add.waddr == waddr::kTlbColorAll && write.alu.add.a == mux::kA && write.alu.raddr_a == 0);

  BuiltinShaderOptions blend;
  blend.blend = true;
  const std::vector<uint64_t> blended = built(BuiltinShader::VaryingColor, blend);
  uint32_t replicate = 0, v8muld = 0, v8adds = 0;
  color_writes = color_loads = 0;
  for (uint64_t word : blended) {
    const Instruction i = decode(word);
    if (i.form != Form::Alu && i.form != Form::SmallImmediate) continue;
    replicate += i.alu.pm && i.alu.pack == pack_mul::k8888 && !i.alu.ws && i.alu.mul.waddr == 1;
    v8muld += i.alu.mul.op == mul::kV8muld;
    v8adds += i.alu.add.op == add::kV8adds && i.alu.add.waddr == waddr::kTlbColorAll;
    color_writes += i.alu.add.waddr == waddr::kTlbColorAll;
    color_loads += i.alu.sig == sig::kColorLoad;
  }
  CHECK(replicate == 1 && v8muld == 2 && v8adds == 1 && color_writes == 1 && color_loads == 1);
  // The constant 0xff000000 that makes the source factor's alpha byte 1.
  bool alpha_one = false;
  for (uint64_t word : blended) {
    const Instruction i = decode(word);
    alpha_one |= i.form == Form::LoadImmediate && i.load.value == 0xff000000u && i.load.waddr_add == waddr::kAcc2;
  }
  CHECK(alpha_one);
  // The textured shader with blending takes the texel's alpha with the r4 unpack 8d_rep.
  const std::vector<uint64_t> textured = built(BuiltinShader::Textured, blend);
  bool unpacked = false;
  for (uint64_t word : textured) {
    const Instruction i = decode(word);
    unpacked |= i.form == Form::Alu && i.alu.pm && i.alu.unpack == unpack::k8dRep && i.alu.add.a == mux::kR4 && i.alu.ws && i.alu.add.waddr == 1;
  }
  CHECK(unpacked);
  // A constant colour does not blend.
  CHECK(built(BuiltinShader::ConstantColor, blend).empty());
}

void test_builtin_shaders() {
  std::vector<Variant> variants;
  variants.push_back({"coordinate", BuiltinShader::Coordinate, {}});
  for (uint32_t v = 0; v <= kMaxBuiltinVaryings; ++v) {
    BuiltinShaderOptions options;
    options.varyings = v;
    variants.push_back({"vertex", BuiltinShader::Vertex, options});
  }
  for (bool depth : {false, true}) {
    BuiltinShaderOptions options;
    options.depth = depth;
    variants.push_back({"constant colour", BuiltinShader::ConstantColor, options});
    for (bool blend : {false, true}) {
      options.blend = blend;
      variants.push_back({"textured", BuiltinShader::Textured, options});
      variants.push_back({"varying colour", BuiltinShader::VaryingColor, options});
    }
  }
  for (uint32_t mask = 1; mask < 8; ++mask) {
    BuiltinShaderOptions options;
    options.stencil = (mask & 1) != 0;
    options.depth = (mask & 2) != 0;
    options.color = (mask & 4) != 0;
    variants.push_back({"clear", BuiltinShader::Clear, options});
  }

  DmaArena arena;
  for (const Variant& variant : variants) {
    const std::vector<uint64_t> program = built(variant.shader, variant.options);
    CHECK(!program.empty());
    if (program.empty()) continue;
    // 11.8: every register-access rule holds.
    const QpuRuleResult rules = check(program);
    if (rules.error != QpuRuleError::None) printf("  %s: %s at %u\n", variant.name, qpu_rule_error_name(rules.error), rules.ip);
    CHECK(rules.error == QpuRuleError::None);
    CHECK(rules.instructions == program.size());
    CHECK(!rules.threaded);
    // 11.9: the security validator accepts it, and counts the uniforms the header promises.
    const std::vector<uint8_t> code = bytes_of(program);
    Vc4V3dValidatedShader validated(arena);
    const ShaderError error = validate_shader(ConstByteView(code.data(), code.size()), &validated);
    if (error != ShaderError::None) printf("  %s: %s at %u\n", variant.name, shader_error_name(error), validated.error_ip);
    CHECK(error == ShaderError::None);
    CHECK(validated.instructions == program.size());
    CHECK(validated.uniforms_size == 4 * builtin_shader_uniforms(variant.shader, variant.options));
    CHECK(!validated.threaded);
    CHECK(validated.uniform_resets.count() == 0);
    if (variant.shader == BuiltinShader::Textured) {
      CHECK(validated.samples.count() == 1);
      if (validated.samples.count() == 1) {
        const Vc4V3dTextureSample& sample = validated.samples.view()[0];
        CHECK(!sample.direct && sample.tmu == 0 && sample.params == 2);
        CHECK(sample.p_offset[0] == 0 && sample.p_offset[1] == 4);
      }
    } else {
      CHECK(validated.samples.count() == 0);
    }
    // Fragment shaders end with SCOREBOARD_UNLOCK; vertex and coordinate shaders do not.
    const bool fragment = variant.shader != BuiltinShader::Coordinate && variant.shader != BuiltinShader::Vertex;
    CHECK(decode(program.back()).alu.sig == (fragment ? sig::kScoreboardUnlock : sig::kNone));
    CHECK(decode(program[program.size() - 3]).alu.sig == sig::kProgEnd);
  }
  test_fuzz(built(BuiltinShader::Textured, {}));
  test_fuzz(built(BuiltinShader::Coordinate, {}));
  BuiltinShaderOptions blend_depth;
  blend_depth.blend = blend_depth.depth = true;
  test_fuzz(built(BuiltinShader::VaryingColor, blend_depth));
  test_fuzz(built(BuiltinShader::Textured, blend_depth));
  test_varying_color();

  // The coordinate shader: the VPM read setup asks for four words, the write setup goes to the B side, seven words are written.
  const std::vector<uint64_t> cs = built(BuiltinShader::Coordinate, {});
  const Instruction setup = decode(cs[0]);
  CHECK(setup.form == Form::LoadImmediate && setup.load.value == 0x00401a00 && setup.load.waddr_add == waddr::kVpmvcdSetup);
  const Instruction write_setup = decode(cs[1]);
  CHECK(write_setup.form == Form::LoadImmediate && write_setup.load.value == 0x00001a00 && write_setup.load.waddr_mul == waddr::kVpmvcdSetup &&
        write_setup.load.cond_mul == cond::kAlways && write_setup.load.cond_add == cond::kNever);
  uint32_t vpm_writes = 0, vpm_reads = 0;
  for (uint64_t word : cs) {
    const Instruction i = decode(word);
    if (i.form != Form::Alu) continue;
    vpm_writes += i.alu.add.waddr == waddr::kVpm && i.alu.add.cond != cond::kNever;
    vpm_reads += i.alu.raddr_a == raddr::kVpm;
  }
  CHECK(vpm_writes == kCoordinateOutputWords && vpm_reads == kBuiltinPositionWords);
  // The vertex shader with three varyings reads 7 words and writes 3 + 3.
  BuiltinShaderOptions three;
  three.varyings = 3;
  const std::vector<uint64_t> vs = built(BuiltinShader::Vertex, three);
  CHECK(decode(vs[0]).load.value == (0x00001a00u | 7u << 20));
  vpm_writes = vpm_reads = 0;
  for (uint64_t word : vs) {
    const Instruction i = decode(word);
    if (i.form != Form::Alu) continue;
    vpm_writes += i.alu.add.waddr == waddr::kVpm && i.alu.add.cond != cond::kNever;
    vpm_reads += i.alu.raddr_a == raddr::kVpm;
  }
  CHECK(vpm_writes == 6 && vpm_reads == 7);
  CHECK(builtin_shader_varyings(BuiltinShader::Vertex, three) == 3);
  CHECK(builtin_shader_varyings(BuiltinShader::Textured, {}) == 2);
  CHECK(builtin_shader_varyings(BuiltinShader::ConstantColor, {}) == 0);
  // Sixteen words: the read setup's count field holds 0 for 16 (here 4 + 8 = 12).
  BuiltinShaderOptions eight;
  eight.varyings = 8;
  CHECK(decode(built(BuiltinShader::Vertex, eight)[0]).load.value == (0x00001a00u | 12u << 20));

  // The constant-colour shader writes the uniform to tlb_color_all; with depth it first writes rb15 to tlb_z.
  BuiltinShaderOptions depth;
  depth.depth = true;
  const std::vector<uint64_t> constant = built(BuiltinShader::ConstantColor, depth);
  const Instruction z = decode(constant[2]);
  CHECK(z.alu.add.waddr == waddr::kTlbZ && z.alu.raddr_b == raddr::kFragPayloadZw && z.alu.add.a == mux::kB);
  const Instruction color = decode(constant[3]);
  CHECK(color.alu.add.waddr == waddr::kTlbColorAll && color.alu.raddr_a == raddr::kUnif);

  // Refusals: too many varyings, a clear that writes nothing.
  BuiltinShaderOptions many;
  many.varyings = kMaxBuiltinVaryings + 1;
  CHECK(built(BuiltinShader::Vertex, many).empty());
  CHECK(builtin_shader_uniforms(BuiltinShader::Vertex, many) == 0);
  BuiltinShaderOptions nothing;
  nothing.color = false;
  CHECK(built(BuiltinShader::Clear, nothing).empty());

  // Memory running out at every allocation while a program is built.
  for (uint32_t n = 0;; ++n) {
    DmaArena failing;
    failing.fail_after(n);
    bool ok = false;
    {
      List<uint64_t> words(failing);
      ok = build_builtin_shader(BuiltinShader::Vertex, eight, words);
    }
    CHECK(failing.live_heap_allocations() == 0);
    if (ok) break;
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
}

}  // namespace

int main() {
  test_end_and_registers();
  test_sfu_and_rotation();
  test_peripherals_and_latencies();
  test_program_end();
  test_threading();
  test_tmu_fifo();
  test_builtin_shaders();
  if (g_failed) {
    printf("Vc4V3dQpuRulesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4V3dQpuRulesTest: all passed\n");
  return 0;
}
