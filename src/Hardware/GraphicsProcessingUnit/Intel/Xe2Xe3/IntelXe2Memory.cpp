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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Memory.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint64_t kPage = 4096;

// SG_TILE_ADDR_RANGE: bits 7:1 offset in GiB, bits 17:8 size in GiB (9.1).
constexpr driver::RegisterField kTileOffsetGiB{1, 7};
constexpr driver::RegisterField kTileSizeGiB{8, 10};

}  // namespace

const char* memory_status_name(MemoryStatus status) {
  switch (status) {
    case MemoryStatus::Ok: return "ok";
    case MemoryStatus::Dead: return "registers read all-ones";
    case MemoryStatus::NotInitialised: return "local memory not initialised by the firmware";
    case MemoryStatus::BadTileRange: return "empty tile address range";
    case MemoryStatus::FirmwareError: return "flat CCS area outside the tile or above GSMBASE";
    case MemoryStatus::NoStolen: return "no stolen memory";
    case MemoryStatus::BadWopcm: return "invalid WOPCM size";
    case MemoryStatus::BadStolenBase: return "stolen memory outside the tile";
  }
  return "?";
}

bool local_memory_initialised(IntelXe2Mmio& mmio) {
  const uint32_t value = mmio.read32(reg::kGuCntl);
  return value != kAllOnes && (value & reg::kLmemInit) != 0;
}

MemoryStatus compute_local_memory(const LocalMemoryInputs& in, Xe2LocalMemory* out) {
  Xe2LocalMemory m;
  m.tile_offset = uint64_t{kTileOffsetGiB.take(in.tile_addr_range)} * kGiB;
  m.tile_size = uint64_t{kTileSizeGiB.take(in.tile_addr_range)} * kGiB;
  if (m.tile_size == 0) [[unlikely]] return MemoryStatus::BadTileRange;
  // 7.1 step 15: enabled when bit 0 of the lower word is set; a platform claiming flat CCS with the bit clear has none.
  m.flat_ccs = in.platform_flat_ccs && (in.ccs_lower & reg::kXe2FlatCcsEnable) != 0;
  if (m.flat_ccs) {
    const uint64_t per_node = (uint64_t{reg::kXe2FlatCcsBaseUpperAddrMask.take(in.ccs_upper)} << 32) | (in.ccs_lower & 0xFFFFFFC0u);
    const uint64_t nodes = static_cast<uint64_t>(__builtin_popcount(in.node_mask));
    uint64_t base = 0;
    if (__builtin_mul_overflow(per_node, nodes, &base)) [[unlikely]] return MemoryStatus::FirmwareError;
    base &= ~(kPage - 1);
    m.flat_ccs_base = base;
    // The CCS area lies inside the tile and ends at or below GSMBASE (a violation is a firmware error here; Linux only asserts).
    if (base <= m.tile_offset || base - m.tile_offset > m.tile_size) [[unlikely]] return MemoryStatus::FirmwareError;
    if (base > in.gsmbase || m.tile_size / 512 > in.gsmbase - base) [[unlikely]] return MemoryStatus::FirmwareError;
    m.usable_size = base - m.tile_offset;
  } else {
    if (in.gsmbase <= m.tile_offset) [[unlikely]] return MemoryStatus::FirmwareError;
    m.usable_size = in.gsmbase - m.tile_offset;
  }
  m.small_bar = in.bar2_size < m.usable_size;
  m.cpu_visible_size = m.small_bar ? in.bar2_size : m.usable_size;
  *out = m;
  return MemoryStatus::Ok;
}

MemoryStatus probe_local_memory(IntelXe2Mmio& mmio, IXe2SteeredRead& steered, const Xe2Identity& identity, uint32_t tile,
                                uint64_t bar2_size, Xe2LocalMemory* out) {
  if (!local_memory_initialised(mmio)) [[unlikely]] {
    return mmio.read32(reg::kGuCntl) == kAllOnes ? MemoryStatus::Dead : MemoryStatus::NotInitialised;
  }
  LocalMemoryInputs in;
  in.tile_addr_range = mmio.read32(reg::kSgTileAddrRange + tile * reg::kSgTileAddrRangeStride);
  if (in.tile_addr_range == kAllOnes) [[unlikely]] return MemoryStatus::Dead;
  in.platform_flat_ccs = identity.properties().has_flat_ccs;
  if (in.platform_flat_ccs) {
    in.ccs_lower = steered.read_steered(Gt::Primary, reg::kXe2FlatCcsBaseRangeLower);
    if (in.ccs_lower & reg::kXe2FlatCcsEnable) in.ccs_upper = steered.read_steered(Gt::Primary, reg::kXe2FlatCcsBaseRangeUpper);
    in.node_mask = static_cast<uint16_t>(reg::kXe2NodeEnableMask.take(mmio.read32(reg::kMirrorFuse3)));
  }
  const Read64Result gsm = mmio.read64_halves(reg::kGsmbase);
  if (gsm.value == ~uint64_t{0}) [[unlikely]] return MemoryStatus::Dead;
  in.gsmbase = gsm.value;
  in.bar2_size = bar2_size;
  return compute_local_memory(in, out);
}

bool decode_wopcm_size(uint32_t code, uint64_t* bytes) {
  if (code <= 3) {
    *bytes = kMiB << code;
    return true;
  }
  if (code == 5 || code == 6) {
    *bytes = kMiB << (code - 1);
    return true;
  }
  return false;
}

uint64_t decode_ggc_stolen_size(uint32_t gms_code) {
  if (gms_code <= 4) return uint64_t{gms_code} * 32 * kMiB;
  if (gms_code >= 0xF0 && gms_code <= 0xFE) return uint64_t{gms_code - 0xEFu} * 4 * kMiB;
  return 0;
}

namespace {

MemoryStatus read_wopcm(IntelXe2Mmio& mmio, uint64_t* bytes) {
  const Read64Result reserved = mmio.read64_halves(reg::kStolenReserved);
  if (reserved.value == ~uint64_t{0}) [[unlikely]] return MemoryStatus::Dead;
  if (!decode_wopcm_size(reg::kWopcmSizeMask.take(static_cast<uint32_t>(reserved.value)), bytes)) [[unlikely]] {
    return MemoryStatus::BadWopcm;
  }
  return MemoryStatus::Ok;
}

}  // namespace

MemoryStatus probe_stolen_discrete(IntelXe2Mmio& mmio, const Xe2LocalMemory& local, uint64_t bar2_size, Xe2Stolen* out) {
  Xe2Stolen s;
  const MemoryStatus wopcm = read_wopcm(mmio, &s.wopcm_size);
  if (wopcm != MemoryStatus::Ok) [[unlikely]] return wopcm;
  const Read64Result dsm = mmio.read64_halves(reg::kDsmbase);
  if (dsm.value == ~uint64_t{0}) [[unlikely]] return MemoryStatus::Dead;
  const uint64_t dsm_base = dsm.value & reg::kBdsmMask.mask();
  if (dsm_base < local.tile_offset || dsm_base - local.tile_offset > local.tile_size) [[unlikely]] return MemoryStatus::BadStolenBase;
  s.base = dsm_base - local.tile_offset;
  const uint64_t room = local.tile_size - s.base;
  if (room < s.wopcm_size) [[unlikely]] return MemoryStatus::BadStolenBase;
  s.size = (room - s.wopcm_size) & ~(kMiB - 1);
  if (s.size == 0) return MemoryStatus::NoStolen;
  s.bar2_offset = s.base;   // single tile: the tile's BAR offset is 0
  s.cpu_visible = s.base <= bar2_size && s.size <= bar2_size - s.base;
  *out = s;
  return MemoryStatus::Ok;
}

MemoryStatus probe_stolen_integrated(IntelXe2Mmio& mmio, const Xe2Identity& identity, uint64_t bar2_base, uint64_t bar2_size,
                                     Xe2Stolen* out) {
  const uint32_t ggc = mmio.read32(reg::kGgc);
  if (ggc == kAllOnes) [[unlikely]] return MemoryStatus::Dead;
  if (reg::kGgmsMask.take(ggc) != 3) return MemoryStatus::NoStolen;   // not the 8 MiB GTT
  const uint64_t total = decode_ggc_stolen_size(reg::kGmsMask.take(ggc));
  if (total == 0) return MemoryStatus::NoStolen;
  Xe2Stolen s;
  const MemoryStatus wopcm = read_wopcm(mmio, &s.wopcm_size);
  if (wopcm != MemoryStatus::Ok) [[unlikely]] return wopcm;
  if (total <= s.wopcm_size) return MemoryStatus::NoStolen;
  s.base = kGttStolenBytes;
  s.size = total - s.wopcm_size;
  // Workaround 14019821291 (media 13.00 to 20.00): the GSC's PSMI buffer may sit just below the WOPCM.
  if (version_in(identity.media_version(), 1300, 2000)) {
    const uint64_t psmi = mmio.read64_halves(gt_offset(Gt::Media, reg::kGscpsmiBase)).value & ~uint64_t{0x3F};
    const uint64_t start = bar2_base + kGttStolenBytes;
    if (psmi >= start && psmi - start < s.size) {
      s.size = psmi - start;
      s.truncated_by_psmi = true;
    }
  }
  if (s.size == 0) return MemoryStatus::NoStolen;
  if (bar2_size < kGttStolenBytes || s.size > bar2_size - kGttStolenBytes) return MemoryStatus::NoStolen;
  s.bar2_offset = kGttStolenBytes;
  s.cpu_visible = true;
  *out = s;
  return MemoryStatus::Ok;
}

}  // namespace hardware::intel_xe2
