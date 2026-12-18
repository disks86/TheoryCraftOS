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

// The multimedia memory hub (MMHUB 3.3, Strix Point and Strix Halo): the translation every engine outside graphics goes through, the PSP and SDMA
// among them. enable() is amdgpu's mmhub_v3_3_gart_enable: the GART for VM context 0, the system aperture over the video memory, the L1 TLBs, the L2
// cache, context 0 (flat), the identity aperture off, contexts 1 to 15 (4-level, for later use), the invalidation ranges, the stand-alone walker, and
// the TLS setting. The firmware leaves all of it off, and the PSP cannot reach its ring until it is on.
struct AmdMmhubLayout {
  uint64_t fb_start = 0, fb_end = 0;   // the video memory in the GPU's addresses (MMHUB FB_LOCATION)
  uint64_t vram_base_offset = 0;       // its system address (FB_OFFSET)
  uint64_t gart_start = 0, gart_end = 0;
  uint64_t gart_table_physical = 0;    // the GART's flat page table (8 bytes per 4 KiB page), in the video memory
  uint64_t scratch_physical = 0;       // the page for accesses inside the aperture that map nothing
  uint64_t dummy_physical = 0;         // the page faulting accesses go to
};

// A snapshot of the hub's state, for the log (what the firmware left, and the first fault).
struct AmdMmhubState {
  uint32_t l1_tlb_cntl = 0, l2_cntl = 0, context0_cntl = 0, aperture_low = 0, aperture_high = 0;
  uint32_t fault_status = 0, fault_addr_lo = 0, fault_addr_hi = 0;
};

class AmdMmhub33 {
 public:
  // `segment1` is the MMHUB's second register base (dwords), where all of these registers are.
  AmdMmhub33(IVcnRegisters& registers, uint64_t segment1) : regs_(registers), base_(segment1) {}

  // The GART amdgpu places: 512 MiB at the top of the 48-bit space, on a 4 GiB boundary.
  static constexpr uint64_t kGartBytes = 512ull << 20;
  static constexpr uint64_t gart_start() { return (0xFFFFFFFFFFFFull - kGartBytes + 1) & ~((4ull << 30) - 1); }
  static constexpr uint64_t gart_table_bytes() { return kGartBytes / 4096 * 8; }

  AmdMmhubState state();
  // gmc_v11_0_gart_enable's part for this hub: mmhub_v3_3_gart_enable, the protection-fault defaults on, and a flush of VM 0's translations. False if
  // the flush was never acknowledged.
  [[nodiscard]] bool enable(const AmdMmhubLayout& layout);
  // gmc_v11_0_flush_gpu_tlb for this hub before KIQ and MES exist: invalidation engine 17, with its semaphore. False if it timed out.
  [[nodiscard]] bool flush_tlb(uint32_t vmid);
  // mmhub_v3_3_gart_disable: every context off, the L1 TLBs and the L2 cache off.
  void disable();

  // Register offsets in the second base (mmhub_3_3_0_offset.h).
  static constexpr uint32_t kL2Cntl = 0x0800, kL2Cntl2 = 0x0801, kL2Cntl3 = 0x0802, kFaultCntl2 = 0x0809, kFaultStatus = 0x080c, kFaultAddrLo = 0x080d,
                            kFaultAddrHi = 0x080e, kFaultDefaultLo = 0x080f, kFaultDefaultHi = 0x0810, kIdentityLowLo = 0x0812, kIdentityLowHi = 0x0813,
                            kIdentityHighLo = 0x0814, kIdentityHighHi = 0x0815, kIdentityOffsetLo = 0x0816, kIdentityOffsetHi = 0x0817, kL2Cntl4 = 0x0818,
                            kL2Cntl5 = 0x081e, kContext0Cntl = 0x0840, kFaultCntl = 0x0808, kInvalidateEng0Sem = 0x0851, kInvalidateEng0Req = 0x0863,
                            kInvalidateEng1Req = 0x0864, kInvalidateEng0Ack = 0x0875, kContext1Cntl = 0x0841, kInvalidateEng0RangeLo = 0x0887,
                            kInvalidateEng0RangeHi = 0x0888, kInvalidateEng1RangeLo = 0x0889, kContext0BaseLo = 0x08ab, kContext0BaseHi = 0x08ac,
                            kContext1BaseLo = 0x08ad, kContext0StartLo = 0x08cb, kContext0StartHi = 0x08cc, kContext0EndLo = 0x08eb,
                            kContext0EndHi = 0x08ec, kContext1StartLo = 0x08cd, kContext1StartHi = 0x08ce, kContext1EndLo = 0x08ed, kContext1EndHi = 0x08ee,
                            kApertureDefaultLsb = 0x09d8, kApertureDefaultMsb = 0x09d9, kAgpTop = 0x09ee, kAgpBot = 0x09ef, kAgpBase = 0x09f0,
                            kApertureLow = 0x09f1, kApertureHigh = 0x09f2, kL1TlbCntl = 0x09f3, kSawCntl4 = 0x0707, kSawContext0Cntl = 0x0708,
                            kSawBaseLo = 0x070a, kSawBaseHi = 0x070b, kSawStartLo = 0x070c, kSawStartHi = 0x070d, kSawEndLo = 0x070e, kSawEndHi = 0x070f,
                            kSawContextsDisable = 0x0710, kDagb0L1TlbRw = 0x00a4, kDagb1L1TlbRw = 0x0163;

 private:
  uint32_t read(uint32_t reg) { return regs_.read(static_cast<uint32_t>(base_ + reg)); }
  void write(uint32_t reg, uint32_t value) { regs_.write(static_cast<uint32_t>(base_ + reg), value); }

  IVcnRegisters& regs_;
  uint64_t base_;
};

}  // namespace hardware
