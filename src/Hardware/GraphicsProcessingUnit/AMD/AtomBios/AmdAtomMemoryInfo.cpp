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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMemoryInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

namespace {

AtomError table_or_error(const AmdAtomImage& image, uint32_t index, AtomTable* table) {
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  *table = image.data_table(index);
  return table->present() ? AtomError::None : table->error;
}

constexpr uint8_t kLpddr5 = 35;
constexpr uint32_t kMaxChannelWidthLog2 = 16;   // channel_width is a log2; anything wider than 64 Kbit per channel is not a real code
constexpr uint32_t kUmcConfigDefaultEcc = 0x2;          // UMC_CONFIG__DEFAULT_MEM_ECC_ENABLE
constexpr uint32_t kUmcConfig1EccCapable = 0x10000;     // UMC_CONFIG1__ENABLE_ECC_CAPABLE
static_assert(kUmcConfigDefaultEcc == fw::UMC_CONFIG__DEFAULT_MEM_ECC_ENABLE);
static_assert(kUmcConfig1EccCapable == fw::UMC_CONFIG1__ENABLE_ECC_CAPABLE);
static_assert(kLpddr5 == fw::LpDdr5MemType);

// width = channels x (1 << log2 width); false when the code is not a usable shift.
bool channel_width(uint8_t channels, uint8_t log2_width, uint32_t* bits) {
  if (log2_width > kMaxChannelWidthLog2) [[unlikely]] return false;
  *bits = uint32_t{channels} << log2_width;
  return true;
}

// The fields of a vram_module the 9.2 walk reads, per module layout (v9 for vram_info 2.3 and 2.6, v10 for 2.4, v11 for 2.5).
struct ModuleLayout {
  AtomField size, memory_type, channel_num, channel_width, vendor_rev;
};
#define TCOS_ATOM_MODULE_LAYOUT(M) ModuleLayout{M::vram_module_size, M::memory_type, M::channel_num, M::channel_width, M::vender_rev_id}
constexpr ModuleLayout kModuleV9 = TCOS_ATOM_MODULE_LAYOUT(fw::atom_vram_module_v9);
constexpr ModuleLayout kModuleV10 = TCOS_ATOM_MODULE_LAYOUT(fw::atom_vram_module_v10);
constexpr ModuleLayout kModuleV11 = TCOS_ATOM_MODULE_LAYOUT(fw::atom_vram_module_v11);
#undef TCOS_ATOM_MODULE_LAYOUT
// The module array and count sit at the same place in every 2.x header.
static_assert(fw::atom_vram_info_header_v2_3::vram_module.offset == fw::atom_vram_info_header_v2_4::vram_module.offset);
static_assert(fw::atom_vram_info_header_v2_3::vram_module.offset == fw::atom_vram_info_header_v2_5::vram_module.offset);
static_assert(fw::atom_vram_info_header_v2_3::vram_module.offset == fw::atom_vram_info_header_v2_6::vram_module.offset);
static_assert(fw::atom_vram_info_header_v2_3::vram_module_num.offset == fw::atom_vram_info_header_v2_5::vram_module_num.offset);

AtomError vram_info_v2(const AtomTableReader& t, const ModuleLayout& layout, uint32_t bios_scratch4, AtomMemoryInfo* info) {
  namespace h = fw::atom_vram_info_header_v2_3;
  uint8_t count = 0;
  if (!t.u8(h::vram_module_num, &count)) [[unlikely]] return AtomError::TableMalformed;
  uint32_t module_id = (bios_scratch4 >> 16) & 0xFF;
  if (module_id > count) module_id = 0;   // (9.2: greater than, as the document says)
  AtomTableReader module = t.at(h::vram_module.offset);
  for (uint32_t i = 0; i < module_id; ++i) {
    uint16_t size = 0;
    if (!module.u16(layout.size, &size)) [[unlikely]] return AtomError::TableMalformed;
    if (size > module.remaining()) [[unlikely]] return AtomError::TableMalformed;
    module = module.at(size);
  }
  uint8_t type = 0, channels = 0, log2_width = 0, vendor = 0;
  if (!module.u8(layout.memory_type, &type) || !module.u8(layout.channel_num, &channels) || !module.u8(layout.channel_width, &log2_width) ||
      !module.u8(layout.vendor_rev, &vendor)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  if (!channel_width(channels, log2_width, &info->width_bits)) [[unlikely]] return AtomError::TableMalformed;
  info->type = type;
  info->codes = AtomMemoryCodes::Dgpu;
  info->vendor = vendor & 0xF;
  info->channels = channels;
  info->module_index = static_cast<uint8_t>(module_id);
  return AtomError::None;
}

}  // namespace

AtomMemoryKind memory_kind(const AtomMemoryInfo& info) {
  if (info.codes == AtomMemoryCodes::Dmi17) {
    switch (info.type) {
      case 19: case 28: return AtomMemoryKind::Ddr2;
      case 24: case 29: return AtomMemoryKind::Ddr3;
      case 26: return AtomMemoryKind::Ddr4;
      case 30: return AtomMemoryKind::Lpddr4;
      case 34: return AtomMemoryKind::Ddr5;
      case 35: return AtomMemoryKind::Lpddr5;
      default: return AtomMemoryKind::Unknown;   // LPDDR5x (36) has no mapping (9.2)
    }
  }
  switch (info.type) {
    case 0x50: return AtomMemoryKind::Gddr5;
    case 0x60: return AtomMemoryKind::Hbm2;
    case 0x61: return AtomMemoryKind::Hbm2e;
    case 0x70: return AtomMemoryKind::Gddr6;
    case 0x80: return AtomMemoryKind::Hbm3;
    case 0x81: return AtomMemoryKind::Hbm3e;
    default: return AtomMemoryKind::Unknown;
  }
}

AtomError memory_from_legacy_integrated_info(const AmdAtomImage& image, AtomMemoryInfo* info) {
  *info = AtomMemoryInfo();
  AtomTable table;
  if (const AtomError e = table_or_error(image, data::kIntegratedSystemInfo, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 1 || (table.crev != 8 && table.crev != 9)) [[unlikely]] return AtomError::BadRevision;
  namespace v18 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V1_8;
  namespace v19 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V1_9;
  static_assert(v18::ucUMAChannelNumber.offset == v19::ucUMAChannelNumber.offset && v18::ucMemoryType.offset == v19::ucMemoryType.offset);
  const AtomTableReader t(image, table);
  uint8_t channels = 0, type = 0;
  if (!t.u8(v18::ucUMAChannelNumber, &channels) || !t.u8(v18::ucMemoryType, &type)) [[unlikely]] return AtomError::TableMalformed;
  info->channels = channels;
  info->width_bits = uint32_t{channels} * 64;
  info->type = type;
  info->codes = AtomMemoryCodes::Dmi17;
  return AtomError::None;
}

AtomError memory_from_integrated_info(const AmdAtomImage& image, AtomMemoryInfo* info) {
  *info = AtomMemoryInfo();
  AtomTable table;
  if (const AtomError e = table_or_error(image, data::kintegratedsysteminfo, &table); e != AtomError::None) [[unlikely]] return e;
  AtomField type_field{}, channels_field{};
  if (table.frev == 1 && (table.crev == 11 || table.crev == 12)) {
    static_assert(fw::atom_integrated_system_info_v1_11::memorytype.offset == fw::atom_integrated_system_info_v1_12::memorytype.offset);
    type_field = fw::atom_integrated_system_info_v1_11::memorytype;
    channels_field = fw::atom_integrated_system_info_v1_11::umachannelnumber;
  } else if (table.frev == 2 && table.crev >= 1 && table.crev <= 3) {
    static_assert(fw::atom_integrated_system_info_v2_1::memorytype.offset == fw::atom_integrated_system_info_v2_3::memorytype.offset);
    type_field = fw::atom_integrated_system_info_v2_1::memorytype;
    channels_field = fw::atom_integrated_system_info_v2_1::umachannelnumber;
  } else [[unlikely]] {
    return AtomError::BadRevision;
  }
  const AtomTableReader t(image, table);
  uint8_t type = 0, channels = 0;
  if (!t.u8(type_field, &type) || !t.u8(channels_field, &channels)) [[unlikely]] return AtomError::TableMalformed;
  channels = channels ? channels : 1;
  info->channels = channels;
  info->width_bits = uint32_t{channels} * (type == kLpddr5 ? 32u : 64u);
  info->type = type;
  info->codes = AtomMemoryCodes::Dmi17;
  return AtomError::None;
}

AtomError memory_from_umc_info(const AmdAtomImage& image, uint32_t bios_scratch4, AtomMemoryInfo* info) {
  *info = AtomMemoryInfo();
  AtomTable table;
  if (const AtomError e = table_or_error(image, data::kumc_info, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 4 || table.crev != 0) [[unlikely]] return AtomError::BadRevision;
  namespace v40 = fw::atom_umc_info_v4_0;
  const AtomTableReader t(image, table);
  uint8_t channels = 0, log2_width = 0, type = 0;
  if (!t.u8(v40::channel_num, &channels) || !t.u8(v40::channel_width, &log2_width) || !t.u8(v40::vram_type, &type)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  if (!channel_width(channels, log2_width, &info->width_bits)) [[unlikely]] return AtomError::TableMalformed;
  info->channels = channels;
  info->type = type;
  info->codes = AtomMemoryCodes::Dgpu;
  info->vendor = static_cast<uint8_t>(bios_scratch4 & 0xF);
  return AtomError::None;
}

AtomError memory_from_vram_info(const AmdAtomImage& image, uint32_t bios_scratch4, AtomMemoryInfo* info) {
  *info = AtomMemoryInfo();
  AtomTable table;
  if (const AtomError e = table_or_error(image, data::kvram_info, &table); e != AtomError::None) [[unlikely]] return e;
  const AtomTableReader t(image, table);
  if (table.frev == 2) {
    switch (table.crev) {
      case 3: case 6: return vram_info_v2(t, kModuleV9, bios_scratch4, info);
      case 4: return vram_info_v2(t, kModuleV10, bios_scratch4, info);
      case 5: return vram_info_v2(t, kModuleV11, bios_scratch4, info);
      default: return AtomError::BadRevision;
    }
  }
  if (table.frev == 3 && table.crev == 0) {
    namespace h = fw::atom_vram_info_header_v3_0;
    namespace m = fw::atom_vram_module_v3_0;
    uint8_t type = 0, channels = 0, vendor = 0;
    if (!t.u8(h::memory_type, &type) || !t.u8(h::channel_num, &channels) || !t.at(h::vram_module.offset).u8(m::dram_vendor_id, &vendor)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    info->type = type;
    info->codes = AtomMemoryCodes::Dgpu;
    info->channels = channels;
    info->width_bits = uint32_t{channels} * 16;
    info->vendor = vendor & 0xF;
    return AtomError::None;
  }
  return AtomError::BadRevision;
}

AtomError ecc_from_umc_info(const AmdAtomImage& image, AtomEccInfo* ecc) {
  *ecc = AtomEccInfo();
  AtomTable table;
  if (const AtomError e = table_or_error(image, data::kumc_info, &table); e != AtomError::None) [[unlikely]] return e;
  const AtomTableReader t(image, table);
  static_assert(fw::atom_umc_info_v3_1::umc_config.offset == fw::atom_umc_info_v4_0::umc_config.offset);
  static_assert(fw::atom_umc_info_v3_3::umc_config1.offset == fw::atom_umc_info_v4_0::umc_config1.offset);
  uint8_t config = 0;
  if (!t.u8(fw::atom_umc_info_v3_1::umc_config, &config)) [[unlikely]] return AtomError::TableMalformed;
  const bool default_on = (config & kUmcConfigDefaultEcc) != 0;
  if (table.frev == 3 && (table.crev == 1 || table.crev == 2)) {
    ecc->default_on = default_on;
    ecc->capable = default_on;
    return AtomError::None;
  }
  const bool v33 = table.frev == 3 && table.crev == 3, v40 = table.frev == 4 && table.crev == 0;
  if (!v33 && !v40) [[unlikely]] return AtomError::BadRevision;
  uint32_t config1 = 0;
  if (!t.u32(fw::atom_umc_info_v3_3::umc_config1, &config1)) [[unlikely]] return AtomError::TableMalformed;
  const bool capable1 = (config1 & kUmcConfig1EccCapable) != 0;
  ecc->default_on = default_on;
  ecc->capable = v33 ? (default_on || capable1) : capable1;
  return AtomError::None;
}

AtomError read_uma_options(const AmdAtomImage& image, AtomUmaOptions* options) {
  *options = AtomUmaOptions();
  AtomTable table;
  if (const AtomError e = table_or_error(image, data::kintegratedsysteminfo, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 2 || table.crev != 3) [[unlikely]] return AtomError::BadRevision;
  namespace v23 = fw::atom_integrated_system_info_v2_3;
  namespace opt = fw::uma_carveout_option;
  static_assert(v23::UMASizeControlOption.bytes == kMaxUmaOptions * opt::kSize);
  const AtomTableReader t(image, table);
  AtomUmaOptions o;
  if (!t.u8(v23::UMACarveoutVersion, &o.version) || !t.u8(v23::UMACarveoutIndexMax, &o.count) || !t.u8(v23::UMACarveoutTypeDefault, &o.default_type) ||
      !t.u8(v23::UMACarveoutIndexDefault, &o.default_index) || !t.u8(v23::UMACarveoutType, &o.current_type) ||
      !t.u8(v23::UMACarveoutIndex, &o.current_index)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  if (o.count > kMaxUmaOptions) [[unlikely]] return AtomError::BadArgument;
  for (uint32_t i = 0; i < o.count; ++i) {
    const AtomTableReader entry = t.at(v23::UMASizeControlOption.offset + i * opt::kSize);
    AtomUmaOption& out = o.options[i];
    uint8_t gb = 0;
    if (!entry.u8(opt::memoryCarvedGb, &gb) || !entry.u8(opt::memoryRemainingGb, &out.remaining_gb) ||
        !entry.u8(opt::uma_carveout_option_flags, &out.flags)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    out.bytes = gb == 0 ? (512ull << 20) : (uint64_t{gb} << 30);
    for (uint32_t c = 0; c < opt::optionName.bytes; ++c) {
      uint8_t ch = 0;
      if (!entry.u8(opt::optionName.offset + c, &ch)) [[unlikely]] return AtomError::TableMalformed;
      if (ch == 0) break;
      out.name[c] = static_cast<char>(ch);
    }
  }
  *options = o;
  return AtomError::None;
}

}  // namespace hardware::amd_atom
