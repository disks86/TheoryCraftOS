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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemMcr.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRegisters.hpp"

namespace hardware::intel_xehpg {

namespace {

constexpr uint32_t kLmemInit = 1u << 7;   // GU_CNTL
constexpr uint64_t kOneMiBMask = ~uint64_t{kMiB - 1};

bool all_ones64(uint64_t v) { return v == ~uint64_t{0}; }

}  // namespace

XeHpgStatus decode_wopcm(uint64_t stolen_reserved, uint64_t* bytes) {
  *bytes = 0;
  // The same decode as the memory-and-submission unit's (MemoryAndSubmission.md 8): one implementation.
  uint64_t size = 0;
  if (intel_mem::decode_wopcm_size(stolen_reserved, &size) != intel_mem::MemStatus::Ok) [[unlikely]] return XeHpgStatus::Invalid;
  *bytes = size;
  return XeHpgStatus::Ok;
}

XeHpgStatus decode_gms(uint32_t ggc, uint64_t* bytes) {
  *bytes = 0;
  const uint32_t gms = reg::kGgc_GmsMask.take(ggc);
  if (gms <= 4) {
    *bytes = uint64_t{gms} * 32 * kMiB;
    return XeHpgStatus::Ok;
  }
  if (gms >= 0xf0 && gms <= 0xfe) {
    *bytes = uint64_t{gms - 0xf0 + 1} * 4 * kMiB;
    return XeHpgStatus::Ok;
  }
  return XeHpgStatus::Invalid;
}

XeHpgStatus probe_local_memory(const XeHpgIdentity& identity, driver::IRegisterSpace& bar0, intel_mem::IntelMemMcr& mcr, uint64_t bar2_bytes,
                               LocalMemoryLayout* out) {
  *out = LocalMemoryLayout{};
  if (!identity.valid() || !facts(identity.family()).local_memory) [[unlikely]] return XeHpgStatus::Unsupported;
  // Step 1.
  const uint32_t control = bar0.read32(reg::kGuCntl);
  if (control == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
  if ((control & kLmemInit) == 0) [[unlikely]] return XeHpgStatus::LocalMemoryNotReady;
  LocalMemoryLayout m;
  m.bar2_bytes = bar2_bytes;
  // Step 2: tile 0.
  const uint32_t range = bar0.read32(reg::SgTileAddrRange(0));
  if (range == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
  m.physical_bytes = uint64_t{(range >> 8) & 0x3FFu} * kGiB;
  m.tile_offset = uint64_t{(range >> 1) & 0x7Fu} * kGiB;
  if (m.physical_bytes == 0) [[unlikely]] return XeHpgStatus::Invalid;
  // Step 3: the flat-CCS base.
  uint32_t ccs = 0;
  const intel_mem::MemStatus read = mcr.read(reg::kXehpFlatCcsBaseAddr, &ccs);
  if (read != intel_mem::MemStatus::Ok) [[unlikely]] return from_mem_status(read);
  if (ccs == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
  m.ccs_base = uint64_t{ccs >> 8} * kFlatCcsUnit;
  // Step 4 and 9.2: the device's regions above it.
  const uint64_t gsm = bar0.read64_split(reg::kGsmbase);
  const uint64_t dsm = bar0.read64_split(reg::kDsmbase);
  const uint64_t reserved = bar0.read64_split(reg::kStolenReserved);
  if (all_ones64(gsm) || all_ones64(dsm) || all_ones64(reserved)) [[unlikely]] return XeHpgStatus::Dead;
  const uint64_t dsm_base = reg::kDsmbase_BdsmMask.take(dsm) << reg::kDsmbase_BdsmMask.shift;
  const uint64_t gsm_base = gsm & kOneMiBMask;
  if (dsm_base < m.tile_offset || gsm_base < m.tile_offset) [[unlikely]] return XeHpgStatus::Invalid;
  m.stolen_base = dsm_base - m.tile_offset;
  m.gsm_base = gsm_base - m.tile_offset;
  if (decode_wopcm(reserved, &m.wopcm_bytes) != XeHpgStatus::Ok) [[unlikely]] return XeHpgStatus::Invalid;
  // 3.1: usable memory, then the flat-CCS store, then the GSM, then stolen memory, then the WOPCM, inside the tile.
  if (m.ccs_base == 0 || m.ccs_base > m.gsm_base || m.gsm_base > m.stolen_base || m.stolen_base > m.physical_bytes) [[unlikely]] {
    return XeHpgStatus::Invalid;
  }
  if (m.wopcm_bytes > m.physical_bytes - m.stolen_base) [[unlikely]] return XeHpgStatus::Invalid;
  m.stolen_bytes = (m.physical_bytes - m.stolen_base - m.wopcm_bytes) & kOneMiBMask;
  m.usable_bytes = m.ccs_base;
  // Step 5: what the CPU can map.
  m.cpu_visible_bytes = bar2_bytes < m.usable_bytes ? bar2_bytes : m.usable_bytes;
  m.small_bar = bar2_bytes < m.usable_bytes;
  m.stolen_cpu_visible = m.stolen_bytes != 0 && m.stolen_base <= bar2_bytes && m.stolen_bytes <= bar2_bytes - m.stolen_base;
  *out = m;
  return XeHpgStatus::Ok;
}

XeHpgStatus probe_integrated_stolen(const XeHpgIdentity& identity, driver::IRegisterSpace& bar0, intel_mem::IntelMemUncore* media,
                                    uint64_t bar2_base, uint64_t bar2_bytes, IntegratedStolenLayout* out) {
  *out = IntegratedStolenLayout{};
  if (!identity.valid() || !identity.mtl_class()) [[unlikely]] return XeHpgStatus::Unsupported;
  IntegratedStolenLayout s;
  // Step 1: an 8 MiB GGTT.
  const uint32_t ggc = bar0.read32(reg::kGgc);
  if (ggc == 0xFFFFFFFFu) [[unlikely]] return XeHpgStatus::Dead;
  if (reg::kGgc_GgmsMask.take(ggc) != 3) [[unlikely]] return XeHpgStatus::Invalid;
  // Steps 2 to 4.
  if (decode_gms(ggc, &s.gms_bytes) != XeHpgStatus::Ok) [[unlikely]] return XeHpgStatus::Invalid;
  const uint64_t reserved = bar0.read64_split(reg::kStolenReserved);
  if (all_ones64(reserved)) [[unlikely]] return XeHpgStatus::Dead;
  if (decode_wopcm(reserved, &s.wopcm_bytes) != XeHpgStatus::Ok) [[unlikely]] return XeHpgStatus::Invalid;
  if (s.wopcm_bytes > s.gms_bytes) [[unlikely]] return XeHpgStatus::Invalid;
  s.bytes = s.gms_bytes - s.wopcm_bytes;
  // Step 5, Wa_14019821291 (media 13.00): the GSC's PSMI buffer ends the range.
  if (media && identity.media_version == 1300) {
    uint64_t psmi = 0;
    uint32_t low = 0, high = 0;
    if (!media->read32(reg::kGscpsmiBase, &low) || !media->read32(reg::kGscpsmiBase + 4, &high)) [[unlikely]] return XeHpgStatus::NoWake;
    psmi = ((uint64_t{high} << 32) | low) & ~uint64_t{0x3F};
    if (all_ones64(psmi | 0x3F)) [[unlikely]] return XeHpgStatus::Dead;
    const uint64_t start = bar2_base + s.bar2_offset;
    if (psmi >= start && psmi - start < s.bytes) {
      s.bytes = psmi - start;
      s.clipped_by_psmi = true;
      s.psmi_base = psmi;
    }
  }
  s.cpu_visible = s.bar2_offset <= bar2_bytes && s.bytes <= bar2_bytes - s.bar2_offset;
  *out = s;
  return XeHpgStatus::Ok;
}

}  // namespace hardware::intel_xehpg
