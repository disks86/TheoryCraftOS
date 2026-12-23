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

// The L2 cache (LTC) of the Kepler chips (docs/Hardware/Nvidia/NVE0Kepler.md 5.7, 7.4 step 4, 9.3, 9.7, 11.8, 14.2): unit counts,
// the compression tag RAM (size, alignment, base), the LTC registers, the compression-tag (CBC) clear, the L2 side of the ZBC tables,
// the L2 flush and invalidate, and the LTC interrupt.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_kepler {

inline constexpr uint32_t kNvKeplerMaxLtcs = 8;      // 0x00017c has a bit per LTC; Kepler parts have at most 6 FBPs
inline constexpr uint32_t kNvKeplerMaxSlices = 16;   // 0x17e8dc bits 31:28

// 7.4 step 4.1 (and 7.6): ltc_nr = FB partitions (0x022438) minus the disabled ones (bits of 0x022554 below that count); lts_nr =
// 0x17e8dc bits 31:28. DeviceLost for all-ones reads; BadState for no enabled partition, no slice, or more than this unit's limits.
struct NvKeplerLtcCounts {
  uint32_t partitions = 0;
  uint32_t disabled_mask = 0;
  uint32_t ltcs = 0;
  uint32_t slices = 0;   // per LTC
};
[[nodiscard]] NvKeplerStatus nvk_ltc_counts(driver::IRegisterSpace& bar0, NvKeplerLtcCounts* out);

// 9.7: the tag RAM. num_tags = (VRAM >> 17) / 4, capped at 2^17 (2^16 with 16 tag bits, 0x100c80 bit 12), rounded up to 64; tag_align =
// ltc_nr * 0x800; tag_margin = max(0x6000, tag_align); bytes = (num_tags / 64) * 0x6000 + tag_margin + tag_align.
struct NvKeplerTagRam {
  uint32_t tags = 0;
  uint32_t align = 0;
  uint32_t margin = 0;
  uint64_t bytes = 0;
};
[[nodiscard]] Optional<NvKeplerTagRam> nvk_ltc_tag_ram(uint64_t vram_bytes, uint32_t ltcs, bool sixteen_tag_bits);
// 9.7 step 4: tag_base = roundup(address + margin, align) / align, for the VRAM block of `tag_ram.bytes` at `vram_address`. Empty when
// the block is not 4 KiB aligned or the base would not fit the register.
[[nodiscard]] Optional<uint32_t> nvk_ltc_tag_base(uint64_t vram_address, const NvKeplerTagRam& tag_ram);

// 7.4 step 4.3: 0x17e8d8 = ltc_nr, 0x17e000 = ltc_nr, 0x17e8d4 = tag_base, 0x17e8c0 bit 1 = (big page is 128 KiB), in that order.
void nvk_ltc_init(driver::IRegisterSpace& bar0, const NvKeplerLtcCounts& counts, uint32_t tag_base, bool big_page_128k);

// 7.4 step 4.4: clear tags first..last: 0x17e8cc = first, 0x17e8d0 = last, 0x17e8c8 = 4, then every CBC busy register of every LTC and
// slice polled to 0 within 2 s in total. BadArgument for last < first.
[[nodiscard]] NvKeplerStatus nvk_ltc_cbc_clear(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerLtcCounts& counts,
                                               uint32_t first, uint32_t last);

// 11.8, the L2 side of a ZBC entry (index 1..15): 0x17ea44 = index, then the four colour words or the depth value.
[[nodiscard]] NvKeplerStatus nvk_ltc_zbc_color(driver::IRegisterSpace& bar0, uint32_t index, ArrayView<const uint32_t> words);
[[nodiscard]] NvKeplerStatus nvk_ltc_zbc_depth(driver::IRegisterSpace& bar0, uint32_t index, uint32_t value);

// 5.7: L2 flush (0x070010) and invalidate (0x070004): write 1, wait until bits 1:0 read 0 (2 s).
[[nodiscard]] NvKeplerStatus nvk_l2_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time);
[[nodiscard]] NvKeplerStatus nvk_l2_invalidate(driver::IRegisterSpace& bar0, driver::ITimeSource& time);

// 14.2, the LTC interrupt: for every LTC set in 0x00017c (within the counts) and every slice, the status 0x141020 + c * 0x2000 + s * 0x400
// read, and written back when non-zero. The bit names are those of 14.2.
inline constexpr uint32_t kLtsIdleErrorIq = 0x1, kLtsIdleErrorCbc = 0x2, kLtsIdleErrorTstg = 0x4, kLtsIdleErrorDstg = 0x8,
                          kLtsEvictedCb = 0x10, kLtsIllegalCompstat = 0x20, kLtsBlocklinearCb = 0x40, kLtsEccSecError = 0x100,
                          kLtsEccDedError = 0x200, kLtsDebug = 0x400, kLtsAtomicToZ = 0x800, kLtsIllegalAtomic = 0x1000,
                          kLtsBlkactivityErr = 0x2000;
const char* nvk_lts_intr_name(uint32_t bit);   // the name of one bit of 14.2, or null
struct NvKeplerLtsEvent {
  uint8_t ltc = 0, slice = 0;
  uint32_t status = 0;   // bits 15:0 sources (the full register as read)
};
struct NvKeplerLtcIntr {
  uint32_t pending = 0;  // 0x00017c
  NvKeplerLtsEvent events[kNvKeplerMaxLtcs * 4];
  uint32_t count = 0;
  bool truncated = false;
};
[[nodiscard]] NvKeplerStatus nvk_ltc_intr(driver::IRegisterSpace& bar0, const NvKeplerLtcCounts& counts, NvKeplerLtcIntr* out);

}  // namespace hardware::nv_kepler
