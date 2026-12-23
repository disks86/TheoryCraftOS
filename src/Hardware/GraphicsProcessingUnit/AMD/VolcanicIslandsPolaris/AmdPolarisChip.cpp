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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"

namespace hardware::amd_polaris {
namespace {

constexpr BlockVersion v(uint8_t major, uint8_t minor) { return BlockVersion{major, minor}; }
constexpr BlockVersion kNone{};

// One row per chip, in the order of enum Chip. Columns from sections 1.1, 1.3, 1.4, 4, 8.1, 9.1, 9.7, 11.2 and 11.6.
constexpr ChipInfo kChips[kChipCount] = {
    // Topaz (Iceland): GFX 8.0 with GMC 7.4, SDMA 2.4 and the Iceland IH; no display, UVD or VCE (7.8).
    {Chip::Topaz, "Topaz", "topaz", false, v(8, 0), v(7, 4), v(2, 4), kNone, kNone, IhKind::Iceland, DisplayVersion::None,
     2, 7, 1, false, true, false, false, 1, 1, 2, 2, 6, 2, 32, 0x22010001, 0x01, true, 256, 10, 32, 128, false, false, true, false, true,
     true, false, true, true, 127, PipeConfig::P2, 2, &tables::kTileTopaz, amd_fw::Chip::Topaz, 1},
    {Chip::Tonga, "Tonga", "tonga", false, v(8, 0), v(8, 0), v(3, 0), v(5, 0), v(3, 0), IhKind::Tonga, DisplayVersion::Dce10_0,
     2, 7, 2, true, true, false, false, 4, 1, 2, 8, 8, 8, 32, 0x22011003, 0x14, false, 1024, 10, 32, 64, false, false, true, false, true,
     true, true, true, true, 127, PipeConfig::P8_32x32_16x16, 8, &tables::kTileTonga, amd_fw::Chip::Tonga, 0},
    {Chip::Fiji, "Fiji", "fiji", false, v(8, 0), v(8, 5), v(3, 0), v(6, 0), v(3, 0), IhKind::Tonga, DisplayVersion::Dce10_0,
     2, 7, 2, true, false, false, false, 4, 1, 4, 16, 16, 16, 32, 0x22011003, 0x3C, false, 1024, 10, 32, 128, false, false, true, true,
     false, false, true, true, false, 127, PipeConfig::P16_32x32_16x16, 16, &tables::kTileFijiVegaM, amd_fw::Chip::Fiji, 3},
    {Chip::Carrizo, "Carrizo", "carrizo", true, v(8, 0), v(8, 0), v(3, 0), v(6, 0), v(3, 1), IhKind::Carrizo,
     DisplayVersion::Dce11_0, 2, 8, 2, true, false, false, false, 1, 1, 2, 2, 8, 2, 32, 0x22010001, 0x01, false, 1024, 10, 32, 128, false,
     false, false, true, false, false, false, true, true, 63, PipeConfig::P2, 2, &tables::kTileCarrizo, amd_fw::Chip::Carrizo, 2},
    // Stoney: GFX 8.1, one SDMA engine, one MEC, RB+, ETC2, packed d16, 16 LDS banks.
    {Chip::Stoney, "Stoney", "stoney", true, v(8, 1), v(8, 0), v(3, 0), v(6, 2), v(3, 4), IhKind::Carrizo,
     DisplayVersion::Dce11_0, 1, 8, 1, false, false, false, false, 1, 1, 1, 2, 3, 2, 16, 0x22010001, 0x61, false, 1024, 10, 16, 64, true,
     true, false, true, false, false, false, false, true, 63, PipeConfig::P2, 2, &tables::kTileStoney, amd_fw::Chip::Stoney, 4},
    {Chip::Polaris10, "Polaris 10", "polaris10", false, v(8, 0), v(8, 1), v(3, 1), v(6, 3), v(3, 4), IhKind::Tonga,
     DisplayVersion::Dce11_2, 2, 7, 2, true, true, true, true, 0, 0, 0, 0, 0, 0, 32, 0x22011003, 0x50, false, 256, 8, 32, 256, false,
     false, true, true, false, false, false, true, false, 127, PipeConfig::P8_32x32_16x16, 8, &tables::kTilePolaris10, amd_fw::Chip::Polaris10, 5},
    {Chip::Polaris11, "Polaris 11", "polaris11", false, v(8, 0), v(8, 1), v(3, 1), v(6, 3), v(3, 4), IhKind::Tonga,
     DisplayVersion::Dce11_2, 2, 7, 2, true, true, true, true, 0, 0, 0, 0, 0, 0, 32, 0x22011002, 0x5A, false, 256, 8, 32, 256, false,
     false, true, true, false, false, false, true, false, 127, PipeConfig::P4_16x16, 4, &tables::kTilePolaris11, amd_fw::Chip::Polaris11, 6},
    {Chip::Polaris12, "Polaris 12", "polaris12", false, v(8, 0), v(8, 1), v(3, 1), v(6, 3), v(3, 4), IhKind::Tonga,
     DisplayVersion::Dce11_2, 2, 7, 2, true, true, true, true, 0, 0, 0, 0, 0, 0, 32, 0x22011002, 0x64, false, 256, 8, 32, 128, false,
     false, true, true, false, false, false, true, false, 127, PipeConfig::P4_16x16, 4, &tables::kTilePolaris11, amd_fw::Chip::Polaris12, 7},
    {Chip::VegaM, "VegaM", "vegam", false, v(8, 0), v(8, 1), v(3, 1), v(6, 3), v(3, 4), IhKind::Tonga, DisplayVersion::Dce11_22,
     2, 7, 2, true, false, false, true, 0, 0, 0, 0, 0, 0, 32, 0x22011003, 0x6E, false, 256, 8, 32, 128, false, false, true, true, false,
     false, false, true, false, 127, PipeConfig::P16_32x32_16x16, 16, &tables::kTileFijiVegaM, amd_fw::Chip::VegaM, 8},
};

constexpr const char* kLongNames[kChipCount] = {"Topaz (Iceland)", "Tonga", "Fiji", "Carrizo", "Stoney Ridge", "Polaris 10 (Ellesmere)",
                                                "Polaris 11 (Baffin)", "Polaris 12 (Lexa)", "Vega M"};

template <uint32_t N>
constexpr bool contains(const uint8_t (&values)[N], uint8_t value) {
  bool found = false;
  for (const uint8_t candidate : values) found |= candidate == value;
  return found;
}

}  // namespace

const ChipInfo& chip_info(Chip chip) {
  const uint32_t index = static_cast<uint32_t>(chip);
  return kChips[index < kChipCount ? index : 0];
}

const char* long_name(Chip chip) {
  const uint32_t index = static_cast<uint32_t>(chip);
  return index < kChipCount ? kLongNames[index] : "GFX8";
}

bool identify(uint16_t vendor, uint16_t device, uint8_t revision, uint16_t subsystem_vendor, uint16_t subsystem_device, Identity* out) {
  if (vendor != kAmdVendorId) [[unlikely]] return false;
  for (const tables::PciId& id : tables::kPciIds) {
    if (id.device != device) continue;
    Identity identity;
    identity.chip = id.chip;
    identity.device = device;
    identity.revision = revision;
    identity.subsystem_vendor = subsystem_vendor;
    identity.subsystem_device = subsystem_device;
    // 1.2: four revisions of 67FF are Polaris 10 silicon; this decides firmware, configuration and golden tables, so it comes first.
    if (device == 0x67FF && (revision == 0xE3 || revision == 0xE7 || revision == 0xF3 || revision == 0xF7)) identity.chip = Chip::Polaris10;
    *out = identity;
    return true;
  }
  return false;
}

uint32_t silicon_revision_discrete(uint32_t pcie_efuse4) { return reg::kPcieEfuse4_StrapBifAtiRevId.take(pcie_efuse4); }
uint32_t silicon_revision_apu(uint32_t smc_c0014044) { return (smc_c0014044 >> 9) & 0xF; }

uint32_t external_revision(amd_polaris::Chip chip, uint32_t rev_id) {
  const ChipInfo& info = chip_info(chip);
  return info.external_revision_fixed ? info.external_revision_offset : rev_id + info.external_revision_offset;
}

Variants variants(const Identity& identity, uint32_t external_rev) {
  Variants out;
  const uint16_t d = identity.device;
  const uint8_t r = identity.revision;
  if (identity.chip == Chip::Carrizo) out.bristol_ridge = (r >= 0xC8 && r <= 0xCE) || (r >= 0xE1 && r <= 0xE6);
  static constexpr uint8_t kP20a[] = {0xE3, 0xE4, 0xE5, 0xE7, 0xEF}, kP20b[] = {0xE7, 0xEF, 0xFF}, kP30[] = {0xE1, 0xF7};
  static constexpr uint8_t kP21a[] = {0xE0, 0xE5}, kP21b[] = {0xCF, 0xEF, 0xFF}, kP23a[] = {0xC0, 0xC1, 0xC3, 0xC7}, kP23b[] = {0x00, 0x01, 0x10};
  out.p20 = (d == 0x67DF && contains(kP20a, r)) || (d == 0x6FDF && contains(kP20b, r));
  out.p30 = d == 0x67DF && contains(kP30, r);
  out.p21 = (d == 0x67EF && contains(kP21a, r)) || (d == 0x67FF && contains(kP21b, r));
  out.p31 = d == 0x67EF && r == 0xE2;
  out.p23 = (d == 0x6987 && contains(kP23a, r)) || (d == 0x6981 && contains(kP23b, r));
  out.p22 = is_polaris(identity.chip) && external_rev >= 0x6E;
  return out;
}

bool gfx_config(const ChipInfo& info, const BiosGfxCounts* bios, GfxConfig* out) {
  GfxConfig config;
  config.gs_threads = info.gs_threads;
  config.gb_addr_config_base = info.gb_addr_config_base;
  if (info.config_from_bios) {
    if (!bios) [[unlikely]] return false;
    if (bios->shader_engines == 0 || bios->sh_per_se == 0 || bios->backends_per_se == 0 || bios->tile_pipes == 0 || bios->cu_per_sh == 0 ||
        bios->texture_channel_caches == 0) [[unlikely]] {
      return false;
    }
    config.shader_engines = bios->shader_engines;
    config.sh_per_se = bios->sh_per_se;
    config.backends_per_se = bios->backends_per_se;
    config.tile_pipes = bios->tile_pipes;
    config.cu_per_sh = bios->cu_per_sh;
    config.texture_channel_caches = bios->texture_channel_caches;
  } else {
    config.shader_engines = info.shader_engines;
    config.sh_per_se = info.sh_per_se;
    config.backends_per_se = info.backends_per_se;
    config.tile_pipes = info.tile_pipes;
    config.cu_per_sh = info.cu_per_sh;
    config.texture_channel_caches = info.texture_channel_caches;
  }
  *out = config;
  return true;
}

uint64_t vram_bytes(uint32_t config_memsize) {
  uint32_t mib = config_memsize;
  // 4, 7.2: an upper half that is not zero is taken as garbage; then only the low half counts, unless it is zero (keep the whole value).
  if ((mib & 0xFFFF0000u) != 0 && (mib & 0xFFFFu) != 0) mib &= 0xFFFFu;
  return uint64_t{mib} << 20;
}

const char* vram_type_name(VramType type) {
  switch (type) {
    case VramType::Gddr1: return "GDDR1";
    case VramType::Ddr2: return "DDR2";
    case VramType::Gddr3: return "GDDR3";
    case VramType::Gddr4: return "GDDR4";
    case VramType::Gddr5: return "GDDR5";
    case VramType::Hbm: return "HBM";
    case VramType::Ddr3: return "DDR3";
    case VramType::Unknown: break;
  }
  return "unknown";
}

uint32_t vram_type_register(Chip chip) {
  return chip == Chip::Fiji || chip == Chip::VegaM ? kMcSeqMisc0Fiji : reg::kMcSeqMisc0;
}

VramType vram_type(const ChipInfo& info, uint32_t misc0) {
  if (info.apu) return VramType::Unknown;
  // Bits 31:28: 1 GDDR1, 2 DDR2, 3 GDDR3, 4 GDDR4, 5 GDDR5, 6 HBM, 0xB DDR3; anything else unknown.
  static constexpr VramType kTypes[16] = {VramType::Unknown, VramType::Gddr1, VramType::Ddr2, VramType::Gddr3, VramType::Gddr4,
                                          VramType::Gddr5, VramType::Hbm, VramType::Unknown, VramType::Unknown, VramType::Unknown,
                                          VramType::Unknown, VramType::Ddr3, VramType::Unknown, VramType::Unknown, VramType::Unknown,
                                          VramType::Unknown};
  return kTypes[misc0 >> 28];
}

uint32_t channel_count(uint32_t noofchan) {
  static constexpr uint8_t kChannels[9] = {1, 2, 4, 8, 3, 6, 10, 12, 16};
  return noofchan < 9 ? kChannels[noofchan] : 0;
}

uint32_t vram_width_bits(uint32_t mc_arb_ramcfg, uint32_t mc_shared_chmap) {
  const uint32_t per_channel = reg::kMcArbRamcfg_Chansize.take(mc_arb_ramcfg) ? 64u : 32u;
  return per_channel * channel_count(reg::kMcSharedChmap_Noofchan.take(mc_shared_chmap));
}

uint32_t row_size_kib_discrete(uint32_t mc_arb_ramcfg) {
  const uint32_t columns = reg::kMcArbRamcfg_Noofcols.take(mc_arb_ramcfg);
  const uint32_t kib = (4u << (8 + columns)) / 1024;
  return kib > 4 ? 4 : kib;
}

uint32_t row_size_kib_apu(uint32_t dram0_mapping, uint32_t dram1_mapping) {
  const uint32_t maps[4] = {reg::kMcFusDram0BankAddrMapping_Dimm0addrmap.take(dram0_mapping),
                            reg::kMcFusDram0BankAddrMapping_Dimm1addrmap.take(dram0_mapping),
                            reg::kMcFusDram1BankAddrMapping_Dimm0addrmap.take(dram1_mapping),
                            reg::kMcFusDram1BankAddrMapping_Dimm1addrmap.take(dram1_mapping)};
  bool two_kib = false;
  for (const uint32_t map : maps) {
    const bool absent = map == 0 || map == 3 || map == 4 || map > 12;
    two_kib |= !absent & (map == 11);
  }
  return two_kib ? 2 : 1;
}

uint32_t gb_addr_config(uint32_t base, uint32_t row_size_kib) {
  const uint32_t code = row_size_kib >= 4 ? 2u : (row_size_kib == 2 ? 1u : 0u);
  return (base & ~reg::kGbAddrConfig_RowSize.mask()) | reg::kGbAddrConfig_RowSize.place(code);
}

FbRange fb_range(uint32_t mc_vm_fb_location) {
  FbRange range;
  range.base = uint64_t{mc_vm_fb_location & 0xFFFFu} << 24;
  range.top = (uint64_t{mc_vm_fb_location >> 16} << 24) | 0xFFFFFFu;
  return range;
}

uint32_t reference_clock(const ChipInfo& info, uint32_t bios_reference, uint32_t cg_clkpin_cntl, uint32_t cg_clkpin_cntl_2) {
  if (info.chip == Chip::Stoney) return 10000;   // 100 MHz: the BIOS value is wrong on Stoney
  if (info.apu) return bios_reference;
  if (reg::kCgClkpinCntl2_MuxTclkToXclk.take(cg_clkpin_cntl_2)) return 1000;
  if (reg::kCgClkpinCntl_XtalinDivide.take(cg_clkpin_cntl)) return bios_reference / 4;
  return bios_reference;
}

}  // namespace hardware::amd_polaris
