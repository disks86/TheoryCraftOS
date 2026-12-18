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

#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdMmhub33.hpp"

namespace hardware {

namespace {
constexpr uint32_t set_field(uint32_t value, uint32_t mask, uint32_t shift, uint32_t field) { return (value & ~mask) | ((field << shift) & mask); }
constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t kMtypeUc = 3;
constexpr uint32_t kL2CntlDefault3 = 0x80100007, kL2CntlDefault4 = 0x000000c1, kL2CntlDefault5 = 0x00003fe0;
// The VM layout amdgpu gives graphics 11 (amdgpu_vm_adjust_size(256 TiB, 9, 3, 48)): 3 levels below the root, 512-entry blocks, 2^36 pages.
constexpr uint32_t kVmLevels = 3, kVmBlockBits = 9;
constexpr uint64_t kVmMaxPfn = 1ull << 36;
constexpr uint32_t kContexts = 15, kInvalidationEngines = 18;
constexpr uint32_t kPteValid = 1;
}  // namespace

AmdMmhubState AmdMmhub33::state() {
  AmdMmhubState s;
  s.l1_tlb_cntl = read(kL1TlbCntl);
  s.l2_cntl = read(kL2Cntl);
  s.context0_cntl = read(kContext0Cntl);
  s.aperture_low = read(kApertureLow);
  s.aperture_high = read(kApertureHigh);
  s.fault_status = read(kFaultStatus);
  s.fault_addr_lo = read(kFaultAddrLo);
  s.fault_addr_hi = read(kFaultAddrHi);
  return s;
}

bool AmdMmhub33::enable(const AmdMmhubLayout& m) {
  // The GART aperture of context 0; its page directory is the flat table, by system address, marked valid (amdgpu_gmc_pd_addr, gmc_v11_0_get_vm_pde).
  const uint64_t pd = m.gart_table_physical | kPteValid;
  write(kContext0BaseLo, lo(pd));
  write(kContext0BaseHi, hi(pd));
  write(kContext0StartLo, static_cast<uint32_t>(m.gart_start >> 12));
  write(kContext0StartHi, static_cast<uint32_t>(m.gart_start >> 44));
  write(kContext0EndLo, static_cast<uint32_t>(m.gart_end >> 12));
  write(kContext0EndHi, static_cast<uint32_t>(m.gart_end >> 44));

  // The system aperture: no AGP (amdgpu_gmc_set_agp_default: start 0xFFFFFFFFFFFF, end 0, so the aperture is exactly the video memory).
  constexpr uint64_t kAgpStart = 0xFFFFFFFFFFFFull, kAgpEnd = 0;
  write(kAgpBase, 0);
  write(kAgpBot, static_cast<uint32_t>(kAgpStart >> 24));
  write(kAgpTop, static_cast<uint32_t>(kAgpEnd >> 24));
  const uint64_t low = m.fb_start < kAgpStart ? m.fb_start : kAgpStart, high = m.fb_end > kAgpEnd ? m.fb_end : kAgpEnd;
  write(kApertureLow, static_cast<uint32_t>(low >> 18));
  write(kApertureHigh, static_cast<uint32_t>(high >> 18));
  write(kApertureDefaultLsb, static_cast<uint32_t>(m.scratch_physical >> 12));
  write(kApertureDefaultMsb, static_cast<uint32_t>(m.scratch_physical >> 44));
  write(kFaultDefaultLo, static_cast<uint32_t>(m.dummy_physical >> 12));
  write(kFaultDefaultHi, static_cast<uint32_t>(m.dummy_physical >> 44));
  write(kFaultCntl2, set_field(read(kFaultCntl2), 1u << 18, 18, 1));   // ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY

  // L1 TLBs: on, system access mode 3, advanced driver model, mapped accesses only, uncached.
  uint32_t t = read(kL1TlbCntl);
  t = set_field(t, 0x1, 0, 1);
  t = set_field(t, 0x18, 3, 3);
  t = set_field(t, 0x40, 6, 1);
  t = set_field(t, 0x20, 5, 0);
  t = set_field(t, 0x780, 7, 0);
  t = set_field(t, 0x3800, 11, kMtypeUc);
  write(kL1TlbCntl, t);

  // L2 cache (translate_further is off on graphics 11: bank select 9, big-K fragment 6).
  t = read(kL2Cntl);
  t = set_field(t, 0x1, 0, 1);              // ENABLE_L2_CACHE
  t = set_field(t, 0x2, 1, 0);              // ENABLE_L2_FRAGMENT_PROCESSING
  t = set_field(t, 0x800, 11, 1);           // ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY
  t = set_field(t, 0x100, 8, 0);            // L2_PDE0_CACHE_TAG_GENERATION_MODE
  t = set_field(t, 0x40000, 18, 0);         // PDE_FAULT_CLASSIFICATION
  t = set_field(t, 0x80000, 19, 1);         // CONTEXT1_IDENTITY_ACCESS_MODE
  t = set_field(t, 0x3E00000, 21, 0);       // IDENTITY_MODE_FRAGMENT_SIZE
  write(kL2Cntl, t);
  write(kL2Cntl2, set_field(set_field(read(kL2Cntl2), 0x1, 0, 1), 0x2, 1, 1));
  write(kL2Cntl3, set_field(set_field(kL2CntlDefault3, 0x3F, 0, 9), 0xF8000, 15, 6));
  write(kL2Cntl4, set_field(set_field(kL2CntlDefault4, 0x40, 6, 0), 0x80, 7, 0));
  write(kL2Cntl5, set_field(kL2CntlDefault5, 0x1F, 0, 0));

  // Context 0: on, flat (depth 0), no retry.
  t = read(kContext0Cntl);
  t = set_field(t, 0x1, 0, 1);
  t = set_field(t, 0x6, 1, 0);
  t = set_field(t, 0x80, 7, 0);
  write(kContext0Cntl, t);

  // The identity aperture of context 1: off (low above high).
  write(kIdentityLowLo, 0xFFFFFFFFu);
  write(kIdentityLowHi, 0x0000000Fu);
  write(kIdentityHighLo, 0);
  write(kIdentityHighHi, 0);
  write(kIdentityOffsetLo, 0);
  write(kIdentityOffsetHi, 0);

  // Contexts 1 to 15: 4-level tables, every protection fault defaulted, no retry (noretry is 1 on graphics 11).
  const uint32_t ctx_distance = kContext1Cntl - kContext0Cntl, addr_distance = kContext1StartLo - kContext0StartLo;
  for (uint32_t i = 0; i < kContexts; ++i) {
    t = read(kContext1Cntl + i * ctx_distance);
    t = set_field(t, 0x1, 0, 1);
    t = set_field(t, 0x6, 1, kVmLevels);
    t |= 1u << 10 | 1u << 12 | 1u << 14 | 1u << 16 | 1u << 18 | 1u << 20 | 1u << 22;   // range, dummy page, PDE0, valid, read, write, execute
    t = set_field(t, 0x78, 3, kVmBlockBits - 9);
    t = set_field(t, 0x80, 7, 0);
    write(kContext1Cntl + i * ctx_distance, t);
    write(kContext1StartLo + i * addr_distance, 0);
    write(kContext1StartHi + i * addr_distance, 0);
    write(kContext1EndLo + i * addr_distance, lo(kVmMaxPfn - 1));
    write(kContext1EndHi + i * addr_distance, hi(kVmMaxPfn - 1));
  }

  // Invalidation engines: the whole range.
  const uint32_t eng_distance = kInvalidateEng1RangeLo - kInvalidateEng0RangeLo;
  for (uint32_t i = 0; i < kInvalidationEngines; ++i) {
    write(kInvalidateEng0RangeLo + i * eng_distance, 0xFFFFFFFFu);
    write(kInvalidateEng0RangeHi + i * eng_distance, 0x1F);
  }

  // The stand-alone walker: the same GART, context 0 only, page walks snooped.
  write(kSawBaseLo, lo(pd >> 12));
  write(kSawBaseHi, hi(pd >> 12));
  write(kSawStartLo, static_cast<uint32_t>(m.gart_start >> 12));
  write(kSawStartHi, static_cast<uint32_t>(m.gart_start >> 44));
  write(kSawEndLo, static_cast<uint32_t>(m.gart_end >> 12));
  write(kSawEndHi, static_cast<uint32_t>(m.gart_end >> 44));
  write(kSawContext0Cntl, set_field(set_field(read(kSawContext0Cntl), 0x1, 0, 1), 0x6, 1, 0));
  write(kSawContextsDisable, 0xFFFE);
  write(kSawCntl4, read(kSawCntl4) | 1u << 8 | 1u << 11);

  write(kDagb0L1TlbRw, 0);
  write(kDagb1L1TlbRw, 3);

  // Faults go to the default page instead of stopping the hub (amdgpu_vm_fault_stop is "never" by default).
  write(kFaultCntl, read(kFaultCntl) | 0x1FFCu);   // RANGE, PDE0-2, TRANSLATE_FURTHER, NACK, DUMMY_PAGE, VALID, READ, WRITE, EXECUTE (bits 2 to 12)
  return flush_tlb(0);
}

bool AmdMmhub33::flush_tlb(uint32_t vmid) {
  constexpr uint32_t kEngine = 17, kPolls = 1000000;
  const uint32_t distance = kInvalidateEng1Req - kInvalidateEng0Req;
  const uint32_t sem = kInvalidateEng0Sem + kEngine * distance, req = kInvalidateEng0Req + kEngine * distance, ack = kInvalidateEng0Ack + kEngine * distance;
  // mmhub_v3_3_get_invalidate_req: legacy per-VMID, flush type 1, L2 PTEs and PDE0-2, L1 PTEs.
  const uint32_t request = (1u << vmid) | 1u << 16 | 1u << 19 | 1u << 20 | 1u << 21 | 1u << 22 | 1u << 23;
  uint32_t polls = 0;
  while (!(read(sem) & 1) && ++polls < kPolls) {
  }
  const bool got_semaphore = polls < kPolls;
  write(req, request);
  polls = 0;
  while (!(read(ack) & (1u << vmid)) && ++polls < kPolls) {
  }
  const bool acknowledged = polls < kPolls;
  write(sem, 0);
  return got_semaphore && acknowledged;
}

void AmdMmhub33::disable() {
  const uint32_t ctx_distance = kContext1Cntl - kContext0Cntl;
  for (uint32_t i = 0; i <= kContexts; ++i) write(kContext0Cntl + i * ctx_distance, 0);
  uint32_t t = read(kL1TlbCntl);
  t = set_field(t, 0x1, 0, 0);
  t = set_field(t, 0x40, 6, 0);
  write(kL1TlbCntl, t);
  write(kL2Cntl, set_field(read(kL2Cntl), 0x1, 0, 0));
  write(kL2Cntl3, 0);
}

}  // namespace hardware
