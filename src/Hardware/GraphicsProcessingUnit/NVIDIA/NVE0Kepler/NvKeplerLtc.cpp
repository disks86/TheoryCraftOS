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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerRegisters.hpp"

namespace hardware::nv_kepler {

NvKeplerStatus nvk_ltc_counts(driver::IRegisterSpace& bar0, NvKeplerLtcCounts* out) {
  if (!out) [[unlikely]] return NvKeplerStatus::BadArgument;
  NvKeplerLtcCounts c;
  c.partitions = bar0.read32(reg::kFbpCount);
  c.disabled_mask = bar0.read32(reg::kFbpDisable);
  const uint32_t slices = bar0.read32(reg::kLtcSlices);
  if (c.partitions == 0xffffffffu || slices == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
  if (c.partitions == 0 || c.partitions > kNvKeplerMaxLtcs) [[unlikely]] return NvKeplerStatus::BadState;
  const uint32_t present = (1u << c.partitions) - 1u;
  c.ltcs = c.partitions - static_cast<uint32_t>(__builtin_popcount(c.disabled_mask & present));
  c.slices = slices >> 28;
  if (c.ltcs == 0 || c.slices == 0) [[unlikely]] return NvKeplerStatus::BadState;
  *out = c;
  return NvKeplerStatus::Ok;
}

Optional<NvKeplerTagRam> nvk_ltc_tag_ram(uint64_t vram_bytes, uint32_t ltcs, bool sixteen_tag_bits) {
  if (ltcs == 0 || ltcs > kNvKeplerMaxLtcs) [[unlikely]] return {};
  uint64_t tags = (vram_bytes >> 17) / 4;
  const uint64_t cap = sixteen_tag_bits ? (uint64_t{1} << 16) : (uint64_t{1} << 17);
  tags = tags < cap ? tags : cap;
  tags = (tags + 63) & ~uint64_t{63};
  NvKeplerTagRam t;
  t.tags = static_cast<uint32_t>(tags);
  t.align = ltcs * 0x800;
  t.margin = t.align > 0x6000 ? t.align : 0x6000;
  t.bytes = (tags / 64) * 0x6000 + t.margin + t.align;
  return t;
}

Optional<uint32_t> nvk_ltc_tag_base(uint64_t vram_address, const NvKeplerTagRam& tag_ram) {
  if ((vram_address & 0xfff) != 0 || tag_ram.align == 0 || vram_address > (uint64_t{1} << 40)) [[unlikely]] return {};
  const uint64_t start = vram_address + tag_ram.margin;
  const uint64_t base = (start + tag_ram.align - 1) / tag_ram.align;
  if (base > 0xffffffffu) [[unlikely]] return {};
  return static_cast<uint32_t>(base);
}

void nvk_ltc_init(driver::IRegisterSpace& bar0, const NvKeplerLtcCounts& counts, uint32_t tag_base, bool big_page_128k) {
  bar0.write32(reg::kLtcCount2, counts.ltcs);
  bar0.write32(reg::kLtcCount, counts.ltcs);
  bar0.write32(reg::kLtcTagBase, tag_base);
  (void)bar0.update32(reg::kLtcBigPage, 1u << 1, big_page_128k ? (1u << 1) : 0u);
}

NvKeplerStatus nvk_ltc_cbc_clear(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerLtcCounts& counts, uint32_t first,
                                 uint32_t last) {
  if (last < first || counts.ltcs == 0 || counts.ltcs > kNvKeplerMaxLtcs || counts.slices > kNvKeplerMaxSlices) [[unlikely]]
    return NvKeplerStatus::BadArgument;
  bar0.write32(reg::kLtcCbcClearFirst, first);
  bar0.write32(reg::kLtcCbcClearLast, last);
  bar0.write32(reg::kLtcCbcCtrl, 0x4);
  // One 2 s budget for the whole clear: every slice is polled against the same deadline.
  const uint64_t deadline = time.now_us() + kNvKeplerWaitUs;
  for (uint32_t c = 0; c < counts.ltcs; ++c) {
    for (uint32_t s = 0; s < counts.slices; ++s) {
      const uint32_t at = reg::kLtcCbcBusy + c * reg::kLtcStride + s * reg::kLtsStride;
      const uint64_t now = time.now_us();
      const uint64_t left = deadline > now ? deadline - now : 0;
      uint32_t value = 0;
      if (!bar0.poll32(at, 0xffffffffu, 0, time, left, kNvKeplerPollIntervalUs, &value)) [[unlikely]] {
        return value == 0xffffffffu ? NvKeplerStatus::DeviceLost : NvKeplerStatus::Timeout;
      }
    }
  }
  return NvKeplerStatus::Ok;
}

NvKeplerStatus nvk_ltc_zbc_color(driver::IRegisterSpace& bar0, uint32_t index, ArrayView<const uint32_t> words) {
  if (index == 0 || index > 15 || words.size() != 4) [[unlikely]] return NvKeplerStatus::BadArgument;
  bar0.write32(reg::kLtcZbcIndex, index);
  uint32_t at = reg::kLtcZbcColor;
  for (const uint32_t word : words) {
    bar0.write32(at, word);
    at += 4;
  }
  return NvKeplerStatus::Ok;
}

NvKeplerStatus nvk_ltc_zbc_depth(driver::IRegisterSpace& bar0, uint32_t index, uint32_t value) {
  if (index == 0 || index > 15) [[unlikely]] return NvKeplerStatus::BadArgument;
  bar0.write32(reg::kLtcZbcIndex, index);
  bar0.write32(reg::kLtcZbcDepth, value);
  return NvKeplerStatus::Ok;
}

namespace {
NvKeplerStatus l2_operation(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t offset) {
  bar0.write32(offset, 1);
  uint32_t value = 0;
  if (!bar0.poll32(offset, 0x3u, 0, time, kNvKeplerWaitUs, kNvKeplerPollIntervalUs, &value)) [[unlikely]]
    return value == 0xffffffffu ? NvKeplerStatus::DeviceLost : NvKeplerStatus::Timeout;
  return NvKeplerStatus::Ok;
}
}  // namespace

NvKeplerStatus nvk_l2_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time) { return l2_operation(bar0, time, reg::kL2Flush); }
NvKeplerStatus nvk_l2_invalidate(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  return l2_operation(bar0, time, reg::kL2Invalidate);
}

const char* nvk_lts_intr_name(uint32_t bit) {
  switch (bit) {
    case kLtsIdleErrorIq: return "IDLE_ERROR_IQ";
    case kLtsIdleErrorCbc: return "IDLE_ERROR_CBC";
    case kLtsIdleErrorTstg: return "IDLE_ERROR_TSTG";
    case kLtsIdleErrorDstg: return "IDLE_ERROR_DSTG";
    case kLtsEvictedCb: return "EVICTED_CB";
    case kLtsIllegalCompstat: return "ILLEGAL_COMPSTAT";
    case kLtsBlocklinearCb: return "BLOCKLINEAR_CB";
    case kLtsEccSecError: return "ECC_SEC_ERROR";
    case kLtsEccDedError: return "ECC_DED_ERROR";
    case kLtsDebug: return "DEBUG";
    case kLtsAtomicToZ: return "ATOMIC_TO_Z";
    case kLtsIllegalAtomic: return "ILLEGAL_ATOMIC";
    case kLtsBlkactivityErr: return "BLKACTIVITY_ERR";
    default: return nullptr;
  }
}

NvKeplerStatus nvk_ltc_intr(driver::IRegisterSpace& bar0, const NvKeplerLtcCounts& counts, NvKeplerLtcIntr* out) {
  if (!out || counts.ltcs > kNvKeplerMaxLtcs || counts.slices > kNvKeplerMaxSlices) [[unlikely]] return NvKeplerStatus::BadArgument;
  NvKeplerLtcIntr r;
  r.pending = bar0.read32(reg::kPmcLtcIntr);
  if (r.pending == 0xffffffffu) [[unlikely]] {
    *out = r;
    return NvKeplerStatus::DeviceLost;
  }
  for (uint32_t c = 0; c < counts.ltcs; ++c) {
    if ((r.pending & (1u << c)) == 0) continue;
    for (uint32_t s = 0; s < counts.slices; ++s) {
      const uint32_t at = reg::kLtsIntr + c * reg::kLtcStride + s * reg::kLtsStride;
      const uint32_t status = bar0.read32(at);
      if (status == 0) continue;
      bar0.write32(at, status);
      if (r.count == sizeof(r.events) / sizeof(r.events[0])) {
        r.truncated = true;
        continue;
      }
      r.events[r.count++] = {static_cast<uint8_t>(c), static_cast<uint8_t>(s), status};
    }
  }
  *out = r;
  return NvKeplerStatus::Ok;
}

}  // namespace hardware::nv_kepler
