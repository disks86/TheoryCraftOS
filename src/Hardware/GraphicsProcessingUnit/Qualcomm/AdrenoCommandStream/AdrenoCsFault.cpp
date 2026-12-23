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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFault.hpp"

namespace hardware::adreno_cs {

namespace {

constexpr CpErrorSet bit(CpError e) { return cp_error_bit(e); }

// A bit-to-error table: status bit, error.
struct BitError {
  uint8_t status_bit;
  CpError error;
};

// A6xx/A7xx CP_INTERRUPT_STATUS, BR part (5.4).
constexpr BitError kA6xxBr[] = {{0, CpError::OpcodeError}, {1, CpError::UcodeError},     {2, CpError::HwFault},           {4, CpError::RegisterProtection},
                                {5, CpError::AhbError},    {6, CpError::VsdParityError}, {7, CpError::IllegalInstruction}};
// The LPAC (from bit 8) and BV (from bit 13) copies of bits 0, 1, 2, 4, 7.
constexpr BitError kA7xxPipe[] = {{0, CpError::OpcodeError}, {1, CpError::UcodeError}, {2, CpError::HwFault}, {3, CpError::RegisterProtection},
                                  {4, CpError::IllegalInstruction}};
// A5xx CP_INTERRUPT_STATUS (AdrenoA5xx.md section 14).
constexpr BitError kA5xx[] = {{0, CpError::OpcodeError}, {1, CpError::ReservedBitError}, {2, CpError::HwFault},
                              {3, CpError::DmaError},    {4, CpError::RegisterProtection}, {5, CpError::AhbError}};
// A8xx CP_INTERRUPT_STATUS_PIPE (AdrenoA8xx.md).
constexpr BitError kA8xxPipe[] = {{8, CpError::OpcodeError},           {9, CpError::VsdParityError},        {10, CpError::RegisterProtection},
                                  {11, CpError::IllegalInstruction},   {12, CpError::SmmuFault},            {13, CpError::VbifResponse},
                                  {19, CpError::VbifResponse},         {21, CpError::VbifResponse},         {22, CpError::VbifResponse},
                                  {23, CpError::RenderTargetOverflow}, {24, CpError::RenderTargetOverflow}, {25, CpError::RenderTargetOverflow},
                                  {26, CpError::RenderTargetOverflow}};

template <uint64_t N>
CpErrorSet map_bits(uint32_t status, const BitError (&table)[N], uint32_t shift, uint32_t* used) {
  CpErrorSet set = 0;
  for (const BitError& e : table) {
    const uint32_t mask = 1u << (e.status_bit + shift);
    set |= (status & mask) ? bit(e.error) : 0u;
    *used |= mask;
  }
  return set;
}

}  // namespace

const char* cp_error_name(CpError error) {
  static constexpr const char* kNames[] = {"opcode error",       "microcode error",       "hardware fault",  "reserved bit error", "DMA error",
                                           "register protection", "AHB error",             "VSD parity error", "illegal instruction", "type-0 packet in IB",
                                           "IB error",            "SMMU fault",            "CSF wrap error",  "VBIF response error", "render target overflow"};
  static_assert(sizeof(kNames) / sizeof(kNames[0]) == static_cast<uint8_t>(CpError::Count));
  const uint8_t index = static_cast<uint8_t>(error);
  return index < static_cast<uint8_t>(CpError::Count) ? kNames[index] : "unknown";
}

const char* cp_pipe_name(CpPipe pipe) {
  static constexpr const char* kNames[] = {"BR", "BV", "LPAC", "AQE0", "AQE1", "DDE_BR", "DDE_BV"};
  const uint8_t index = static_cast<uint8_t>(pipe);
  return index < static_cast<uint8_t>(CpPipe::Count) ? kNames[index] : "unknown";
}

AxxxCpInterrupt decode_axxx_cp_interrupt(uint32_t status) {
  AxxxCpInterrupt r;
  r.fence = (status & cp_int::kRbInt) != 0;
  r.software = (status & cp_int::kSwInt) != 0;
  r.ib1 = (status & cp_int::kIb1Int) != 0;
  r.ib2 = (status & cp_int::kIb2Int) != 0;
  r.errors |= (status & cp_int::kT0PacketInIb) ? bit(CpError::T0PacketInIb) : 0u;
  r.errors |= (status & cp_int::kOpcodeError) ? bit(CpError::OpcodeError) : 0u;
  r.errors |= (status & cp_int::kProtectedModeError) ? bit(CpError::RegisterProtection) : 0u;
  r.errors |= (status & cp_int::kReservedBitError) ? bit(CpError::ReservedBitError) : 0u;
  r.errors |= (status & cp_int::kIbError) ? bit(CpError::IbError) : 0u;
  return r;
}

bool CpErrorsByPipe::any() const {
  CpErrorSet all = 0;
  for (CpErrorSet e : errors) all |= e;
  return all != 0;
}

CpErrorsByPipe decode_cp_interrupt_status(Generation generation, uint32_t status, uint32_t* unknown_bits) {
  CpErrorsByPipe r;
  uint32_t used = 0;
  if (generation == Generation::A5xx) {
    r.errors[static_cast<uint8_t>(CpPipe::Br)] = map_bits(status, kA5xx, 0, &used);
  } else if (generation == Generation::A6xx || generation == Generation::A7xx) {
    r.errors[static_cast<uint8_t>(CpPipe::Br)] = map_bits(status, kA6xxBr, 0, &used);
    if (generation == Generation::A7xx) {
      r.errors[static_cast<uint8_t>(CpPipe::Lpac)] = map_bits(status, kA7xxPipe, 8, &used);
      r.errors[static_cast<uint8_t>(CpPipe::Bv)] = map_bits(status, kA7xxPipe, 13, &used);
    }
  }
  if (unknown_bits) *unknown_bits = status & ~used;
  return r;
}

A8xxGlobalStatus decode_a8xx_global_status(uint32_t status) {
  A8xxGlobalStatus r;
  r.hw_fault_pipes = static_cast<uint8_t>(status & 0x7F);
  r.sw_fault_pipes = static_cast<uint8_t>((status >> 16) & 0x7F);
  return r;
}

CpErrorSet decode_a8xx_pipe_status(uint32_t status) {
  uint32_t used = 0;
  CpErrorSet set = map_bits(status, kA8xxPipe, 0, &used);
  set |= (status & 0x7F) ? bit(CpError::CsfWrapError) : 0u;
  return set;
}

A8xxHwFault decode_a8xx_hw_fault(uint32_t status) {
  A8xxHwFault r;
  r.csf_faults = static_cast<uint8_t>(status & 0x7F);
  r.sqe_read_burst_overflow = (status & (1u << 8)) != 0;
  r.event_engine_overflow = (status & (1u << 9)) != 0;
  r.ucode_error = (status & (1u << 10)) != 0;
  return r;
}

ProtectFault decode_protect_status(Generation generation, uint32_t value) {
  ProtectFault r;
  if (generation >= Generation::A6xx) {
    r.decoded = true;
    r.register_offset = value & 0x3FFFF;
    r.write = (value & (1u << 20)) == 0;
    r.halted = (value & (1u << 21)) != 0;
    r.violation = (value & (1u << 22)) != 0;
  } else if (generation == Generation::A5xx) {
    r.decoded = true;
    r.register_offset = (value & 0xFFFFF) >> 2;
    r.write = (value & (1u << 24)) != 0;
  }
  return r;
}

Optional<uint32_t> read_faulting_opcode(driver::IRegisterSpace& registers, Generation generation, uint32_t stat_addr, uint32_t stat_data) {
  if (generation == Generation::A5xx) {
    if (stat_addr == kNoRegister || stat_data == kNoRegister) [[unlikely]] return {};
    registers.write32(reg_byte(stat_addr), 0);
    (void)registers.read32(reg_byte(stat_data));
    return registers.read32(reg_byte(stat_data));
  }
  if (stat_addr == kNoRegister) {
    const CpRegisters& cp = cp_registers(generation);
    stat_addr = cp.sqe_stat_addr;
    stat_data = cp.sqe_stat_data;
  }
  if (generation < Generation::A6xx || stat_addr == kNoRegister || stat_data == kNoRegister) [[unlikely]] return {};
  registers.write32(reg_byte(stat_addr), 1);
  return registers.read32(reg_byte(stat_data));
}

// --- 15.2 ---

CpProgress read_cp_progress(driver::IRegisterSpace& registers, Generation generation) {
  const CpRegisters& cp = cp_registers(generation);
  auto read = [&](uint32_t reg) -> uint32_t { return reg == kNoRegister ? 0u : registers.read32(reg_byte(reg)); };
  auto read_base = [&](uint32_t reg) -> uint64_t {
    if (reg == kNoRegister) return 0;
    const uint64_t low = registers.read32(reg_byte(reg));
    return cp.ib_base_64 ? low | uint64_t{registers.read32(reg_byte(reg + 1))} << 32 : low;
  };
  CpProgress p;
  p.ib1_base = read_base(cp.ib1_base);
  p.ib2_base = read_base(cp.ib2_base);
  p.ib1_remaining = read(cp.ib1_rem_size);
  p.ib2_remaining = read(cp.ib2_rem_size);
  if (generation >= Generation::A6xx) {
    p.ib1_remaining += read(cp.roq_avail_ib1) >> 16;
    p.ib2_remaining += read(cp.roq_avail_ib2) >> 16;
  }
  return p;
}

AdrenoCsHangCheck::Verdict AdrenoCsHangCheck::check(uint32_t completed, uint32_t issued, const CpProgress& snapshot) {
  if (fence_passed(completed, issued)) {
    reset();
    return Verdict::Idle;
  }
  if (!have_last_ || completed != last_fence_) {
    have_last_ = true;
    last_fence_ = completed;
    last_snapshot_ = snapshot;
    extra_ = 0;
    return Verdict::Progress;
  }
  if (!progress_) return Verdict::Hung;
  const bool moved = ifpc_ || !(snapshot == last_snapshot_);
  last_snapshot_ = snapshot;
  if (!moved || extra_ >= kHangExtraPeriods) return Verdict::Hung;
  ++extra_;
  return Verdict::Extended;
}

// --- 15.3 ---

RecoveryResult recover(AdrenoCsRingSchedule& schedule, ArrayView<Memptrs* const> memptrs, uint32_t hung_ring, IRecoveryHost& host) {
  RecoveryResult result;
  const uint32_t rings = schedule.rings();
  if (hung_ring >= rings || memptrs.size() < rings) [[unlikely]] return result;
  for (uint32_t ring = 0; ring < rings; ++ring) {
    if (memptrs[ring] == nullptr) [[unlikely]] return result;
  }
  Memptrs& hung = *memptrs[hung_ring];
  // Step 1: the submit with sequence number fence + 1.
  uint64_t cookie = 0;
  const uint32_t next = hung.fence() + 1;
  (void)schedule.for_each_inflight(hung_ring, [&](uint64_t c, uint32_t s) {
    if (s == next) {
      result.blamed_found = true;
      cookie = c;
    }
  });
  result.blamed_cookie = cookie;
  host.count_fault(result.blamed_found, result.blamed_cookie);
  // Step 2.
  if (result.blamed_found && host.vm_is_user_managed(cookie)) host.mark_vm_unusable(cookie);
  // Step 3.
  host.capture_crash_dump(hung_ring, result.blamed_found, result.blamed_cookie);
  // Step 4: the faulting submit counts as completed.
  if (result.blamed_found) hung.set_fence(next);
  // Step 5.
  result.reinitialized = host.reinitialize();
  if (!result.reinitialized) [[unlikely]] return result;
  schedule.forget_contexts();
  // Step 6: retire on every ring from its memptrs fence.
  for (uint32_t ring = 0; ring < rings; ++ring) {
    result.retired += schedule.retire(ring, memptrs[ring]->fence(), [&](uint64_t c, uint32_t s) { host.retired(c, s); });
  }
  // Step 7: highest-priority ring first, oldest first.
  for (uint32_t ring = 0; ring < rings; ++ring) {
    result.resubmitted += schedule.for_each_inflight(ring, [&](uint64_t c, uint32_t s) { host.resubmit(ring, c, s, host.vm_unusable(c)); });
  }
  return result;
}

}  // namespace hardware::adreno_cs
