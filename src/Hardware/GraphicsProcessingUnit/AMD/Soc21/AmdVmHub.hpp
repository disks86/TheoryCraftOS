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

#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/AmdVcn1.hpp"

namespace hardware {

// A SOC21 GPU's virtual-memory hubs: the multimedia hub (MMHUB 3.3: the PSP, the video engines, the display) and the graphics hub (GFXHUB 11.5:
// the command processor, the shaders and SDMA). Both have the same registers and fields at different offsets, so one class with a register table
// does what amdgpu's mmhub_v3_3.c and gfxhub_v11_5_0.c do: enable() is their gart_enable, the GART for VM context 0, the system aperture over the
// video memory, the L1 TLBs, the L2 cache, context 0 (flat), the identity aperture off, contexts 1 to 15 (4-level, for later use), the
// invalidation ranges, and on the MMHUB the stand-alone walker and the TLS setting. The firmware leaves the hubs off.
struct AmdVmHubLayout {
  uint64_t fb_start = 0, fb_end = 0;   // the video memory in the GPU's addresses (FB_LOCATION)
  uint64_t vram_base_offset = 0;       // its system address (FB_OFFSET)
  uint64_t gart_start = 0, gart_end = 0;
  uint64_t gart_table_physical = 0;    // the GART's flat page table (8 bytes per 4 KiB page), in the video memory; both hubs share it
  uint64_t scratch_physical = 0;       // the page for accesses inside the aperture that map nothing
  uint64_t dummy_physical = 0;         // the page faulting accesses go to
};

// A snapshot of a hub's state, for the log (what the firmware left, and the first fault).
struct AmdVmHubState {
  uint32_t l1_tlb_cntl = 0, l2_cntl = 0, context0_cntl = 0, aperture_low = 0, aperture_high = 0;
  uint32_t fault_status = 0, fault_addr_lo = 0, fault_addr_hi = 0;
  uint32_t invalidate_ack = 0;   // invalidation engine 17's acknowledgements (the engine the kernel flushes with)
};

// Where one hub's registers are, in dwords from the register base it lives in, and what differs between the two.
struct AmdVmHubRegisters {
  const char* name;
  uint32_t l2_cntl, l2_cntl2, l2_cntl3, fault_cntl, fault_cntl2, fault_status, fault_addr_lo, fault_addr_hi, fault_default_lo, fault_default_hi;
  uint32_t identity_low_lo, identity_low_hi, identity_high_lo, identity_high_hi, identity_offset_lo, identity_offset_hi, l2_cntl4, l2_cntl5;
  uint32_t context0_cntl, context1_cntl, invalidate_eng0_sem, invalidate_eng0_req, invalidate_eng1_req, invalidate_eng0_ack;
  uint32_t invalidate_eng0_range_lo, invalidate_eng0_range_hi, invalidate_eng1_range_lo;
  uint32_t context0_base_lo, context0_base_hi, context1_base_lo, context0_start_lo, context0_start_hi, context0_end_lo, context0_end_hi;
  uint32_t context1_start_lo, context1_start_hi, context1_end_lo, context1_end_hi;
  uint32_t aperture_default_lsb, aperture_default_msb, agp_top, agp_bot, agp_base, aperture_low, aperture_high, l1_tlb_cntl;
  bool walker;               // the stand-alone walker, TLS and DAGB settings (MMHUB only)
  bool semaphore;            // the invalidation engine's semaphore is taken around a flush (gmc_v11_0_use_invalidate_semaphore: MMHUB only)
  bool retry_interrupt;      // L2_PROTECTION_FAULT_CNTL2.ENABLE_RETRY_FAULT_INTERRUPT is set (GFXHUB only)
  // MMHUB only: the walker's registers.
  uint32_t saw_cntl4, saw_context0_cntl, saw_base_lo, saw_base_hi, saw_start_lo, saw_start_hi, saw_end_lo, saw_end_hi, saw_contexts_disable;
  uint32_t dagb0_l1_tlb_rw, dagb1_l1_tlb_rw;
};

// MMHUB 3.3, in the hub's second register base (mmhub_3_3_0_offset.h).
inline constexpr AmdVmHubRegisters kAmdMmhub33 = {
    "memory hub", 0x0800, 0x0801, 0x0802, 0x0808, 0x0809, 0x080c, 0x080d, 0x080e, 0x080f, 0x0810,
    0x0812, 0x0813, 0x0814, 0x0815, 0x0816, 0x0817, 0x0818, 0x081e,
    0x0840, 0x0841, 0x0851, 0x0863, 0x0864, 0x0875,
    0x0887, 0x0888, 0x0889,
    0x08ab, 0x08ac, 0x08ad, 0x08cb, 0x08cc, 0x08eb, 0x08ec,
    0x08cd, 0x08ce, 0x08ed, 0x08ee,
    0x09d8, 0x09d9, 0x09ee, 0x09ef, 0x09f0, 0x09f1, 0x09f2, 0x09f3,
    true, true, false,
    0x0707, 0x0708, 0x070a, 0x070b, 0x070c, 0x070d, 0x070e, 0x070f, 0x0710,
    0x00a4, 0x0163,
};

// GFXHUB 11.5, in graphics' first register base (gc_11_5_0_offset.h: GCVM_*, GCMC_VM_*).
inline constexpr AmdVmHubRegisters kAmdGfxhub115 = {
    "graphics hub", 0x15c0, 0x15c1, 0x15c2, 0x15c8, 0x15c9, 0x15cc, 0x15cd, 0x15ce, 0x15cf, 0x15d0,
    0x15d2, 0x15d3, 0x15d4, 0x15d5, 0x15d6, 0x15d7, 0x15d8, 0x15de,
    0x168c, 0x168d, 0x169d, 0x16af, 0x16b0, 0x16c1,
    0x16d3, 0x16d4, 0x16d5,
    0x16f7, 0x16f8, 0x16f9, 0x1717, 0x1718, 0x1737, 0x1738,
    0x1719, 0x171a, 0x1739, 0x173a,
    0x15a8, 0x15a9, 0x167e, 0x167f, 0x1680, 0x1681, 0x1682, 0x1683,
    false, false, true,
    0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0,
};

class AmdVmHub {
 public:
  // `base` is the register base (dwords) the table's offsets count from: the MMHUB's second, or graphics' first.
  AmdVmHub(IVcnRegisters& registers, uint64_t base, const AmdVmHubRegisters& table) : regs_(registers), base_(base), r_(table) {}

  // The GART amdgpu places: 512 MiB at the top of the 48-bit space, on a 4 GiB boundary.
  static constexpr uint64_t kGartBytes = 512ull << 20;
  static constexpr uint64_t gart_start() { return (0xFFFFFFFFFFFFull - kGartBytes + 1) & ~((4ull << 30) - 1); }
  static constexpr uint64_t gart_table_bytes() { return kGartBytes / 4096 * 8; }
  // The highest register the table uses (to check the base against the BAR).
  uint32_t last_register() const;

  AmdVmHubState state();
  // gmc_v11_0_gart_enable's part for the MMHUB, or gfx_v11_0_gfxhub_enable for the GFXHUB: the hub's gart_enable, the protection-fault defaults on
  // (amdgpu_vm_fault_stop is "never"), and a flush of VM 0's translations. False if the flush was never acknowledged.
  [[nodiscard]] bool enable(const AmdVmHubLayout& layout);
  // gmc_v11_0_flush_gpu_tlb's register path: invalidation engine 17 (with its semaphore on the MMHUB). Flush type 1 when the hub is enabled (see
  // there); a process's flush passes 2. False if it timed out.
  [[nodiscard]] bool flush_tlb(uint32_t vmid, uint32_t flush_type = 1);
  // The hub's gart_disable: every context off, the L1 TLBs and the L2 cache off.
  void disable();

  const AmdVmHubRegisters& registers() const { return r_; }

 private:
  uint32_t read(uint32_t reg) { return regs_.read(static_cast<uint32_t>(base_ + reg)); }
  void write(uint32_t reg, uint32_t value) { regs_.write(static_cast<uint32_t>(base_ + reg), value); }

  IVcnRegisters& regs_;
  uint64_t base_;
  const AmdVmHubRegisters& r_;
};

}  // namespace hardware
