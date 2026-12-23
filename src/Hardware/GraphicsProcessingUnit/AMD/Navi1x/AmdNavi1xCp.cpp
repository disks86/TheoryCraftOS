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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xCp.hpp"

namespace hardware::amd_navi1x {
namespace {

namespace gc_reg = reg::gc;

constexpr uint32_t kGfxHaltBits = gc_reg::kCpMeCntl_MeHalt.mask() | gc_reg::kCpMeCntl_PfpHalt.mask() | gc_reg::kCpMeCntl_CeHalt.mask();
constexpr uint32_t kMecHaltBits = gc_reg::kCpMecCntl_MecMe1Halt.mask() | gc_reg::kCpMecCntl_MecMe2Halt.mask();
// The IC_OP_CNTL and IC_BASE_CNTL fields have the same positions on all four engines.
constexpr driver::RegisterField kInvalidateCache = gc_reg::kCpPfpIcOpCntl_InvalidateCache;
constexpr driver::RegisterField kInvalidateComplete = gc_reg::kCpPfpIcOpCntl_InvalidateCacheComplete;
constexpr uint32_t kBaseCntlFields = gc_reg::kCpPfpIcBaseCntl_Vmid.mask() | gc_reg::kCpPfpIcBaseCntl_CachePolicy.mask() |
                                     gc_reg::kCpPfpIcBaseCntl_ExeDisable.mask() | gc_reg::kCpPfpIcBaseCntl_AddressClamp.mask();
static_assert(gc_reg::kCpCpcIcBaseCntl_AddressClamp.shift == gc_reg::kCpPfpIcBaseCntl_AddressClamp.shift &&
              gc_reg::kCpMeIcBaseCntl_ExeDisable.shift == gc_reg::kCpPfpIcBaseCntl_ExeDisable.shift &&
              gc_reg::kCpCeIcBaseCntl_CachePolicy.shift == gc_reg::kCpPfpIcBaseCntl_CachePolicy.shift &&
              gc_reg::kCpCpcIcOpCntl_InvalidateCacheComplete.shift == kInvalidateComplete.shift);

constexpr CpEngineRegisters kEngines[] = {
    {gc_reg::kCpPfpIcOpCntl, gc_reg::kCpPfpIcBaseCntl, gc_reg::kCpPfpIcBaseLo, gc_reg::kCpPfpIcBaseHi, gc_reg::kCpHypPfpUcodeAddr,
     gc_reg::kCpHypPfpUcodeData},
    {gc_reg::kCpCeIcOpCntl, gc_reg::kCpCeIcBaseCntl, gc_reg::kCpCeIcBaseLo, gc_reg::kCpCeIcBaseHi, gc_reg::kCpHypCeUcodeAddr,
     gc_reg::kCpHypCeUcodeData},
    {gc_reg::kCpMeIcOpCntl, gc_reg::kCpMeIcBaseCntl, gc_reg::kCpMeIcBaseLo, gc_reg::kCpMeIcBaseHi, gc_reg::kCpHypMeUcodeAddr,
     gc_reg::kCpHypMeUcodeData},
    {gc_reg::kCpCpcIcOpCntl, gc_reg::kCpCpcIcBaseCntl, gc_reg::kCpCpcIcBaseLo, gc_reg::kCpCpcIcBaseHi, gc_reg::kCpMecMe1UcodeAddr,
     gc_reg::kCpMecMe1UcodeData},
};

}  // namespace

CpStatus cp_gfx_halt(AmdNavi1xGc& gc, bool halt) {
  const uint32_t value = (gc.read(gc_reg::kCpMeCntl) & ~kGfxHaltBits) | (halt ? kGfxHaltBits : 0);
  if (!gc.write_guarded(gc_reg::kCpMeCntl, value)) [[unlikely]] return CpStatus::kGuardedWriteFailed;
  if (halt) return CpStatus::kOk;
  if (!gc.space().poll32(gc_reg::kCpStat, 0xFFFFFFFFu, 0, gc.time(), kCpIdleTimeoutUs, 1)) [[unlikely]] return CpStatus::kBusy;
  return CpStatus::kOk;
}

void cp_compute_halt(AmdNavi1xGc& gc, bool halt) {
  gc.write(gc_reg::kCpMecCntl, halt ? kMecHaltBits : 0);
  gc.time().delay_us(kComputeHaltWaitUs);
}

bool kiq_select(AmdNavi1xGc& gc, uint32_t me, uint32_t pipe, uint32_t queue) {
  if (me > 3 || pipe > 3 || queue > 7) [[unlikely]] return false;
  const uint32_t value = kiq_scheduler_value(me, pipe, queue);
  const uint32_t byte0 = gc_reg::kRlcCpSchedulers_Scheduler0.mask();
  (void)gc.update(gc_reg::kRlcCpSchedulers, byte0, value);
  (void)gc.update(gc_reg::kRlcCpSchedulers, byte0, value | 0x80u);
  return true;
}

void cp_legacy_context(AmdNavi1xGc& gc) {
  gc.write(gc_reg::kCpMaxContext, 7);
  gc.write(gc_reg::kCpDeviceId, 1);
}

CpEngineRegisters cp_engine_registers(CpEngineId engine) { return kEngines[static_cast<uint8_t>(engine)]; }

CpStatus cp_load_engine(AmdNavi1xGc& gc, CpEngineId engine, uint64_t code_address, ConstByteView jump_table, uint32_t firmware_version) {
  if ((code_address & 0xFFF) != 0 || (jump_table.size() & 3) != 0) [[unlikely]] return CpStatus::kBadArgument;
  const CpEngineRegisters r = cp_engine_registers(engine);
  // Step 2.
  (void)gc.update(r.ic_op_cntl, kInvalidateCache.mask(), kInvalidateCache.mask());
  if (!gc.space().poll32(r.ic_op_cntl, kInvalidateComplete.mask(), kInvalidateComplete.mask(), gc.time(), kCacheInvalidateTimeoutUs, 1))
      [[unlikely]] {
    return CpStatus::kCacheTimeout;
  }
  // Step 3: VMID 0, CACHE_POLICY 0, EXE_DISABLE 0, ADDRESS_CLAMP 1, other bits kept.
  (void)gc.update(r.ic_base_cntl, kBaseCntlFields, gc_reg::kCpPfpIcBaseCntl_AddressClamp.mask());
  // Step 4.
  gc.write(r.ic_base_lo, static_cast<uint32_t>(code_address) & 0xFFFFF000u);
  gc.write(r.ic_base_hi, static_cast<uint32_t>(code_address >> 32));
  // Step 5.
  gc.write(r.ucode_addr, 0);
  for (uint64_t at = 0; at < jump_table.size(); at += 4) {
    gc.write(r.ucode_data, uint32_t{jump_table[at]} | uint32_t{jump_table[at + 1]} << 8 | uint32_t{jump_table[at + 2]} << 16 |
                               uint32_t{jump_table[at + 3]} << 24);
  }
  gc.write(r.ucode_addr, firmware_version);
  return CpStatus::kOk;
}

bool legacy_ring_cntl(uint32_t ring_bytes, uint32_t* cntl) {
  *cntl = 0;
  constexpr uint32_t kMinBytes = 32, kMaxBytes = 4u << 20;
  if (ring_bytes < kMinBytes || ring_bytes > kMaxBytes || (ring_bytes & (ring_bytes - 1)) != 0) [[unlikely]] return false;
  const uint32_t bufsz = static_cast<uint32_t>(__builtin_ctz(ring_bytes / 8));
  *cntl = gc_reg::kCpRb0Cntl_RbBufsz.place(bufsz) | gc_reg::kCpRb0Cntl_RbBlksz.place(bufsz - 2);
  return true;
}

CpStatus cp_program_legacy_ring(AmdNavi1xGc& gc, const LegacyRing& ring) {
  uint32_t cntl = 0;
  if (!legacy_ring_cntl(ring.ring_bytes, &cntl) || (ring.ring_address & 0xFF) != 0 || (ring.rptr_address & 3) != 0 ||
      (ring.wptr_poll_address & 3) != 0 || ring.doorbell_index > gc_reg::kCpRbDoorbellControl_DoorbellOffset.mask() >> 2) [[unlikely]] {
    return CpStatus::kBadArgument;
  }
  // Step 1.
  gc.write(gc_reg::kCpRbWptrDelay, 0);
  gc.write(gc_reg::kCpRbVmid, 0);
  // Step 2.
  gc.write(gc_reg::kCpRb0Cntl, cntl);
  // Step 3.
  gc.write(gc_reg::kCpRb0Wptr, 0);
  gc.write(gc_reg::kCpRb0WptrHi, 0);
  // Step 4.
  gc.write(gc_reg::kCpRb0RptrAddr, static_cast<uint32_t>(ring.rptr_address) & 0xFFFFFFFCu);
  gc.write(gc_reg::kCpRb0RptrAddrHi, static_cast<uint32_t>(ring.rptr_address >> 32) & 0xFFFFu);
  gc.write(gc_reg::kCpRbWptrPollAddrLo, static_cast<uint32_t>(ring.wptr_poll_address) & 0xFFFFFFFCu);
  gc.write(gc_reg::kCpRbWptrPollAddrHi, static_cast<uint32_t>(ring.wptr_poll_address >> 32) & 0xFFFFu);
  // Step 5.
  gc.time().delay_us(kLegacyRingSettleUs);
  gc.write(gc_reg::kCpRb0Cntl, cntl);
  // Step 6.
  gc.write(gc_reg::kCpRb0Base, static_cast<uint32_t>(ring.ring_address >> 8));
  gc.write(gc_reg::kCpRb0BaseHi, static_cast<uint32_t>(ring.ring_address >> 40));
  // Step 7.
  (void)gc.update(gc_reg::kCpRbDoorbellControl,
                  gc_reg::kCpRbDoorbellControl_DoorbellOffset.mask() | gc_reg::kCpRbDoorbellControl_DoorbellEn.mask(),
                  gc_reg::kCpRbDoorbellControl_DoorbellOffset.place(ring.doorbell_index) | gc_reg::kCpRbDoorbellControl_DoorbellEn.mask());
  gc.write(gc_reg::kCpRbDoorbellRangeLower, gc_reg::kCpRbDoorbellRangeLower_DoorbellRangeLower.place(ring.doorbell_index));
  gc.write(gc_reg::kCpRbDoorbellRangeUpper, gc_reg::kCpRbDoorbellRangeUpper_DoorbellRangeUpper.mask());
  // Step 8.
  gc.write(gc_reg::kCpRbActive, 1);
  return CpStatus::kOk;
}

}  // namespace hardware::amd_navi1x
