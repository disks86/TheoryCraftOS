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

// FirmwareInfo (master data 4) of every revision, the clocks and PLL limits it carries, the other reference clocks of atomfirmware images, and
// the VRAM the firmware keeps (docs/Hardware/AMD/AtomBios.md 7.5, 9.1, 9.3 (SRAM ECC, RAS EEPROM), 12.11 (PLL limits), 15.1).
//
// Revisions: legacy ATOM_FIRMWARE_INFO 1.1, 1.2, 1.3, 1.4, 2.1, 2.2 and atomfirmware firmware_info 3.1, 3.2, 3.3, 3.4, 3.5 (frev 3). Any other
// revision is BadRevision. Every field is read only when the table's declared size covers it; a field the table is too short for is reported as
// absent (0, and the `truncated` flag), so that a short table never reads bytes that belong to the next one.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"

namespace hardware::amd_atom {

// The fields of the legacy revisions that 12.11 turns into PLL limits, raw (10 kHz units unless said otherwise; 0 = absent or not given).
struct AtomLegacyClockFields {
  uint32_t max_engine_pll_output = 0, max_memory_pll_output = 0, max_pixel_pll_output = 0;   // ul*PLL_Output (2.2: engine/memory absent)
  uint32_t min_pixel_pll_output = 0;                                                         // ulMinPixelClockPLL_Output (1.2+)
  uint16_t min_engine_pll_input = 0, max_engine_pll_input = 0, min_engine_pll_output = 0;    // 1.x, 2.1
  uint16_t min_memory_pll_input = 0, max_memory_pll_input = 0, min_memory_pll_output = 0;    // 1.x, 2.1
  uint16_t max_pixel_clock = 0;                                                              // usMaxPixelClock (not in 2.2)
  uint16_t min_pixel_pll_input = 0, max_pixel_pll_input = 0;
  uint16_t lcd_min_pixel_pll_output = 0, lcd_max_pixel_pll_output = 0;                       // 1.4+, in 1 MHz units (x 100 for 10 kHz)
  uint16_t reference_clock = 0;                // u16 at 0x52: usReferenceClock (1.x) / usCoreReferenceClock (2.x)
  uint16_t memory_reference_clock = 0;         // usMemoryReferenceClock (2.1+); 0 on 1.x
  uint32_t default_display_clock = 0;          // ulDefaultDispEngineClkFreq (2.1+)
  uint16_t dp_external_clock = 0;              // usUniphyDPModeExtClkFreq (2.1+)
  uint32_t asic_max_engine_clock = 0, asic_max_memory_clock = 0;   // 1.x
  uint8_t asic_max_temperature = 0;                                // 1.x
  uint8_t min_allowed_backlight = 0;                               // 1.2+
  uint8_t design_id = 0;                                           // 1.x
  uint32_t spll_output = 0, gpupll_output = 0;                     // 2.2
  uint8_t remote_display_config = 0, product_branding = 0;         // 2.2
};

struct AtomFirmwareInfo {
  uint8_t frev = 0, crev = 0;
  bool atomfirmware = false;           // frev 3
  bool truncated = false;              // the declared size is smaller than the revision's structure: the missing fields read as 0
  uint32_t firmware_revision = 0;
  // Boot clocks (10 kHz) and voltages (mV). 3.5 has no boot clocks or voltages (`boot_values_present` false).
  bool boot_values_present = false;
  uint32_t boot_sclk_10khz = 0, boot_mclk_10khz = 0;
  uint16_t boot_vddc_mv = 0, boot_vddci_mv = 0, boot_mvddc_mv = 0, boot_vddgfx_mv = 0;   // legacy: VDDC from 1.4, the others in 2.2
  uint16_t boot_mvddq_mv = 0, boot_mvpp_mv = 0;                                         // 3.2-3.4
  uint32_t capability = 0;             // usFirmwareCapability (legacy, 16 bits) or firmware_capability (atomfirmware)
  uint8_t memory_module_id = 0, cooling_solution_id = 0;   // cooling: 2.2, 3.x
  // atomfirmware only.
  uint32_t scratch_base = 0;           // bios_scratch_reg_startaddr (dword index)
  uint64_t mc_base_address = 0;        // mc_baseaddr_high:low
  uint8_t board_i2c_feature_id = 0, board_i2c_feature_gpio_id = 0, board_i2c_feature_slave_addr = 0;   // 3.2+
  uint8_t ras_eeprom_i2c_address = 0;  // 3.4+ ras_rom_i2c_slave_addr (0: no RAS EEPROM)
  uint32_t zfb_start_16mb = 0;         // 3.2-3.4
  uint32_t pptable_id = 0;             // 3.3+
  uint32_t mvdd_ratio = 0;             // 3.4
  uint16_t hw_boot_vddgfx_mv = 0, hw_boot_vddc_mv = 0, hw_boot_mvddc_mv = 0, hw_boot_vddci_mv = 0;   // 3.4
  uint32_t maco_power_limit_mw = 0, usb_power_limit_mw = 0;   // 3.4+
  uint32_t fw_reserved_kb = 0;         // 3.4+ fw_reserved_size_in_kb (9.1)
  uint32_t pspbl_init_done_register = 0, pspbl_init_done_value = 0, pspbl_init_done_timeout = 0;   // 3.4
  uint32_t fw_protect_region_kb = 0;   // 3.5
  uint32_t spi_rom_size = 0;           // 3.5
  uint16_t supported_devices_in_objinfo = 0, display_phy_tuning_size = 0;   // 3.5
  uint8_t hw_blt_mode = 0;             // 3.5
  // Legacy only.
  AtomLegacyClockFields legacy;

  bool sram_ecc() const { return atomfirmware && (capability & kCapSramEcc) != 0; }   // 9.3
  bool has_ras_eeprom() const { return ras_eeprom_i2c_address != 0; }                 // 9.3
  static constexpr uint32_t kCapSramEcc = 1u << 9;
};

// Reads FirmwareInfo. TableMissing / TableMalformed from the master entry, BadRevision for a revision not listed above.
[[nodiscard]] AtomError read_firmware_info(const AmdAtomImage& image, AtomFirmwareInfo* info);

// 12.11: one PLL's limits, in 10 kHz units.
struct AtomPllLimits {
  uint32_t reference = 0;
  uint32_t min_output = 0, max_output = 0;
  uint32_t min_input = 0, max_input = 0;
  uint32_t lcd_min_output = 0, lcd_max_output = 0;   // pixel PLL only (equal to min/max_output when the BIOS gives none)
  // The driver's divider ranges (12.11 "driver constants").
  uint32_t min_post_div = 0, max_post_div = 0, min_ref_div = 0, max_ref_div = 0, min_feedback_div = 0, max_feedback_div = 0;
  uint32_t min_frac_feedback_div = 0, max_frac_feedback_div = 0;
};

struct AtomLegacyClocks {
  AtomPllLimits pixel, engine, memory;
  uint32_t max_pixel_clock = 0;          // 40000 (400 MHz) when the BIOS gives 0
  uint32_t default_display_clock = 0;    // 2.1+, with amdgpu's DP adjustment (below 53900: 60000; 53900-60000: 62500); 0 before 2.1
  uint32_t default_display_clock_raw = 0;
  uint32_t dp_external_clock = 0;        // 0: none
};

inline constexpr uint32_t kDefaultMinPllOutput = 64800;   // 648 MHz
inline constexpr uint32_t kDefaultMaxPixelClock = 40000;  // 400 MHz

// 12.11 from a legacy FirmwareInfo. BadRevision for an atomfirmware table (its PLL data is in smu_info / umc_info, 15.1).
[[nodiscard]] AtomError legacy_clocks(const AtomFirmwareInfo& info, AtomLegacyClocks* clocks);

// 15.1 on atomfirmware images: the system (engine) PLL reference from smu_info 3.x / 4.0 core_refclk_10khz, and the memory PLL reference from
// umc_info mem_refclk_10khz (3.x, 4.0). TableMissing / BadRevision / TableMalformed when the table is absent, of another format, or too short.
[[nodiscard]] AtomError core_reference_clock(const AmdAtomImage& image, uint32_t* refclk_10khz);
[[nodiscard]] AtomError memory_reference_clock(const AmdAtomImage& image, uint32_t* refclk_10khz);
// 15.1: the GPU timestamp reference on Navi10 and later, gfx_info golden_tsc_count_lower_refclk (frev 3, or 2.6) / rlc_gpu_timer_refclk (other
// 2.2+ revisions); both are the u32 at 0x28. BadRevision for 2.0 and 2.1, which have neither.
[[nodiscard]] AtomError gpu_timer_reference_clock(const AmdAtomImage& image, uint32_t* refclk);

// 9.1: the VRAM the firmware keeps out of the driver's allocator.
struct AtomFirmwareVram {
  // Legacy VRAM_UsageByFirmware / atomfirmware vram_usagebyfirmware 2.1: where the x86 VBIOS keeps its data (start in bytes, flags removed), and
  // its size. Keep it unused while the VBIOS may still run (before the driver takes over the display).
  bool vbios_block_present = false;
  uint8_t vbios_block_flags = 0;   // bits 31:30 of the start address
  uint64_t vbios_block_offset = 0, vbios_block_bytes = 0;
  // firmware_info 3.4/3.5 fw_reserved_size_in_kb: bytes at the top of VRAM (0 for other revisions).
  uint64_t top_reserved_bytes = 0;
};
[[nodiscard]] AtomError read_firmware_vram(const AmdAtomImage& image, AtomFirmwareVram* vram);

}  // namespace hardware::amd_atom
