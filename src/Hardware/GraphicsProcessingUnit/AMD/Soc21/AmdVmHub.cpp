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

#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdVmHub.hpp"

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

uint32_t AmdVmHub::last_register() const {
  const uint32_t contexts = r_.context1_end_hi + (kContexts - 1) * (r_.context1_start_lo - r_.context0_start_lo);
  const uint32_t engines = r_.invalidate_eng0_range_hi + (kInvalidationEngines - 1) * (r_.invalidate_eng1_range_lo - r_.invalidate_eng0_range_lo);
  uint32_t last = r_.l1_tlb_cntl > contexts ? r_.l1_tlb_cntl : contexts;
  last = last > engines ? last : engines;
  return last > r_.aperture_default_msb ? last : r_.aperture_default_msb;
}

AmdVmHubState AmdVmHub::state() {
  AmdVmHubState s;
  s.l1_tlb_cntl = read(r_.l1_tlb_cntl);
  s.l2_cntl = read(r_.l2_cntl);
  s.context0_cntl = read(r_.context0_cntl);
  s.aperture_low = read(r_.aperture_low);
  s.aperture_high = read(r_.aperture_high);
  s.fault_status = read(r_.fault_status);
  s.fault_addr_lo = read(r_.fault_addr_lo);
  s.fault_addr_hi = read(r_.fault_addr_hi);
  const uint32_t distance = r_.invalidate_eng1_req - r_.invalidate_eng0_req;
  // (Not the semaphore: reading it takes it.)
  s.invalidate_ack = read(r_.invalidate_eng0_ack + 17 * distance);
  return s;
}

bool AmdVmHub::enable(const AmdVmHubLayout& m) {
  // The GART aperture of context 0; its page directory is the flat table, by system address, marked valid (amdgpu_gmc_pd_addr, gmc_v11_0_get_vm_pde).
  const uint64_t pd = m.gart_table_physical | kPteValid;
  write(r_.context0_base_lo, lo(pd));
  write(r_.context0_base_hi, hi(pd));
  write(r_.context0_start_lo, static_cast<uint32_t>(m.gart_start >> 12));
  write(r_.context0_start_hi, static_cast<uint32_t>(m.gart_start >> 44));
  write(r_.context0_end_lo, static_cast<uint32_t>(m.gart_end >> 12));
  write(r_.context0_end_hi, static_cast<uint32_t>(m.gart_end >> 44));

  // The system aperture: no AGP (amdgpu_gmc_set_agp_default: start 0xFFFFFFFFFFFF, end 0, so the aperture is exactly the video memory).
  constexpr uint64_t kAgpStart = 0xFFFFFFFFFFFFull, kAgpEnd = 0;
  write(r_.agp_base, 0);
  write(r_.agp_bot, static_cast<uint32_t>(kAgpStart >> 24));
  write(r_.agp_top, static_cast<uint32_t>(kAgpEnd >> 24));
  const uint64_t low = m.fb_start < kAgpStart ? m.fb_start : kAgpStart, high = m.fb_end > kAgpEnd ? m.fb_end : kAgpEnd;
  write(r_.aperture_low, static_cast<uint32_t>(low >> 18));
  write(r_.aperture_high, static_cast<uint32_t>(high >> 18));
  write(r_.aperture_default_lsb, static_cast<uint32_t>(m.scratch_physical >> 12));
  write(r_.aperture_default_msb, static_cast<uint32_t>(m.scratch_physical >> 44));
  write(r_.fault_default_lo, static_cast<uint32_t>(m.dummy_physical >> 12));
  write(r_.fault_default_hi, static_cast<uint32_t>(m.dummy_physical >> 44));
  uint32_t fault2 = set_field(read(r_.fault_cntl2), 1u << 18, 18, 1);   // ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY
  if (r_.retry_interrupt) fault2 = set_field(fault2, 1u << 19, 19, 1);  // ENABLE_RETRY_FAULT_INTERRUPT
  write(r_.fault_cntl2, fault2);

  // L1 TLBs: on, system access mode 3, advanced driver model, mapped accesses only, uncached.
  uint32_t t = read(r_.l1_tlb_cntl);
  t = set_field(t, 0x1, 0, 1);
  t = set_field(t, 0x18, 3, 3);
  t = set_field(t, 0x40, 6, 1);
  t = set_field(t, 0x20, 5, 0);
  t = set_field(t, 0x780, 7, 0);
  t = set_field(t, 0x3800, 11, kMtypeUc);
  write(r_.l1_tlb_cntl, t);

  // L2 cache (translate_further is off on graphics 11: bank select 9, big-K fragment 6).
  t = read(r_.l2_cntl);
  t = set_field(t, 0x1, 0, 1);              // ENABLE_L2_CACHE
  t = set_field(t, 0x2, 1, 0);              // ENABLE_L2_FRAGMENT_PROCESSING
  t = set_field(t, 0x800, 11, 1);           // ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY
  t = set_field(t, 0x100, 8, 0);            // L2_PDE0_CACHE_TAG_GENERATION_MODE
  t = set_field(t, 0x40000, 18, 0);         // PDE_FAULT_CLASSIFICATION
  t = set_field(t, 0x80000, 19, 1);         // CONTEXT1_IDENTITY_ACCESS_MODE
  t = set_field(t, 0x3E00000, 21, 0);       // IDENTITY_MODE_FRAGMENT_SIZE
  write(r_.l2_cntl, t);
  write(r_.l2_cntl2, set_field(set_field(read(r_.l2_cntl2), 0x1, 0, 1), 0x2, 1, 1));
  write(r_.l2_cntl3, set_field(set_field(kL2CntlDefault3, 0x3F, 0, 9), 0xF8000, 15, 6));
  write(r_.l2_cntl4, set_field(set_field(kL2CntlDefault4, 0x40, 6, 0), 0x80, 7, 0));
  write(r_.l2_cntl5, set_field(kL2CntlDefault5, 0x1F, 0, 0));

  // Context 0: on, flat (depth 0), no retry.
  t = read(r_.context0_cntl);
  t = set_field(t, 0x1, 0, 1);
  t = set_field(t, 0x6, 1, 0);
  t = set_field(t, 0x80, 7, 0);
  write(r_.context0_cntl, t);

  // The identity aperture of context 1: off (low above high).
  write(r_.identity_low_lo, 0xFFFFFFFFu);
  write(r_.identity_low_hi, 0x0000000Fu);
  write(r_.identity_high_lo, 0);
  write(r_.identity_high_hi, 0);
  write(r_.identity_offset_lo, 0);
  write(r_.identity_offset_hi, 0);

  // Contexts 1 to 15: 4-level tables, every protection fault defaulted, no retry (noretry is 1 on graphics 11).
  const uint32_t ctx_distance = r_.context1_cntl - r_.context0_cntl, addr_distance = r_.context1_start_lo - r_.context0_start_lo;
  for (uint32_t i = 0; i < kContexts; ++i) {
    t = read(r_.context1_cntl + i * ctx_distance);
    t = set_field(t, 0x1, 0, 1);
    t = set_field(t, 0x6, 1, kVmLevels);
    t |= 1u << 10 | 1u << 12 | 1u << 14 | 1u << 16 | 1u << 18 | 1u << 20 | 1u << 22;   // range, dummy page, PDE0, valid, read, write, execute
    t = set_field(t, 0x78, 3, kVmBlockBits - 9);
    t = set_field(t, 0x80, 7, 0);
    write(r_.context1_cntl + i * ctx_distance, t);
    write(r_.context1_start_lo + i * addr_distance, 0);
    write(r_.context1_start_hi + i * addr_distance, 0);
    write(r_.context1_end_lo + i * addr_distance, lo(kVmMaxPfn - 1));
    write(r_.context1_end_hi + i * addr_distance, hi(kVmMaxPfn - 1));
  }

  // Invalidation engines: the whole range.
  const uint32_t eng_distance = r_.invalidate_eng1_range_lo - r_.invalidate_eng0_range_lo;
  for (uint32_t i = 0; i < kInvalidationEngines; ++i) {
    write(r_.invalidate_eng0_range_lo + i * eng_distance, 0xFFFFFFFFu);
    write(r_.invalidate_eng0_range_hi + i * eng_distance, 0x1F);
  }

  // The stand-alone walker (MMHUB only): the same GART, context 0 only, page walks snooped.
  if (r_.walker) {
    write(r_.saw_base_lo, lo(pd >> 12));
    write(r_.saw_base_hi, hi(pd >> 12));
    write(r_.saw_start_lo, static_cast<uint32_t>(m.gart_start >> 12));
    write(r_.saw_start_hi, static_cast<uint32_t>(m.gart_start >> 44));
    write(r_.saw_end_lo, static_cast<uint32_t>(m.gart_end >> 12));
    write(r_.saw_end_hi, static_cast<uint32_t>(m.gart_end >> 44));
    write(r_.saw_context0_cntl, set_field(set_field(read(r_.saw_context0_cntl), 0x1, 0, 1), 0x6, 1, 0));
    write(r_.saw_contexts_disable, 0xFFFE);
    write(r_.saw_cntl4, read(r_.saw_cntl4) | 1u << 8 | 1u << 11);

    write(r_.dagb0_l1_tlb_rw, 0);
    write(r_.dagb1_l1_tlb_rw, 3);
  }

  // Faults go to the default page instead of stopping the hub (amdgpu_vm_fault_stop is "never" by default).
  // RANGE, PDE0-2, TRANSLATE_FURTHER, NACK, DUMMY_PAGE, VALID, READ, WRITE, EXECUTE (bits 2 to 12) on; CRASH_ON_NO_RETRY_FAULT and CRASH_ON_RETRY_FAULT
  // (bits 30 and 31) off.
  write(r_.fault_cntl, (read(r_.fault_cntl) | 0x1FFCu) & ~0xC0000000u);
  return flush_tlb(0);
}

bool AmdVmHub::flush_tlb(uint32_t vmid, uint32_t flush_type) {
  constexpr uint32_t kEngine = 17, kPolls = 1000000;
  const uint32_t distance = r_.invalidate_eng1_req - r_.invalidate_eng0_req;
  const uint32_t sem = r_.invalidate_eng0_sem + kEngine * distance, req = r_.invalidate_eng0_req + kEngine * distance, ack = r_.invalidate_eng0_ack + kEngine * distance;
  // The hub's get_invalidate_req: legacy per-VMID, L2 PTEs and PDE0-2, L1 PTEs. Flush type 1, not the 0 amdgpu's gart_enable paths pass: on the
  // Framework Desktop (Strix Halo) the memory hub did not acknowledge a type-0 flush (amdgpu only logs that timeout and goes on), and does a type 1.
  const uint32_t request = (1u << (vmid & 0xF)) | (flush_type & 7) << 16 | 1u << 19 | 1u << 20 | 1u << 21 | 1u << 22 | 1u << 23;
  uint32_t polls = 0;
  if (r_.semaphore) {
    while (!(read(sem) & 1) && ++polls < kPolls) {
    }
  }
  const bool got_semaphore = polls < kPolls;
  write(req, request);
  polls = 0;
  while (!(read(ack) & (1u << vmid)) && ++polls < kPolls) {
  }
  const bool acknowledged = polls < kPolls;
  if (r_.semaphore) write(sem, 0);
  return got_semaphore && acknowledged;
}

void AmdVmHub::disable() {
  const uint32_t ctx_distance = r_.context1_cntl - r_.context0_cntl;
  for (uint32_t i = 0; i <= kContexts; ++i) write(r_.context0_cntl + i * ctx_distance, 0);
  uint32_t t = read(r_.l1_tlb_cntl);
  t = set_field(t, 0x1, 0, 0);
  t = set_field(t, 0x40, 6, 0);
  write(r_.l1_tlb_cntl, t);
  write(r_.l2_cntl, set_field(read(r_.l2_cntl), 0x1, 0, 0));
  write(r_.l2_cntl3, 0);
}

}  // namespace hardware
