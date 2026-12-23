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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"

namespace hardware::amd_si {
namespace {

using G = Generation;

// Sections 1 and 3, one row per chip in the order of the Chip enumeration.
constexpr ChipInfo kChips[kChipCount] = {
    {Chip::Tahiti, G::Gfx6, "Tahiti", "tahiti", "TAHITI", false, 6, 0, 6, 3, 1, 1, 0, 0, {2, 12, 8, 2, 4, 12, 0x12011003, 0x100, 32}},
    {Chip::Pitcairn, G::Gfx6, "Pitcairn", "pitcairn", "PITCAIRN", false, 6, 0, 6, 3, 1, 1, 0, 0, {2, 8, 5, 2, 4, 8, 0x12011003, 0x100, 32}},
    {Chip::CapeVerde, G::Gfx6, "Cape Verde", "verde", "VERDE", false, 6, 0, 6, 3, 1, 1, 0, 0, {1, 4, 5, 2, 4, 4, 0x12010002, 0x40, 32}},
    {Chip::Oland, G::Gfx6, "Oland", "oland", "OLAND", false, 6, 4, 2, 3, 1, 0, 0, 0, {1, 4, 6, 1, 2, 4, 0x12010002, 0x40, 16}},
    {Chip::Hainan, G::Gfx6, "Hainan", "hainan", "HAINAN", false, 0, 0, 0, 0, 0, 0, 0, 0, {1, 4, 5, 1, 1, 2, 0x02010001, 0x40, 16}},
    {Chip::Bonaire, G::Gfx7, "Bonaire", "bonaire", "BONAIRE", false, 8, 2, 6, 4, 2, 2, 0, 1, {2, 4, 7, 1, 2, 4, 0x12010001, 0x100, 32}},
    {Chip::Hawaii, G::Gfx7, "Hawaii", "hawaii", "HAWAII", false, 8, 5, 6, 4, 2, 2, 0, 1, {4, 16, 11, 1, 4, 16, 0x12011003, 0x100, 32}},
    {Chip::Kaveri, G::Gfx7, "Kaveri", "kaveri", "KAVERI", true, 8, 1, 4, 4, 2, 2, 0, 2, {1, 4, 8, 1, 2, 4, 0x12010001, 0x100, 16}},
    {Chip::Kabini, G::Gfx7, "Kabini", "kabini", "KABINI", true, 8, 3, 2, 4, 2, 2, 0, 1, {1, 2, 2, 1, 1, 2, 0x12010001, 0x100, 16}},
    {Chip::Mullins, G::Gfx7, "Mullins", "mullins", "MULLINS", true, 8, 3, 2, 4, 2, 2, 0, 1, {1, 2, 2, 1, 1, 2, 0x12010001, 0x100, 16}},
};

constexpr bool rows_in_order() {
  for (uint32_t i = 0; i < kChipCount; ++i) {
    if (static_cast<uint32_t>(kChips[i].chip) != i) return false;
  }
  return true;
}
static_assert(rows_in_order(), "kChips must follow the Chip enumeration");

constexpr bool ids_sorted() {
  for (uint32_t i = 1; i < kPciIdCount; ++i) {
    if (kPciIds[i - 1].device >= kPciIds[i].device) return false;
  }
  return true;
}
static_assert(ids_sorted(), "the generated PCI IDs are sorted and unique");

}  // namespace

const ChipInfo& chip_info(Chip chip) {
  const uint32_t index = static_cast<uint32_t>(chip);
  return kChips[index < kChipCount ? index : 0];
}

uint32_t rb_bits_per_sh(const ChipInfo& info) { return info.geometry.rbs_per_se / info.geometry.shs_per_se; }
uint32_t rb_slot_width(const ChipInfo& info) { return info.chip == Chip::Hawaii ? 4 : 2; }

bool identify(uint16_t vendor, uint16_t device, uint8_t revision, Identity* out) {
  if (vendor != kAmdVendorId) return false;
  // Binary search over the sorted generated table.
  uint32_t low = 0, high = kPciIdCount;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    if (kPciIds[middle].device < device) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  if (low == kPciIdCount || kPciIds[low].device != device) return false;
  const PciId& id = kPciIds[low];
  out->chip = id.chip;
  out->device = device;
  out->revision = revision;
  out->mobile = id.mobile;
  out->source = id.source;
  return true;
}

uint32_t external_revision(Chip chip, uint16_t device, uint32_t internal) {
  switch (chip) {
    case Chip::Tahiti: return internal == 0 ? 1 : internal == 1 ? 5 : 6;
    case Chip::Pitcairn: return internal + 20;
    case Chip::CapeVerde: return internal + 40;
    case Chip::Oland: return 60;
    case Chip::Hainan: return 70;
    case Chip::Bonaire: return internal + 0x14;
    case Chip::Hawaii: return 0x28;
    case Chip::Kaveri: return device == 0x1312 || device == 0x1316 || device == 0x1317 ? 0x41 : 0x1;
    // The document lists revisions 0 to 2 only; any other Kabini revision has no external revision (0, as amdgpu leaves it unset).
    case Chip::Kabini: return internal == 0 ? 0x81 : internal == 1 ? 0x82 : internal == 2 ? 0x85 : 0;
    case Chip::Mullins: return internal + 0xA1;
    case Chip::Count: break;
  }
  return 0;
}

const char* product_name(uint16_t device, uint8_t revision) {
  for (const ProductName& entry : kProductNames) {
    if (entry.device == device && entry.revision == revision) return entry.name;
  }
  return nullptr;
}

MemoryInfo decode_mc_seq_misc0(uint32_t value) {
  MemoryInfo info;
  const uint32_t type = value >> 28;
  info.type = type == 5 ? MemoryType::Gddr5 : type == 0xB ? MemoryType::Ddr3 : MemoryType::Unknown;
  info.vendor = static_cast<uint8_t>((value >> 8) & 0xF);
  info.revision = static_cast<uint8_t>((value >> 12) & 0xF);
  info.si58 = (value >> 24) == 0x58;
  return info;
}

uint64_t vram_bytes(Generation generation, uint32_t config_memsize) {
  uint32_t megabytes = config_memsize;
  // GFX6 firmware error (section 4): both halves set; only the low 16 bits are the size.
  if (generation == Generation::Gfx6 && (megabytes & 0xFFFF0000u) != 0 && (megabytes & 0xFFFFu) != 0) megabytes &= 0xFFFFu;
  return uint64_t{megabytes} << 20;
}

FbRange decode_fb_location(uint32_t value) {
  FbRange range;
  range.start = uint64_t{value & 0xFFFFu} << 24;
  range.end = (uint64_t{value >> 16} << 24) | 0xFFFFFFu;
  return range;
}

uint32_t channel_count(uint32_t mc_shared_chmap) {
  // 9.7: 0 = 1, 1 = 2, 2 = 4, 3 = 8, 4 = 3, 5 = 6, 6 = 10, 7 = 12, 8 = 16; other codes are not listed.
  static constexpr uint8_t kChannels[16] = {1, 2, 4, 8, 3, 6, 10, 12, 16, 0, 0, 0, 0, 0, 0, 0};
  return kChannels[(mc_shared_chmap >> 12) & 0xF];
}

uint32_t channel_bits(Generation generation, uint32_t mc_arb_ramcfg) {
  // The GFX6 override bit (CHANSIZE_OVERRIDE, bit 11) selects 16-bit channels; else CHANSIZE (bit 8) selects 64, its absence 32.
  if (generation == Generation::Gfx6 && (mc_arb_ramcfg & (1u << 11)) != 0) return 16;
  return (mc_arb_ramcfg & (1u << 8)) != 0 ? 64 : 32;
}

uint32_t row_size_kib(uint32_t mc_arb_ramcfg) {
  const uint32_t columns = (mc_arb_ramcfg >> 6) & 3;
  const uint32_t kib = (4u << (8 + columns)) / 1024;
  return kib > 4 ? 4 : kib;
}

uint32_t row_size_code(uint32_t mc_arb_ramcfg) {
  const uint32_t kib = row_size_kib(mc_arb_ramcfg);
  return kib >= 4 ? 2 : kib >= 2 ? 1 : 0;
}

uint32_t gb_addr_config(const ChipInfo& info, uint32_t mc_arb_ramcfg) {
  return (info.geometry.gb_addr_config & ~(3u << 28)) | (row_size_code(mc_arb_ramcfg) << 28);
}

}  // namespace hardware::amd_si
