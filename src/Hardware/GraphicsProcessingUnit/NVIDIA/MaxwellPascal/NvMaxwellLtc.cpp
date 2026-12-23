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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

constexpr uint64_t round_up(uint64_t value, uint64_t align) { return (value + align - 1) / align * align; }

NvMaxwellStatus read_checked(driver::IRegisterSpace& bar0, uint32_t offset, uint32_t* value) {
  *value = bar0.read32(offset);
  return nvmaxwell_check_read(*value);
}

bool is_pascal_dgpu_ltc(const NvMaxwellChip& chip) { return chip.ltc == NvMaxwellLtc::Gp100 || chip.ltc == NvMaxwellLtc::Gp102; }

NvMaxwellStatus wait_slices(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellLtcInfo& ltc, uint32_t bit) {
  for (uint32_t c = 0; c < ltc.ltc_count; ++c) {
    for (uint32_t s = 0; s < ltc.slices_per_ltc; ++s) {
      const NvMaxwellStatus status = nvmaxwell_poll(bar0, time, reg::ltc_slice(reg::kLtcSliceCbcStatus, c, s), bit, 0);
      if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
    }
  }
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus cbc_op(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellLtcInfo& ltc, uint32_t bit) {
  if (ltc.ltc_count == 0 || ltc.ltc_count > kMaxLtcs || ltc.slices_per_ltc == 0 || ltc.slices_per_ltc > kMaxSlicesPerLtc) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  if (nvmaxwell_is_dead(bar0.update32(reg::kLtcCbcCtrl1, bit, bit))) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  return wait_slices(bar0, time, ltc, bit);
}

NvMaxwellStatus check_zbc_index(uint32_t index) {
  if (index < kZbcFirstIndex || index > kZbcLastIndex) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return NvMaxwellStatus::Ok;
}

}  // namespace

NvMaxwellStatus nvmaxwell_ltc_probe(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, NvMaxwellLtcInfo* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellLtcInfo info;
  NvMaxwellStatus status;
  uint32_t value = 0;
  if (chip.ltc == NvMaxwellLtc::Gm107) {
    uint32_t fbps = 0, disabled = 0;
    if ((status = read_checked(bar0, reg::kTopFbpCount, &fbps)) != NvMaxwellStatus::Ok) [[unlikely]] return status;
    if ((status = read_checked(bar0, reg::kFuseFbpaDisable, &disabled)) != NvMaxwellStatus::Ok) [[unlikely]] return status;
    if (fbps == 0 || fbps > 32) [[unlikely]] return NvMaxwellStatus::BadTopology;
    const uint32_t present = fbps == 32 ? 0xffffffffu : (1u << fbps) - 1;
    info.ltc_count = static_cast<uint32_t>(__builtin_popcount(~disabled & present));
  } else {
    if ((status = read_checked(bar0, reg::kRingEnumLtc, &value)) != NvMaxwellStatus::Ok) [[unlikely]] return status;
    info.ltc_count = value & 0x1f;
  }
  if (info.ltc_count == 0 || info.ltc_count > kMaxLtcs) [[unlikely]] return NvMaxwellStatus::BadTopology;

  if ((status = read_checked(bar0, reg::kLtcCbcParam, &value)) != NvMaxwellStatus::Ok) [[unlikely]] return status;
  info.slices_per_ltc = value >> 28;
  info.comptags_per_line = value & 0xffff;
  info.cache_line_bytes = 512u << ((value >> 24) & 0xf);
  if (info.slices_per_ltc == 0 || info.slices_per_ltc > kMaxSlicesPerLtc) [[unlikely]] return NvMaxwellStatus::BadTopology;
  if (chip.is_pascal()) {
    if ((status = read_checked(bar0, reg::kLtcCbcParam2, &value)) != NvMaxwellStatus::Ok) [[unlikely]] return status;
    info.gobs_per_line_per_slice = value & 0xffff;
  }
  if ((status = read_checked(bar0, reg::kLtcTstgInfo1, &value)) != NvMaxwellStatus::Ok) [[unlikely]] return status;
  info.slice_size_kib = value & 0xffff;
  *out = info;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_tag_plan(const NvMaxwellChip& chip, const NvMaxwellLtcInfo& ltc, uint64_t cover_bytes, uint32_t mmu_ctrl,
                                   NvMaxwellTagPlan* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (is_pascal_dgpu_ltc(chip)) [[unlikely]] return NvMaxwellStatus::Unsupported;
  if (ltc.ltc_count == 0 || ltc.ltc_count > kMaxLtcs || ltc.slices_per_ltc == 0 || ltc.slices_per_ltc > kMaxSlicesPerLtc) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  NvMaxwellTagPlan plan;
  plan.base_align = ltc.ltc_count * 0x800;
  if (chip.ltc == NvMaxwellLtc::Gp10b) {
    // 7.5: one line per 64 KiB, capped at the 18-bit field.
    if (ltc.gobs_per_line_per_slice == 0 || ltc.cache_line_bytes == 0) [[unlikely]] return NvMaxwellStatus::BadTopology;
    const uint64_t mib = cover_bytes >> 20;
    const uint64_t lines = mib * 16 > kMaxTagLine ? kMaxTagLine : mib * 16;
    if (lines == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
    uint64_t size = round_up(lines * ltc.gobs_per_line_per_slice, ltc.cache_line_bytes) * ltc.slices_per_ltc * ltc.ltc_count;
    size = round_up(size, 0x1000) + uint64_t{ltc.ltc_count} * 0x800;
    plan.tag_lines = static_cast<uint32_t>(lines);
    plan.size_bytes = round_up(size, 0x10000);
    plan.alignment = 0x10000;
    plan.margin = 0;
  } else {
    // 9.3: (VRAM >> 17) / 4 lines, 16- or 17-bit limit, rounded up to 64.
    uint64_t tags = (cover_bytes >> 17) / 4;
    const uint64_t limit = (mmu_ctrl & (1u << 12)) ? (1u << 16) : (1u << 17);
    tags = tags > limit ? limit : tags;
    tags = round_up(tags, 64);
    if (tags == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
    plan.tag_lines = static_cast<uint32_t>(tags);
    plan.margin = plan.base_align > 0x6000 ? plan.base_align : 0x6000;
    plan.size_bytes = (tags / 64) * 0x6000 + plan.margin + plan.base_align;
    plan.alignment = 0x1000;
  }
  *out = plan;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_tag_base(const NvMaxwellTagPlan& plan, uint64_t address, uint32_t* base) {
  if (!base || plan.base_align == 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (address > UINT64_MAX - plan.margin - plan.base_align) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const uint64_t value = (address + plan.margin + plan.base_align - 1) / plan.base_align;
  if (value > 0xffffffffu) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *base = static_cast<uint32_t>(value);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_ltc_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                   const NvMaxwellLtcInfo& ltc, const uint32_t* tag_base, uint32_t smmu_stream_id) {
  switch (chip.ltc) {
    case NvMaxwellLtc::Gm107: {
      bar0.write32(reg::kLtcCount, ltc.ltc_count);
      if (tag_base) bar0.write32(reg::kLtcCbcBase, *tag_base);
      uint32_t mmu = 0;
      const NvMaxwellStatus status = read_checked(bar0, reg::kFbMmuCtrl, &mmu);
      if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
      (void)bar0.update32(reg::kLtcBigPage, 0x2, (mmu & 1) ? 0 : 0x2);   // 128 KiB big pages when 0x100c80 bit 0 is 0
      return NvMaxwellStatus::Ok;
    }
    case NvMaxwellLtc::Gm200:
      if (tag_base) bar0.write32(reg::kLtcCbcBase, *tag_base);
      return NvMaxwellStatus::Ok;
    case NvMaxwellLtc::Gp100:
    case NvMaxwellLtc::Gp102:
      if (tag_base) [[unlikely]] return NvMaxwellStatus::Unsupported;   // no base rule for the dGPUs (19)
      return NvMaxwellStatus::Ok;
    case NvMaxwellLtc::Gp10b:
      bar0.write32(reg::kLtcCount, ltc.ltc_count);
      bar0.write32(reg::kLtcCount10b, ltc.ltc_count);
      bar0.write32(reg::kFbActiveLtcs, ltc.ltc_count);
      bar0.write32(reg::kLtcSmmuStreamId, smmu_stream_id << 2);
      if (tag_base) {
        bar0.write32(reg::kLtcCbcBase, *tag_base);
        return nvmaxwell_cbc_invalidate(bar0, time, ltc);
      }
      return NvMaxwellStatus::Ok;
  }
  return NvMaxwellStatus::Unsupported;
}

NvMaxwellStatus nvmaxwell_cbc_invalidate(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellLtcInfo& ltc) {
  return cbc_op(bar0, time, ltc, reg::kCbcInvalidate);
}

NvMaxwellStatus nvmaxwell_cbc_clean(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellLtcInfo& ltc) {
  return cbc_op(bar0, time, ltc, reg::kCbcClean);
}

NvMaxwellStatus nvmaxwell_cbc_clear(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellLtcInfo& ltc, uint32_t first,
                                    uint32_t last) {
  if (first > last || last > kMaxTagLine) [[unlikely]] return NvMaxwellStatus::BadArgument;
  for (uint32_t start = first;;) {
    const uint32_t end = last - start >= kCbcClearChunk ? start + kCbcClearChunk - 1 : last;
    bar0.write32(reg::kLtcCbcCtrl2, start);
    bar0.write32(reg::kLtcCbcCtrl3, end);
    const NvMaxwellStatus status = cbc_op(bar0, time, ltc, reg::kCbcClear);
    if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
    if (end == last) return NvMaxwellStatus::Ok;
    start = end + 1;
  }
}

NvMaxwellStatus nvmaxwell_host_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  bar0.write32(reg::kFlush, 1);
  return nvmaxwell_poll(bar0, time, reg::kFlush, 0x2, 0);
}

NvMaxwellStatus nvmaxwell_l2_invalidate(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  bar0.write32(reg::kL2Invalidate, 1);
  return nvmaxwell_poll(bar0, time, reg::kL2Invalidate, 0x3, 0);
}

NvMaxwellStatus nvmaxwell_l2_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  bar0.write32(reg::kL2FlushDirty, 1);
  return nvmaxwell_poll(bar0, time, reg::kL2FlushDirty, 0x3, 0);
}

const char* nvmaxwell_ltc_cause_name(uint32_t bit) {
  struct Name {
    uint32_t bit;
    const char* name;
  };
  static constexpr Name kNames[] = {
      {kLtcIdleErrorIq, "IDLE_ERROR_IQ"},     {kLtcIdleErrorCbc, "IDLE_ERROR_CBC"},     {kLtcIdleErrorTstg, "IDLE_ERROR_TSTG"},
      {kLtcIdleErrorDstg, "IDLE_ERROR_DSTG"}, {kLtcEvictedCb, "EVICTED_CB"},            {kLtcIllegalCompstat, "ILLEGAL_COMPSTAT"},
      {kLtcBlocklinearCb, "BLOCKLINEAR_CB"},  {kLtcEccSecError, "ECC_SEC_ERROR"},       {kLtcEccDedError, "ECC_DED_ERROR"},
      {kLtcDebug, "DEBUG"},                   {kLtcAtomicToZ, "ATOMIC_TO_Z"},           {kLtcIllegalAtomic, "ILLEGAL_ATOMIC"},
      {kLtcBlkactivityErr, "BLKACTIVITY_ERR"},
  };
  for (const Name& name : kNames)
    if (name.bit == bit) return name.name;
  return nullptr;
}

NvMaxwellStatus nvmaxwell_ltc_intr(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const NvMaxwellLtcInfo& ltc,
                                   NvMaxwellLtcIntrReport* report) {
  if (ltc.ltc_count > kMaxLtcs || ltc.slices_per_ltc > kMaxSlicesPerLtc) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellLtcIntrReport local;
  NvMaxwellLtcIntrReport& r = report ? *report : local;
  r = NvMaxwellLtcIntrReport{};
  r.pending = bar0.read32(chip.is_pascal() ? reg::kPmcIntrLtcPascal : reg::kPmcIntrLtcMaxwell);
  if (nvmaxwell_is_dead(r.pending)) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  const uint32_t valid = ltc.ltc_count >= 32 ? 0xffffffffu : (1u << ltc.ltc_count) - 1;
  r.unknown_ltcs = r.pending & ~valid;
  for (uint32_t c = 0; c < ltc.ltc_count; ++c) {
    if (!(r.pending & (1u << c))) continue;
    for (uint32_t s = 0; s < ltc.slices_per_ltc; ++s) {
      const uint32_t offset = reg::ltc_slice(reg::kLtcSliceIntr, c, s);
      const uint32_t status = bar0.read32(offset);
      if (nvmaxwell_is_dead(status)) [[unlikely]] return NvMaxwellStatus::DeviceLost;
      if (status == 0 || nvmaxwell_is_pri_error(status)) continue;
      bar0.write32(offset, status);
      if (r.event_count == NvMaxwellLtcIntrReport::kMaxEvents) [[unlikely]] {
        r.events_truncated = true;
        continue;
      }
      r.events[r.event_count++] = NvMaxwellLtcSliceEvent{static_cast<uint8_t>(c), static_cast<uint8_t>(s), status};
    }
  }
  return NvMaxwellStatus::Ok;
}

bool nvmaxwell_has_zbc_stencil(const NvMaxwellChip& chip) { return chip.ltc == NvMaxwellLtc::Gp102 || chip.ltc == NvMaxwellLtc::Gp10b; }

NvMaxwellStatus nvmaxwell_ltc_zbc_color(driver::IRegisterSpace& bar0, uint32_t index, const uint32_t (&ds)[4]) {
  const NvMaxwellStatus status = check_zbc_index(index);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  bar0.write32(reg::kLtcZbcIndex, index);
  for (uint32_t i = 0; i < 4; ++i) bar0.write32(reg::kLtcZbcColor + 4 * i, ds[i]);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_ltc_zbc_depth(driver::IRegisterSpace& bar0, uint32_t index, uint32_t value) {
  const NvMaxwellStatus status = check_zbc_index(index);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  bar0.write32(reg::kLtcZbcIndex, index);
  bar0.write32(reg::kLtcZbcDepth, value);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_ltc_zbc_stencil(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t index, uint32_t value) {
  if (!nvmaxwell_has_zbc_stencil(chip)) [[unlikely]] return NvMaxwellStatus::Unsupported;
  const NvMaxwellStatus status = check_zbc_index(index);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  bar0.write32(reg::kLtcZbcIndex, index);
  bar0.write32(reg::kLtcZbcStencil, value);
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
