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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dQpuChecker.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dQpu.hpp"

namespace hardware::vc4_v3d {

const char* qpu_rule_error_name(QpuRuleError error) {
  switch (error) {
    case QpuRuleError::None: return "none";
    case QpuRuleError::NoProgramEnd: return "no PROG_END with its delay slots";
    case QpuRuleError::RegisterReadAfterWrite: return "register read right after its write";
    case QpuRuleError::R4AfterSfu: return "r4 used within two instructions of an SFU write";
    case QpuRuleError::RotateOperands: return "MUL rotation operand outside r0-r3";
    case QpuRuleError::RotateAfterR5Write: return "rotate by r5 right after an r5 write";
    case QpuRuleError::RotateAfterAccumulatorWrite: return "rotated accumulator written by the previous instruction";
    case QpuRuleError::MsFlagsAfterTlbZ: return "ms_flags read within two instructions of a tlb_z write";
    case QpuRuleError::TwoPeripherals: return "two peripheral accesses in one instruction";
    case QpuRuleError::UniformAfterAddressWrite: return "uniform read within two instructions of a uniforms_addr write";
    case QpuRuleError::TmuAfterNoswap: return "TMU write within three instructions of TMU_NOSWAP";
    case QpuRuleError::TlbAtStart: return "TLB access in the first two instructions";
    case QpuRuleError::EndPeripheral: return "VPM, varyings or uniforms at the program end";
    case QpuRuleError::EndRegister14: return "register 14 used at the program end";
    case QpuRuleError::EndPhysicalWrite: return "PROG_END writes a regfile register";
    case QpuRuleError::LastWritesTlbZ: return "last instruction writes tlb_z";
    case QpuRuleError::SwitchWhileLocked: return "thread switch while the scoreboard is locked";
    case QpuRuleError::SwitchAfterLast: return "thread switch after LAST_THREAD_SWITCH";
    case QpuRuleError::SwitchTooClose: return "thread switch within two instructions of another";
    case QpuRuleError::LastSwitchNotLast: return "final thread switch is not LAST_THREAD_SWITCH";
    case QpuRuleError::ThreadedHighRegister: return "threaded program uses registers 16-31";
    case QpuRuleError::TextureNotSwitched: return "texture result collected without a thread switch";
    case QpuRuleError::TmuLoadWithoutRequest: return "TMU load without a request";
    case QpuRuleError::TmuFifoFull: return "TMU FIFO overfilled";
    case QpuRuleError::LostAccumulator: return "accumulator read after a thread switch";
    case QpuRuleError::LostFlags: return "flags used after a thread switch";
  }
  return "unknown";
}

namespace {

using namespace qpu;

constexpr uint8_t kR4Bit = 1u << 4, kR5Bit = 1u << 5;
constexpr uint8_t kLostOnSwitch = 0x0f | kR5Bit;   // r0..r3 and r5 (r4 is written by the loads that follow a switch)
constexpr int64_t kLongAgo = -1000;
constexpr uint32_t kQueueCapacity = 8;

// What one instruction reads, writes and touches.
struct Access {
  uint32_t read_a = 0, read_b = 0, write_a = 0, write_b = 0;   // regfile registers, bit n = register n
  uint8_t acc_read = 0, acc_write = 0;                          // bit n = rn (r4 written only through writes_r4)
  bool writes_r4 = false;
  bool sfu = false, tlb = false, tlb_z = false, uniforms_address = false, noswap = false;
  bool reads_uniform = false, reads_vary = false, reads_ms_flags = false, vpm = false;
  uint32_t peripherals = 0;
  uint8_t tmu_writes[2] = {};
  bool tmu_s[2] = {};
  int8_t tmu_load = -1;
  uint32_t signal = sig::kNone;
  bool uses_flags = false, sets_flags = false;
  bool rotate = false;
  uint32_t rotation = 0, mul_a = 0, mul_b = 0;
};

uint64_t word_at(ArrayView<const uint64_t> program, uint64_t ip) { return program[ip]; }

constexpr bool conditional(uint32_t condition) { return condition != cond::kNever && condition != cond::kAlways; }

void note_write(Access& access, uint32_t waddr, bool file_a) {
  if (waddr < 32) {
    (file_a ? access.write_a : access.write_b) |= 1u << waddr;
    return;
  }
  if (waddr >= waddr::kAcc0 && waddr <= waddr::kAcc3) {
    access.acc_write |= static_cast<uint8_t>(1u << (waddr - waddr::kAcc0));
    return;
  }
  if (waddr == waddr::kAcc5) {
    access.acc_write |= kR5Bit;
    return;
  }
  if (waddr == waddr::kTmuNoswap) {
    access.noswap = true;
    ++access.peripherals;
    return;
  }
  if (waddr == waddr::kUniformsAddress) {
    access.uniforms_address = true;
    ++access.peripherals;
    return;
  }
  if (waddr >= waddr::kTlbStencilSetup && waddr <= waddr::kTlbAlphaMask) {
    access.tlb = true;
    access.tlb_z |= waddr == waddr::kTlbZ;
    ++access.peripherals;
    return;
  }
  if (waddr >= waddr::kVpm && waddr <= waddr::kVpmAddr) {
    access.vpm = true;
    ++access.peripherals;
    return;
  }
  if (waddr == waddr::kMutexRelease) {
    ++access.peripherals;
    return;
  }
  if (waddr >= waddr::kSfuRecip && waddr <= waddr::kSfuLog) {
    access.sfu = true;
    access.writes_r4 = true;
    ++access.peripherals;
    return;
  }
  if (waddr >= waddr::kTmu0S) {
    const uint32_t unit = (waddr - waddr::kTmu0S) / 4;
    ++access.tmu_writes[unit];
    access.tmu_s[unit] |= ((waddr - waddr::kTmu0S) % 4) == 0;
    ++access.peripherals;
  }
}

// A regfile read address on port A (file_a) or B.
void note_read(Access& access, uint32_t address, bool file_a) {
  if (address < 32) {
    (file_a ? access.read_a : access.read_b) |= 1u << address;
    return;
  }
  if (address == raddr::kUnif) {
    access.reads_uniform = true;
    return;
  }
  if (address == raddr::kVary) {
    access.reads_vary = true;
    ++access.peripherals;
    return;
  }
  if (address >= raddr::kVpm && address <= raddr::kVpmLdWait) {
    access.vpm = true;
    ++access.peripherals;
    return;
  }
  if (address == raddr::kMutexAcquire) {
    ++access.peripherals;
    return;
  }
  if (address == raddr::kMsRevFlags && file_a) access.reads_ms_flags = true;
}

void note_mux(Access& access, uint32_t mux_value) {
  if (mux_value <= mux::kR5) access.acc_read |= static_cast<uint8_t>(1u << mux_value);
}

Access access_of(uint64_t word) {
  Access access;
  const Instruction instruction = decode(word);
  if (instruction.form == Form::Branch) {
    const Branch& branch = instruction.branch;
    access.signal = sig::kBranch;
    if (branch.reg) access.read_a |= 1u << branch.raddr_a;
    access.uses_flags = branch.cond != branch_cond::kAlways;
    note_write(access, branch.waddr_add, true);
    note_write(access, branch.waddr_mul, false);
    return access;
  }
  if (instruction.form == Form::LoadImmediate) {
    const LoadImmediate& load = instruction.load;
    access.signal = sig::kLoadImm;
    if (load.cond_add != cond::kNever) note_write(access, load.waddr_add, !load.ws);
    if (load.cond_mul != cond::kNever) note_write(access, load.waddr_mul, load.ws);
    access.uses_flags = conditional(load.cond_add) || conditional(load.cond_mul);
    return access;
  }
  const Alu& alu = instruction.alu;
  access.signal = alu.sig;
  note_read(access, alu.raddr_a, true);
  if (alu.sig != sig::kSmallImm) note_read(access, alu.raddr_b, false);
  if (alu.add.op != add::kNop) {
    note_mux(access, alu.add.a);
    note_mux(access, alu.add.b);
  }
  if (alu.mul.op != mul::kNop) {
    note_mux(access, alu.mul.a);
    note_mux(access, alu.mul.b);
    if (alu.sig == sig::kSmallImm && alu.raddr_b >= kSmallImmediateRotateR5) {
      access.rotate = true;
      access.rotation = alu.raddr_b;
      access.mul_a = alu.mul.a;
      access.mul_b = alu.mul.b;
    }
  }
  if (alu.add.cond != cond::kNever) note_write(access, alu.add.waddr, !alu.ws);
  if (alu.mul.cond != cond::kNever) note_write(access, alu.mul.waddr, alu.ws);
  access.uses_flags = conditional(alu.add.cond) || conditional(alu.mul.cond);
  access.sets_flags = alu.sf;
  switch (alu.sig) {
    case sig::kCoverageLoad:
    case sig::kColorLoad:
    case sig::kColorLoadEnd:
    case sig::kAlphaMaskLoad:
      access.writes_r4 = true;
      access.tlb = true;
      ++access.peripherals;
      break;
    case sig::kLoadTmu0:
    case sig::kLoadTmu1:
      access.writes_r4 = true;
      access.tmu_load = static_cast<int8_t>(alu.sig - sig::kLoadTmu0);
      ++access.peripherals;
      break;
    default: break;
  }
  return access;
}

constexpr bool ends_program(uint32_t signal) { return signal == sig::kProgEnd || signal == sig::kColorLoadEnd; }
constexpr bool switches(uint32_t signal) { return signal == sig::kThreadSwitch || signal == sig::kLastThreadSwitch; }

struct Request {
  uint32_t ip = 0;
  uint32_t words = 0;
};
struct TmuQueue {
  Request items[kQueueCapacity];
  uint32_t head = 0, count = 0;
  uint32_t pending_words = 0;   // written for the request not yet submitted by its S write
};

QpuRuleResult fail(QpuRuleResult result, QpuRuleError error, uint64_t ip) {
  result.error = error;
  result.ip = static_cast<uint32_t>(ip);
  return result;
}

}  // namespace

QpuRuleResult check_qpu_rules(ArrayView<const uint64_t> program) {
  QpuRuleResult result;
  uint64_t end = program.size();
  for (uint64_t ip = 0; ip < program.size(); ++ip) {
    const Instruction instruction = decode(program[ip]);
    if (instruction.form == Form::Alu && ends_program(instruction.alu.sig)) {
      end = ip;
      break;
    }
  }
  if (end >= program.size() || program.size() - end < 3) [[unlikely]] return fail(result, QpuRuleError::NoProgramEnd, end);
  const uint64_t count = end + 3;
  result.instructions = static_cast<uint32_t>(count);
  for (uint64_t ip = 0; ip < count; ++ip) result.threaded |= switches(access_of(program[ip]).signal);
  const bool threaded = result.threaded;
  const uint32_t max_requests = threaded ? 2 : 4, max_words = threaded ? 4 : 8;

  Access previous;
  int64_t sfu_at = kLongAgo, tlb_z_at = kLongAgo, uniforms_address_at = kLongAgo, noswap_at = kLongAgo;
  int64_t last_switch = kLongAgo, earlier_switch = kLongAgo, lose_at = -1;
  uint32_t last_switch_signal = 0;
  bool after_last_switch = false, locked = false, flags_defined = true;
  uint8_t defined = 0xff;
  TmuQueue queues[2];
  uint32_t requests = 0, words = 0;

  for (uint64_t ip = 0; ip < count; ++ip) {
    const int64_t at = static_cast<int64_t>(ip);
    const Access cur = access_of(word_at(program, ip));
    if (at == lose_at) {
      defined = static_cast<uint8_t>(defined & ~kLostOnSwitch);
      flags_defined = false;
    }

    if ((previous.write_a & cur.read_a) | (previous.write_b & cur.read_b)) [[unlikely]]
      return fail(result, QpuRuleError::RegisterReadAfterWrite, ip);
    // The third delay slot of a relative branch runs right before the branch target.
    if (ip >= 3) {
      const Instruction branch = decode(word_at(program, ip - 3));
      if (branch.form == Form::Branch && branch.branch.relative && !branch.branch.reg) {
        const int64_t target = relative_branch_destination(at - 3, branch.branch.target);
        if (target >= 0 && static_cast<uint64_t>(target) < count && target != at + 1) {
          const Access destination = access_of(word_at(program, static_cast<uint64_t>(target)));
          if ((cur.write_a & destination.read_a) | (cur.write_b & destination.read_b)) [[unlikely]]
            return fail(result, QpuRuleError::RegisterReadAfterWrite, static_cast<uint64_t>(target));
        }
      }
    }
    if (at - sfu_at <= 2 && ((cur.acc_read & kR4Bit) || cur.writes_r4)) [[unlikely]] return fail(result, QpuRuleError::R4AfterSfu, ip);
    if (cur.rotate) {
      if (cur.mul_a > mux::kR3 || cur.mul_b > mux::kR3) [[unlikely]] return fail(result, QpuRuleError::RotateOperands, ip);
      if (cur.rotation == kSmallImmediateRotateR5 && ((previous.acc_write & kR5Bit) || previous.reads_vary)) [[unlikely]]
        return fail(result, QpuRuleError::RotateAfterR5Write, ip);
      if (previous.acc_write & ((1u << cur.mul_a) | (1u << cur.mul_b))) [[unlikely]]
        return fail(result, QpuRuleError::RotateAfterAccumulatorWrite, ip);
    }
    if (cur.reads_ms_flags && at - tlb_z_at <= 2) [[unlikely]] return fail(result, QpuRuleError::MsFlagsAfterTlbZ, ip);
    if (cur.peripherals > 1) [[unlikely]] return fail(result, QpuRuleError::TwoPeripherals, ip);
    if (cur.reads_uniform && at - uniforms_address_at <= 2) [[unlikely]] return fail(result, QpuRuleError::UniformAfterAddressWrite, ip);
    if ((cur.tmu_writes[0] | cur.tmu_writes[1]) && at - noswap_at < 3) [[unlikely]] return fail(result, QpuRuleError::TmuAfterNoswap, ip);
    if (ip < 2 && cur.tlb) [[unlikely]] return fail(result, QpuRuleError::TlbAtStart, ip);
    if (ip >= end) {
      if (cur.vpm || cur.reads_vary || cur.reads_uniform || cur.uniforms_address) [[unlikely]]
        return fail(result, QpuRuleError::EndPeripheral, ip);
      if ((cur.read_a | cur.read_b | cur.write_a | cur.write_b) & (1u << 14)) [[unlikely]] return fail(result, QpuRuleError::EndRegister14, ip);
      if (ip == end && (cur.write_a | cur.write_b)) [[unlikely]] return fail(result, QpuRuleError::EndPhysicalWrite, ip);
      if (ip + 1 == count && cur.tlb_z) [[unlikely]] return fail(result, QpuRuleError::LastWritesTlbZ, ip);
    }

    if (threaded) {
      if ((cur.read_a | cur.read_b | cur.write_a | cur.write_b) & 0xffff0000u) [[unlikely]]
        return fail(result, QpuRuleError::ThreadedHighRegister, ip);
      if (cur.acc_read & kLostOnSwitch & ~defined) [[unlikely]] return fail(result, QpuRuleError::LostAccumulator, ip);
      if (cur.uses_flags && !flags_defined) [[unlikely]] return fail(result, QpuRuleError::LostFlags, ip);
    }
    if (cur.signal == sig::kWaitForScoreboard || cur.tlb) locked = true;
    if (cur.signal == sig::kScoreboardUnlock) locked = false;
    if (switches(cur.signal)) {
      if (locked) [[unlikely]] return fail(result, QpuRuleError::SwitchWhileLocked, ip);
      if (after_last_switch) [[unlikely]] return fail(result, QpuRuleError::SwitchAfterLast, ip);
      if (at - last_switch < 3) [[unlikely]] return fail(result, QpuRuleError::SwitchTooClose, ip);
      earlier_switch = last_switch;
      last_switch = at;
      last_switch_signal = cur.signal;
      lose_at = at + 3;
      after_last_switch = cur.signal == sig::kLastThreadSwitch;
    }

    // TMU results come back in request order: a load pops the oldest request of its unit.
    if (cur.tmu_load >= 0) {
      TmuQueue& queue = queues[cur.tmu_load];
      if (queue.count == 0) [[unlikely]] return fail(result, QpuRuleError::TmuLoadWithoutRequest, ip);
      const Request request = queue.items[queue.head];
      if (threaded) {
        const int64_t effective = last_switch + 2 < at ? last_switch : earlier_switch;
        if (effective == kLongAgo || static_cast<int64_t>(request.ip) > effective + 2) [[unlikely]]
          return fail(result, QpuRuleError::TextureNotSwitched, ip);
      }
      queue.head = (queue.head + 1) % kQueueCapacity;
      --queue.count;
      --requests;
      words -= request.words;
    }
    for (uint32_t unit = 0; unit < 2; ++unit) {
      if (cur.tmu_writes[unit] == 0) continue;
      TmuQueue& queue = queues[unit];
      queue.pending_words += cur.tmu_writes[unit];
      words += cur.tmu_writes[unit];
      if (cur.tmu_s[unit]) {
        if (queue.count == kQueueCapacity) [[unlikely]] return fail(result, QpuRuleError::TmuFifoFull, ip);
        queue.items[(queue.head + queue.count) % kQueueCapacity] = Request{static_cast<uint32_t>(ip), queue.pending_words};
        ++queue.count;
        ++requests;
        queue.pending_words = 0;
      }
      if (requests > max_requests || words > max_words) [[unlikely]] return fail(result, QpuRuleError::TmuFifoFull, ip);
    }

    defined = static_cast<uint8_t>(defined | cur.acc_write | (cur.reads_vary ? kR5Bit : 0));
    flags_defined |= cur.sets_flags;
    if (cur.sfu) sfu_at = at;
    if (cur.tlb_z) tlb_z_at = at;
    if (cur.uniforms_address) uniforms_address_at = at;
    if (cur.noswap) noswap_at = at;
    previous = cur;
  }
  if (threaded && last_switch_signal != sig::kLastThreadSwitch) [[unlikely]]
    return fail(result, QpuRuleError::LastSwitchNotLast, static_cast<uint64_t>(last_switch));
  return result;
}

}  // namespace hardware::vc4_v3d
