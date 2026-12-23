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

// The QPU instruction encoder and decoder (Vc4V3dQpu) and the shader validator of section 11.9 (Vc4V3dShaderValidator): words worked out by hand
// from VideoCoreIV.Qpu.md, round trips of random words through decode and encode, every encoder refusal; then programs assembled in the test for
// every rule of 11.9 - the end and its delay slots, the forbidden signals and write addresses, uniform counting, texture requests per TMU (with
// their stream offsets), the direct-access clamp pattern and every way of breaking it, the uniform-stream reset in a loop with the appended slot,
// branch rules, thread-switch rules and the register limit of threaded programs - and the validator over every truncated prefix and every
// single-bit flip of valid programs, memory running out at every allocation, and the four-offset placement.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dQpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dShaderValidator.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;
using namespace hardware::vc4_v3d::qpu;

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
uint64_t prog_end() { return sig_nop(sig::kProgEnd); }
// add <waddr> = a + b with the given muxes and read addresses.
uint64_t add_op(uint32_t op, uint32_t waddr, uint32_t a, uint32_t b, uint32_t ra = raddr::kNop, uint32_t rb = raddr::kNop) {
  return w(add_only(op, waddr, a, b, ra, rb));
}
uint64_t mov_unif(uint32_t waddr) { return add_op(add::kOr, waddr, mux::kA, mux::kA, raddr::kUnif); }   // waddr = uniform
uint64_t mov_r(uint32_t waddr, uint32_t acc) { return add_op(add::kOr, waddr, acc, acc); }
uint64_t load_imm(uint32_t waddr, uint32_t value) {
  LoadImmediate l;
  l.waddr_add = waddr;
  l.value = value;
  return w(l);
}
uint64_t branch_to(int64_t ip, int64_t dest, uint32_t condition = branch_cond::kAlways) {
  Branch b;
  b.cond = condition;
  b.target = relative_branch_target(ip, dest);
  return w(b);
}
std::vector<uint64_t> ending() { return {prog_end(), nop(), nop()}; }
std::vector<uint64_t> with_end(std::vector<uint64_t> body) {
  for (uint64_t e : ending()) body.push_back(e);
  return body;
}
std::vector<uint8_t> bytes_of(const std::vector<uint64_t>& words) {
  std::vector<uint8_t> out;
  for (uint64_t word : words)
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>(word >> (8 * i)));
  return out;
}

drivertest::DmaArena g_arena;

ShaderError check(const std::vector<uint64_t>& words, Vc4V3dValidatedShader* out = nullptr) {
  Vc4V3dValidatedShader local(g_arena);
  const std::vector<uint8_t> b = bytes_of(words);
  return validate_shader(ConstByteView(b.data(), b.size()), out ? out : &local);
}

// ---- Encoding ----

void hand_words() {
  CHECK(w(Alu{}) == 0x100009e7009e7000ull);   // the default ALU instruction is the NOP
  CHECK(prog_end() == 0x300009e7009e7000ull);
  CHECK(add_op(add::kAdd, waddr::kAcc0, mux::kR1, mux::kR2) == 0x100208270C9E7280ull);
  CHECK(load_imm(waddr::kAcc1, 0x12345678) == 0xE002086712345678ull);
  CHECK(branch_to(0, 0) == 0xF0F809E7FFFFFFE0ull);
  CHECK(relative_branch_target(10, 20) == 48 && relative_branch_destination(10, 48) == 20);
  CHECK(relative_branch_destination(5, relative_branch_target(5, 0)) == 0);

  // A MUL instruction with WS, SF, pack (PM = 1), unpack, and a small immediate.
  Alu alu = mul_only(mul::kFmul, 5, mux::kR0, mux::kB, raddr::kNop, 33);
  alu.sig = sig::kSmallImm;
  alu.ws = true;
  alu.sf = true;
  alu.pm = true;
  alu.pack = pack_mul::k8888;
  alu.unpack = unpack::k8d;
  const uint64_t word = w(alu);
  CHECK(kSig.take(word) == sig::kSmallImm && kWs.take(word) == 1 && kSf.take(word) == 1 && kPm.take(word) == 1 && kPack.take(word) == 3);
  CHECK(kUnpack.take(word) == 7 && kOpMul.take(word) == mul::kFmul && kWaddrMul.take(word) == 5 && kSmallImm.take(word) == 33);
  const Instruction back = decode(word);
  CHECK(back.form == Form::SmallImmediate && back.alu.mul.op == mul::kFmul && back.alu.mul.b == mux::kB && back.alu.raddr_b == 33);
  Instruction as_instruction;
  as_instruction.form = Form::SmallImmediate;
  as_instruction.alu = alu;
  CHECK(encode(as_instruction).value_or(0) == word);
  as_instruction.form = Form::Alu;
  CHECK(!encode(as_instruction).has_value());   // a small immediate needs its form

  CHECK(small_immediate_value(0).value_or(1) == 0 && small_immediate_value(16).value_or(0) == 0xfffffff0);
  CHECK(small_immediate_value(32).value_or(0) == 0x3f800000 && small_immediate_value(47).value_or(0) == 0x3f000000);
  CHECK(!small_immediate_value(48).has_value());
  CHECK(small_immediate_encoding(0xffffffff).value_or(0) == 31 && small_immediate_encoding(0x41800000).value_or(0) == 36);
  CHECK(!small_immediate_encoding(16).has_value());
}

void encoder_refusals() {
  Alu alu;
  alu.add.op = 9;   // not in the table
  CHECK(!encode(alu).has_value());
  alu = Alu{};
  alu.add.waddr = 64;
  CHECK(!encode(alu).has_value());
  alu = Alu{};
  alu.mul.op = 8;
  CHECK(!encode(alu).has_value());
  alu = Alu{};
  alu.add.a = 8;   // the Mesa-internal small-immediate mux marker is not an encoding
  CHECK(!encode(alu).has_value());
  alu = Alu{};
  alu.pm = true;
  alu.pack = 1;   // no MUL pack 1
  CHECK(!encode(alu).has_value());
  alu = Alu{};
  alu.sig = sig::kBranch;
  CHECK(!encode(alu).has_value());
  LoadImmediate l;
  l.mode = 2;
  CHECK(!encode(l).has_value());
  l = LoadImmediate{};
  l.cond_add = 8;
  CHECK(!encode(l).has_value());
  Branch b;
  b.cond = 12;
  CHECK(!encode(b).has_value());
  b = Branch{};
  b.raddr_a = 32;
  CHECK(!encode(b).has_value());
}

void round_trips() {
  uint64_t state = 0x9E3779B97F4A7C15ull;
  uint32_t encodable = 0;
  for (int i = 0; i < 20000; ++i) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    const Instruction d = decode(state);
    const Optional<uint64_t> again = encode(d);
    if (!again.has_value()) continue;
    ++encodable;
    uint64_t mask = ~0ull;   // the bits the form defines
    if (d.form == Form::Branch) mask = ~(kWs.mask() | (uint64_t{0xf} << 56));
    if (d.form == Form::LoadImmediate) mask = ~kSf.mask();
    CHECK(again.value() == (state & mask));
  }
  CHECK(encodable > 10000);
}

// ---- Validation ----

void ends_and_sizes() {
  Vc4V3dValidatedShader s(g_arena);
  CHECK(check(with_end({nop()}), &s) == ShaderError::None);
  CHECK(s.instructions == 4 && s.uniforms_size == 0 && !s.threaded && s.samples.count() == 0 && s.uniform_resets.count() == 0);
  // Trailing words after the delay slots are not part of the program.
  std::vector<uint64_t> trailing = with_end({nop()});
  trailing.push_back(sig_nop(sig::kSwBreakpoint));
  CHECK(check(trailing, &s) == ShaderError::None && s.instructions == 4);
  CHECK(check({}) == ShaderError::BadSize);
  Vc4V3dValidatedShader t(g_arena);
  const uint8_t odd[12] = {};
  CHECK(validate_shader(ConstByteView(odd), &t) == ShaderError::BadSize);
  CHECK(check({nop(), nop()}) == ShaderError::NoProgramEnd);
  CHECK(check({nop(), prog_end()}) == ShaderError::Truncated);
  CHECK(check({nop(), prog_end(), nop()}) == ShaderError::Truncated);
}

void signals_and_writes() {
  for (uint32_t s : {sig::kSwBreakpoint, sig::kCoverageLoad, sig::kColorLoadEnd, sig::kAlphaMaskLoad})
    CHECK(check(with_end({sig_nop(s)})) == ShaderError::BadSignal);
  for (uint32_t s : {sig::kWaitForScoreboard, sig::kScoreboardUnlock, sig::kColorLoad, sig::kLoadTmu0, sig::kLoadTmu1})
    CHECK(check(with_end({sig_nop(s)})) == ShaderError::None);
  for (uint32_t bad : {waddr::kHostInt, waddr::kTmuNoswap, waddr::kTlbAlphaMask, waddr::kMutexRelease, waddr::kVpmAddr}) {
    CHECK(check(with_end({mov_r(bad, mux::kR0)})) == ShaderError::BadWriteAddress);
    CHECK(check(with_end({w(mul_only(mul::kFmul, bad, mux::kR0, mux::kR0))})) == ShaderError::BadWriteAddress);
    CHECK(check(with_end({load_imm(bad, 1)})) == ShaderError::BadWriteAddress);
  }
  // VPM data and setup, TLB writes and the stencil setup are allowed.
  for (uint32_t ok : {waddr::kVpm, waddr::kVpmvcdSetup, waddr::kTlbZ, waddr::kTlbColorAll, waddr::kTlbColorMs, waddr::kTlbStencilSetup,
                      waddr::kSfuRecip, waddr::kSfuLog})
    CHECK(check(with_end({mov_r(ok, mux::kR0)})) == ShaderError::None);
}

void uniform_counting() {
  Vc4V3dValidatedShader s(g_arena);
  Alu both = add_only(add::kAdd, waddr::kAcc0, mux::kA, mux::kB, raddr::kUnif, raddr::kUnif);
  Alu small = add_only(add::kAdd, waddr::kAcc0, mux::kR0, mux::kB, raddr::kNop, raddr::kUnif);
  small.sig = sig::kSmallImm;   // raddr_b 32 is the small immediate 1.0 here, not a uniform read
  CHECK(check(with_end({mov_unif(waddr::kAcc0), add_op(add::kAdd, waddr::kAcc1, mux::kR0, mux::kB, raddr::kNop, raddr::kUnif), w(both), w(small)}),
              &s) == ShaderError::None);
  CHECK(s.uniforms_size == 12 && s.uniforms_src_size == 12);
}

void texture_samples() {
  Vc4V3dValidatedShader s(g_arena);
  // r0 = uniform (offset 0); t then s on TMU0 take P0 (4) and P1 (8); then a four-word request on TMU1 (12..24).
  CHECK(check(with_end({mov_unif(waddr::kAcc0), mov_r(waddr::kTmu0T, mux::kR0), mov_r(waddr::kTmu0S, mux::kR0), sig_nop(sig::kLoadTmu0),
                        mov_r(waddr::kTmu1R, mux::kR0), mov_r(waddr::kTmu1T, mux::kR0), mov_r(waddr::kTmu1B, mux::kR0),
                        w(mul_only(mul::kFmul, waddr::kTmu1S, mux::kR0, mux::kR0)), sig_nop(sig::kLoadTmu1)}),
              &s) == ShaderError::None);
  CHECK(s.uniforms_size == 28 && s.samples.count() == 2);
  if (s.samples.count() == 2) {
    const Vc4V3dTextureSample& a = s.samples[0];
    CHECK(!a.direct && a.tmu == 0 && a.params == 2 && a.p_offset[0] == 4 && a.p_offset[1] == 8);
    const Vc4V3dTextureSample& b = s.samples[1];
    CHECK(!b.direct && b.tmu == 1 && b.params == 4 && b.p_offset[0] == 12 && b.p_offset[1] == 16 && b.p_offset[2] == 20 && b.p_offset[3] == 24);
  }
  // The two TMUs are tracked apart: interleaved requests.
  CHECK(check(with_end({mov_r(waddr::kTmu0T, mux::kR0), mov_r(waddr::kTmu1T, mux::kR0), mov_r(waddr::kTmu1S, mux::kR0),
                        mov_r(waddr::kTmu0S, mux::kR0)}),
              &s) == ShaderError::None);
  CHECK(s.samples.count() == 2 && s.samples[0].tmu == 1 && s.samples[0].p_offset[0] == 4 && s.samples[1].tmu == 0 && s.samples[1].p_offset[0] == 0 &&
        s.samples[1].p_offset[1] == 12);
  CHECK(check(with_end({mov_r(waddr::kTmu0T, mux::kR0), mov_r(waddr::kTmu0R, mux::kR0), mov_r(waddr::kTmu0B, mux::kR0),
                        mov_r(waddr::kTmu0T, mux::kR0), mov_r(waddr::kTmu0S, mux::kR0)})) == ShaderError::TooManyTextureWrites);
  CHECK(check(with_end({mov_r(waddr::kTmu0T, mux::kR0), mov_unif(waddr::kTmu0S)})) == ShaderError::TextureUniformConflict);
  Alu two = add_only(add::kOr, waddr::kTmu0T, mux::kR0, mux::kR0);
  two.mul = AluOp{mul::kV8min, waddr::kTmu1T, cond::kAlways, mux::kR0, mux::kR0};
  CHECK(check(with_end({w(two)})) == ShaderError::TextureBothUnits);
  CHECK(check(with_end({mov_r(waddr::kTmu0T, mux::kR0)})) == ShaderError::UnfinishedTexture);
  // A load immediate is a non-direct write too; as the first S write it is no valid direct access.
  CHECK(check(with_end({load_imm(waddr::kTmu0T, 1), load_imm(waddr::kTmu0S, 2)}), &s) == ShaderError::None && s.samples.count() == 1);
  CHECK(check(with_end({load_imm(waddr::kTmu0S, 2)})) == ShaderError::BadDirectAccess);
}

// The direct-access pattern of 11.9 with the clamped value in `reg` (an accumulator mux or regfile A register).
Alu clamp_max(uint32_t waddr, uint32_t source_mux) {
  Alu a = add_only(add::kMax, waddr, source_mux, mux::kB, raddr::kNop, 0);
  a.sig = sig::kSmallImm;   // small immediate 0
  return a;
}
uint64_t clamp_min(uint32_t waddr, uint32_t clamped_mux, uint32_t raddr_a = raddr::kUnif) {
  return add_op(add::kMin, waddr, clamped_mux, mux::kA, raddr_a);
}
uint64_t direct_add(uint32_t clamped_mux, uint32_t uniform_mux = mux::kA) {
  return uniform_mux == mux::kA ? add_op(add::kAdd, waddr::kTmu0S, clamped_mux, mux::kA, raddr::kUnif)
                                : add_op(add::kAdd, waddr::kTmu0S, clamped_mux, mux::kB, raddr::kNop, raddr::kUnif);
}

std::vector<uint64_t> direct_program() {
  return with_end({mov_unif(waddr::kAcc1), w(clamp_max(waddr::kAcc0, mux::kR1)), clamp_min(waddr::kAcc0, mux::kR0), direct_add(mux::kR0),
                   sig_nop(sig::kLoadTmu0)});
}

void direct_access() {
  Vc4V3dValidatedShader s(g_arena);
  CHECK(check(direct_program(), &s) == ShaderError::None);
  CHECK(s.uniforms_size == 12 && s.samples.count() == 1);
  if (s.samples.count() == 1) {
    const Vc4V3dTextureSample& d = s.samples[0];
    CHECK(d.direct && d.tmu == 0 && d.params == 2 && d.p_offset[0] == 8 && d.p_offset[1] == 4);
  }
  // The uniform through the B port works the same.
  CHECK(check(with_end({w(clamp_max(waddr::kAcc0, mux::kR1)), clamp_min(waddr::kAcc0, mux::kR0), direct_add(mux::kR0, mux::kB)}), &s) ==
        ShaderError::None);
  // The clamp kept in regfile A survives a thread switch; in an accumulator it does not.
  Alu max_to_a = clamp_max(3, mux::kR1);
  CHECK(check(with_end({w(max_to_a), nop(), add_op(add::kMin, 4, mux::kA, mux::kA, 3), nop(), sig_nop(sig::kThreadSwitch), nop(), nop(), nop(),
                        add_op(add::kAdd, waddr::kTmu0S, mux::kA, mux::kB, 4, raddr::kUnif)})) == ShaderError::BadDirectAccess);
  // (the MIN above reads its "uniform" from regfile A 3, not the stream: no MIN clamp.) Done right, through regfile A:
  CHECK(check(with_end({w(max_to_a), nop(), add_op(add::kMin, 4, mux::kA, mux::kB, 3, raddr::kUnif), nop(), sig_nop(sig::kThreadSwitch), nop(),
                        nop(), nop(), add_op(add::kAdd, waddr::kTmu0S, mux::kA, mux::kB, 4, raddr::kUnif)}),
              &s) == ShaderError::None);
  CHECK(s.threaded && s.samples.count() == 1 && s.samples[0].direct);
  CHECK(check(with_end({w(clamp_max(waddr::kAcc0, mux::kR1)), clamp_min(waddr::kAcc0, mux::kR0), sig_nop(sig::kThreadSwitch), nop(), nop(),
                        direct_add(mux::kR0)})) == ShaderError::BadDirectAccess);

  // Every way of breaking the pattern.
  CHECK(check(with_end({clamp_min(waddr::kAcc0, mux::kR1), direct_add(mux::kR0)})) == ShaderError::BadDirectAccess);   // no MAX
  CHECK(check(with_end({w(clamp_max(waddr::kAcc0, mux::kR1)), direct_add(mux::kR0)})) == ShaderError::BadDirectAccess);   // no MIN
  Alu max_by_one = clamp_max(waddr::kAcc0, mux::kR1);
  max_by_one.raddr_b = 1;   // MAX with 1, not 0
  CHECK(check(with_end({w(max_by_one), clamp_min(waddr::kAcc0, mux::kR0), direct_add(mux::kR0)})) == ShaderError::BadDirectAccess);
  Alu conditional = clamp_max(waddr::kAcc0, mux::kR1);
  conditional.add.cond = cond::kZs;
  CHECK(check(with_end({w(conditional), clamp_min(waddr::kAcc0, mux::kR0), direct_add(mux::kR0)})) == ShaderError::BadDirectAccess);
  CHECK(check(with_end({w(clamp_max(waddr::kAcc0, mux::kR1)), clamp_min(waddr::kAcc0, mux::kR0), mov_r(waddr::kAcc0, mux::kR1),
                        direct_add(mux::kR0)})) == ShaderError::BadDirectAccess);   // overwritten in between
  CHECK(check(with_end({w(clamp_max(waddr::kAcc0, mux::kR1)), clamp_min(waddr::kAcc0, mux::kR0),
                        add_op(add::kAdd, waddr::kTmu0S, mux::kA, mux::kR0, raddr::kUnif)})) == ShaderError::BadDirectAccess);   // swapped
  CHECK(check(with_end({w(clamp_max(waddr::kAcc0, mux::kR1)), clamp_min(waddr::kAcc0, mux::kR0),
                        add_op(add::kSub, waddr::kTmu0S, mux::kR0, mux::kA, raddr::kUnif)})) == ShaderError::BadDirectAccess);   // not ADD
  CHECK(check(with_end({w(clamp_max(waddr::kAcc0, mux::kR1)), clamp_min(waddr::kAcc0, mux::kR0),
                        w(mul_only(mul::kMul24, waddr::kTmu0S, mux::kR0, mux::kA, raddr::kUnif))})) == ShaderError::BadDirectAccess);   // MUL
  Alu small_add = add_only(add::kAdd, waddr::kTmu0S, mux::kR0, mux::kA, raddr::kUnif, 0);
  small_add.sig = sig::kSmallImm;
  CHECK(check(with_end({w(clamp_max(waddr::kAcc0, mux::kR1)), clamp_min(waddr::kAcc0, mux::kR0), w(small_add)})) == ShaderError::BadDirectAccess);
  // A block boundary forgets the clamp.
  CHECK(check({w(clamp_max(waddr::kAcc0, mux::kR1)), clamp_min(waddr::kAcc0, mux::kR0), branch_to(2, 7), nop(), nop(), nop(), direct_add(mux::kR0),
               prog_end(), nop(), nop()}) == ShaderError::BadDirectAccess);
}

// A loop: the block at instruction 1 is a branch target, so it resets the stream first (r1 = 4, then uniforms_addr = r1 + uniform at slot 0).
std::vector<uint64_t> loop_program(uint32_t immediate = 4) {
  return {nop(),
          load_imm(waddr::kAcc1, immediate),
          add_op(add::kAdd, waddr::kUniformsAddress, mux::kR1, mux::kA, raddr::kUnif),
          mov_unif(waddr::kAcc0),
          branch_to(4, 1, branch_cond::kAnyZc),
          nop(), nop(), nop(),
          prog_end(), nop(), nop()};
}

void uniform_resets() {
  Vc4V3dValidatedShader s(g_arena);
  CHECK(check(loop_program(), &s) == ShaderError::None);
  // Slot 0 is the reset's, 4 the loop body's uniform, and the backward branch with no reset after it gets the appended slot at 8.
  CHECK(s.uniforms_src_size == 8 && s.uniforms_size == 12 && s.uniform_resets.count() == 2);
  if (s.uniform_resets.count() == 2) CHECK(s.uniform_resets[0] == 0 && s.uniform_resets[1] == 8);

  CHECK(check(loop_program(8)) == ShaderError::BadUniformReset);   // the immediate must be the slot's offset + 4
  std::vector<uint64_t> p = loop_program();
  p[2] = w(mul_only(mul::kFmul, waddr::kUniformsAddress, mux::kR1, mux::kA, raddr::kUnif));
  CHECK(check(p) == ShaderError::BadUniformReset);   // through the MUL
  p = loop_program();
  Alu swapped = add_only(add::kAdd, waddr::kUniformsAddress, mux::kR1, mux::kA, raddr::kUnif);
  swapped.ws = true;
  p[2] = w(swapped);
  CHECK(check(p) == ShaderError::BadUniformReset);   // the B side: a relative change
  p = loop_program();
  Alu packed = add_only(add::kAdd, waddr::kUniformsAddress, mux::kR1, mux::kA, raddr::kUnif);
  packed.pack = pack_a::k16a;
  p[2] = w(packed);
  CHECK(check(p) == ShaderError::BadUniformReset);
  p = loop_program();
  Alu with_signal = add_only(add::kAdd, waddr::kUniformsAddress, mux::kR1, mux::kA, raddr::kUnif);
  with_signal.sig = sig::kWaitForScoreboard;
  p[2] = w(with_signal);
  CHECK(check(p) == ShaderError::BadUniformReset);
  p = loop_program();
  with_signal.sig = sig::kLoadTmu0;
  p[2] = w(with_signal);
  CHECK(check(p) == ShaderError::None);
  p = loop_program();
  LoadImmediate conditional;
  conditional.waddr_add = waddr::kAcc1;
  conditional.value = 4;
  conditional.cond_add = cond::kZs;
  p[1] = w(conditional);
  CHECK(check(p) == ShaderError::BadUniformReset);
  p = loop_program();
  LoadImmediate lanes;
  lanes.waddr_add = waddr::kAcc1;
  lanes.value = 4;
  lanes.mode = load_imm::kU2;
  p[1] = w(lanes);
  CHECK(check(p) == ShaderError::BadUniformReset);
  p = loop_program();
  p[2] = add_op(add::kAdd, waddr::kUniformsAddress, mux::kR1, mux::kR2);
  CHECK(check(p) == ShaderError::BadUniformReset);   // the second operand must be a uniform
  p = loop_program();
  p[2] = add_op(add::kAdd, waddr::kUniformsAddress, mux::kR5, mux::kA, raddr::kUnif);
  CHECK(check(p) == ShaderError::BadUniformReset);   // r5 is not a source the rule allows
  p = loop_program();
  p[1] = nop();
  p[2] = mov_unif(waddr::kAcc0);
  CHECK(check(p) == ShaderError::UniformBeforeReset);
  p = loop_program();
  p[1] = mov_r(waddr::kTmu0T, mux::kR0);
  CHECK(check(p) == ShaderError::UniformBeforeReset);
  CHECK(check({load_imm(waddr::kUniformsAddress, 0), prog_end(), nop(), nop()}) == ShaderError::BadUniformReset);
  // A reset outside any loop is fine and needs no appended slot.
  CHECK(check(with_end({load_imm(waddr::kAcc2, 4), add_op(add::kAdd, waddr::kUniformsAddress, mux::kR2, mux::kA, raddr::kUnif)}), &s) ==
        ShaderError::None);
  CHECK(s.uniforms_size == 4 && s.uniform_resets.count() == 1 && s.uniform_resets[0] == 0);
  // A forward branch needs no slot either, but its target block still resets before it reads.
  CHECK(check({branch_to(0, 4), nop(), nop(), nop(), load_imm(waddr::kAcc1, 4),
               add_op(add::kAdd, waddr::kUniformsAddress, mux::kR1, mux::kA, raddr::kUnif), prog_end(), nop(), nop()},
              &s) == ShaderError::None);
  CHECK(s.uniforms_size == 4 && s.uniform_resets.count() == 1);
}

void branches() {
  Branch b;
  b.target = relative_branch_target(0, 4);
  b.relative = false;
  CHECK(check({w(b), nop(), nop(), nop(), prog_end(), nop(), nop()}) == ShaderError::BadBranch);
  b.relative = true;
  b.reg = true;
  CHECK(check({w(b), nop(), nop(), nop(), prog_end(), nop(), nop()}) == ShaderError::BadBranch);
  b.reg = false;
  b.target += 4;
  CHECK(check({w(b), nop(), nop(), nop(), prog_end(), nop(), nop()}) == ShaderError::BadBranch);   // misaligned
  b = Branch{};
  b.target = relative_branch_target(0, 4);
  b.waddr_add = waddr::kAcc0;
  CHECK(check({w(b), nop(), nop(), nop(), prog_end(), nop(), nop()}) == ShaderError::BadBranch);   // a link
  CHECK(check({nop(), branch_to(1, -1), nop(), nop(), nop(), prog_end(), nop(), nop()}) == ShaderError::BadBranch);
  // Target at PROG_END's last delay slot (index 6) is outside; at the first (5) it is inside.
  CHECK(check({branch_to(0, 6), nop(), nop(), nop(), prog_end(), nop(), nop()}) == ShaderError::BadBranch);
  CHECK(check({branch_to(0, 5), nop(), nop(), nop(), prog_end(), nop(), nop()}) == ShaderError::None);
  // The instruction after the delay slots must be inside the program.
  CHECK(check({nop(), nop(), nop(), branch_to(3, 0), prog_end(), nop(), nop()}) == ShaderError::BadBranch);
  CHECK(check({branch_to(0, 4), branch_to(1, 5), nop(), nop(), nop(), prog_end(), nop(), nop()}) == ShaderError::BranchInDelaySlot);
  CHECK(check({branch_to(0, 4), nop(), nop(), branch_to(3, 7), nop(), nop(), nop(), prog_end(), nop(), nop()}) == ShaderError::BranchInDelaySlot);
  CHECK(check({branch_to(0, 4), nop(), nop(), nop(), branch_to(4, 8), nop(), nop(), nop(), prog_end(), nop(), nop()}) == ShaderError::None);
  CHECK(check({sig_nop(sig::kThreadSwitch), nop(), nop(), branch_to(3, 7), nop(), nop(), nop(), prog_end(), nop(), nop()}) ==
        ShaderError::BranchAfterThreadSwitch);
  CHECK(check({sig_nop(sig::kThreadSwitch), nop(), nop(), nop(), branch_to(4, 8), nop(), nop(), nop(), prog_end(), nop(), nop()}) ==
        ShaderError::None);
  // A texture request open across a block boundary.
  CHECK(check({mov_r(waddr::kTmu0T, mux::kR0), branch_to(1, 5), nop(), nop(), nop(), mov_r(waddr::kTmu0S, mux::kR0), prog_end(), nop(), nop()}) ==
        ShaderError::UnfinishedTexture);
}

void threading() {
  Vc4V3dValidatedShader s(g_arena);
  CHECK(check(with_end({sig_nop(sig::kThreadSwitch), nop(), sig_nop(sig::kThreadSwitch)})) == ShaderError::ThreadSwitchTooClose);
  CHECK(check(with_end({sig_nop(sig::kThreadSwitch), nop(), nop(), sig_nop(sig::kLastThreadSwitch)}), &s) == ShaderError::None);
  CHECK(s.threaded);
  CHECK(check(with_end({sig_nop(sig::kLastThreadSwitch), nop(), sig_nop(sig::kThreadSwitch)})) == ShaderError::ThreadSwitchTooClose);
  // Registers 16..31 of either file, read or written, only in an unthreaded program.
  CHECK(check(with_end({mov_r(16, mux::kR0)}), &s) == ShaderError::None && !s.threaded);
  CHECK(check(with_end({mov_r(16, mux::kR0), sig_nop(sig::kThreadSwitch)})) == ShaderError::ThreadedHighRegister);
  CHECK(check(with_end({sig_nop(sig::kThreadSwitch), add_op(add::kOr, waddr::kAcc0, mux::kB, mux::kB, raddr::kNop, 31)})) ==
        ShaderError::ThreadedHighRegister);
  CHECK(check(with_end({sig_nop(sig::kThreadSwitch), add_op(add::kOr, waddr::kAcc0, mux::kA, mux::kB, 15, 15)})) == ShaderError::None);
  CHECK(check(with_end({sig_nop(sig::kThreadSwitch), load_imm(20, 1)})) == ShaderError::ThreadedHighRegister);
}

// Every prefix and every single-bit flip: never a crash or an out-of-bounds read; what passes keeps every recorded offset inside the stream and
// contains no forbidden signal or write address.
bool consistent(const std::vector<uint8_t>& bytes, const Vc4V3dValidatedShader& s) {
  if (uint64_t{s.instructions} * 8 > bytes.size()) return false;
  for (const Vc4V3dTextureSample& sample : s.samples) {
    if (sample.params < 2 || sample.params > 4) return false;
    for (uint32_t i = 0; i < sample.params; ++i)
      if (sample.p_offset[i] + 4 > s.uniforms_size) return false;
  }
  for (uint32_t offset : s.uniform_resets)
    if (offset + 4 > s.uniforms_size) return false;
  for (uint32_t ip = 0; ip < s.instructions; ++ip) {
    uint64_t word = 0;
    for (int i = 0; i < 8; ++i) word |= uint64_t{bytes[ip * 8 + i]} << (8 * i);
    const uint32_t signal = kSig.take(word);
    if (signal == sig::kSwBreakpoint || signal == sig::kCoverageLoad || signal == sig::kColorLoadEnd || signal == sig::kAlphaMaskLoad) return false;
    if (signal == sig::kBranch) continue;
    for (uint32_t waddr : {kWaddrAdd.take(word), kWaddrMul.take(word)})
      if (waddr == waddr::kHostInt || waddr == waddr::kTmuNoswap || waddr == waddr::kTlbAlphaMask || waddr == waddr::kMutexRelease ||
          waddr == waddr::kVpmAddr)
        return false;
  }
  return true;
}

void fuzz(const std::vector<uint64_t>& program) {
  const std::vector<uint8_t> bytes = bytes_of(program);
  Vc4V3dValidatedShader s(g_arena);
  CHECK(validate_shader(ConstByteView(bytes.data(), bytes.size()), &s) == ShaderError::None);
  const uint64_t needed = uint64_t{s.instructions} * 8;
  for (size_t n = 0; n < bytes.size(); ++n) {
    const ShaderError error = validate_shader(ConstByteView(bytes.data(), n), &s);
    CHECK((error == ShaderError::None) == (n >= needed && n % 8 == 0));
  }
  uint32_t rejected = 0;
  for (size_t bit = 0; bit < bytes.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = bytes;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const ShaderError error = validate_shader(ConstByteView(flipped.data(), flipped.size()), &s);
    if (error != ShaderError::None)
      ++rejected;
    else
      CHECK(consistent(flipped, s));
  }
  CHECK(rejected > 0);
}

void fuzzing() {
  fuzz(direct_program());
  fuzz(loop_program());
  fuzz(with_end({mov_unif(waddr::kAcc0), mov_r(waddr::kTmu0T, mux::kR0), mov_r(waddr::kTmu0S, mux::kR0), sig_nop(sig::kLoadTmu0),
                 sig_nop(sig::kThreadSwitch), nop(), nop(), mov_r(waddr::kTlbColorAll, mux::kR4)}));
}

void out_of_memory() {
  const std::vector<uint8_t> bytes = bytes_of(direct_program());
  const std::vector<uint8_t> loop = bytes_of(loop_program());
  const uint64_t before = g_arena.live_heap_allocations();
  for (const std::vector<uint8_t>* program : {&bytes, &loop}) {
    bool done = false;
    for (uint32_t n = 0; n < 16 && !done; ++n) {
      {
        Vc4V3dValidatedShader s(g_arena);
        g_arena.fail_after(n);
        const ShaderError error = validate_shader(ConstByteView(program->data(), program->size()), &s);
        g_arena.clear_failures();
        CHECK(error == ShaderError::None || error == ShaderError::OutOfMemory);
        done = error == ShaderError::None;
      }
      CHECK(g_arena.live_heap_allocations() == before);
    }
    CHECK(done);
  }
}

void placement() {
  CHECK(shader_placement_offset(1) == 256 && shader_placement_offset(2) == 512 && shader_placement_offset(3) == 768 &&
        shader_placement_offset(4) == 0);
  const std::vector<uint8_t> code = bytes_of(with_end({nop()}));
  std::vector<uint8_t> buffer(32 + kShaderPlacementSlack, 0xAA);
  CHECK(place_shader(ConstByteView(code.data(), code.size()), 4, 768, ByteView(buffer.data(), buffer.size())));
  bool zero_before = true, zero_after = true;
  for (size_t i = 0; i < 768; ++i) zero_before &= buffer[i] == 0;
  CHECK(zero_before);
  CHECK(std::vector<uint8_t>(buffer.begin() + 768, buffer.begin() + 800) == code);
  for (size_t i = 800; i < buffer.size(); ++i) zero_after &= buffer[i] == 0;
  CHECK(zero_after);
  std::vector<uint8_t> small(32 + 767, 0xAA);
  CHECK(!place_shader(ConstByteView(code.data(), code.size()), 4, 768, ByteView(small.data(), small.size())));
  CHECK(small[0] == 0xAA);   // untouched
  CHECK(!place_shader(ConstByteView(code.data(), code.size()), 5, 0, ByteView(buffer.data(), buffer.size())));   // more than the code
  CHECK(shader_error_name(ShaderError::BadDirectAccess)[0] != 'u');
}

}  // namespace

int main() {
  hand_words();
  encoder_refusals();
  round_trips();
  ends_and_sizes();
  signals_and_writes();
  uniform_counting();
  texture_samples();
  direct_access();
  uniform_resets();
  branches();
  threading();
  fuzzing();
  out_of_memory();
  placement();
  if (g_failed) {
    printf("Vc4V3dShaderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4V3dShaderTest: all passed\n");
  return 0;
}
