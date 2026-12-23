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
// The codec clocks of docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.3, set by the common block: UVD's VCLK and DCLK and VCE's ECLK, in
// the discrete form (SMC CG_*CLK_CNTL / _STATUS with the direct-control bit) and the APU form (GNB_CLKn_DFS_CNTL / _STATUS, divider
// bits 6:0 only, done bit 0x10000), each poll up to 100 times at 10 ms.
//
// The post divider comes from the BIOS clock-divider query (AtomBios.md ComputeMemoryEnginePLL); the caller that owns the codec engines
// asks it and passes the divider here (checklist K2). Topaz has neither UVD nor VCE: NoEngine, nothing written.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"

namespace hardware::amd_polaris {

enum class CodecClock : uint8_t { Vclk, Dclk, Eclk };
enum class CodecClockStatus : uint8_t {
  Done,
  NoEngine,      // the chip has no UVD (VCLK, DCLK) or no VCE (ECLK)
  BadDivider,    // above the 7-bit divider field: nothing written
  Timeout,       // the status bit did not come within 100 polls of 10 ms
};
const char* codec_clock_status_name(CodecClockStatus status);

inline constexpr uint32_t kCodecClockPolls = 100;
inline constexpr uint32_t kCodecClockPollIntervalUs = 10'000;
inline constexpr uint32_t kCodecClockMaxDivider = 0x7F;
inline constexpr uint32_t kApuCodecClockDone = 0x10000;

// The SMC addresses and bits of one clock on this chip's form.
struct CodecClockRegisters {
  uint32_t control = 0, status = 0;
  uint32_t clear_mask = 0;     // bits cleared before the divider is OR'ed in
  uint32_t done_mask = 0;      // the status bit polled
};
CodecClockRegisters codec_clock_registers(CodecClock clock, bool apu);

// One UVD clock: clear (direct-control bit and) divider, OR in `post_divider`, write; poll the status bit.
[[nodiscard]] CodecClockStatus set_uvd_clock(AmdPolarisAccess& access, CodecClock clock, uint32_t post_divider);
// UVD: VCLK, then DCLK (stops at the first failure).
[[nodiscard]] CodecClockStatus set_uvd_clocks(AmdPolarisAccess& access, uint32_t vclk_divider, uint32_t dclk_divider);
// VCE: wait for the status bit, read-modify-write the control register, wait again.
[[nodiscard]] CodecClockStatus set_vce_clock(AmdPolarisAccess& access, uint32_t eclk_divider);

}  // namespace hardware::amd_polaris
