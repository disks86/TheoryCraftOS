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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

namespace {

// The structure size of each revision (the generated layouts' kSize).
uint32_t structure_size(uint8_t frev, uint8_t crev) {
  if (frev == 1) {
    switch (crev) {
      case 1: return legacy::ATOM_FIRMWARE_INFO::kSize;
      case 2: return legacy::ATOM_FIRMWARE_INFO_V1_2::kSize;
      case 3: return legacy::ATOM_FIRMWARE_INFO_V1_3::kSize;
      case 4: return legacy::ATOM_FIRMWARE_INFO_V1_4::kSize;
      default: return 0;
    }
  }
  if (frev == 2) {
    switch (crev) {
      case 1: return legacy::ATOM_FIRMWARE_INFO_V2_1::kSize;
      case 2: return legacy::ATOM_FIRMWARE_INFO_V2_2::kSize;
      default: return 0;
    }
  }
  if (frev == 3) {
    switch (crev) {
      case 1: return fw::atom_firmware_info_v3_1::kSize;
      case 2: return fw::atom_firmware_info_v3_2::kSize;
      case 3: return fw::atom_firmware_info_v3_3::kSize;
      case 4: return fw::atom_firmware_info_v3_4::kSize;
      case 5: return fw::atom_firmware_info_v3_5::kSize;
      default: return 0;
    }
  }
  return 0;
}

void read_legacy(const AtomTableReader& t, uint8_t frev, uint8_t crev, AtomFirmwareInfo* info) {
  namespace v1 = legacy::ATOM_FIRMWARE_INFO;        // the fields every 1.x revision shares
  namespace v12 = legacy::ATOM_FIRMWARE_INFO_V1_2;
  namespace v14 = legacy::ATOM_FIRMWARE_INFO_V1_4;
  namespace v21 = legacy::ATOM_FIRMWARE_INFO_V2_1;
  namespace v22 = legacy::ATOM_FIRMWARE_INFO_V2_2;
  AtomLegacyClockFields& c = info->legacy;
  info->firmware_revision = t.u32_or0(v1::ulFirmwareRevision);
  info->boot_sclk_10khz = t.u32_or0(v1::ulDefaultEngineClock);
  info->boot_mclk_10khz = t.u32_or0(v1::ulDefaultMemoryClock);
  info->boot_values_present = true;
  info->capability = t.u16_or0(v1::usFirmwareCapability);
  info->memory_module_id = t.u8_or0(v1::ucMemoryModule_ID);
  c.max_pixel_pll_output = t.u32_or0(v1::ulMaxPixelClockPLL_Output);
  c.min_pixel_pll_input = t.u16_or0(v1::usMinPixelClockPLL_Input);
  c.max_pixel_pll_input = t.u16_or0(v1::usMaxPixelClockPLL_Input);
  c.reference_clock = t.u16_or0(v1::usReferenceClock);   // usCoreReferenceClock on 2.x: the same place
  const bool two_two = frev == 2 && crev == 2;
  if (!two_two) {
    c.max_engine_pll_output = t.u32_or0(v1::ulMaxEngineClockPLL_Output);
    c.max_memory_pll_output = t.u32_or0(v1::ulMaxMemoryClockPLL_Output);
    c.min_engine_pll_input = t.u16_or0(v1::usMinEngineClockPLL_Input);
    c.max_engine_pll_input = t.u16_or0(v1::usMaxEngineClockPLL_Input);
    c.min_engine_pll_output = t.u16_or0(v1::usMinEngineClockPLL_Output);
    c.min_memory_pll_input = t.u16_or0(v1::usMinMemoryClockPLL_Input);
    c.max_memory_pll_input = t.u16_or0(v1::usMaxMemoryClockPLL_Input);
    c.min_memory_pll_output = t.u16_or0(v1::usMinMemoryClockPLL_Output);
    c.max_pixel_clock = t.u16_or0(v1::usMaxPixelClock);
  }
  if (frev == 1) {
    c.asic_max_engine_clock = t.u32_or0(v1::ulASICMaxEngineClock);
    c.asic_max_memory_clock = t.u32_or0(v1::ulASICMaxMemoryClock);
    c.asic_max_temperature = t.u8_or0(v1::ucASICMaxTemperature);
    c.design_id = t.u8_or0(v1::ucDesign_ID);
  }
  if (frev == 2 || crev >= 2) {
    c.min_pixel_pll_output = t.u32_or0(v12::ulMinPixelClockPLL_Output);
    c.min_allowed_backlight = t.u8_or0(v12::ucMinAllowedBL_Level);
  }
  if (frev == 2 || crev >= 4) {
    info->boot_vddc_mv = t.u16_or0(v14::usBootUpVDDCVoltage);
    c.lcd_min_pixel_pll_output = t.u16_or0(v14::usLcdMinPixelClockPLL_Output);
    c.lcd_max_pixel_pll_output = t.u16_or0(v14::usLcdMaxPixelClockPLL_Output);
  }
  if (frev == 2) {
    c.memory_reference_clock = t.u16_or0(v21::usMemoryReferenceClock);
    c.default_display_clock = t.u32_or0(v21::ulDefaultDispEngineClkFreq);
    c.dp_external_clock = t.u16_or0(v21::usUniphyDPModeExtClkFreq);
  }
  if (two_two) {
    info->boot_vddci_mv = t.u16_or0(v22::usBootUpVDDCIVoltage);
    info->boot_mvddc_mv = t.u16_or0(v22::usBootUpMVDDCVoltage);
    info->boot_vddgfx_mv = t.u16_or0(v22::usBootUpVDDGFXVoltage);
    info->cooling_solution_id = t.u8_or0(v22::ucCoolingSolution_ID);
    c.spll_output = t.u32_or0(v22::ulSPLL_OutputFreq);
    c.gpupll_output = t.u32_or0(v22::ulGPUPLL_OutputFreq);
    c.remote_display_config = t.u8_or0(v22::ucRemoteDisplayConfig);
    c.product_branding = t.u8_or0(v22::ucProductBranding);
  }
}

void read_atomfirmware(const AtomTableReader& t, uint8_t crev, AtomFirmwareInfo* info) {
  namespace v31 = fw::atom_firmware_info_v3_1;
  namespace v32 = fw::atom_firmware_info_v3_2;
  namespace v33 = fw::atom_firmware_info_v3_3;
  namespace v34 = fw::atom_firmware_info_v3_4;
  namespace v35 = fw::atom_firmware_info_v3_5;
  info->atomfirmware = true;
  info->firmware_revision = t.u32_or0(v31::firmware_revision);
  info->capability = t.u32_or0(v31::firmware_capability);
  info->scratch_base = t.u32_or0(v31::bios_scratch_reg_startaddr);
  info->memory_module_id = t.u8_or0(v31::mem_module_id);
  info->cooling_solution_id = t.u8_or0(v31::coolingsolution_id);
  info->mc_base_address = (uint64_t{t.u32_or0(v31::mc_baseaddr_high)} << 32) | t.u32_or0(v31::mc_baseaddr_low);
  if (crev <= 4) {
    // 3.5 replaced the boot clocks and voltages with reserved fields.
    info->boot_values_present = true;
    info->boot_sclk_10khz = t.u32_or0(v31::bootup_sclk_in10khz);
    info->boot_mclk_10khz = t.u32_or0(v31::bootup_mclk_in10khz);
    info->boot_vddc_mv = t.u16_or0(v31::bootup_vddc_mv);
    info->boot_vddci_mv = t.u16_or0(v31::bootup_vddci_mv);
    info->boot_mvddc_mv = t.u16_or0(v31::bootup_mvddc_mv);
    info->boot_vddgfx_mv = t.u16_or0(v31::bootup_vddgfx_mv);
  }
  if (crev >= 2) {
    info->board_i2c_feature_id = t.u8_or0(v32::board_i2c_feature_id);
    info->board_i2c_feature_gpio_id = t.u8_or0(v32::board_i2c_feature_gpio_id);
    info->board_i2c_feature_slave_addr = t.u8_or0(v32::board_i2c_feature_slave_addr);
  }
  if (crev >= 2 && crev <= 4) {
    info->boot_mvddq_mv = t.u16_or0(v32::bootup_mvddq_mv);
    info->boot_mvpp_mv = t.u16_or0(v32::bootup_mvpp_mv);
    info->zfb_start_16mb = t.u32_or0(v32::zfbstartaddrin16mb);
  }
  if (crev >= 3) info->pptable_id = t.u32_or0(v33::pplib_pptable_id);
  if (crev >= 4) {
    info->ras_eeprom_i2c_address = t.u8_or0(v34::ras_rom_i2c_slave_addr);
    info->maco_power_limit_mw = t.u32_or0(v34::maco_pwrlimit_mw);
    info->usb_power_limit_mw = t.u32_or0(v34::usb_pwrlimit_mw);
    info->fw_reserved_kb = t.u32_or0(v34::fw_reserved_size_in_kb);
  }
  if (crev == 4) {
    info->mvdd_ratio = t.u32_or0(v34::mvdd_ratio);
    info->hw_boot_vddgfx_mv = t.u16_or0(v34::hw_bootup_vddgfx_mv);
    info->hw_boot_vddc_mv = t.u16_or0(v34::hw_bootup_vddc_mv);
    info->hw_boot_mvddc_mv = t.u16_or0(v34::hw_bootup_mvddc_mv);
    info->hw_boot_vddci_mv = t.u16_or0(v34::hw_bootup_vddci_mv);
    info->pspbl_init_done_register = t.u32_or0(v34::pspbl_init_done_reg_addr);
    info->pspbl_init_done_value = t.u32_or0(v34::pspbl_init_done_value);
    info->pspbl_init_done_timeout = t.u32_or0(v34::pspbl_init_done_check_timeout);
  }
  if (crev == 5) {
    info->fw_protect_region_kb = t.u32_or0(v35::fw_protect_region_size_in_kb);
    info->hw_blt_mode = t.u8_or0(v35::hw_blt_mode);
    info->spi_rom_size = t.u32_or0(v35::spi_rom_size);
    info->supported_devices_in_objinfo = t.u16_or0(v35::support_dev_in_objinfo);
    info->display_phy_tuning_size = t.u16_or0(v35::disp_phy_tunning_size);
  }
}

AtomError present_or_error(const AtomTable& t) {
  if (t.present()) return AtomError::None;
  return t.error;
}

// PLL limits with the 12.11 defaults and divider ranges.
void pixel_dividers(AtomPllLimits* p) {
  p->min_post_div = 2, p->max_post_div = 0x7F;
  p->min_ref_div = 2, p->max_ref_div = 0x3FF;
  p->min_feedback_div = 4, p->max_feedback_div = 0xFFF;
  p->min_frac_feedback_div = 0, p->max_frac_feedback_div = 9;
}
void engine_dividers(AtomPllLimits* p) {
  p->min_post_div = 1, p->max_post_div = 1;
  p->min_ref_div = 2, p->max_ref_div = 0xFF;
  p->min_feedback_div = 4, p->max_feedback_div = 0xFF;
  p->min_frac_feedback_div = 0, p->max_frac_feedback_div = 0;
}

}  // namespace

AtomError read_firmware_info(const AmdAtomImage& image, AtomFirmwareInfo* info) {
  *info = AtomFirmwareInfo();
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  const AtomTable table = image.data_table(data::kFirmwareInfo);
  if (const AtomError e = present_or_error(table); e != AtomError::None) [[unlikely]] return e;
  const uint32_t size = structure_size(table.frev, table.crev);
  if (size == 0) [[unlikely]] return AtomError::BadRevision;
  info->frev = table.frev;
  info->crev = table.crev;
  info->truncated = table.size < size;
  const AtomTableReader t(image, table);
  if (table.frev == 3) read_atomfirmware(t, table.crev, info);
  else read_legacy(t, table.frev, table.crev, info);
  return AtomError::None;
}

AtomError legacy_clocks(const AtomFirmwareInfo& info, AtomLegacyClocks* clocks) {
  *clocks = AtomLegacyClocks();
  if (info.atomfirmware || info.frev == 0) [[unlikely]] return AtomError::BadRevision;
  const AtomLegacyClockFields& c = info.legacy;
  auto or_default = [](uint32_t value, uint32_t fallback) { return value ? value : fallback; };

  AtomPllLimits& p = clocks->pixel;
  pixel_dividers(&p);
  p.reference = c.reference_clock;
  p.min_output = or_default(c.min_pixel_pll_output, kDefaultMinPllOutput);
  p.max_output = c.max_pixel_pll_output;
  p.min_input = c.min_pixel_pll_input;
  p.max_input = c.max_pixel_pll_input;
  p.lcd_min_output = c.lcd_min_pixel_pll_output ? uint32_t{c.lcd_min_pixel_pll_output} * 100 : p.min_output;
  p.lcd_max_output = c.lcd_max_pixel_pll_output ? uint32_t{c.lcd_max_pixel_pll_output} * 100 : p.max_output;

  AtomPllLimits& e = clocks->engine;
  engine_dividers(&e);
  e.reference = c.reference_clock;
  e.min_output = or_default(c.min_engine_pll_output, kDefaultMinPllOutput);
  e.max_output = c.max_engine_pll_output;
  e.min_input = c.min_engine_pll_input;
  e.max_input = c.max_engine_pll_input;
  e.lcd_min_output = e.min_output;
  e.lcd_max_output = e.max_output;

  AtomPllLimits& m = clocks->memory;
  engine_dividers(&m);
  m.reference = info.frev >= 2 ? c.memory_reference_clock : c.reference_clock;
  m.min_output = or_default(c.min_memory_pll_output, kDefaultMinPllOutput);
  m.max_output = c.max_memory_pll_output;
  m.min_input = c.min_memory_pll_input;
  m.max_input = c.max_memory_pll_input;
  m.lcd_min_output = m.min_output;
  m.lcd_max_output = m.max_output;

  clocks->max_pixel_clock = or_default(c.max_pixel_clock, kDefaultMaxPixelClock);
  if (info.frev >= 2) {
    const uint32_t raw = c.default_display_clock;
    clocks->default_display_clock_raw = raw;
    // amdgpu's "reasonable default for DP" (12.11). radeon instead substitutes per DCE generation when the value is 0: the chip unit's rule.
    clocks->default_display_clock = raw < 53900 ? 60000 : raw <= 60000 ? 62500 : raw;
    clocks->dp_external_clock = c.dp_external_clock;
  }
  return AtomError::None;
}

AtomError core_reference_clock(const AmdAtomImage& image, uint32_t* refclk_10khz) {
  const AtomTable table = image.data_table(data::ksmu_info);
  if (const AtomError e = present_or_error(table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 3 && table.frev != 4) [[unlikely]] return AtomError::BadRevision;
  // core_refclk_10khz is at 0x10 in smu_info 3.1-3.6 and 4.0.
  static_assert(fw::atom_smu_info_v3_1::core_refclk_10khz.offset == fw::atom_smu_info_v4_0::core_refclk_10khz.offset);
  if (!AtomTableReader(image, table).u32(fw::atom_smu_info_v3_1::core_refclk_10khz, refclk_10khz)) [[unlikely]] return AtomError::TableMalformed;
  return AtomError::None;
}

AtomError memory_reference_clock(const AmdAtomImage& image, uint32_t* refclk_10khz) {
  const AtomTable table = image.data_table(data::kumc_info);
  if (const AtomError e = present_or_error(table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 3 && table.frev != 4) [[unlikely]] return AtomError::BadRevision;
  static_assert(fw::atom_umc_info_v3_1::mem_refclk_10khz.offset == fw::atom_umc_info_v4_0::mem_refclk_10khz.offset);
  if (!AtomTableReader(image, table).u32(fw::atom_umc_info_v3_1::mem_refclk_10khz, refclk_10khz)) [[unlikely]] return AtomError::TableMalformed;
  return AtomError::None;
}

AtomError gpu_timer_reference_clock(const AmdAtomImage& image, uint32_t* refclk) {
  const AtomTable table = image.data_table(data::kgfx_info);
  if (const AtomError e = present_or_error(table); e != AtomError::None) [[unlikely]] return e;
  const bool usable = table.frev == 3 || (table.frev == 2 && table.crev >= 2);
  if (!usable) [[unlikely]] return AtomError::BadRevision;
  static_assert(fw::atom_gfx_info_v3_0::golden_tsc_count_lower_refclk.offset == fw::atom_gfx_info_v2_2::rlc_gpu_timer_refclk.offset);
  if (!AtomTableReader(image, table).u32(fw::atom_gfx_info_v2_2::rlc_gpu_timer_refclk, refclk)) [[unlikely]] return AtomError::TableMalformed;
  return AtomError::None;
}

AtomError read_firmware_vram(const AmdAtomImage& image, AtomFirmwareVram* vram) {
  *vram = AtomFirmwareVram();
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  constexpr uint32_t kFlagShift = 30, kAddressMask = 0x3FFFFFFF;
  const AtomTable usage = image.data_table(data::kVRAM_UsageByFirmware);
  if (usage.present()) {
    const AtomTableReader t(image, usage);
    uint32_t start = 0, size_kb = 0;
    bool ok = false;
    if (!image.atomfirmware_header()) {
      namespace u = legacy::ATOM_VRAM_USAGE_BY_FIRMWARE;
      namespace r = legacy::ATOM_FIRMWARE_VRAM_RESERVE_INFO;
      uint16_t kb = 0;
      ok = t.u32(u::asFirmwareVramReserveInfo.offset + r::ulStartAddrUsedByFirmware.offset, &start) &&
           t.u16(u::asFirmwareVramReserveInfo.offset + r::usFirmwareUseInKb.offset, &kb);
      size_kb = kb;
    } else if (usage.crev <= 1) {
      namespace v21 = fw::vram_usagebyfirmware_v2_1;
      uint16_t kb = 0;
      ok = t.u32(v21::start_address_in_kb, &start) && t.u16(v21::used_by_firmware_in_kb, &kb);
      size_kb = kb;
    }
    if (ok) {
      vram->vbios_block_present = true;
      vram->vbios_block_flags = static_cast<uint8_t>(start >> kFlagShift);
      vram->vbios_block_offset = uint64_t{start & kAddressMask} << 10;
      vram->vbios_block_bytes = uint64_t{size_kb} << 10;
    }
  }
  if (image.atomfirmware_header()) {
    AtomFirmwareInfo info;
    if (read_firmware_info(image, &info) == AtomError::None && info.atomfirmware) vram->top_reserved_bytes = uint64_t{info.fw_reserved_kb} << 10;
  }
  return AtomError::None;
}

}  // namespace hardware::amd_atom
