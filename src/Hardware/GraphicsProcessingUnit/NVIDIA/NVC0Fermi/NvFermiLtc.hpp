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

// The Fermi L2 cache and compression tags (docs/Hardware/Nvidia/NVC0Fermi.md section 9.7, the partitions of 9.6, the L2 controls of
// 5.5): the LTC layout from the partition registers (with GF108's per-FBPA disable bits), the comptag RAM sizing and tag_base, the LTC
// init writes and the L2 eviction tuning, clearing comptag lines with the per-slice wait, and the L2 invalidate and flush.
//
// The comptag RAM itself (VRAM, 4 KiB aligned, contiguous) is allocated by the owner from the plan; the PTE side of compression is in
// NvMemFifo's page format. Not synchronized: the device serialises its memory set-up.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"

namespace hardware::nv_fermi {

namespace reg {
inline constexpr uint32_t kMmuControl = 0x100c80;        // bit 0: 64 KiB big pages; bit 12: 16-bit comptag lines
inline constexpr uint32_t kLtcIntrEnable = 0x17e820;
inline constexpr uint32_t kLtcCbcControl = 0x17e8c0;     // bit 1: big pages are 128 KiB
inline constexpr uint32_t kLtcCbcCommand = 0x17e8c8;     // 4 = clear
inline constexpr uint32_t kLtcCbcClearStart = 0x17e8cc;
inline constexpr uint32_t kLtcCbcClearEnd = 0x17e8d0;
inline constexpr uint32_t kLtcTagBase = 0x17e8d4;
inline constexpr uint32_t kLtcCount = 0x17e8d8;
inline constexpr uint32_t kLtcEviction = 0x17e91c;       // bits 20:16: max ways evict
inline constexpr uint32_t kLtcSliceCbcStatus = 0x1410c8; // + ltc * 0x2000 + slice * 0x400: 0 when the clear finished
inline constexpr uint32_t kL2Invalidate = 0x070004;
inline constexpr uint32_t kL2Flush = 0x070010;
}  // namespace reg

inline constexpr uint8_t kNvfMaxFbps = 16;   // Fermi has at most 6 (1.5); larger counts read from the fuses are refused

struct NvFermiLtcLayout {
  uint8_t fbp_count = 0;          // 0x022438
  uint32_t fbp_enabled = 0;       // partitions with memory (bit p)
  uint8_t fbpas_per_fbp = 1;      // GF108: 0x02243c / fbp_count; 1 elsewhere
  uint8_t ltc_count = 0;          // one LTC per enabled partition
  uint8_t lts_per_ltc = 0;        // 0x17e8dc >> 28
};
// Reads the layout. NoDevice when BAR0 answers all-ones; DeviceError for no partition, more than kNvfMaxFbps, every partition disabled,
// GF108 FBPA counts that do not divide evenly (or give more than 8 per partition), or no slice per LTC.
[[nodiscard]] NvFermiStatus nvf_ltc_read_layout(const NvFermiChip& chip, driver::IRegisterSpace& bar0, NvFermiLtcLayout* out);

struct NvFermiComptagPlan {
  uint32_t tags = 0;              // comptag lines, a multiple of 64
  uint32_t align = 0;             // ltc_count * 0x800
  uint32_t margin = 0;            // max(0x6000, align)
  uint64_t bytes = 0;             // VRAM to allocate: tags / 64 * 0x6000 + margin + align
};
// The 9.7 sizing for `vram_bytes` of memory: a quarter of VRAM, capped at 1 << 16 lines with `narrow_lines` (0x100c80 bit 12) and at
// 1 << 17 otherwise, rounded up to 64. BadArgument for an ltc_count of 0.
[[nodiscard]] NvFermiStatus nvf_comptag_plan(uint64_t vram_bytes, bool narrow_lines, uint8_t ltc_count, NvFermiComptagPlan* out);
// tag_base = ceil((address + margin) / align) for the comptag RAM at `address`. BadArgument for an address that is not 4 KiB aligned
// or a plan without an alignment.
[[nodiscard]] NvFermiStatus nvf_comptag_base(const NvFermiComptagPlan& plan, uint64_t address, uint32_t* tag_base);

// The LTC init of 9.7: clear 0x00100000 in 0x17e820, 0x17e8d8 = ltc_count, 0x17e8d4 = tag_base, 0x17e8c0 bit 1 = big_page_128k, then
// the eviction tuning (0x17e91c bits 20:16 = 9 when 0x121c74 reads 1). BadArgument for a layout without LTCs.
[[nodiscard]] NvFermiStatus nvf_ltc_init(driver::IRegisterSpace& bar0, const NvFermiLtcLayout& layout, uint32_t tag_base, bool big_page_128k);

// Clears comptag lines [first, last]: 0x17e8cc = first, 0x17e8d0 = last, 0x17e8c8 = 4, then waits (2 s each) for every slice of every
// LTC. BadArgument for first > last or last outside the plan's lines (nothing written); Timeout when a slice stays busy.
[[nodiscard]] NvFermiStatus nvf_ltc_clear_comptags(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFermiLtcLayout& layout,
                                                   const NvFermiComptagPlan& plan, uint32_t first, uint32_t last);

// 5.5: write 1, wait (2 s) until bits 1:0 read 0. Timeout otherwise.
[[nodiscard]] NvFermiStatus nvf_l2_invalidate(driver::IRegisterSpace& bar0, driver::ITimeSource& time);
[[nodiscard]] NvFermiStatus nvf_l2_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time);

}  // namespace hardware::nv_fermi
