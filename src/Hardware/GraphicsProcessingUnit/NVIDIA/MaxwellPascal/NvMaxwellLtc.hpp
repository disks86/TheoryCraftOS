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

// The L2 cache (LTC) of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md sections 5.6, 7.5, 9.3, 11.5, 14.1): its counts, the
// compression tag store (sizing, base, clears), the cache maintenance commands, its interrupt and the LTC half of the ZBC tables.
//
//   NvMaxwellLtcInfo ltc;
//   if (s = nvmaxwell_ltc_probe(chip, bar0, &ltc); s != Ok) ...
//   NvMaxwellTagPlan plan;
//   if (nvmaxwell_tag_plan(chip, ltc, vram_bytes, bar0.read32(reg::kFbMmuCtrl), &plan) == Ok) {
//     ... allocate plan.size_bytes in VRAM at plan.alignment ...; plan.base = nvmaxwell_tag_base(plan, ltc, address) ...
//   }
//   nvmaxwell_ltc_init(chip, bar0, time, ltc, plan_or_null, smmu_stream_id);
//
// None of the calls is synchronized: the device runs them under its lock (CBC clears from the memory manager, ZBC from the table manager).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"

namespace hardware::nv_maxwell {

// Bounds that keep every per-LTC and per-slice address inside its window (5.6: LTC stride 0x2000, slice stride 0x200, so at most 16 slices
// per LTC; 16 LTCs end at 0x160000, below the broadcast block at 0x17e000).
inline constexpr uint32_t kMaxLtcs = 16, kMaxSlicesPerLtc = 16;
inline constexpr uint32_t kMaxTagLine = 0x3ffff;   // CTRL2/CTRL3 are 18-bit fields
inline constexpr uint32_t kCbcClearChunk = 16384;

struct NvMaxwellLtcInfo {
  uint32_t ltc_count = 0;
  uint32_t slices_per_ltc = 0;
  uint32_t comptags_per_line = 0;    // CBC_PARAM bits 15:0
  uint32_t cache_line_bytes = 0;     // 512 << CBC_PARAM bits 27:24
  uint32_t gobs_per_line_per_slice = 0;   // Pascal: CBC_PARAM2 bits 15:0; 0 before Pascal
  uint32_t slice_size_kib = 0;       // TSTG_INFO_1 bits 15:0
  uint32_t slice_count() const { return ltc_count * slices_per_ltc; }
};

// 7.5 step 1 and the CBC parameters. BadTopology for an LTC count of 0 or above kMaxLtcs, or a slice count of 0 or above kMaxSlicesPerLtc;
// DeviceLost / PrivError for a dead read.
[[nodiscard]] NvMaxwellStatus nvmaxwell_ltc_probe(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, NvMaxwellLtcInfo* out);

// The compression tag store (9.3 for GM107..GM206 and GM20B, 7.5 for GP10B).
struct NvMaxwellTagPlan {
  uint32_t tag_lines = 0;     // lines that the CBC covers (the clear range is 0 .. tag_lines - 1)
  uint64_t size_bytes = 0;    // VRAM (Maxwell) or carve-out (GP10B) to allocate
  uint64_t alignment = 0;     // of the allocation
  uint32_t margin = 0;        // Maxwell: added to the address before the base is taken
  uint32_t base_align = 0;    // LTC count * 0x800
};
// `cover_bytes` is the memory that compressed surfaces may use (the VRAM size on the dGPUs, the memory to cover on GP10B); `mmu_ctrl` is
// 0x100c80 (bit 12 selects the 16-bit tag limit). Unsupported on the Pascal dGPUs, whose base rule is not known (19; status file gap).
[[nodiscard]] NvMaxwellStatus nvmaxwell_tag_plan(const NvMaxwellChip& chip, const NvMaxwellLtcInfo& ltc, uint64_t cover_bytes,
                                                 uint32_t mmu_ctrl, NvMaxwellTagPlan* out);
// The value for 0x17e278 of a store allocated at `address`: ceil((address + margin) / base_align). BadArgument when it does not fit 32 bits.
[[nodiscard]] NvMaxwellStatus nvmaxwell_tag_base(const NvMaxwellTagPlan& plan, uint64_t address, uint32_t* base);

// 7.5 step 3: the per-chip LTC set-up. `tag_base` is null when no tag store was allocated (compression is then not used and the base is
// not written). GP10B: `smmu_stream_id` goes to 0x160000 (<< 2); a base is followed by a CBC invalidate.
[[nodiscard]] NvMaxwellStatus nvmaxwell_ltc_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                 const NvMaxwellLtcInfo& ltc, const uint32_t* tag_base, uint32_t smmu_stream_id);

// CBC operations: clean (bit 0), invalidate (bit 1) of the whole cache; clear (bit 2) of tag lines first..last, in chunks of at most
// kCbcClearChunk lines. Each operation waits on every slice's copy of the bit (0x14046c..) for 2 s.
[[nodiscard]] NvMaxwellStatus nvmaxwell_cbc_invalidate(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellLtcInfo& ltc);
[[nodiscard]] NvMaxwellStatus nvmaxwell_cbc_clean(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellLtcInfo& ltc);
[[nodiscard]] NvMaxwellStatus nvmaxwell_cbc_clear(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellLtcInfo& ltc,
                                                  uint32_t first, uint32_t last);

// Host flush (0x070000 = 1, bit 1 clear), L2 invalidate (0x070004 = 1, bits 1:0 = 0) and L2 flush of dirty lines (0x070010), 2 s each.
[[nodiscard]] NvMaxwellStatus nvmaxwell_host_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time);
[[nodiscard]] NvMaxwellStatus nvmaxwell_l2_invalidate(driver::IRegisterSpace& bar0, driver::ITimeSource& time);
[[nodiscard]] NvMaxwellStatus nvmaxwell_l2_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time);

// The slice interrupt causes of 5.6.
enum NvMaxwellLtcCause : uint32_t {
  kLtcIdleErrorIq = 0x1, kLtcIdleErrorCbc = 0x2, kLtcIdleErrorTstg = 0x4, kLtcIdleErrorDstg = 0x8, kLtcEvictedCb = 0x10,
  kLtcIllegalCompstat = 0x20, kLtcBlocklinearCb = 0x40, kLtcEccSecError = 0x100, kLtcEccDedError = 0x200, kLtcDebug = 0x400,
  kLtcAtomicToZ = 0x800, kLtcIllegalAtomic = 0x1000, kLtcBlkactivityErr = 0x2000,
};
inline constexpr uint32_t kLtcKnownCauses = 0x3f7f;
// The name of one cause bit; nullptr for a bit 5.6 does not name.
const char* nvmaxwell_ltc_cause_name(uint32_t bit);

struct NvMaxwellLtcSliceEvent {
  uint8_t ltc = 0, slice = 0;
  uint32_t status = 0;     // the full status word as read (and written back)
  uint32_t causes() const { return status & 0xffff; }
  uint32_t unknown_causes() const { return causes() & ~kLtcKnownCauses; }
};
struct NvMaxwellLtcIntrReport {
  uint32_t pending = 0;            // the PMC LTC mask (0x17c / 0x1c0)
  uint32_t unknown_ltcs = 0;       // pending bits at or above the LTC count (nothing to read there)
  static constexpr uint32_t kMaxEvents = 32;
  NvMaxwellLtcSliceEvent events[kMaxEvents];
  uint32_t event_count = 0;
  bool events_truncated = false;   // more slices reported than fit (they are still cleared)
};
// 14.1: for each pending LTC, every slice with a non-zero status is recorded and its value written back.
[[nodiscard]] NvMaxwellStatus nvmaxwell_ltc_intr(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const NvMaxwellLtcInfo& ltc,
                                                 NvMaxwellLtcIntrReport* report);

// The LTC half of the ZBC tables (5.6, 11.5): index 1..15 (0 is reserved). Stencil only on GP102 and later (GP102..GP108, GP10B).
inline constexpr uint32_t kZbcFirstIndex = 1, kZbcLastIndex = 15;
[[nodiscard]] NvMaxwellStatus nvmaxwell_ltc_zbc_color(driver::IRegisterSpace& bar0, uint32_t index, const uint32_t (&ds)[4]);
[[nodiscard]] NvMaxwellStatus nvmaxwell_ltc_zbc_depth(driver::IRegisterSpace& bar0, uint32_t index, uint32_t value);
[[nodiscard]] NvMaxwellStatus nvmaxwell_ltc_zbc_stencil(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t index, uint32_t value);
bool nvmaxwell_has_zbc_stencil(const NvMaxwellChip& chip);

}  // namespace hardware::nv_maxwell
