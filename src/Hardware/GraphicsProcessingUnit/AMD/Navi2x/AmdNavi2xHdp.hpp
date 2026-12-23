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

// The host data path of GFX10.3 (docs/Hardware/AMD/Navi2x.md 9.4, 15.4; HDP 5.0 after Navi1x.md 9.4 and 15.4) and the ATHUB 2.1 clock
// gating of 15.4:
//   - init: HDP_MISC_CNTL.FLUSH_INVALIDATE_CACHE (the memory-controller enable order of 9.3);
//   - the write-path flush, through the remapped register at MMIO 0x7F000 or, on a virtual function or without the remap, through
//     BIF_BX_DEV0_EPF0_VF0_HDP_MEM_COHERENCY_FLUSH_CNTL; HDP 5.2 posts it by reading the NBIO memory-size register (the remapped register
//     must not be read back), a virtual function by reading the flush register itself;
//   - the read-cache invalidate (write 1, read back);
//   - memory power gating (5.0: light sleep first; 5.2: shut-down first) with the clock overrides around it, and medium-grain gating.
// The sequences are chosen by the reported HDP version (A5: 5.2.1 -> 5.2, 5.2.0 and 5.0.x -> 5.0), never by chip.
//
// Not synchronized: the owner (AmdNavi2xGmc) calls init and the gating steps during bring-up; flush() and invalidate_read_cache() write
// one register each and may be called from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRegisters.hpp"

namespace hardware::amd_navi2x {

enum class HdpStatus : uint8_t { kOk, kDeviceLost, kNotSupported };

// The memory power modes a chip has (15.3 gives HDP LS; deep sleep and shut-down are taken when a feature set names them).
struct HdpMemoryModes {
  bool light_sleep = false;
  bool deep_sleep = false;
  bool shut_down = false;
  bool any() const { return light_sleep || deep_sleep || shut_down; }
};

inline constexpr uint32_t kHdpRemapFlushByte = 0x7F000;   // 7.2 step 3

class AmdNavi2xHdp {
 public:
  // `hdp_base` is HDP segment 0 from the discovery table (0x0F20 on every chip of 4.2).
  AmdNavi2xHdp(amd_core::AmdCoreMmio& mmio, HdpSequences sequences, uint32_t hdp_base = reg::hdp::kBases[0])
      : mmio_(mmio), sequences_(sequences), base_(hdp_base) {}

  HdpSequences sequences() const { return sequences_; }

  void init();
  // `direct`: a virtual function, or the remap page is not used (7.2 step 3).
  void flush(bool direct);
  // The dword a ring writes 0 to for a flush (9.4: the same register as the CPU's).
  static uint32_t flush_word(bool direct);
  void invalidate_read_cache();
  // 9.4 / Navi1x.md 15.4: nothing happens (kOk) when the chip has none of the modes.
  [[nodiscard]] HdpStatus set_memory_power(bool enable, const HdpMemoryModes& modes);
  [[nodiscard]] HdpStatus set_medium_grain_gating(bool gate);

  // The HDP_MEM_POWER_CTRL value that enabling writes (exposed for the tests).
  static uint32_t memory_power_value(HdpSequences sequences, const HdpMemoryModes& modes);

 private:
  uint32_t word(const reg::Reg& r) const { return base_ + r.index; }

  amd_core::AmdCoreMmio& mmio_;
  HdpSequences sequences_;
  uint32_t base_;
};

// 15.4 ATHUB 2.1 gating: ATHUB_MISC_CNTL.CG_ENABLE when `mc_mgcg`, CG_MEM_LS_ENABLE when `mc_ls_and_hdp_ls`; written only on a change, and
// never on a virtual function (kNotSupported). `athub_base` is ATHUB segment 0 (0x0C00).
[[nodiscard]] HdpStatus set_athub_clock_gating(amd_core::AmdCoreMmio& mmio, bool mc_mgcg, bool mc_ls_and_hdp_ls, bool virtual_function,
                                               uint32_t athub_base = reg::athub::kBases[0]);

}  // namespace hardware::amd_navi2x
