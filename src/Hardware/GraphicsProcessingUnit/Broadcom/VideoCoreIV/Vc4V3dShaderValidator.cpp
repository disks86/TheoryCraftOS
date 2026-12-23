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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dShaderValidator.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dQpu.hpp"

namespace hardware::vc4_v3d {

const char* shader_error_name(ShaderError error) {
  switch (error) {
    case ShaderError::None: return "none";
    case ShaderError::BadSize: return "size not a non-zero multiple of 8";
    case ShaderError::NoProgramEnd: return "no PROG_END";
    case ShaderError::Truncated: return "PROG_END delay slots outside the buffer";
    case ShaderError::BadSignal: return "forbidden signal";
    case ShaderError::BadWriteAddress: return "forbidden write address";
    case ShaderError::BadBranch: return "bad branch";
    case ShaderError::BranchInDelaySlot: return "branch in a branch delay slot";
    case ShaderError::BranchAfterThreadSwitch: return "branch within three instructions of a thread switch";
    case ShaderError::ThreadSwitchTooClose: return "thread switches too close";
    case ShaderError::ThreadedHighRegister: return "threaded shader uses registers 16-31";
    case ShaderError::TextureBothUnits: return "ADD and MUL both write a TMU";
    case ShaderError::TooManyTextureWrites: return "more than four writes in a texture request";
    case ShaderError::TextureUniformConflict: return "texture setup and uniform read in one instruction";
    case ShaderError::BadDirectAccess: return "direct TMU access not clamped";
    case ShaderError::UnfinishedTexture: return "texture request left open";
    case ShaderError::BadUniformReset: return "bad uniforms address write";
    case ShaderError::UniformBeforeReset: return "uniform use before the stream is reset";
    case ShaderError::OutOfMemory: return "out of memory";
  }
  return "unknown";
}

namespace {

using namespace qpu;

uint64_t word_at(ConstByteView code, uint64_t ip) {
  uint64_t word = 0;
  for (uint32_t i = 0; i < 8; ++i) word |= uint64_t{code[ip * 8 + i]} << (8 * i);
  return word;
}

// Tracked registers: regfile A 0..31, regfile B 32..63, r0..r3 64..67, r5 68.
constexpr uint32_t kRegB = 32, kAcc = 64, kR5 = 68, kTracked = 69, kNone = 0xff;

enum class Clamp : uint8_t { None, Max, Min };
struct RegisterState {
  Clamp clamp = Clamp::None;
  bool immediate = false;
  uint32_t min_uniform = 0;   // Clamp::Min: stream offset of the limit uniform
  uint32_t value = 0;         // immediate: the loaded value
};

// The register an ALU or load-immediate write lands in (kNone for an I/O address).
uint32_t written_register(uint32_t waddr, bool add_side, bool ws) {
  if (waddr < 32) return (add_side != ws) ? waddr : kRegB + waddr;   // ADD writes A unless swapped, MUL writes B unless swapped
  if (waddr >= waddr::kAcc0 && waddr <= waddr::kAcc3) return kAcc + (waddr - waddr::kAcc0);
  if (waddr == waddr::kAcc5) return kR5;
  return kNone;
}

enum class OperandKind : uint8_t { Register, Uniform, SmallImmediate, Other };
struct Operand {
  OperandKind kind = OperandKind::Other;
  uint32_t index = 0;   // Register: tracked index; SmallImmediate: the encoding
};

Operand operand(const Alu& alu, uint32_t mux_value) {
  Operand out;
  if (mux_value <= mux::kR3) {
    out.kind = OperandKind::Register;
    out.index = kAcc + mux_value;
  } else if (mux_value == mux::kR5) {
    out.kind = OperandKind::Register;
    out.index = kR5;
  } else if (mux_value == mux::kA) {
    if (alu.raddr_a < 32) {
      out.kind = OperandKind::Register;
      out.index = alu.raddr_a;
    } else if (alu.raddr_a == raddr::kUnif) {
      out.kind = OperandKind::Uniform;
    }
  } else if (mux_value == mux::kB) {
    if (alu.sig == sig::kSmallImm) {
      out.kind = OperandKind::SmallImmediate;
      out.index = alu.raddr_b;
    } else if (alu.raddr_b < 32) {
      out.kind = OperandKind::Register;
      out.index = kRegB + alu.raddr_b;
    } else if (alu.raddr_b == raddr::kUnif) {
      out.kind = OperandKind::Uniform;
    }
  }
  return out;
}

constexpr bool forbidden_signal(uint32_t s) {
  return s == sig::kSwBreakpoint || s == sig::kCoverageLoad || s == sig::kColorLoadEnd || s == sig::kAlphaMaskLoad;
}
constexpr bool forbidden_write(uint32_t w) {
  return w == waddr::kHostInt || w == waddr::kTmuNoswap || w == waddr::kTlbAlphaMask || w == waddr::kMutexRelease || w == waddr::kVpmAddr;
}
constexpr bool tmu_write(uint32_t w) { return w >= waddr::kTmu0S && w <= waddr::kTmu1B; }
constexpr bool thread_switch(uint32_t s) { return s == sig::kThreadSwitch || s == sig::kLastThreadSwitch; }
// The signals the uniform-stream reset may carry (11.9).
constexpr bool reset_signal_ok(uint32_t s) {
  return s == sig::kNone || s == sig::kScoreboardUnlock || s == sig::kColorLoad || s == sig::kLoadTmu0 || s == sig::kLoadTmu1;
}

constexpr uint8_t kBlockAfterBranch = 1, kBlockBranchTarget = 2;
constexpr int64_t kLongAgo = -1000;

struct Validator {
  explicit Validator(Vc4V3dValidatedShader& shader) : out(shader) {}
  Vc4V3dValidatedShader& out;
  RegisterState regs[kTracked];
  uint32_t uniforms = 0;   // bytes read so far
  uint8_t tmu_writes[2] = {};
  uint32_t tmu_offsets[2][4] = {};
  bool needs_reset = false;
  bool needs_loop_slot = false;
  bool high_registers = false;
  int64_t last_switch = kLongAgo, last_branch = kLongAgo;
  int64_t clear_accumulators_at = -1;

  void forget(uint32_t index) {
    if (index < kTracked) regs[index] = RegisterState{};
  }
  void forget_all() {
    for (RegisterState& r : regs) r = RegisterState{};
  }
  void note_physical(uint32_t address) { high_registers |= address < 32 && address >= 16; }

  [[nodiscard]] bool add_sample(const Vc4V3dTextureSample& sample) { return out.samples.push_back(sample); }

  ShaderError tmu(const Alu* alu, uint32_t w, bool add_side, bool reads_uniform, uint32_t slot) {
    const uint32_t unit = (w - waddr::kTmu0S) / 4, which = (w - waddr::kTmu0S) % 4;
    if (which == 0 && tmu_writes[unit] == 0) {
      // A direct read: ADD(clamped register, uniform) on the ADD unit, no small immediate.
      if (!alu || !add_side || alu->sig == sig::kSmallImm || alu->add.op != add::kAdd) [[unlikely]] return ShaderError::BadDirectAccess;
      const Operand a = operand(*alu, alu->add.a), b = operand(*alu, alu->add.b);
      if (a.kind != OperandKind::Register || regs[a.index].clamp != Clamp::Min || b.kind != OperandKind::Uniform) [[unlikely]]
        return ShaderError::BadDirectAccess;
      Vc4V3dTextureSample sample;
      sample.direct = true;
      sample.tmu = static_cast<uint8_t>(unit);
      sample.params = 2;
      sample.p_offset[0] = slot;                       // the base: this instruction's uniform
      sample.p_offset[1] = regs[a.index].min_uniform;  // the limit: the MIN's uniform
      return add_sample(sample) ? ShaderError::None : ShaderError::OutOfMemory;
    }
    if (reads_uniform) [[unlikely]] return ShaderError::TextureUniformConflict;
    if (tmu_writes[unit] >= 4) [[unlikely]] return ShaderError::TooManyTextureWrites;
    tmu_offsets[unit][tmu_writes[unit]] = slot;
    ++tmu_writes[unit];
    uniforms += 4;   // the configuration word comes from the stream
    if (which == 0) {
      Vc4V3dTextureSample sample;
      sample.tmu = static_cast<uint8_t>(unit);
      sample.params = tmu_writes[unit];
      for (uint32_t i = 0; i < 4; ++i) sample.p_offset[i] = tmu_offsets[unit][i];
      tmu_writes[unit] = 0;
      return add_sample(sample) ? ShaderError::None : ShaderError::OutOfMemory;
    }
    return ShaderError::None;
  }

  ShaderError uniform_reset(const Alu& alu, uint32_t slot) {
    if (alu.mul.waddr == waddr::kUniformsAddress || alu.ws || alu.add.op != add::kAdd || alu.add.cond != cond::kAlways ||
        !reset_signal_ok(alu.sig) || (!alu.pm && alu.pack != 0)) [[unlikely]]
      return ShaderError::BadUniformReset;
    const Operand a = operand(alu, alu.add.a), b = operand(alu, alu.add.b);
    if (a.kind != OperandKind::Register || a.index == kR5 || !regs[a.index].immediate || regs[a.index].value != slot + 4 ||
        b.kind != OperandKind::Uniform) [[unlikely]]
      return ShaderError::BadUniformReset;
    if (!out.uniform_resets.push_back(slot)) [[unlikely]] return ShaderError::OutOfMemory;
    needs_reset = false;
    needs_loop_slot = false;
    return ShaderError::None;
  }

  ShaderError alu_instruction(const Alu& alu, int64_t ip) {
    if (forbidden_signal(alu.sig)) [[unlikely]] return ShaderError::BadSignal;
    if (forbidden_write(alu.add.waddr) || forbidden_write(alu.mul.waddr)) [[unlikely]] return ShaderError::BadWriteAddress;
    if (thread_switch(alu.sig)) {
      if (ip - last_switch < 3) [[unlikely]] return ShaderError::ThreadSwitchTooClose;
      last_switch = ip;
      out.threaded = true;
      clear_accumulators_at = ip + 2;   // the switch happens after its two delay slots
    }
    note_physical(alu.raddr_a);
    if (alu.sig != sig::kSmallImm) note_physical(alu.raddr_b);
    note_physical(alu.add.waddr);
    note_physical(alu.mul.waddr);

    const bool reads_uniform = alu.raddr_a == raddr::kUnif || (alu.sig != sig::kSmallImm && alu.raddr_b == raddr::kUnif);
    const bool add_tmu = tmu_write(alu.add.waddr), mul_tmu = tmu_write(alu.mul.waddr);
    const bool resets = alu.add.waddr == waddr::kUniformsAddress || alu.mul.waddr == waddr::kUniformsAddress;
    if (add_tmu && mul_tmu) [[unlikely]] return ShaderError::TextureBothUnits;
    if (needs_reset && !resets && (reads_uniform || add_tmu || mul_tmu)) [[unlikely]] return ShaderError::UniformBeforeReset;
    const uint32_t slot = uniforms;

    // Clamp patterns, judged on the state before this instruction's writes.
    Clamp add_clamp = Clamp::None;
    uint32_t add_min_uniform = 0;
    if (alu.add.cond == cond::kAlways) {
      const Operand a = operand(alu, alu.add.a), b = operand(alu, alu.add.b);
      const bool zero_a = a.kind == OperandKind::SmallImmediate && a.index == 0;
      const bool zero_b = b.kind == OperandKind::SmallImmediate && b.index == 0;
      if (alu.add.op == add::kMax && (zero_a || zero_b)) {
        add_clamp = Clamp::Max;
      } else if (alu.add.op == add::kMin && a.kind == OperandKind::Register && regs[a.index].clamp == Clamp::Max && b.kind == OperandKind::Uniform) {
        add_clamp = Clamp::Min;
        add_min_uniform = slot;
      }
    }

    if (resets) {
      const ShaderError error = uniform_reset(alu, slot);
      if (error != ShaderError::None) [[unlikely]] return error;
    }
    if (add_tmu || mul_tmu) {
      const ShaderError error = tmu(&alu, add_tmu ? alu.add.waddr : alu.mul.waddr, add_tmu, reads_uniform, slot);
      if (error != ShaderError::None) [[unlikely]] return error;
    }
    if (reads_uniform) uniforms += 4;

    const uint32_t add_reg = written_register(alu.add.waddr, true, alu.ws), mul_reg = written_register(alu.mul.waddr, false, alu.ws);
    forget(add_reg);
    forget(mul_reg);
    if (add_reg != kNone && add_clamp != Clamp::None) {
      regs[add_reg].clamp = add_clamp;
      regs[add_reg].min_uniform = add_min_uniform;
    }
    return ShaderError::None;
  }

  ShaderError load_instruction(const LoadImmediate& load) {
    if (forbidden_write(load.waddr_add) || forbidden_write(load.waddr_mul)) [[unlikely]] return ShaderError::BadWriteAddress;
    if (load.waddr_add == waddr::kUniformsAddress || load.waddr_mul == waddr::kUniformsAddress) [[unlikely]] return ShaderError::BadUniformReset;
    const bool add_tmu = tmu_write(load.waddr_add), mul_tmu = tmu_write(load.waddr_mul);
    if (add_tmu && mul_tmu) [[unlikely]] return ShaderError::TextureBothUnits;
    if (needs_reset && (add_tmu || mul_tmu)) [[unlikely]] return ShaderError::UniformBeforeReset;
    note_physical(load.waddr_add);
    note_physical(load.waddr_mul);
    if (add_tmu || mul_tmu) {
      const ShaderError error = tmu(nullptr, add_tmu ? load.waddr_add : load.waddr_mul, add_tmu, false, uniforms);
      if (error != ShaderError::None) [[unlikely]] return error;
    }
    const uint32_t add_reg = written_register(load.waddr_add, true, load.ws), mul_reg = written_register(load.waddr_mul, false, load.ws);
    forget(add_reg);
    forget(mul_reg);
    // Only an unconditional, unpacked 32-bit load gives a register one known value.
    const bool plain = load.mode == load_imm::kU32 && load.pack == 0;
    if (plain && add_reg != kNone && load.cond_add == cond::kAlways) {
      regs[add_reg].immediate = true;
      regs[add_reg].value = load.value;
    }
    if (plain && mul_reg != kNone && load.cond_mul == cond::kAlways) {
      regs[mul_reg].immediate = true;
      regs[mul_reg].value = load.value;
    }
    return ShaderError::None;
  }

  ShaderError branch_instruction(const Branch& branch, int64_t ip, int64_t destination) {
    if (ip - last_branch <= 3) [[unlikely]] return ShaderError::BranchInDelaySlot;
    if (ip - last_switch <= 3) [[unlikely]] return ShaderError::BranchAfterThreadSwitch;
    (void)branch;
    last_branch = ip;
    if (destination <= ip) needs_loop_slot = true;
    return ShaderError::None;
  }
};

}  // namespace

ShaderError validate_shader(ConstByteView code, Vc4V3dValidatedShader* out) {
  out->instructions = 0;
  out->uniforms_size = 0;
  out->uniforms_src_size = 0;
  out->threaded = false;
  out->samples.clear();
  out->uniform_resets.clear();
  out->error_ip = 0;
  if (code.empty() || code.size() % 8 != 0) [[unlikely]] return ShaderError::BadSize;
  const uint64_t available = code.size() / 8;

  // Pass 1: the end of the program, and the blocks that branches start.
  uint64_t end = available;
  for (uint64_t ip = 0; ip < available; ++ip) {
    if (qpu::kSig.take(word_at(code, ip)) == qpu::sig::kProgEnd) {
      end = ip;
      break;
    }
  }
  if (end == available) [[unlikely]] return ShaderError::NoProgramEnd;
  if (available - end < 3) [[unlikely]] {
    out->error_ip = static_cast<uint32_t>(end);
    return ShaderError::Truncated;
  }
  const uint64_t count = end + 3;
  if (count > 0xffffffffull) [[unlikely]] return ShaderError::BadSize;
  List<uint8_t> blocks(out->allocator);
  if (!blocks.resize(count)) [[unlikely]] return ShaderError::OutOfMemory;
  for (uint64_t ip = 0; ip < count; ++ip) {
    const qpu::Instruction instruction = qpu::decode(word_at(code, ip));
    if (instruction.form != qpu::Form::Branch) continue;
    const qpu::Branch& branch = instruction.branch;
    out->error_ip = static_cast<uint32_t>(ip);
    if (!branch.relative || branch.reg || (branch.target & 7) != 0 || branch.waddr_add != qpu::waddr::kNop || branch.waddr_mul != qpu::waddr::kNop)
        [[unlikely]]
      return ShaderError::BadBranch;
    const int64_t destination = qpu::relative_branch_destination(static_cast<int64_t>(ip), branch.target);
    // The target lies inside the program, before PROG_END's last delay slot; the instruction after the delay slots too.
    if (destination < 0 || destination >= static_cast<int64_t>(end + 2) || ip + 4 >= count) [[unlikely]] return ShaderError::BadBranch;
    blocks[static_cast<uint64_t>(destination)] |= kBlockBranchTarget;
    blocks[ip + 4] |= kBlockAfterBranch;
  }

  // Pass 2: every instruction in order.
  Validator v(*out);
  for (uint64_t ip = 0; ip < count; ++ip) {
    out->error_ip = static_cast<uint32_t>(ip);
    const int64_t sip = static_cast<int64_t>(ip);
    if (blocks[ip] != 0) {
      if (v.tmu_writes[0] != 0 || v.tmu_writes[1] != 0) [[unlikely]] return ShaderError::UnfinishedTexture;
      v.forget_all();
      if (blocks[ip] & kBlockBranchTarget) v.needs_reset = true;
    }
    const qpu::Instruction instruction = qpu::decode(word_at(code, ip));
    ShaderError error = ShaderError::None;
    switch (instruction.form) {
      case qpu::Form::Alu:
      case qpu::Form::SmallImmediate: error = v.alu_instruction(instruction.alu, sip); break;
      case qpu::Form::LoadImmediate: error = v.load_instruction(instruction.load); break;
      case qpu::Form::Branch:
        error = v.branch_instruction(instruction.branch, sip, qpu::relative_branch_destination(sip, instruction.branch.target));
        break;
    }
    if (error != ShaderError::None) [[unlikely]] return error;
    if (sip == v.clear_accumulators_at)
      for (uint32_t r = kAcc; r < kTracked; ++r) v.forget(r);   // accumulators do not survive the switch
  }
  out->error_ip = static_cast<uint32_t>(count - 1);
  if (v.tmu_writes[0] != 0 || v.tmu_writes[1] != 0) [[unlikely]] return ShaderError::UnfinishedTexture;
  if (out->threaded && v.high_registers) [[unlikely]] return ShaderError::ThreadedHighRegister;
  out->uniforms_src_size = v.uniforms;
  out->uniforms_size = v.uniforms;
  if (v.needs_loop_slot) {
    if (!out->uniform_resets.push_back(v.uniforms)) [[unlikely]] return ShaderError::OutOfMemory;
    out->uniforms_size += 4;
  }
  out->instructions = static_cast<uint32_t>(count);
  out->error_ip = 0;
  return ShaderError::None;
}

bool place_shader(ConstByteView code, uint32_t instructions, uint32_t offset, ByteView buffer) {
  const uint64_t bytes = uint64_t{instructions} * 8;
  if (bytes > code.size() || offset > buffer.size() || bytes > buffer.size() - offset) [[unlikely]] return false;
  buffer.fill(0);
  return buffer.subview(offset, bytes).copy_from(code.first(bytes));
}

}  // namespace hardware::vc4_v3d
