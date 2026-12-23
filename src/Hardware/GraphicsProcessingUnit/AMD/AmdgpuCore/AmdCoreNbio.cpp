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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreNbio.hpp"

namespace hardware::amd_core {

const reg::NbioLayout* nbio_layout(IpVersion nbio) {
  const uint32_t mm = uint32_t{nbio.major} << 8 | nbio.minor;
  switch (mm) {
    case 0x0203: return &reg::kNbio23;
    case 0x0403: return &reg::kNbio43;
    case 0x0601: return &reg::kNbio61;
    case 0x0603: return &reg::kNbif631;
    case 0x0700: return &reg::kNbio70;
    case 0x0702: return &reg::kNbio72;
    case 0x0704: return &reg::kNbio74;
    case 0x0707: return &reg::kNbio77;
    case 0x070B: return &reg::kNbio711;
    default: return nullptr;
  }
}

uint32_t nbio_ih_doorbell_count(IpVersion nbio) {
  const uint32_t mm = uint32_t{nbio.major} << 8 | nbio.minor;
  switch (mm) {
    case 0x0203:
    case 0x0700:
    case 0x0702:
    case 0x0707:
    case 0x070B: return 2;
    case 0x0601: return 6;
    case 0x0704:
    case 0x0709:
    case 0x0403:
    case 0x0603: return 8;
    default: return 0;
  }
}

bool AmdCoreNbio::word(reg::Reg r, uint32_t* out) const {
  if (!r.present() || r.segment >= bases_.size()) [[unlikely]] return false;
  const uint32_t base = bases_[r.segment];
  if (r.offset > 0xFFFFFFFFu - base) [[unlikely]] return false;
  *out = base + r.offset;
  return true;
}

uint32_t AmdCoreNbio::memsize_word() const {
  uint32_t w = 0;
  return word(layout_.config_memsize, &w) ? w : reg::kAbsent;
}

NbioStatus AmdCoreNbio::remap_hdp(uint32_t hole_byte) {
  uint32_t mem = 0, regw = 0;
  if (!word(layout_.remap_hdp_mem_flush, &mem) || !word(layout_.remap_hdp_reg_flush, &regw)) [[unlikely]] return NbioStatus::kAbsent;
  const reg::Field fm = layout_.remap_hdp_mem_flush_address, fr = layout_.remap_hdp_reg_flush_address;
  // The ADDRESS field holds byte-address bits 18:2: the hole and hole + 4 must be dword aligned and fit it.
  if ((hole_byte & 3) != 0 || !fits(fm, hole_byte >> fm.shift) || hole_byte > 0xFFFFFFFFu - 4 || !fits(fr, (hole_byte + 4) >> fr.shift))
      [[unlikely]] {
    return NbioStatus::kBadValue;
  }
  mmio_.write(mem, fm.place(hole_byte >> fm.shift));
  mmio_.write(regw, fr.place((hole_byte + 4) >> fr.shift));
  return NbioStatus::kOk;
}

NbioStatus AmdCoreNbio::enable_doorbell_aperture(bool enable) {
  uint32_t w = 0;
  if (!word(layout_.doorbell_aper_en, &w)) [[unlikely]] return NbioStatus::kAbsent;
  const reg::Field f = layout_.doorbell_aper_en_bif_doorbell_aper_en;
  mmio_.update(w, f.mask(), f.place(enable ? 1 : 0));
  return NbioStatus::kOk;
}

NbioStatus AmdCoreNbio::set_selfring_aperture(bool enable, uint64_t doorbell_bus_address) {
  uint32_t cntl = 0, low = 0, high = 0;
  if (!word(layout_.selfring_cntl, &cntl) || !word(layout_.selfring_base_low, &low) || !word(layout_.selfring_base_high, &high)) [[unlikely]] {
    return NbioStatus::kAbsent;
  }
  if (!enable) {
    mmio_.write(cntl, 0);
    return NbioStatus::kOk;
  }
  mmio_.write(low, static_cast<uint32_t>(doorbell_bus_address));
  mmio_.write(high, static_cast<uint32_t>(doorbell_bus_address >> 32));
  mmio_.write(cntl, layout_.selfring_cntl_doorbell_selfring_gpa_aper_en.place(1) | layout_.selfring_cntl_doorbell_selfring_gpa_aper_mode.place(1) |
                        layout_.selfring_cntl_doorbell_selfring_gpa_aper_size.place(0));
  return NbioStatus::kOk;
}

NbioStatus AmdCoreNbio::set_doorbell_range(DoorbellRange range, uint32_t first_slot, uint32_t slots) {
  reg::Reg r;
  reg::Field offset, size;
  switch (range) {
    case DoorbellRange::kSdma0: r = layout_.sdma0_range, offset = layout_.sdma0_range_offset, size = layout_.sdma0_range_size; break;
    case DoorbellRange::kSdma1: r = layout_.sdma1_range, offset = layout_.sdma1_range_offset, size = layout_.sdma1_range_size; break;
    case DoorbellRange::kIh: r = layout_.ih_range, offset = layout_.ih_range_offset, size = layout_.ih_range_size; break;
    case DoorbellRange::kMmsch0: r = layout_.mmsch0_range, offset = layout_.mmsch0_range_offset, size = layout_.mmsch0_range_size; break;
    case DoorbellRange::kVcn0: r = layout_.vcn0_range, offset = layout_.vcn0_range_offset, size = layout_.vcn0_range_size; break;
    case DoorbellRange::kVcn1: r = layout_.vcn1_range, offset = layout_.vcn1_range_offset, size = layout_.vcn1_range_size; break;
    case DoorbellRange::kCsdma: r = layout_.csdma_range, offset = layout_.csdma_range_offset, size = layout_.csdma_range_size; break;
  }
  uint32_t w = 0;
  if (!word(r, &w) || offset.bits == 0 || size.bits == 0) [[unlikely]] return NbioStatus::kAbsent;
  if (slots == 0) {
    mmio_.update(w, size.mask(), 0);
    return NbioStatus::kOk;
  }
  if (!fits(offset, first_slot) || !fits(size, slots)) [[unlikely]] return NbioStatus::kBadValue;
  mmio_.update(w, offset.mask() | size.mask(), offset.place(first_slot) | size.place(slots));
  return NbioStatus::kOk;
}

NbioStatus AmdCoreNbio::s2a_entry(reg::Reg r, const S2aFields& f, uint32_t awid, uint32_t slot, uint32_t size, uint32_t awaddr, bool enable) {
  uint32_t w = 0;
  if (!word(r, &w) || f.enable.bits == 0 || f.range_size.bits == 0) [[unlikely]] return NbioStatus::kAbsent;
  const uint32_t mask = f.enable.mask() | f.awid.mask() | f.range_offset.mask() | f.range_size.mask() | f.awaddr.mask();
  if (!enable || size == 0) {
    mmio_.update(w, f.enable.mask() | f.range_size.mask(), 0);
    return NbioStatus::kOk;
  }
  if (!fits(f.awid, awid) || !fits(f.range_offset, slot) || !fits(f.range_size, size) || (awaddr != 0 && !fits(f.awaddr, awaddr))) [[unlikely]] {
    return NbioStatus::kBadValue;
  }
  mmio_.update(w, mask, f.enable.place(1) | f.awid.place(awid) | f.range_offset.place(slot) | f.range_size.place(size) | f.awaddr.place(awaddr));
  return NbioStatus::kOk;
}

NbioStatus AmdCoreNbio::set_s2a_ih(uint32_t slot, bool enable) {
  const S2aFields f{layout_.s2a_entry1_enable, layout_.s2a_entry1_awid, layout_.s2a_entry1_range_offset, layout_.s2a_entry1_range_size,
                    layout_.s2a_entry1_awaddr_31_28_value};
  return s2a_entry(layout_.s2a_entry1, f, 0, slot, kS2aIhRangeSize, 0, enable);
}

NbioStatus AmdCoreNbio::set_s2a_sdma0(uint32_t slot, uint32_t slots) {
  // Entry 2 carries SDMA instance 0 on NBIO 4.3 only (7.6 step 4).
  if (&layout_ != &reg::kNbio43) [[unlikely]] return NbioStatus::kAbsent;
  const S2aFields f{layout_.s2a_entry2_enable, layout_.s2a_entry2_awid, layout_.s2a_entry2_range_offset, layout_.s2a_entry2_range_size,
                    layout_.s2a_entry2_awaddr_31_28_value};
  return s2a_entry(layout_.s2a_entry2, f, kS2aSdmaAwid, slot, slots, kS2aSdmaAwaddr, slots != 0);
}

NbioStatus AmdCoreNbio::set_ih_doorbells(uint32_t slot, uint32_t count, bool enable) {
  if (layout_.s2a_entry1.present()) return set_s2a_ih(slot, enable);
  return set_doorbell_range(DoorbellRange::kIh, slot, enable ? count : 0);
}

NbioStatus AmdCoreNbio::program_interrupt_control(uint64_t dummy_page_bus_address) {
  uint32_t cntl = 0, cntl2 = 0;
  if (!word(layout_.interrupt_cntl, &cntl) || !word(layout_.interrupt_cntl2, &cntl2)) [[unlikely]] return NbioStatus::kAbsent;
  if ((dummy_page_bus_address & 0xFF) != 0 || (dummy_page_bus_address >> 8) > 0xFFFFFFFFull) [[unlikely]] return NbioStatus::kBadValue;
  mmio_.write(cntl2, static_cast<uint32_t>(dummy_page_bus_address >> 8));
  mmio_.update(cntl, layout_.interrupt_cntl_ih_dummy_rd_override.mask() | layout_.interrupt_cntl_ih_req_nonsnoop_en.mask(), 0);
  return NbioStatus::kOk;
}

}  // namespace hardware::amd_core
